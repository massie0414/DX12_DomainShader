#include "App.h"

#include "Log.h"
#include "Screenshot.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>

using namespace DirectX;

namespace
{
    // ---- 地形 ----
    constexpr float    kTerrainSize    = 1024.0f;   // 一辺の長さ（ワールド単位）
    constexpr uint32_t kPatchesPerSide = 32;        // 一辺あたりのパッチの数（32 x 32 = 1024 パッチ）
    constexpr uint32_t kHeightmapSize  = 1024;      // 高さマップの解像度
    constexpr float    kSeaLevel       = 0.24f;     // 海面の高さ（高さマップの値）

    // ---- カメラ ----
    constexpr float kFovY                 = XMConvertToRadians(60.0f);
    constexpr float kNearZ                = 0.5f;
    constexpr float kFarZ                 = 4000.0f;
    constexpr float kMinHeightAboveGround = 2.0f;
    constexpr float kMouseSensitivity     = 0.004f;   // ラジアン / ピクセル

    // ---- 調整できる値の範囲 ----
    constexpr float kMinEdgePixels = 2.0f;
    constexpr float kMaxEdgePixels = 256.0f;
    constexpr float kMaxHeightScale = 400.0f;

    constexpr wchar_t kHelpText[] =
        L"【カメラ】\n"
        L"  左 / 右ドラッグ: 視点を回す\n"
        L"  W / A / S / D: 前後左右に移動\n"
        L"  E / Q: 上昇 / 下降\n"
        L"  Shift: 速く移動（押している間）\n"
        L"  マウスホイール: 移動速度を変更\n"
        L"  R: カメラを最初の位置に戻す\n"
        L"\n"
        L"【テッセレーション】\n"
        L"  1 / 2 / 3: 分割方法（partitioning）を integer / fractional_even / fractional_odd にする\n"
        L"  T: 分割係数の決め方を切り替え（適応分割 ⇔ 一様分割）\n"
        L"  ↑ / ↓: 分割を細かく / 粗くする（押している間なめらかに変わる）\n"
        L"  C: HS での視錐台カリング ON / OFF\n"
        L"\n"
        L"【表示】\n"
        L"  F: ワイヤーフレーム（なし → 重ねて表示 → ワイヤーフレームのみ）\n"
        L"  L: 分割係数をヒートマップで表示\n"
        L"  ← / →: 高さの倍率を変える（0 にすると平らになる）\n"
        L"  V: 垂直同期 ON / OFF\n"
        L"  P: スクリーンショットを PNG で保存\n"
        L"  F1 / H: このヘルプ\n"
        L"  Esc: 終了";

    // 1234567 → "1,234,567"
    std::wstring FormatCount(uint64_t value)
    {
        const std::wstring digits = std::to_wstring(value);
        std::wstring result;
        for (size_t i = 0; i < digits.size(); ++i)
        {
            if (i > 0 && (digits.size() - i) % 3 == 0)
            {
                result += L',';
            }
            result += digits[i];
        }
        return result;
    }

    const wchar_t* ToString(WireframeMode mode)
    {
        switch (mode)
        {
        case WireframeMode::Off:     return L"なし";
        case WireframeMode::Overlay: return L"重ねて表示";
        case WireframeMode::Only:    return L"ワイヤーフレームのみ";
        default:                     return L"?";
        }
    }

    bool ParsePartitioning(const std::wstring& text, Partitioning& partitioning)
    {
        for (int i = 0; i < static_cast<int>(Partitioning::Count); ++i)
        {
            if (text == ::ToString(static_cast<Partitioning>(i)))
            {
                partitioning = static_cast<Partitioning>(i);
                return true;
            }
        }
        return false;
    }
}

// =============================================================================
// コマンドライン引数
// =============================================================================

bool ParseCommandLine(int argc, wchar_t** argv, AppOptions& options, std::wstring& error)
{
    Settings& settings = options.settings;
    for (int i = 1; i < argc; ++i)
    {
        const std::wstring arg = argv[i];
        auto hasValues = [&](int count) { return i + count < argc; };
        try
        {
            if (arg == L"--help" || arg == L"-h" || arg == L"/?")
            {
                options.showUsage = true;
            }
            else if (arg == L"--warp")
            {
                options.useWarp = true;
            }
            else if (arg == L"--width" && hasValues(1))
            {
                options.width = std::clamp(std::stoul(argv[++i]), 64ul, 8192ul);
            }
            else if (arg == L"--height" && hasValues(1))
            {
                options.height = std::clamp(std::stoul(argv[++i]), 64ul, 8192ul);
            }
            else if (arg == L"--seed" && hasValues(1))
            {
                options.seed = std::stoul(argv[++i]);
            }
            else if (arg == L"--partitioning" && hasValues(1))
            {
                if (!ParsePartitioning(argv[++i], settings.partitioning))
                {
                    error = L"--partitioning には integer / fractional_even / fractional_odd のどれかを指定してください";
                    return false;
                }
            }
            else if (arg == L"--pixels" && hasValues(1))
            {
                settings.tessMode = TessMode::Adaptive;
                settings.targetEdgePixels = std::clamp(std::stof(argv[++i]), kMinEdgePixels, kMaxEdgePixels);
            }
            else if (arg == L"--uniform" && hasValues(1))
            {
                settings.tessMode = TessMode::Uniform;
                settings.uniformTessFactor = std::clamp(std::stof(argv[++i]), 1.0f, 64.0f);
            }
            else if (arg == L"--wireframe" && hasValues(1))
            {
                const int mode = std::stoi(argv[++i]);
                if (mode < 0 || mode >= static_cast<int>(WireframeMode::Count))
                {
                    error = L"--wireframe には 0 / 1 / 2 を指定してください";
                    return false;
                }
                settings.wireframe = static_cast<WireframeMode>(mode);
            }
            else if (arg == L"--lod-color")
            {
                settings.lodColor = true;
            }
            else if (arg == L"--no-culling")
            {
                settings.frustumCulling = false;
            }
            else if (arg == L"--height-scale" && hasValues(1))
            {
                settings.heightScale = std::clamp(std::stof(argv[++i]), 0.0f, kMaxHeightScale);
            }
            else if (arg == L"--camera" && hasValues(5))
            {
                for (float& value : options.camera)
                {
                    value = std::stof(argv[++i]);
                }
                options.hasCamera = true;
            }
            else if (arg == L"--capture" && hasValues(1))
            {
                options.capturePath = argv[++i];
            }
            else if (arg == L"--frames" && hasValues(1))
            {
                options.captureFrames = std::max(1, std::stoi(argv[++i]));
            }
            else if (arg == L"--log" && hasValues(1))
            {
                options.logPath = argv[++i];
            }
            else
            {
                error = L"不明な引数か、値が足りません: " + arg;
                return false;
            }
        }
        catch (const std::exception&)
        {
            error = L"引数の値を読み取れません: " + arg;
            return false;
        }
    }
    return true;
}

// =============================================================================
// 初期化
// =============================================================================

void App::Initialize(HWND hwnd, const AppOptions& options)
{
    m_hwnd = hwnd;
    m_options = options;
    m_settings = options.settings;

    const auto start = std::chrono::steady_clock::now();
    m_heightmap = Heightmap::Generate(kHeightmapSize, options.seed);
    const double elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    Log::Write(std::format(L"高さマップ {0} x {0} を生成しました（{1:.0f} ms）", kHeightmapSize, elapsedMs));

    TerrainDesc terrain;
    terrain.size = kTerrainSize;
    terrain.patchesPerSide = kPatchesPerSide;
    terrain.seaLevel = kSeaLevel;

    RECT client = {};
    GetClientRect(hwnd, &client);
    m_renderer.Initialize(hwnd, static_cast<UINT>(client.right - client.left), static_cast<UINT>(client.bottom - client.top),
                          options.useWarp, m_heightmap, terrain);
    Log::Write(L"GPU: " + m_renderer.AdapterName());

    if (options.hasCamera)
    {
        m_camera.Set(XMFLOAT3(options.camera[0], options.camera[1], options.camera[2]),
                     XMConvertToRadians(options.camera[3]), XMConvertToRadians(options.camera[4]));
    }
    else
    {
        ResetCamera();
    }
    KeepCameraAboveGround();

    m_lastTime = std::chrono::steady_clock::now();
    m_initialized = true;
}

void App::ResetCamera()
{
    // 島の南西の浜辺の沖から、島の中心の山並みのほうを見る。
    // 手前 (細かく分割) から奥 (粗く分割) まで写るので、F キーのワイヤーフレームで LOD の変化が分かりやすい
    m_camera.Set(XMFLOAT3(-230.0f, 90.0f, -330.0f), XMConvertToRadians(35.0f), XMConvertToRadians(-12.0f));
    KeepCameraAboveGround();
}

void App::KeepCameraAboveGround()
{
    // CPU 側にも高さマップがあるので、カメラの真下の地面の高さを調べて、地面に潜らないようにする
    XMFLOAT3& position = m_camera.Position();
    const float u = position.x / kTerrainSize + 0.5f;
    const float v = 0.5f - position.z / kTerrainSize;
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f)
    {
        return;
    }
    const float ground = std::max(m_heightmap.Sample(u, v), kSeaLevel) * m_settings.heightScale;
    position.y = std::max(position.y, ground + kMinHeightAboveGround);
}

// =============================================================================
// 毎フレームの処理
// =============================================================================

void App::Tick()
{
    // ウィンドウプロシージャの中で起きた例外は、ここで投げ直して main.cpp で処理する
    if (m_pendingError)
    {
        std::exception_ptr error = m_pendingError;
        m_pendingError = nullptr;
        std::rethrow_exception(error);
    }

    const auto now = std::chrono::steady_clock::now();
    const float deltaTime = std::min(std::chrono::duration<float>(now - m_lastTime).count(), 0.1f);
    m_lastTime = now;

    if (m_minimized)
    {
        Sleep(10);   // 最小化している間は描画しない
        return;
    }

    Update(deltaTime);
    Render();
    UpdateTitle(deltaTime);
}

void App::Update(float deltaTime)
{
    auto axis = [this](int positiveKey, int negativeKey)
    {
        return (m_keys[positiveKey] ? 1.0f : 0.0f) - (m_keys[negativeKey] ? 1.0f : 0.0f);
    };

    // ---- カメラの移動 ----
    const float distance = m_moveSpeed * (m_keys[VK_SHIFT] ? 4.0f : 1.0f) * deltaTime;
    m_camera.Move(axis('W', 'S') * distance, axis('D', 'A') * distance, axis('E', 'Q') * distance);

    // ---- ↑ / ↓: 分割の細かさ（押している間、1 秒で 2 倍 / 半分の速さでなめらかに変える）----
    const float tessInput = axis(VK_UP, VK_DOWN);
    if (tessInput != 0.0f)
    {
        const float rate = std::exp2(tessInput * deltaTime);
        if (m_settings.tessMode == TessMode::Uniform)
        {
            m_settings.uniformTessFactor = std::clamp(m_settings.uniformTessFactor * rate, 1.0f, 64.0f);
        }
        else
        {
            m_settings.targetEdgePixels = std::clamp(m_settings.targetEdgePixels / rate, kMinEdgePixels, kMaxEdgePixels);
        }
    }

    // ---- ← / →: 高さの倍率 ----
    const float heightInput = axis(VK_RIGHT, VK_LEFT);
    if (heightInput != 0.0f)
    {
        m_settings.heightScale = std::clamp(m_settings.heightScale + heightInput * 100.0f * deltaTime, 0.0f, kMaxHeightScale);
    }

    KeepCameraAboveGround();
}

void App::Render()
{
    FrameParams params;
    XMStoreFloat4x4(&params.view, m_camera.ViewMatrix());
    params.cameraPos = m_camera.Position();
    params.fovY = kFovY;
    params.nearZ = kNearZ;
    params.farZ = kFarZ;
    params.partitioning = m_settings.partitioning;
    params.tessMode = m_settings.tessMode;
    params.targetEdgePixels = m_settings.targetEdgePixels;
    params.uniformTessFactor = m_settings.uniformTessFactor;
    params.heightScale = m_settings.heightScale;
    params.frustumCulling = m_settings.frustumCulling;
    params.wireframe = m_settings.wireframe;
    params.lodColor = m_settings.lodColor;

    ++m_frameCount;
    const bool autoCapture = !m_options.capturePath.empty() && m_frameCount == static_cast<uint64_t>(m_options.captureFrames);
    const bool capture = autoCapture || m_screenshotRequested;
    m_screenshotRequested = false;

    CapturedImage image;
    m_renderer.Render(params, m_settings.vsync, capture ? &image : nullptr);
    if (!capture)
    {
        return;
    }

    std::wstring path = m_options.capturePath;
    if (!autoCapture)
    {
        SYSTEMTIME time = {};
        GetLocalTime(&time);
        path = std::format(L"screenshot_{:04}{:02}{:02}_{:02}{:02}{:02}.png", time.wYear, time.wMonth, time.wDay,
                           time.wHour, time.wMinute, time.wSecond);
    }

    std::wstring error;
    const bool saved = SavePngBgr24(path, image.width, image.height, image.bgr, error);
    if (saved)
    {
        Log::Write(L"スクリーンショットを保存しました: " + path);
        SetStatus(L"保存しました: " + path);
    }
    else
    {
        Log::Write(L"スクリーンショットを保存できませんでした: " + error);
        SetStatus(L"保存できませんでした: " + error);
    }

    if (autoCapture)
    {
        // パイプライン統計は数フレーム前の値だが、カメラが止まっているので同じ結果になる
        const PipelineStats& stats = m_renderer.Stats();
        Log::Write(std::format(L"パイプライン統計: パッチ {} / DS の実行 {} 回 / 三角形 {}", FormatCount(stats.patches),
                               FormatCount(stats.dsInvocations), FormatCount(stats.triangles)));
        m_exitCode = saved ? 0 : 2;
        m_quit = true;
    }
}

void App::UpdateTitle(float deltaTime)
{
    ++m_titleFrames;
    m_titleTimer += deltaTime;
    if (m_statusTimer > 0.0f)
    {
        m_statusTimer -= deltaTime;
    }
    if (m_titleTimer < 0.25f)
    {
        return;
    }
    m_fps = static_cast<float>(m_titleFrames) / m_titleTimer;
    m_titleFrames = 0;
    m_titleTimer = 0.0f;

    const PipelineStats& stats = m_renderer.Stats();
    const std::wstring tess = m_settings.tessMode == TessMode::Adaptive
                                  ? std::format(L"適応分割 {:.1f}px", m_settings.targetEdgePixels)
                                  : std::format(L"一様分割 {:.2f}", m_settings.uniformTessFactor);

    std::wstring title = std::format(L"DX12 Domain Shader | {:.0f} FPS | {} | {} | DS {} 回 | 三角形 {} | カリング {}",
                                     m_fps, ToString(m_settings.partitioning), tess, FormatCount(stats.dsInvocations),
                                     FormatCount(stats.triangles), m_settings.frustumCulling ? L"ON" : L"OFF");
    if (!m_settings.vsync)
    {
        title += L" | VSync OFF";
    }
    if (m_renderer.IsWarp())
    {
        title += L" | WARP";
    }
    title += L" | F1: ヘルプ";
    if (m_statusTimer > 0.0f)
    {
        title = m_status + L" | " + title;
    }
    SetWindowTextW(m_hwnd, title.c_str());
}

void App::SetStatus(const std::wstring& message)
{
    m_status = message;
    m_statusTimer = 2.5f;
}

void App::ShowHelp()
{
    MessageBoxW(m_hwnd, kHelpText, L"操作方法", MB_OK | MB_ICONINFORMATION);
    // メッセージボックスを開いている間のキーの離し忘れを防ぐ
    std::fill(std::begin(m_keys), std::end(m_keys), false);
    m_dragging = false;
}

void App::OnFatalError()
{
    m_renderer.FlushDebugMessages();
}

// =============================================================================
// 入力
// =============================================================================

void App::OnKeyDown(WPARAM key, bool isRepeat)
{
    if (key < std::size(m_keys))
    {
        m_keys[key] = true;
    }
    if (isRepeat)
    {
        return;   // 押しっぱなしの自動リピートでは切り替えない
    }

    switch (key)
    {
    case '1':
    case VK_NUMPAD1:
        m_settings.partitioning = Partitioning::Integer;
        break;
    case '2':
    case VK_NUMPAD2:
        m_settings.partitioning = Partitioning::FractionalEven;
        break;
    case '3':
    case VK_NUMPAD3:
        m_settings.partitioning = Partitioning::FractionalOdd;
        break;
    case 'T':
        m_settings.tessMode = m_settings.tessMode == TessMode::Adaptive ? TessMode::Uniform : TessMode::Adaptive;
        SetStatus(m_settings.tessMode == TessMode::Adaptive ? L"適応分割（画面上の大きさで決める）" : L"一様分割（すべて同じ係数）");
        break;
    case 'C':
        m_settings.frustumCulling = !m_settings.frustumCulling;
        break;
    case 'F':
        m_settings.wireframe = static_cast<WireframeMode>((static_cast<int>(m_settings.wireframe) + 1) %
                                                          static_cast<int>(WireframeMode::Count));
        SetStatus(std::wstring(L"ワイヤーフレーム: ") + ToString(m_settings.wireframe));
        break;
    case 'L':
        m_settings.lodColor = !m_settings.lodColor;
        SetStatus(m_settings.lodColor ? L"分割係数のヒートマップ（青: 粗い → 赤: 細かい）" : L"地形の色");
        break;
    case 'V':
        m_settings.vsync = !m_settings.vsync;
        break;
    case 'R':
        ResetCamera();
        break;
    case 'P':
        m_screenshotRequested = true;
        break;
    case 'H':
    case VK_F1:
        ShowHelp();
        break;
    case VK_ESCAPE:
        PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
        break;
    default:
        break;
    }
}

bool App::HandleMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, LRESULT& result)
{
    result = 0;
    try
    {
        switch (message)
        {
        case WM_SIZE:
            m_minimized = (wParam == SIZE_MINIMIZED);
            if (m_initialized && !m_minimized)
            {
                m_renderer.Resize(LOWORD(lParam), HIWORD(lParam));
            }
            return true;

        case WM_KEYDOWN:
            OnKeyDown(wParam, (lParam & (1 << 30)) != 0);   // ビット 30: 直前もキーが押されていた（自動リピート）
            return true;

        case WM_KEYUP:
            if (wParam < std::size(m_keys))
            {
                m_keys[wParam] = false;
            }
            return true;

        case WM_KILLFOCUS:
            std::fill(std::begin(m_keys), std::end(m_keys), false);
            m_dragging = false;
            return false;

        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
            SetCapture(hwnd);
            m_dragging = true;
            m_lastMouse = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            return true;

        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
            if ((wParam & (MK_LBUTTON | MK_RBUTTON)) == 0)
            {
                m_dragging = false;
                ReleaseCapture();
            }
            return true;

        case WM_CAPTURECHANGED:
            m_dragging = false;
            return true;

        case WM_MOUSEMOVE:
            if (m_dragging)
            {
                const POINT mouse = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                m_camera.Rotate(static_cast<float>(mouse.x - m_lastMouse.x) * kMouseSensitivity,
                                -static_cast<float>(mouse.y - m_lastMouse.y) * kMouseSensitivity);
                m_lastMouse = mouse;
            }
            return true;

        case WM_MOUSEWHEEL:
            m_moveSpeed = std::clamp(m_moveSpeed * (GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? 1.25f : 0.8f), 5.0f, 1000.0f);
            SetStatus(std::format(L"移動速度 {:.0f}", m_moveSpeed));
            return true;

        case WM_DESTROY:
            m_quit = true;
            return false;   // PostQuitMessage は main.cpp のウィンドウプロシージャで呼ぶ

        default:
            return false;
        }
    }
    catch (...)
    {
        // 例外をウィンドウプロシージャの外（OS のコード）に投げないように、いったん保存しておく
        m_pendingError = std::current_exception();
        return true;
    }
}
