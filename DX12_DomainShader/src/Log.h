#pragma once

// =============================================================================
// ログ出力
//   Visual Studio の出力ウィンドウ（OutputDebugString）と、--log で指定したファイルに書く
// =============================================================================

#include <string>

namespace Log
{
    // ログファイルを UTF-8 のテキストとして開く（既にあれば上書き）
    void Open(const std::wstring& path);
    void Close();

    // 出力ウィンドウとログファイルの両方に書く
    void Write(const std::wstring& message);

    // ログファイルにだけ書く（デバッグレイヤーのメッセージなど、出力ウィンドウには既に表示されるもの）
    void WriteFileOnly(const std::wstring& message);
}

std::wstring Utf8ToWide(const std::string& text);
std::string WideToUtf8(const std::wstring& text);
