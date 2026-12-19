#pragma once

// =============================================================================
// スクリーンショットを PNG で保存する（Windows Imaging Component を使用）
// =============================================================================

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

// 24bit BGR（1 行 = width * 3 バイト、詰めて並べたもの）の画像を PNG ファイルに保存する。
// 失敗した場合は false を返し、errorMessage に理由を入れる。
bool SavePngBgr24(const std::wstring& path, UINT width, UINT height, const std::vector<uint8_t>& pixels,
                  std::wstring& errorMessage);
