#pragma once

// =============================================================================
// Direct3D 12 による描画
//   デバイス・スワップチェーン・リソース・パイプラインステートを作り、
//   地形のパッチをテッセレーション（VS → HS → テッセレータ → DS → PS）で描画する。
// =============================================================================

#include "Common.h"

#include <vector>

class Heightmap;

// テッセレータの分割方法（HS の partitioning 属性）
enum class Partitioning : int
{
    Integer,          // "integer"
    FractionalEven,   // "fractional_even"
    FractionalOdd,    // "fractional_odd"
    Count,
};

// 分割係数の決め方（HS のパッチ定数関数で使う）
enum class TessMode : int
{
    Adaptive,   // 画面上の大きさに合わせる（近いほど細かい）
    Uniform,    // すべてのパッチを同じ係数で分割する
};

// ワイヤーフレームの表示
enum class WireframeMode : int
{
    Off,       // 地形のみ
    Overlay,   // 地形 + ワイヤーフレーム
    Only,      // ワイヤーフレームのみ（奥の線は隠す）
    Count,
};

// HLSL の partitioning 属性と同じ文字列（L"integer" など）
const wchar_t* ToString(Partitioning partitioning);

// 地形の形
struct TerrainDesc
{
    float    size = 1024.0f;        // 地形の一辺の長さ（ワールド単位）
    uint32_t patchesPerSide = 32;   // 一辺あたりのパッチの数
    float    seaLevel = 0.2f;       // 海面の高さ（高さマップの値 0〜1）
};

// 1 フレームの描画に使う値（App が毎フレーム用意する）
struct FrameParams
{
    DirectX::XMFLOAT4X4 view = {};
    DirectX::XMFLOAT3   cameraPos = {};
    float               fovY = 1.0f;
    float               nearZ = 0.5f;
    float               farZ = 4000.0f;

    Partitioning  partitioning = Partitioning::FractionalOdd;
    TessMode      tessMode = TessMode::Adaptive;
    float         targetEdgePixels = 8.0f;    // 適応分割: 三角形の 1 辺の目標ピクセル数
    float         uniformTessFactor = 8.0f;   // 一様分割: 分割係数
    float         heightScale = 150.0f;       // 高さマップの値 → ワールドの高さ
    bool          frustumCulling = true;
    WireframeMode wireframe = WireframeMode::Off;
    bool          lodColor = false;           // 分割係数のヒートマップで表示する
};

// パイプライン統計クエリの結果（GPU が実際に処理した数）
struct PipelineStats
{
    bool     valid = false;
    uint64_t patches = 0;         // 入力したパッチの数（IAPrimitives）
    uint64_t dsInvocations = 0;   // DS の実行回数 = テッセレータが生成した頂点の数
    uint64_t triangles = 0;       // ラスタライザーに送られた三角形の数（CInvocations）
};

// 画面の画像（スクリーンショット用、24bit BGR）
struct CapturedImage
{
    UINT width = 0;
    UINT height = 0;
    std::vector<uint8_t> bgr;
};

class Renderer
{
public:
    static constexpr UINT kFrameCount = 2;   // バックバッファの数 = 同時に処理するフレームの数

    Renderer() = default;
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    void Initialize(HWND hwnd, UINT width, UINT height, bool useWarp, const Heightmap& heightmap,
                    const TerrainDesc& terrain);
    void Resize(UINT width, UINT height);

    // 1 フレーム描画して Present する。capture を渡すと、このフレームの画像を取り出す
    void Render(const FrameParams& params, bool vsync, CapturedImage* capture = nullptr);

    void WaitForGpu();
    void FlushDebugMessages();   // デバッグレイヤーのメッセージをログファイルへ書き出す

    const PipelineStats& Stats() const { return m_stats; }
    const std::wstring& AdapterName() const { return m_adapterName; }
    bool IsWarp() const { return m_isWarp; }

private:
    // 分割方法（ハルシェーダー）ごとに作るパイプラインステート
    struct PipelineSet
    {
        ComPtr<ID3D12PipelineState> solid;       // 地形
        ComPtr<ID3D12PipelineState> depthOnly;   // 深度だけ書く（ワイヤーフレームのみの表示で、奥の線を隠す）
        ComPtr<ID3D12PipelineState> wireframe;   // ワイヤーフレーム
    };

    void CreateDevice(bool useWarp);
    void CreateCommandObjects();
    void CreateSwapChain(HWND hwnd);
    void CreateDescriptorHeaps();
    void CreateSizeDependentResources();
    void CreateRootSignature();
    void CreatePipelineStates();
    void CreateConstantBuffer();
    void CreateQueryObjects();
    void UploadStaticResources(const Heightmap& heightmap);

    void UpdateConstants(const FrameParams& params);
    void ReadPipelineStats();
    void MoveToNextFrame();

    ComPtr<ID3D12Resource> CreateBuffer(UINT64 size, D3D12_HEAP_TYPE heapType, D3D12_RESOURCE_STATES initialState);
    D3D12_CPU_DESCRIPTOR_HANDLE RtvHandle(UINT index) const;

    // デバイス
    ComPtr<IDXGIFactory4>   m_factory;
    ComPtr<ID3D12Device>    m_device;
    ComPtr<ID3D12InfoQueue> m_infoQueue;   // デバッグレイヤーのメッセージ（Debug ビルドのみ）
    std::wstring            m_adapterName;
    bool                    m_isWarp = false;

    // コマンドと同期
    ComPtr<ID3D12CommandQueue>        m_queue;
    ComPtr<ID3D12CommandAllocator>    m_allocators[kFrameCount];
    ComPtr<ID3D12GraphicsCommandList> m_commandList;
    ComPtr<ID3D12Fence>               m_fence;
    HANDLE                            m_fenceEvent = nullptr;
    UINT64                            m_fenceValues[kFrameCount] = {};   // 各フレームのコマンドの完了を表すフェンス値
    UINT64                            m_nextFenceValue = 1;

    // スワップチェーンと、画面サイズに依存するリソース
    ComPtr<IDXGISwapChain3>      m_swapChain;
    ComPtr<ID3D12Resource>       m_backBuffers[kFrameCount];
    ComPtr<ID3D12Resource>       m_depthBuffer;
    ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
    ComPtr<ID3D12DescriptorHeap> m_dsvHeap;
    ComPtr<ID3D12DescriptorHeap> m_srvHeap;   // シェーダーから見える（高さマップの SRV）
    UINT                         m_rtvDescriptorSize = 0;
    UINT                         m_frameIndex = 0;
    UINT                         m_width = 0;
    UINT                         m_height = 0;

    // パイプライン
    ComPtr<ID3D12RootSignature> m_rootSignature;
    PipelineSet                 m_pipelines[static_cast<int>(Partitioning::Count)];

    // 地形
    TerrainDesc              m_terrain;
    uint32_t                 m_heightmapSize = 0;
    ComPtr<ID3D12Resource>   m_vertexBuffer;
    ComPtr<ID3D12Resource>   m_indexBuffer;
    ComPtr<ID3D12Resource>   m_heightmapTexture;
    D3D12_VERTEX_BUFFER_VIEW m_vertexBufferView = {};
    D3D12_INDEX_BUFFER_VIEW  m_indexBufferView = {};
    UINT                     m_indexCount = 0;

    // 定数バッファ（フレームごとに 1 区画。作ってから破棄するまで Map したまま使う）
    ComPtr<ID3D12Resource> m_constantBuffer;
    uint8_t*               m_constantBufferData = nullptr;

    // パイプライン統計クエリ（フレームごとに 1 つ）
    ComPtr<ID3D12QueryHeap> m_queryHeap;
    ComPtr<ID3D12Resource>  m_queryReadback;
    bool                    m_queryResolved[kFrameCount] = {};
    PipelineStats           m_stats;
};
