#include "Heightmap.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <random>
#include <thread>

namespace
{
    // ---- 2 次元のグラディエントノイズ（Perlin ノイズ）---------------------------------
    class PerlinNoise
    {
    public:
        explicit PerlinNoise(uint32_t seed)
        {
            std::array<uint8_t, 256> permutation;
            std::iota(permutation.begin(), permutation.end(), static_cast<uint8_t>(0));
            std::mt19937 rng(seed);
            std::shuffle(permutation.begin(), permutation.end(), rng);
            for (int i = 0; i < 512; ++i)
            {
                m_perm[i] = permutation[i & 255];
            }
        }

        // 戻り値はおよそ -1〜1
        float Noise(float x, float y) const
        {
            const float fx = std::floor(x);
            const float fy = std::floor(y);
            const int   xi = static_cast<int>(fx) & 255;
            const int   yi = static_cast<int>(fy) & 255;
            const float dx = x - fx;
            const float dy = y - fy;
            const float u  = Fade(dx);
            const float v  = Fade(dy);

            const int a = m_perm[xi] + yi;
            const int b = m_perm[xi + 1] + yi;
            const float n00 = Grad(m_perm[a], dx, dy);
            const float n10 = Grad(m_perm[b], dx - 1.0f, dy);
            const float n01 = Grad(m_perm[a + 1], dx, dy - 1.0f);
            const float n11 = Grad(m_perm[b + 1], dx - 1.0f, dy - 1.0f);
            return Lerp(Lerp(n00, n10, u), Lerp(n01, n11, u), v);
        }

    private:
        static float Fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }
        static float Lerp(float a, float b, float t) { return a + (b - a) * t; }

        // 格子点の勾配ベクトル（8 方向）と、格子点からの位置ベクトルの内積
        static float Grad(int hash, float x, float y)
        {
            switch (hash & 7)
            {
            case 0:  return x + y;
            case 1:  return -x + y;
            case 2:  return x - y;
            case 3:  return -x - y;
            case 4:  return x;
            case 5:  return -x;
            case 6:  return y;
            default: return -y;
            }
        }

        uint8_t m_perm[512] = {};
    };

    float SmoothStep(float edge0, float edge1, float x)
    {
        const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    // fBm: 周波数を 2 倍、振幅を半分にしながらノイズを重ねる。戻り値はおよそ -1〜1
    float Fbm(const PerlinNoise& noise, float x, float y, int octaves)
    {
        float sum = 0.0f;
        float total = 0.0f;
        float amplitude = 0.5f;
        float frequency = 1.0f;
        for (int i = 0; i < octaves; ++i)
        {
            // オクターブごとに少しずらして、原点付近に模様が集まらないようにする
            sum += amplitude * noise.Noise(x * frequency + 17.3f * i, y * frequency - 11.1f * i);
            total += amplitude;
            amplitude *= 0.5f;
            frequency *= 2.0f;
        }
        return sum / total;
    }

    // 尾根ノイズ: |noise| を反転すると、値が 0 になる所が鋭い尾根になる。戻り値はおよそ 0〜1
    float RidgedFbm(const PerlinNoise& noise, float x, float y, int octaves)
    {
        float sum = 0.0f;
        float total = 0.0f;
        float amplitude = 0.5f;
        float frequency = 1.0f;
        float weight = 1.0f;
        for (int i = 0; i < octaves; ++i)
        {
            float n = 1.0f - std::fabs(noise.Noise(x * frequency + 7.7f * i, y * frequency + 3.1f * i));
            n = n * n * weight;
            weight = std::clamp(n * 1.5f, 0.0f, 1.0f);   // 尾根の上ほど細かい起伏を足す
            sum += amplitude * n;
            total += amplitude;
            amplitude *= 0.5f;
            frequency *= 2.0f;
        }
        return sum / total;
    }

    // 地形の高さ（正規化する前の値）。x, y は 0〜1
    float TerrainFunction(const PerlinNoise& baseNoise, const PerlinNoise& ridgeNoise, const PerlinNoise& warpNoise,
                          float x, float y)
    {
        // ドメインワープ: 座標をノイズで少しゆがめて、地形の形を自然にする
        const float wx = Fbm(warpNoise, x * 2.0f, y * 2.0f, 4) * 0.12f;
        const float wy = Fbm(warpNoise, x * 2.0f + 5.2f, y * 2.0f + 1.3f, 4) * 0.12f;
        const float px = x + wx;
        const float py = y + wy;

        // なだらかな起伏と、その高い所に出る山脈
        const float continent = Fbm(baseNoise, px * 3.0f, py * 3.0f, 6) * 0.5f + 0.5f;
        const float mountains = RidgedFbm(ridgeNoise, px * 4.0f, py * 4.0f, 8);
        float h = continent * 0.55f + mountains * SmoothStep(0.42f, 0.72f, continent) * 0.65f;

        // 島の形: 中心から離れるほど低くして、まわりを海にする
        const float dx = x - 0.5f;
        const float dy = y - 0.5f;
        const float d = std::sqrt(dx * dx + dy * dy) * 2.0f;   // 中心で 0、辺の中央で 1
        h *= 1.0f - SmoothStep(0.55f, 0.98f, d);
        return h;
    }
}

Heightmap Heightmap::Generate(uint32_t size, uint32_t seed)
{
    Heightmap map;
    map.m_size = size;
    map.m_data.resize(static_cast<size_t>(size) * size);

    const PerlinNoise baseNoise(seed);
    const PerlinNoise ridgeNoise(seed * 7919u + 1u);
    const PerlinNoise warpNoise(seed * 104729u + 2u);

    // 行をスレッドに振り分けて、並列に計算する
    const unsigned int threadCount = std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::thread> threads;
    for (unsigned int t = 0; t < threadCount; ++t)
    {
        threads.emplace_back([&, t]()
        {
            for (uint32_t y = t; y < size; y += threadCount)
            {
                for (uint32_t x = 0; x < size; ++x)
                {
                    const float fx = (x + 0.5f) / size;
                    const float fy = (y + 0.5f) / size;
                    map.m_data[static_cast<size_t>(y) * size + x] = TerrainFunction(baseNoise, ridgeNoise, warpNoise, fx, fy);
                }
            }
        });
    }
    for (std::thread& thread : threads)
    {
        thread.join();
    }

    // 0〜1 に正規化する
    const auto [minIt, maxIt] = std::minmax_element(map.m_data.begin(), map.m_data.end());
    const float minValue = *minIt;
    const float range = *maxIt - minValue;
    const float scale = range > 0.0f ? 1.0f / range : 0.0f;
    for (float& h : map.m_data)
    {
        h = (h - minValue) * scale;
    }
    return map;
}

float Heightmap::Sample(float u, float v) const
{
    const float maxIndex = static_cast<float>(m_size - 1);
    const float x = std::clamp(u * m_size - 0.5f, 0.0f, maxIndex);
    const float y = std::clamp(v * m_size - 0.5f, 0.0f, maxIndex);
    const uint32_t x0 = static_cast<uint32_t>(x);
    const uint32_t y0 = static_cast<uint32_t>(y);
    const uint32_t x1 = std::min(x0 + 1, m_size - 1);
    const uint32_t y1 = std::min(y0 + 1, m_size - 1);
    const float tx = x - static_cast<float>(x0);
    const float ty = y - static_cast<float>(y0);

    auto at = [this](uint32_t px, uint32_t py) { return m_data[static_cast<size_t>(py) * m_size + px]; };
    const float top    = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * tx;
    const float bottom = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * tx;
    return top + (bottom - top) * ty;
}

std::vector<std::vector<float>> Heightmap::BuildMipChain() const
{
    std::vector<std::vector<float>> mips;
    mips.push_back(m_data);

    uint32_t size = m_size;
    while (size > 1)
    {
        const uint32_t half = size / 2;
        const std::vector<float>& src = mips.back();
        std::vector<float> dst(static_cast<size_t>(half) * half);
        for (uint32_t y = 0; y < half; ++y)
        {
            for (uint32_t x = 0; x < half; ++x)
            {
                const size_t s = static_cast<size_t>(y) * 2 * size + static_cast<size_t>(x) * 2;
                dst[static_cast<size_t>(y) * half + x] = 0.25f * (src[s] + src[s + 1] + src[s + size] + src[s + size + 1]);
            }
        }
        mips.push_back(std::move(dst));   // src はここで無効になるが、もう使わない
        size = half;
    }
    return mips;
}
