#pragma once

// =============================================================================
// アプリケーション
//   入力（キーボード・マウス）、カメラ、表示設定を管理して、毎フレーム Renderer に描画させる。
// =============================================================================

#include "Common.h"
#include "Camera.h"
#include "Heightmap.h"
#include "Renderer.h"

#include <chrono>
#include <exception>
#include <string>

// 実行中にキー操作で切り替えられる設定
struct Settings
{
    Partitioning  partitioning = Partitioning::FractionalOdd;
    TessMode      tessMode = TessMode::Adaptive;
    float         targetEdgePixels = 8.0f;    // 適応分割: 三角形の 1 辺の目標ピクセル数
    float         uniformTessFactor = 8.0f;   // 一様分割: 分割係数
    float         heightScale = 160.0f;       // 高さの倍率（高さマップの値 1.0 が何ワールド単位か）
    bool          frustumCulling = true;
    WireframeMode wireframe = WireframeMode::Off;
    bool          lodColor = false;
    bool          vsync = true;
};

// コマンドライン引数で指定する起動時の設定
struct AppOptions
{
    Settings     settings;
    bool         showUsage = false;   // --help: 使い方を表示して終了する
    bool         useWarp = false;
    UINT         width = 1280;
    UINT         height = 720;
    uint32_t     seed = 1;
    bool         hasCamera = false;
    float        camera[5] = {};    // x, y, z, yaw（度）, pitch（度）
    std::wstring capturePath;       // 空でなければ、captureFrames フレーム目を保存して終了する
    int          captureFrames = 5;
    std::wstring logPath;
};

// コマンドライン引数を解釈する。失敗したら false を返し、error に理由を入れる
bool ParseCommandLine(int argc, wchar_t** argv, AppOptions& options, std::wstring& error);

class App
{
public:
    void Initialize(HWND hwnd, const AppOptions& options);

    // 1 フレーム進める（入力の反映 → 描画 → タイトルの更新）
    void Tick();

    // ウィンドウメッセージを処理する。処理した場合は true を返し、result に戻り値を入れる
    bool HandleMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, LRESULT& result);

    // 致命的なエラーで終了する前に呼ぶ（デバッグレイヤーのメッセージをログへ書き出す）
    void OnFatalError();

    bool ShouldQuit() const { return m_quit; }
    int ExitCode() const { return m_exitCode; }

private:
    void Update(float deltaTime);
    void Render();
    void UpdateTitle(float deltaTime);

    void OnKeyDown(WPARAM key, bool isRepeat);
    void ResetCamera();
    void KeepCameraAboveGround();
    void SetStatus(const std::wstring& message);
    void ShowHelp();

    HWND       m_hwnd = nullptr;
    AppOptions m_options;
    Settings   m_settings;
    Heightmap  m_heightmap;
    Renderer   m_renderer;
    FlyCamera  m_camera;
    float      m_moveSpeed = 60.0f;   // ワールド単位 / 秒

    // 入力
    bool  m_keys[256] = {};
    bool  m_dragging = false;
    POINT m_lastMouse = {};

    // 状態
    bool     m_initialized = false;
    bool     m_minimized = false;
    bool     m_quit = false;
    int      m_exitCode = 0;
    uint64_t m_frameCount = 0;
    bool     m_screenshotRequested = false;
    std::chrono::steady_clock::time_point m_lastTime;
    std::exception_ptr m_pendingError;   // ウィンドウプロシージャ内で起きた例外（Tick で投げ直す）

    // タイトルバーの表示
    float        m_titleTimer = 0.0f;
    int          m_titleFrames = 0;
    float        m_fps = 0.0f;
    std::wstring m_status;
    float        m_statusTimer = 0.0f;
};
