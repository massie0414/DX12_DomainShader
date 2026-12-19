#pragma once

// =============================================================================
// 共通のインクルードとヘルパー
//   WIN32_LEAN_AND_MEAN と NOMINMAX はプロジェクトの設定で定義している
// =============================================================================

#include <windows.h>
#include <wrl/client.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <DirectXMath.h>

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

using Microsoft::WRL::ComPtr;

// HRESULT が失敗を表していたら、失敗した式・ファイル名・行番号を含む例外を投げる
#define THROW_IF_FAILED(expr) ThrowIfFailed((expr), #expr, __FILE__, __LINE__)

inline void ThrowIfFailed(HRESULT hr, const char* expr, const char* file, int line)
{
    if (FAILED(hr))
    {
        char message[1024];
        sprintf_s(message, "%s\nHRESULT = 0x%08X\n%s(%d)", expr, static_cast<unsigned int>(hr), file, line);
        throw std::runtime_error(message);
    }
}
