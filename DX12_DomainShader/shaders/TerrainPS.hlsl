// =============================================================================
// ピクセルシェーダー（地形の色と光）
//
//   ・法線は高さマップの差分から求める（DS が作る頂点の細かさに関係なく、なめらかな陰影になる）
//   ・海面より低い所は海、それ以外は高さと傾きで色を決める
//   ・太陽光（ランバート）と空からの環境光で照らし、遠くほどフォグ（空の色）に溶け込ませる
// =============================================================================
#include "Common.hlsli"

// 高さと傾きから地面の色を決める
float3 TerrainAlbedo(float height01, float3 normal)
{
    const float3 sand   = SrgbToLinear(float3(0.80f, 0.74f, 0.55f));
    const float3 grass  = SrgbToLinear(float3(0.36f, 0.52f, 0.22f));
    const float3 forest = SrgbToLinear(float3(0.20f, 0.36f, 0.16f));
    const float3 rock   = SrgbToLinear(float3(0.47f, 0.43f, 0.39f));
    const float3 snow   = SrgbToLinear(float3(0.94f, 0.96f, 0.99f));

    float t     = saturate((height01 - gSeaLevel) / max(1.0f - gSeaLevel, 1e-3f));   // 0: 海岸, 1: 最高点
    float slope = 1.0f - normal.y;                                                     // 0: 平ら, 1: 垂直

    float3 color = sand;
    color = lerp(color, grass,  smoothstep(0.01f, 0.04f, t));
    color = lerp(color, forest, smoothstep(0.18f, 0.32f, t));
    color = lerp(color, rock,   smoothstep(0.42f, 0.58f, t));
    color = lerp(color, rock,   smoothstep(0.12f, 0.30f, slope));                      // 急な斜面は岩
    color = lerp(color, snow,   smoothstep(0.62f, 0.72f, t) * (1.0f - smoothstep(0.30f, 0.50f, slope)));
    return color;
}

float4 main(DSOutput input) : SV_Target
{
    // ---- 高さマップから法線を求める（中心差分）----
    // PS では画面上の微分が使えるので、遠くは粗いミップを読んで、陰影のちらつきを抑える
    float  lod  = max(gHeightmap.CalculateLevelOfDetail(gLinearClamp, input.uv), 0.0f);
    float2 step = gHeightmapTexelSize * exp2(lod);

    float height01 = gHeightmap.SampleLevel(gLinearClamp, input.uv, lod);
    float hL = gHeightmap.SampleLevel(gLinearClamp, input.uv - float2(step.x, 0.0f), lod);
    float hR = gHeightmap.SampleLevel(gLinearClamp, input.uv + float2(step.x, 0.0f), lod);
    float hT = gHeightmap.SampleLevel(gLinearClamp, input.uv - float2(0.0f, step.y), lod);
    float hB = gHeightmap.SampleLevel(gLinearClamp, input.uv + float2(0.0f, step.y), lod);

    // u は +X 方向、v は -Z 方向に対応しているので、Z 成分の符号に注意する
    float3 normal = normalize(float3((hL - hR) * gHeightScale,
                                     2.0f * step.x * gTerrainSize,
                                     (hB - hT) * gHeightScale));

    float3 viewDir = normalize(gCameraPos - input.positionW);
    float3 albedo;
    float  specular = 0.0f;

    if (height01 < gSeaLevel)
    {
        // 海: 深いほど暗い青。水面は平らなので法線は真上
        float depth = saturate((gSeaLevel - height01) / 0.12f);
        albedo   = lerp(SrgbToLinear(float3(0.22f, 0.48f, 0.52f)), SrgbToLinear(float3(0.04f, 0.13f, 0.26f)), depth);
        normal   = float3(0.0f, 1.0f, 0.0f);
        specular = pow(saturate(dot(normal, normalize(gSunDirection + viewDir))), 256.0f) * 2.0f;
    }
    else
    {
        albedo = TerrainAlbedo(height01, normal);
    }

    // ---- ライティング ----
    const float3 sunColor = float3(1.00f, 0.95f, 0.86f) * 2.4f;
    float  ndotl   = saturate(dot(normal, gSunDirection));
    float3 ambient = lerp(SrgbToLinear(float3(0.36f, 0.31f, 0.25f)),   // 地面からの照り返し
                          SrgbToLinear(float3(0.62f, 0.74f, 0.92f)),   // 空
                          normal.y * 0.5f + 0.5f) * 0.55f;
    float3 color = albedo * (sunColor * ndotl + ambient) + sunColor * specular;

    if (gColorMode == 1)
    {
        // 分割係数のヒートマップ（形がわかるように陰影だけ付ける）
        return float4(TessFactorColor(input.tessFactor) * (0.35f + 0.65f * ndotl), 1.0f);
    }

    // ---- フォグ ----
    float dist = length(gCameraPos - input.positionW);
    float fog  = 1.0f - exp(-dist * gFogDensity);
    return float4(lerp(color, gFogColor, fog), 1.0f);
}
