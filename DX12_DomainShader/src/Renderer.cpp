#include "Renderer.h"

#include "Heightmap.h"
#include "Log.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstring>

// ビルド時に fxc が HLSL をコンパイルして作るヘッダー（シェーダーのバイトコードの配列）。
// $(IntDir) に出力され、プロジェクトの「追加のインクルード ディレクトリ」に指定してある。
#include "TerrainVS.h"
#include "TerrainHS_Integer.h"
#include "TerrainHS_FractionalEven.h"
#include "TerrainHS_FractionalOdd.h"
#include "TerrainDS.h"
#include "TerrainPS.h"
#include "WireframePS.h"

using namespace DirectX;

namespace
{
    constexpr DXGI_FORMAT kBackBufferFormat   = DXGI_FORMAT_R8G8B8A8_UNORM;
    constexpr DXGI_FORMAT kRenderTargetFormat = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;   // sRGB として書き込む
    constexpr DXGI_FORMAT kDepthFormat        = DXGI_FORMAT_D32_FLOAT;

    // シェーダーの定数バッファ（Common.hlsli の FrameConstants と同じ並び）
    struct FrameConstants
    {
        XMFLOAT4X4 viewProj;

        XMFLOAT3 cameraPos;
        float    heightScale;

        XMFLOAT3 sunDirection;
        float    terrainSize;

        XMFLOAT2 heightmapTexelSize;
        float    screenScale;
        float    targetEdgePixels;

        float    uniformTessFactor;
        uint32_t tessMode;
        uint32_t frustumCulling;
        uint32_t colorMode;

        XMFLOAT4 frustumPlanes[6];

        XMFLOAT3 fogColor;
        float    fogDensity;

        XMFLOAT4 wireColor;

        float    seaLevel;
        uint32_t wireUsesTessColor;
        XMFLOAT2 padding;
    };
    static_assert(sizeof(FrameConstants) == 272, "Common.hlsli の FrameConstants と大きさを合わせる");

    // 定数バッファビューは 256 バイト境界に置く必要がある
    constexpr UINT kConstantBufferStride = (sizeof(FrameConstants) + 255u) & ~255u;

    // 頂点バッファの 1 頂点 = パッチの制御点
    struct ControlPoint
    {
        XMFLOAT3 position;   // Y = 0 の平面上の位置
        XMFLOAT2 uv;         // 高さマップの UV
    };

    XMFLOAT3 SrgbToLinear(float r, float g, float b)
    {
        return XMFLOAT3(std::pow(r, 2.2f), std::pow(g, 2.2f), std::pow(b, 2.2f));
    }

    const XMFLOAT3 kSkyColor       = SrgbToLinear(0.64f, 0.77f, 0.91f);   // 背景とフォグの色
    const XMFLOAT3 kWireBackground = SrgbToLinear(0.05f, 0.06f, 0.08f);   // ワイヤーフレームのみの表示の背景

    // ---- D3D12 の構造体を作る小さなヘルパー（d3dx12.h の代わり）----------------------

    D3D12_HEAP_PROPERTIES HeapProperties(D3D12_HEAP_TYPE type)
    {
        D3D12_HEAP_PROPERTIES props = {};
        props.Type = type;
        props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
        props.CreationNodeMask = 1;
        props.VisibleNodeMask = 1;
        return props;
    }

    D3D12_RESOURCE_DESC BufferDesc(UINT64 size)
    {
        D3D12_RESOURCE_DESC desc = {};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = size;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_UNKNOWN;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        return desc;
    }

    D3D12_RESOURCE_DESC Texture2DDesc(DXGI_FORMAT format, UINT width, UINT height, UINT16 mipLevels,
                                      D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
    {
        D3D12_RESOURCE_DESC desc = {};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = mipLevels;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = flags;
        return desc;
    }

    D3D12_RESOURCE_BARRIER TransitionBarrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                                             D3D12_RESOURCE_STATES after)
    {
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = resource;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = before;
        barrier.Transition.StateAfter = after;
        return barrier;
    }

    // ビュー・プロジェクション行列から視錐台の 6 平面を取り出す（Gribb と Hartmann の方法）。
    // DirectXMath は行ベクトルの規約（clip = p × M）なので、M の列を組み合わせる。
    // 例: 左の平面は -w <= x、つまり p・(列3 + 列0) >= 0。
    void ExtractFrustumPlanes(FXMMATRIX viewProj, XMFLOAT4 planes[6])
    {
        XMFLOAT4X4 m;
        XMStoreFloat4x4(&m, viewProj);
        auto column = [&m](int c) { return XMVectorSet(m.m[0][c], m.m[1][c], m.m[2][c], m.m[3][c]); };
        const XMVECTOR c0 = column(0);
        const XMVECTOR c1 = column(1);
        const XMVECTOR c2 = column(2);
        const XMVECTOR c3 = column(3);

        const XMVECTOR raw[6] =
        {
            XMVectorAdd(c3, c0),        // 左   -w <= x
            XMVectorSubtract(c3, c0),   // 右    x <= w
            XMVectorAdd(c3, c1),        // 下   -w <= y
            XMVectorSubtract(c3, c1),   // 上    y <= w
            c2,                         // 手前  0 <= z
            XMVectorSubtract(c3, c2),   // 奥    z <= w
        };
        for (int i = 0; i < 6; ++i)
        {
            XMStoreFloat4(&planes[i], XMPlaneNormalize(raw[i]));   // 法線を単位ベクトルにする
        }
    }
}

const wchar_t* ToString(Partitioning partitioning)
{
    switch (partitioning)
    {
    case Partitioning::Integer:        return L"integer";
    case Partitioning::FractionalEven: return L"fractional_even";
    case Partitioning::FractionalOdd:  return L"fractional_odd";
    default:                           return L"?";
    }
}

// =============================================================================
// 初期化
// =============================================================================

Renderer::~Renderer()
{
    // GPU が使っているリソースを解放しないように、処理の完了を待つ
    if (m_queue && m_fence && m_fenceEvent)
    {
        try
        {
            WaitForGpu();
        }
        catch (...)
        {
        }
    }
    if (m_fenceEvent)
    {
        CloseHandle(m_fenceEvent);
    }
}

void Renderer::Initialize(HWND hwnd, UINT width, UINT height, bool useWarp, const Heightmap& heightmap,
                          const TerrainDesc& terrain)
{
    m_width = std::max(width, 1u);
    m_height = std::max(height, 1u);
    m_terrain = terrain;
    m_heightmapSize = heightmap.Size();

    CreateDevice(useWarp);
    CreateCommandObjects();
    CreateSwapChain(hwnd);
    CreateDescriptorHeaps();
    CreateSizeDependentResources();
    CreateRootSignature();
    CreatePipelineStates();
    CreateConstantBuffer();
    CreateQueryObjects();
    UploadStaticResources(heightmap);
    FlushDebugMessages();
}

void Renderer::CreateDevice(bool useWarp)
{
    UINT factoryFlags = 0;

#if defined(_DEBUG)
    // デバッグレイヤー: API の誤った使い方を検出して、出力ウィンドウに表示する。
    // （Windows のオプション機能「グラフィックス ツール」が必要）
    bool debugLayerEnabled = false;
    {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
        {
            debug->EnableDebugLayer();
            debugLayerEnabled = true;
            factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
        }
        else
        {
            Log::Write(L"D3D12 デバッグレイヤーを有効にできませんでした（グラフィックス ツールがインストールされていない可能性があります）");
        }
    }
#endif

    if (FAILED(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory))))
    {
        THROW_IF_FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&m_factory)));
    }

    if (!useWarp)
    {
        // 高性能な GPU から順に、D3D12（機能レベル 11_0）に対応しているものを探す
        ComPtr<IDXGIFactory6> factory6;
        if (SUCCEEDED(m_factory.As(&factory6)))
        {
            for (UINT i = 0; !m_device; ++i)
            {
                ComPtr<IDXGIAdapter1> adapter;
                if (factory6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) ==
                    DXGI_ERROR_NOT_FOUND)
                {
                    break;
                }
                DXGI_ADAPTER_DESC1 desc = {};
                adapter->GetDesc1(&desc);
                if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 &&
                    SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device))))
                {
                    m_adapterName = desc.Description;
                }
            }
        }
    }

    if (!m_device)
    {
        // 対応する GPU がない（または --warp を指定した）ときは、WARP（ソフトウェアラスタライザー）を使う
        ComPtr<IDXGIAdapter1> warpAdapter;
        THROW_IF_FAILED(m_factory->EnumWarpAdapter(IID_PPV_ARGS(&warpAdapter)));
        THROW_IF_FAILED(D3D12CreateDevice(warpAdapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device)));
        DXGI_ADAPTER_DESC1 desc = {};
        warpAdapter->GetDesc1(&desc);
        m_adapterName = desc.Description;
        m_isWarp = true;
    }
    m_device->SetName(L"Device");

#if defined(_DEBUG)
    if (debugLayerEnabled && SUCCEEDED(m_device.As(&m_infoQueue)))
    {
        if (IsDebuggerPresent())
        {
            // デバッガーの接続中は、エラーが起きた時点で止める
            m_infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, TRUE);
            m_infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, TRUE);
        }

        // 情報レベルのメッセージは記録しない（警告とエラーだけをログに書く）
        D3D12_MESSAGE_SEVERITY denySeverities[] = { D3D12_MESSAGE_SEVERITY_INFO, D3D12_MESSAGE_SEVERITY_MESSAGE };
        D3D12_INFO_QUEUE_FILTER filter = {};
        filter.DenyList.NumSeverities = _countof(denySeverities);
        filter.DenyList.pSeverityList = denySeverities;
        m_infoQueue->PushStorageFilter(&filter);
    }
#endif
}

void Renderer::CreateCommandObjects()
{
    D3D12_COMMAND_QUEUE_DESC queueDesc = {};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    THROW_IF_FAILED(m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_queue)));

    for (UINT i = 0; i < kFrameCount; ++i)
    {
        THROW_IF_FAILED(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_allocators[i])));
    }
    THROW_IF_FAILED(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocators[0].Get(), nullptr,
                                                IID_PPV_ARGS(&m_commandList)));
    THROW_IF_FAILED(m_commandList->Close());

    THROW_IF_FAILED(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)));
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!m_fenceEvent)
    {
        THROW_IF_FAILED(HRESULT_FROM_WIN32(GetLastError()));
    }
}

void Renderer::CreateSwapChain(HWND hwnd)
{
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = m_width;
    desc.Height = m_height;
    desc.Format = kBackBufferFormat;   // フリップモデルのスワップチェーンは _SRGB にできないので、RTV で sRGB にする
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = kFrameCount;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

    ComPtr<IDXGISwapChain1> swapChain;
    THROW_IF_FAILED(m_factory->CreateSwapChainForHwnd(m_queue.Get(), hwnd, &desc, nullptr, nullptr, &swapChain));
    THROW_IF_FAILED(m_factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER));   // Alt+Enter の全画面切り替えは使わない
    THROW_IF_FAILED(swapChain.As(&m_swapChain));
    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
}

void Renderer::CreateDescriptorHeaps()
{
    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc = {};
    rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvDesc.NumDescriptors = kFrameCount;
    THROW_IF_FAILED(m_device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&m_rtvHeap)));
    m_rtvDescriptorSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_DESCRIPTOR_HEAP_DESC dsvDesc = {};
    dsvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    dsvDesc.NumDescriptors = 1;
    THROW_IF_FAILED(m_device->CreateDescriptorHeap(&dsvDesc, IID_PPV_ARGS(&m_dsvHeap)));

    D3D12_DESCRIPTOR_HEAP_DESC srvDesc = {};
    srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvDesc.NumDescriptors = 1;
    srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    THROW_IF_FAILED(m_device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&m_srvHeap)));
}

void Renderer::CreateSizeDependentResources()
{
    // バックバッファの RTV（sRGB として書き込む）
    for (UINT i = 0; i < kFrameCount; ++i)
    {
        THROW_IF_FAILED(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_backBuffers[i])));
        D3D12_RENDER_TARGET_VIEW_DESC rtvDesc = {};
        rtvDesc.Format = kRenderTargetFormat;
        rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        m_device->CreateRenderTargetView(m_backBuffers[i].Get(), &rtvDesc, RtvHandle(i));
    }

    // 深度バッファ
    const D3D12_HEAP_PROPERTIES heap = HeapProperties(D3D12_HEAP_TYPE_DEFAULT);
    const D3D12_RESOURCE_DESC desc = Texture2DDesc(kDepthFormat, m_width, m_height, 1, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    D3D12_CLEAR_VALUE clearValue = {};
    clearValue.Format = kDepthFormat;
    clearValue.DepthStencil.Depth = 1.0f;
    THROW_IF_FAILED(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                                      &clearValue, IID_PPV_ARGS(&m_depthBuffer)));
    m_depthBuffer->SetName(L"DepthBuffer");

    D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
    dsvDesc.Format = kDepthFormat;
    dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    m_device->CreateDepthStencilView(m_depthBuffer.Get(), &dsvDesc, m_dsvHeap->GetCPUDescriptorHandleForHeapStart());
}

void Renderer::CreateRootSignature()
{
    // [0] 定数バッファ b0（ルート CBV）。VS・HS・DS・PS のすべてで使う
    // [1] 高さマップ t0（ディスクリプターテーブル）。VS・DS・PS で使う
    // s0 は静的サンプラー
    D3D12_DESCRIPTOR_RANGE srvRange = {};
    srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors = 1;
    srvRange.BaseShaderRegister = 0;
    srvRange.OffsetInDescriptorsFromTableStart = 0;

    D3D12_ROOT_PARAMETER params[2] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable.NumDescriptorRanges = 1;
    params[1].DescriptorTable.pDescriptorRanges = &srvRange;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
    sampler.MinLOD = 0.0f;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderRegister = 0;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC desc = {};
    desc.NumParameters = _countof(params);
    desc.pParameters = params;
    desc.NumStaticSamplers = 1;
    desc.pStaticSamplers = &sampler;
    desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> error;
    const HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error);
    if (FAILED(hr))
    {
        const std::string message = error ? static_cast<const char*>(error->GetBufferPointer()) : "unknown error";
        throw std::runtime_error("D3D12SerializeRootSignature: " + message);
    }
    THROW_IF_FAILED(m_device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                  IID_PPV_ARGS(&m_rootSignature)));
}

void Renderer::CreatePipelineStates()
{
    const D3D12_INPUT_ELEMENT_DESC inputLayout[] =
    {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(ControlPoint, position), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, offsetof(ControlPoint, uv),       D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    // 分割方法ごとのハルシェーダー（partitioning 属性はコンパイル時に決まるため、別々のシェーダーになる）
    const D3D12_SHADER_BYTECODE hullShaders[] =
    {
        { g_TerrainHS_Integer,        sizeof(g_TerrainHS_Integer) },
        { g_TerrainHS_FractionalEven, sizeof(g_TerrainHS_FractionalEven) },
        { g_TerrainHS_FractionalOdd,  sizeof(g_TerrainHS_FractionalOdd) },
    };
    static_assert(_countof(hullShaders) == static_cast<size_t>(Partitioning::Count));

    D3D12_GRAPHICS_PIPELINE_STATE_DESC base = {};
    base.pRootSignature = m_rootSignature.Get();
    base.VS = { g_TerrainVS, sizeof(g_TerrainVS) };
    base.DS = { g_TerrainDS, sizeof(g_TerrainDS) };
    base.PS = { g_TerrainPS, sizeof(g_TerrainPS) };

    for (D3D12_RENDER_TARGET_BLEND_DESC& rt : base.BlendState.RenderTarget)
    {
        rt.BlendEnable = FALSE;
        rt.LogicOpEnable = FALSE;
        rt.SrcBlend = D3D12_BLEND_ONE;
        rt.DestBlend = D3D12_BLEND_ZERO;
        rt.BlendOp = D3D12_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D12_BLEND_ONE;
        rt.DestBlendAlpha = D3D12_BLEND_ZERO;
        rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        rt.LogicOp = D3D12_LOGIC_OP_NOOP;
        rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
    base.SampleMask = UINT_MAX;

    base.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    base.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;   // 時計回りが表（HS の outputtopology("triangle_cw") と合わせる）
    base.RasterizerState.FrontCounterClockwise = FALSE;
    base.RasterizerState.DepthClipEnable = TRUE;

    base.DepthStencilState.DepthEnable = TRUE;
    base.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    base.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    base.DepthStencilState.StencilEnable = FALSE;
    base.DepthStencilState.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
    base.DepthStencilState.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
    base.DepthStencilState.FrontFace = { D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS };
    base.DepthStencilState.BackFace = base.DepthStencilState.FrontFace;

    base.InputLayout = { inputLayout, _countof(inputLayout) };
    // テッセレーションを使うときは、プリミティブの種類を「パッチ」にする（HS と DS が必須になる）
    base.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
    base.NumRenderTargets = 1;
    base.RTVFormats[0] = kRenderTargetFormat;
    base.DSVFormat = kDepthFormat;
    base.SampleDesc.Count = 1;

    for (int i = 0; i < static_cast<int>(Partitioning::Count); ++i)
    {
        PipelineSet& set = m_pipelines[i];

        // (1) 地形
        D3D12_GRAPHICS_PIPELINE_STATE_DESC solid = base;
        solid.HS = hullShaders[i];
        THROW_IF_FAILED(m_device->CreateGraphicsPipelineState(&solid, IID_PPV_ARGS(&set.solid)));

        // (2) 深度だけ書く（ピクセルシェーダーなし、色は書かない）
        D3D12_GRAPHICS_PIPELINE_STATE_DESC depthOnly = solid;
        depthOnly.PS = {};
        depthOnly.BlendState.RenderTarget[0].RenderTargetWriteMask = 0;
        THROW_IF_FAILED(m_device->CreateGraphicsPipelineState(&depthOnly, IID_PPV_ARGS(&set.depthOnly)));

        // (3) ワイヤーフレーム: 同じパッチをもう一度テッセレーションして、三角形の辺だけを描く。
        //     地形の面と同じ深度になるので、深度バイアスで少し手前に寄せて、LESS_EQUAL で重ねる。
        D3D12_GRAPHICS_PIPELINE_STATE_DESC wireframe = solid;
        wireframe.PS = { g_WireframePS, sizeof(g_WireframePS) };
        wireframe.RasterizerState.FillMode = D3D12_FILL_MODE_WIREFRAME;
        wireframe.RasterizerState.DepthBias = -8;
        wireframe.RasterizerState.SlopeScaledDepthBias = -1.0f;
        wireframe.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        wireframe.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        D3D12_RENDER_TARGET_BLEND_DESC& blend = wireframe.BlendState.RenderTarget[0];
        blend.BlendEnable = TRUE;   // 地形の上に半透明で重ねる
        blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
        blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        THROW_IF_FAILED(m_device->CreateGraphicsPipelineState(&wireframe, IID_PPV_ARGS(&set.wireframe)));
    }
}

void Renderer::CreateConstantBuffer()
{
    // アップロードヒープに置いて CPU から毎フレーム書き込む（フレームごとに別の区画を使う）
    m_constantBuffer = CreateBuffer(static_cast<UINT64>(kConstantBufferStride) * kFrameCount, D3D12_HEAP_TYPE_UPLOAD,
                                    D3D12_RESOURCE_STATE_GENERIC_READ);
    m_constantBuffer->SetName(L"FrameConstants");
    const D3D12_RANGE noRead = { 0, 0 };
    THROW_IF_FAILED(m_constantBuffer->Map(0, &noRead, reinterpret_cast<void**>(&m_constantBufferData)));
}

void Renderer::CreateQueryObjects()
{
    // パイプライン統計クエリ: DS の実行回数や、ラスタライザーに送られた三角形の数を GPU から取得する
    D3D12_QUERY_HEAP_DESC desc = {};
    desc.Type = D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS;
    desc.Count = kFrameCount;
    THROW_IF_FAILED(m_device->CreateQueryHeap(&desc, IID_PPV_ARGS(&m_queryHeap)));

    m_queryReadback = CreateBuffer(sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS) * kFrameCount, D3D12_HEAP_TYPE_READBACK,
                                   D3D12_RESOURCE_STATE_COPY_DEST);
    m_queryReadback->SetName(L"PipelineStatisticsReadback");
}

void Renderer::UploadStaticResources(const Heightmap& heightmap)
{
    // ---- パッチの制御点（頂点）---------------------------------------------------------
    // (n + 1) x (n + 1) の格子点。u は +X 方向、v は -Z 方向（高さマップの上端が奥）に対応する。
    const uint32_t n = m_terrain.patchesPerSide;
    const float size = m_terrain.size;
    std::vector<ControlPoint> vertices;
    vertices.reserve(static_cast<size_t>(n + 1) * (n + 1));
    for (uint32_t row = 0; row <= n; ++row)
    {
        for (uint32_t col = 0; col <= n; ++col)
        {
            const float u = static_cast<float>(col) / static_cast<float>(n);
            const float v = static_cast<float>(row) / static_cast<float>(n);
            vertices.push_back({ XMFLOAT3((u - 0.5f) * size, 0.0f, (0.5f - v) * size), XMFLOAT2(u, v) });
        }
    }

    // ---- インデックス: 1 パッチ = 制御点 4 つ ------------------------------------------
    //   [0] (u=0, v=0) ---- [1] (u=1, v=0)
    //    |                    |
    //   [2] (u=0, v=1) ---- [3] (u=1, v=1)
    std::vector<uint32_t> indices;
    indices.reserve(static_cast<size_t>(n) * n * 4);
    for (uint32_t row = 0; row < n; ++row)
    {
        for (uint32_t col = 0; col < n; ++col)
        {
            const uint32_t i0 = row * (n + 1) + col;
            indices.push_back(i0);           // [0]
            indices.push_back(i0 + 1);       // [1]
            indices.push_back(i0 + n + 1);   // [2]
            indices.push_back(i0 + n + 2);   // [3]
        }
    }
    m_indexCount = static_cast<UINT>(indices.size());

    THROW_IF_FAILED(m_allocators[0]->Reset());
    THROW_IF_FAILED(m_commandList->Reset(m_allocators[0].Get(), nullptr));
    std::vector<ComPtr<ID3D12Resource>> uploadBuffers;   // コピーが終わるまで生かしておく

    // データをアップロードヒープ経由でデフォルトヒープのバッファへコピーする
    auto createStaticBuffer = [&](const void* data, UINT64 byteSize, D3D12_RESOURCE_STATES finalState, const wchar_t* name)
    {
        ComPtr<ID3D12Resource> buffer = CreateBuffer(byteSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
        buffer->SetName(name);
        ComPtr<ID3D12Resource> upload = CreateBuffer(byteSize, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);

        void* mapped = nullptr;
        const D3D12_RANGE noRead = { 0, 0 };
        THROW_IF_FAILED(upload->Map(0, &noRead, &mapped));
        std::memcpy(mapped, data, static_cast<size_t>(byteSize));
        upload->Unmap(0, nullptr);

        const D3D12_RESOURCE_BARRIER toCopyDest = TransitionBarrier(buffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        m_commandList->ResourceBarrier(1, &toCopyDest);
        m_commandList->CopyBufferRegion(buffer.Get(), 0, upload.Get(), 0, byteSize);
        const D3D12_RESOURCE_BARRIER toFinal = TransitionBarrier(buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, finalState);
        m_commandList->ResourceBarrier(1, &toFinal);

        uploadBuffers.push_back(upload);
        return buffer;
    };

    const UINT vertexBytes = static_cast<UINT>(vertices.size() * sizeof(ControlPoint));
    const UINT indexBytes = static_cast<UINT>(indices.size() * sizeof(uint32_t));
    m_vertexBuffer = createStaticBuffer(vertices.data(), vertexBytes, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, L"ControlPoints");
    m_indexBuffer = createStaticBuffer(indices.data(), indexBytes, D3D12_RESOURCE_STATE_INDEX_BUFFER, L"PatchIndices");

    m_vertexBufferView.BufferLocation = m_vertexBuffer->GetGPUVirtualAddress();
    m_vertexBufferView.SizeInBytes = vertexBytes;
    m_vertexBufferView.StrideInBytes = sizeof(ControlPoint);
    m_indexBufferView.BufferLocation = m_indexBuffer->GetGPUVirtualAddress();
    m_indexBufferView.SizeInBytes = indexBytes;
    m_indexBufferView.Format = DXGI_FORMAT_R32_UINT;

    // ---- 高さマップ（R32_FLOAT、ミップマップ付き）-------------------------------------
    const std::vector<std::vector<float>> mips = heightmap.BuildMipChain();
    const UINT mipCount = static_cast<UINT>(mips.size());
    const D3D12_RESOURCE_DESC textureDesc = Texture2DDesc(DXGI_FORMAT_R32_FLOAT, heightmap.Size(), heightmap.Size(),
                                                          static_cast<UINT16>(mipCount));
    const D3D12_HEAP_PROPERTIES defaultHeap = HeapProperties(D3D12_HEAP_TYPE_DEFAULT);
    THROW_IF_FAILED(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &textureDesc,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_heightmapTexture)));
    m_heightmapTexture->SetName(L"Heightmap");

    // テクスチャのコピー元は、行の先頭を 256 バイト境界にそろえる必要がある（配置は GetCopyableFootprints で求める）
    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(mipCount);
    std::vector<UINT> rowCounts(mipCount);
    std::vector<UINT64> rowBytes(mipCount);
    UINT64 uploadBytes = 0;
    m_device->GetCopyableFootprints(&textureDesc, 0, mipCount, 0, footprints.data(), rowCounts.data(), rowBytes.data(), &uploadBytes);

    ComPtr<ID3D12Resource> textureUpload = CreateBuffer(uploadBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    uint8_t* mapped = nullptr;
    const D3D12_RANGE noRead = { 0, 0 };
    THROW_IF_FAILED(textureUpload->Map(0, &noRead, reinterpret_cast<void**>(&mapped)));
    for (UINT mip = 0; mip < mipCount; ++mip)
    {
        const uint8_t* src = reinterpret_cast<const uint8_t*>(mips[mip].data());
        for (UINT row = 0; row < rowCounts[mip]; ++row)
        {
            std::memcpy(mapped + footprints[mip].Offset + static_cast<UINT64>(row) * footprints[mip].Footprint.RowPitch,
                        src + static_cast<UINT64>(row) * rowBytes[mip], static_cast<size_t>(rowBytes[mip]));
        }
    }
    textureUpload->Unmap(0, nullptr);

    for (UINT mip = 0; mip < mipCount; ++mip)
    {
        D3D12_TEXTURE_COPY_LOCATION dst = {};
        dst.pResource = m_heightmapTexture.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.SubresourceIndex = mip;

        D3D12_TEXTURE_COPY_LOCATION src = {};
        src.pResource = textureUpload.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint = footprints[mip];

        m_commandList->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    uploadBuffers.push_back(textureUpload);

    // VS・DS（ピクセルシェーダー以外）と PS の両方から読む
    const D3D12_RESOURCE_BARRIER toShaderResource = TransitionBarrier(
        m_heightmapTexture.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    m_commandList->ResourceBarrier(1, &toShaderResource);

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels = mipCount;
    m_device->CreateShaderResourceView(m_heightmapTexture.Get(), &srvDesc, m_srvHeap->GetCPUDescriptorHandleForHeapStart());

    // コピーを実行して完了を待つ（その後、アップロード用のバッファは解放してよい）
    THROW_IF_FAILED(m_commandList->Close());
    ID3D12CommandList* lists[] = { m_commandList.Get() };
    m_queue->ExecuteCommandLists(1, lists);
    WaitForGpu();
}

ComPtr<ID3D12Resource> Renderer::CreateBuffer(UINT64 size, D3D12_HEAP_TYPE heapType, D3D12_RESOURCE_STATES initialState)
{
    const D3D12_HEAP_PROPERTIES heap = HeapProperties(heapType);
    const D3D12_RESOURCE_DESC desc = BufferDesc(size);
    ComPtr<ID3D12Resource> buffer;
    THROW_IF_FAILED(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initialState, nullptr,
                                                      IID_PPV_ARGS(&buffer)));
    return buffer;
}

D3D12_CPU_DESCRIPTOR_HANDLE Renderer::RtvHandle(UINT index) const
{
    D3D12_CPU_DESCRIPTOR_HANDLE handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index) * m_rtvDescriptorSize;
    return handle;
}

// =============================================================================
// 毎フレームの処理
// =============================================================================

void Renderer::Resize(UINT width, UINT height)
{
    width = std::max(width, 1u);
    height = std::max(height, 1u);
    if (!m_swapChain || (width == m_width && height == m_height))
    {
        return;
    }

    // バックバッファを参照しているコマンドがなくなるまで待ってから作り直す
    WaitForGpu();
    for (ComPtr<ID3D12Resource>& backBuffer : m_backBuffers)
    {
        backBuffer.Reset();
    }
    m_depthBuffer.Reset();

    THROW_IF_FAILED(m_swapChain->ResizeBuffers(kFrameCount, width, height, kBackBufferFormat, 0));
    m_width = width;
    m_height = height;
    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    CreateSizeDependentResources();
}

void Renderer::UpdateConstants(const FrameParams& params)
{
    const float aspect = static_cast<float>(m_width) / static_cast<float>(m_height);
    const XMMATRIX view = XMLoadFloat4x4(&params.view);
    const XMMATRIX proj = XMMatrixPerspectiveFovLH(params.fovY, aspect, params.nearZ, params.farZ);
    const XMMATRIX viewProj = XMMatrixMultiply(view, proj);

    FrameConstants c = {};
    // HLSL は既定で行列を列優先（column_major）として読むので、転置して渡す
    XMStoreFloat4x4(&c.viewProj, XMMatrixTranspose(viewProj));
    c.cameraPos = params.cameraPos;
    c.heightScale = params.heightScale;
    XMStoreFloat3(&c.sunDirection, XMVector3Normalize(XMVectorSet(-0.55f, 0.50f, 0.65f, 0.0f)));
    c.terrainSize = m_terrain.size;
    const float texel = 1.0f / static_cast<float>(m_heightmapSize);
    c.heightmapTexelSize = XMFLOAT2(texel, texel);
    c.screenScale = static_cast<float>(m_height) / (2.0f * std::tan(params.fovY * 0.5f));
    c.targetEdgePixels = params.targetEdgePixels;
    c.uniformTessFactor = params.uniformTessFactor;
    c.tessMode = params.tessMode == TessMode::Uniform ? 1u : 0u;
    c.frustumCulling = params.frustumCulling ? 1u : 0u;
    c.colorMode = params.lodColor ? 1u : 0u;
    ExtractFrustumPlanes(viewProj, c.frustumPlanes);
    c.fogColor = kSkyColor;
    c.fogDensity = 0.0007f;
    if (params.wireframe == WireframeMode::Only)
    {
        c.wireColor = XMFLOAT4(0.70f, 0.82f, 1.0f, 1.0f);
        c.wireUsesTessColor = params.lodColor ? 1u : 0u;
    }
    else
    {
        c.wireColor = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.35f);   // 地形の上に半透明の黒で重ねる
        c.wireUsesTessColor = 0u;
    }
    c.seaLevel = m_terrain.seaLevel;

    std::memcpy(m_constantBufferData + static_cast<size_t>(m_frameIndex) * kConstantBufferStride, &c, sizeof(c));
}

void Renderer::ReadPipelineStats()
{
    // このフレームリソースで前回解決したクエリの結果を読む（GPU の処理は MoveToNextFrame で完了を確認済み）
    if (!m_queryResolved[m_frameIndex])
    {
        return;
    }
    const SIZE_T offset = static_cast<SIZE_T>(m_frameIndex) * sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS);
    const D3D12_RANGE readRange = { offset, offset + sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS) };
    void* mapped = nullptr;
    THROW_IF_FAILED(m_queryReadback->Map(0, &readRange, &mapped));
    D3D12_QUERY_DATA_PIPELINE_STATISTICS data = {};
    std::memcpy(&data, static_cast<const uint8_t*>(mapped) + offset, sizeof(data));
    const D3D12_RANGE noWrite = { 0, 0 };
    m_queryReadback->Unmap(0, &noWrite);

    m_stats.valid = true;
    m_stats.patches = data.IAPrimitives;
    m_stats.dsInvocations = data.DSInvocations;
    m_stats.triangles = data.CInvocations;
}

void Renderer::Render(const FrameParams& params, bool vsync, CapturedImage* capture)
{
    ReadPipelineStats();
    UpdateConstants(params);

    ID3D12CommandAllocator* allocator = m_allocators[m_frameIndex].Get();
    THROW_IF_FAILED(allocator->Reset());
    THROW_IF_FAILED(m_commandList->Reset(allocator, nullptr));
    ID3D12GraphicsCommandList* cmd = m_commandList.Get();

    ID3D12Resource* backBuffer = m_backBuffers[m_frameIndex].Get();
    const D3D12_RESOURCE_BARRIER toRenderTarget = TransitionBarrier(backBuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    cmd->ResourceBarrier(1, &toRenderTarget);

    const D3D12_VIEWPORT viewport = { 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };
    const D3D12_RECT scissor = { 0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height) };
    cmd->RSSetViewports(1, &viewport);
    cmd->RSSetScissorRects(1, &scissor);

    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = RtvHandle(m_frameIndex);
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
    cmd->OMSetRenderTargets(1, &rtv, FALSE, &dsv);

    const XMFLOAT3& background = params.wireframe == WireframeMode::Only ? kWireBackground : kSkyColor;
    const float clearColor[4] = { background.x, background.y, background.z, 1.0f };
    cmd->ClearRenderTargetView(rtv, clearColor, 0, nullptr);
    cmd->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

    cmd->SetGraphicsRootSignature(m_rootSignature.Get());
    ID3D12DescriptorHeap* heaps[] = { m_srvHeap.Get() };
    cmd->SetDescriptorHeaps(_countof(heaps), heaps);
    cmd->SetGraphicsRootConstantBufferView(0, m_constantBuffer->GetGPUVirtualAddress() +
                                                  static_cast<UINT64>(m_frameIndex) * kConstantBufferStride);
    cmd->SetGraphicsRootDescriptorTable(1, m_srvHeap->GetGPUDescriptorHandleForHeapStart());

    // 制御点 4 つで 1 パッチのリストとして描く（テッセレーションでは PATCHLIST を使う）
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
    cmd->IASetVertexBuffers(0, 1, &m_vertexBufferView);
    cmd->IASetIndexBuffer(&m_indexBufferView);

    const PipelineSet& pipelines = m_pipelines[static_cast<int>(params.partitioning)];

    // 1 パス目: 地形（「ワイヤーフレームのみ」のときは深度だけ）。このパスの処理数をクエリで数える
    cmd->SetPipelineState(params.wireframe == WireframeMode::Only ? pipelines.depthOnly.Get() : pipelines.solid.Get());
    cmd->BeginQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_PIPELINE_STATISTICS, m_frameIndex);
    cmd->DrawIndexedInstanced(m_indexCount, 1, 0, 0, 0);
    cmd->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_PIPELINE_STATISTICS, m_frameIndex);

    // 2 パス目: ワイヤーフレーム
    if (params.wireframe != WireframeMode::Off)
    {
        cmd->SetPipelineState(pipelines.wireframe.Get());
        cmd->DrawIndexedInstanced(m_indexCount, 1, 0, 0, 0);
    }

    cmd->ResolveQueryData(m_queryHeap.Get(), D3D12_QUERY_TYPE_PIPELINE_STATISTICS, m_frameIndex, 1, m_queryReadback.Get(),
                          static_cast<UINT64>(m_frameIndex) * sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS));
    m_queryResolved[m_frameIndex] = true;

    // スクリーンショット: バックバッファを CPU から読めるバッファへコピーする
    ComPtr<ID3D12Resource> captureBuffer;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT captureFootprint = {};
    const UINT captureWidth = m_width;
    const UINT captureHeight = m_height;
    if (capture)
    {
        const D3D12_RESOURCE_DESC backBufferDesc = backBuffer->GetDesc();
        UINT64 captureBytes = 0;
        m_device->GetCopyableFootprints(&backBufferDesc, 0, 1, 0, &captureFootprint, nullptr, nullptr, &captureBytes);
        captureBuffer = CreateBuffer(captureBytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);

        const D3D12_RESOURCE_BARRIER toCopySource = TransitionBarrier(backBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        cmd->ResourceBarrier(1, &toCopySource);

        D3D12_TEXTURE_COPY_LOCATION dst = {};
        dst.pResource = captureBuffer.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = captureFootprint;
        D3D12_TEXTURE_COPY_LOCATION src = {};
        src.pResource = backBuffer;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src.SubresourceIndex = 0;
        cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);

        const D3D12_RESOURCE_BARRIER toPresent = TransitionBarrier(backBuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        cmd->ResourceBarrier(1, &toPresent);
    }
    else
    {
        const D3D12_RESOURCE_BARRIER toPresent = TransitionBarrier(backBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        cmd->ResourceBarrier(1, &toPresent);
    }

    THROW_IF_FAILED(cmd->Close());
    ID3D12CommandList* lists[] = { cmd };
    m_queue->ExecuteCommandLists(1, lists);

    const HRESULT hr = m_swapChain->Present(vsync ? 1 : 0, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
    {
        FlushDebugMessages();
        char message[128];
        sprintf_s(message, "GPU デバイスが失われました (reason = 0x%08X)",
                  static_cast<unsigned int>(m_device->GetDeviceRemovedReason()));
        throw std::runtime_error(message);
    }
    THROW_IF_FAILED(hr);

    MoveToNextFrame();

    if (capture)
    {
        WaitForGpu();
        uint8_t* mapped = nullptr;
        THROW_IF_FAILED(captureBuffer->Map(0, nullptr, reinterpret_cast<void**>(&mapped)));
        capture->width = captureWidth;
        capture->height = captureHeight;
        capture->bgr.resize(static_cast<size_t>(captureWidth) * captureHeight * 3);
        for (UINT y = 0; y < captureHeight; ++y)
        {
            const uint8_t* src = mapped + captureFootprint.Offset + static_cast<size_t>(y) * captureFootprint.Footprint.RowPitch;
            uint8_t* dst = capture->bgr.data() + static_cast<size_t>(y) * captureWidth * 3;
            for (UINT x = 0; x < captureWidth; ++x)
            {
                dst[x * 3 + 0] = src[x * 4 + 2];   // B
                dst[x * 3 + 1] = src[x * 4 + 1];   // G
                dst[x * 3 + 2] = src[x * 4 + 0];   // R
            }
        }
        const D3D12_RANGE noWrite = { 0, 0 };
        captureBuffer->Unmap(0, &noWrite);
    }

    FlushDebugMessages();
}

void Renderer::MoveToNextFrame()
{
    // 今のフレームのコマンドが終わったら、このフェンス値になる
    const UINT64 fenceValue = m_nextFenceValue++;
    THROW_IF_FAILED(m_queue->Signal(m_fence.Get(), fenceValue));
    m_fenceValues[m_frameIndex] = fenceValue;

    // 次のバックバッファ（とそのフレームリソース）を GPU がまだ使っていたら、終わるまで待つ
    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    if (m_fence->GetCompletedValue() < m_fenceValues[m_frameIndex])
    {
        THROW_IF_FAILED(m_fence->SetEventOnCompletion(m_fenceValues[m_frameIndex], m_fenceEvent));
        WaitForSingleObject(m_fenceEvent, INFINITE);
    }
}

void Renderer::WaitForGpu()
{
    const UINT64 fenceValue = m_nextFenceValue++;
    THROW_IF_FAILED(m_queue->Signal(m_fence.Get(), fenceValue));
    THROW_IF_FAILED(m_fence->SetEventOnCompletion(fenceValue, m_fenceEvent));
    WaitForSingleObject(m_fenceEvent, INFINITE);
}

void Renderer::FlushDebugMessages()
{
    if (!m_infoQueue)
    {
        return;
    }
    static const wchar_t* const kSeverityNames[] = { L"CORRUPTION", L"ERROR", L"WARNING", L"INFO", L"MESSAGE" };

    const UINT64 count = m_infoQueue->GetNumStoredMessages();
    for (UINT64 i = 0; i < count; ++i)
    {
        SIZE_T length = 0;
        if (FAILED(m_infoQueue->GetMessage(i, nullptr, &length)) || length == 0)
        {
            continue;
        }
        std::vector<uint8_t> buffer(length);
        D3D12_MESSAGE* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
        if (FAILED(m_infoQueue->GetMessage(i, message, &length)))
        {
            continue;
        }
        const int severity = std::clamp(static_cast<int>(message->Severity), 0, 4);
        // 出力ウィンドウにはデバッグレイヤー自身が表示するので、ログファイルにだけ書く
        Log::WriteFileOnly(std::wstring(L"[D3D12 ") + kSeverityNames[severity] + L"] " + Utf8ToWide(message->pDescription));
    }
    m_infoQueue->ClearStoredMessages();
}
