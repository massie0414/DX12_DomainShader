// =============================================================================
// DX12 Domain Shader
//   ドメインシェーダー（テッセレーション）を使って、高さマップから起伏のある地形を描くサンプル
//
//   VS  : パッチの四隅（制御点）の高さを求める
//   HS  : パッチをどのくらい細かく分割するか（テッセレーション係数）を決める
//   テッセレータ（固定機能）: 係数に従って、パッチ内の分割位置を生成する
//   DS  : 生成された位置ごとに高さマップを読み、頂点座標を求める
//   PS  : 高さと傾きで色を付けて照らす
// =============================================================================

#include "App.h"
#include "Log.h"

#include <shellapi.h>

namespace
{
    constexpr wchar_t kWindowClassName[] = L"DX12DomainShaderWindow";
    constexpr wchar_t kWindowTitle[] = L"DX12 Domain Shader";

    constexpr wchar_t kUsage[] =
        L"使い方: DX12_DomainShader.exe [オプション]\n"
        L"\n"
        L"--warp : WARP（ソフトウェアラスタライザー）で動かす\n"
        L"--width N / --height N : クライアント領域のサイズ（既定は 1280 x 720）\n"
        L"--seed N : 地形を作る乱数のシード（既定は 1）\n"
        L"--partitioning 名前 : integer / fractional_even / fractional_odd\n"
        L"--pixels N : 適応分割にして、三角形の 1 辺を約 N ピクセルにする\n"
        L"--uniform N : 一様分割にして、分割係数を N にする（1〜64）\n"
        L"--wireframe N : 0 = なし、1 = 重ねて表示、2 = ワイヤーフレームのみ\n"
        L"--lod-color : 分割係数のヒートマップで表示する\n"
        L"--no-culling : HS での視錐台カリングをしない\n"
        L"--height-scale N : 高さの倍率（既定は 160）\n"
        L"--camera X Y Z YAW PITCH : カメラの位置と向き（角度は度）\n"
        L"--capture ファイル名 : 指定したフレームを PNG で保存して終了する\n"
        L"--frames N : --capture で保存するフレーム（既定は 5）\n"
        L"--log ファイル名 : ログをファイルに書き出す";

    App* g_app = nullptr;

    LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        if (g_app)
        {
            LRESULT result = 0;
            if (g_app->HandleMessage(hwnd, message, wParam, lParam, result))
            {
                return result;
            }
        }

        switch (message)
        {
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO*>(lParam)->ptMinTrackSize = { 320, 240 };
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
    }
}

int WINAPI wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int showCommand)
{
    // ---- コマンドライン引数 ----
    AppOptions options;
    {
        int argc = 0;
        wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        std::wstring error;
        const bool parsed = argv != nullptr && ParseCommandLine(argc, argv, options, error);
        if (argv)
        {
            LocalFree(argv);
        }
        if (!parsed)
        {
            MessageBoxW(nullptr, (error + L"\n\n" + kUsage).c_str(), kWindowTitle, MB_OK | MB_ICONERROR);
            return 1;
        }
    }
    if (options.showUsage)
    {
        MessageBoxW(nullptr, kUsage, kWindowTitle, MB_OK | MB_ICONINFORMATION);
        return 0;
    }
    if (!options.logPath.empty())
    {
        Log::Open(options.logPath);
    }

    // スクリーンショットの保存（WIC）で COM を使う
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // ---- ウィンドウ ----
    WNDCLASSEXW windowClass = {};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_HREDRAW | CS_VREDRAW;
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance;
    windowClass.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = kWindowClassName;
    RegisterClassExW(&windowClass);

    // クライアント領域が指定のサイズになるように、枠を含めたウィンドウの大きさを求める
    const DWORD style = WS_OVERLAPPEDWINDOW;
    RECT rect = { 0, 0, static_cast<LONG>(options.width), static_cast<LONG>(options.height) };
    AdjustWindowRect(&rect, style, FALSE);
    HWND hwnd = CreateWindowExW(0, kWindowClassName, kWindowTitle, style, CW_USEDEFAULT, CW_USEDEFAULT,
                                rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, instance, nullptr);
    if (!hwnd)
    {
        MessageBoxW(nullptr, L"ウィンドウを作成できませんでした", kWindowTitle, MB_OK | MB_ICONERROR);
        return 1;
    }

    // ---- メインループ ----
    int exitCode = 0;
    {
        App app;
        try
        {
            app.Initialize(hwnd, options);
            g_app = &app;
            ShowWindow(hwnd, showCommand);

            MSG msg = {};
            while (msg.message != WM_QUIT)
            {
                if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
                {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                else if (!app.ShouldQuit())
                {
                    app.Tick();
                    if (app.ShouldQuit())
                    {
                        DestroyWindow(hwnd);   // --capture で保存が終わったときなど
                    }
                }
            }
            exitCode = app.ExitCode();
        }
        catch (const std::exception& e)
        {
            app.OnFatalError();
            const std::wstring message = Utf8ToWide(e.what());
            Log::Write(L"エラー: " + message);
            if (options.capturePath.empty())
            {
                MessageBoxW(hwnd, message.c_str(), L"エラー", MB_OK | MB_ICONERROR);
            }
            exitCode = 1;
        }
        g_app = nullptr;
    }   // ここで App（と Renderer）が破棄される。Renderer は GPU の処理の完了を待ってからリソースを解放する

    if (IsWindow(hwnd))
    {
        DestroyWindow(hwnd);
    }
    if (SUCCEEDED(comResult))
    {
        CoUninitialize();
    }
    Log::Close();
    return exitCode;
}
