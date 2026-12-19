#include "Log.h"

#include <windows.h>

#include <cstdio>

namespace
{
    FILE* g_logFile = nullptr;
}

void Log::Open(const std::wstring& path)
{
    Close();
    // UTF-8 のバイト列をそのまま書くので、バイナリモードで開く
    if (_wfopen_s(&g_logFile, path.c_str(), L"wb") != 0)
    {
        g_logFile = nullptr;
    }
}

void Log::Close()
{
    if (g_logFile)
    {
        fclose(g_logFile);
        g_logFile = nullptr;
    }
}

void Log::Write(const std::wstring& message)
{
    OutputDebugStringW((message + L"\n").c_str());
    WriteFileOnly(message);
}

void Log::WriteFileOnly(const std::wstring& message)
{
    if (!g_logFile)
    {
        return;
    }
    const std::string line = WideToUtf8(message) + "\r\n";
    fwrite(line.data(), 1, line.size(), g_logFile);
    fflush(g_logFile);
}

std::wstring Utf8ToWide(const std::string& text)
{
    if (text.empty())
    {
        return {};
    }
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length);
    return result;
}

std::string WideToUtf8(const std::wstring& text)
{
    if (text.empty())
    {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length, nullptr, nullptr);
    return result;
}
