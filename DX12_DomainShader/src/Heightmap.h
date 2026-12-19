#pragma once

// =============================================================================
// 高さマップ（値は 0〜1）
//   外部の画像は使わず、CPU でノイズを重ねて島の地形を生成する。
//   GPU にはテクスチャとして送り、DS がこの値で頂点を持ち上げる。
// =============================================================================

#include <cstdint>
#include <vector>

class Heightmap
{
public:
    // size × size の高さマップを生成する（size は 2 のべき乗）
    static Heightmap Generate(uint32_t size, uint32_t seed);

    uint32_t Size() const { return m_size; }
    const std::vector<float>& Data() const { return m_data; }

    // バイリニア補間で高さ（0〜1）を読む。u, v は 0〜1（GPU のサンプラーと同じくテクセルの中心が基準）
    float Sample(float u, float v) const;

    // ミップマップを作る（2x2 テクセルの平均で縮小する）。[0] は元の高さマップ、最後は 1x1
    std::vector<std::vector<float>> BuildMipChain() const;

private:
    uint32_t m_size = 0;
    std::vector<float> m_data;   // m_data[y * m_size + x]
};
