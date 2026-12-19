// =============================================================================
// 全シェーダー共通の定義
//
//   テッセレーションを使うパイプライン:
//     IA → VS → HS → [テッセレータ（固定機能）] → DS → ラスタライザー → PS
//
//   このサンプルでは、地形を「四角形のパッチ」の格子として描く。
//   1 つのパッチは四隅の 4 頂点（制御点）だけでできていて、
//     HS : パッチをどのくらい細かく分割するか（テッセレーション係数）を決める
//     テッセレータ : 係数に従ってパッチ内の分割位置（ドメイン座標 uv）を生成する
//     DS : 生成された位置ごとに、高さマップを読んで頂点座標を求める
// =============================================================================
#ifndef COMMON_HLSLI
#define COMMON_HLSLI

// 毎フレーム更新する定数（C++ 側の FrameConstants と同じ並び）
cbuffer FrameConstants : register(b0)
{
    float4x4 gViewProj;           // ワールド → クリップ空間

    float3   gCameraPos;          // カメラのワールド座標
    float    gHeightScale;        // 高さマップの値（0〜1）をワールドの高さに変換する倍率

    float3   gSunDirection;       // 太陽の方向（地表から太陽へ向かう単位ベクトル）
    float    gTerrainSize;        // 地形の一辺の長さ（ワールド単位）

    float2   gHeightmapTexelSize; // 高さマップの 1 テクセルの大きさ（UV 単位）
    float    gScreenScale;        // 画面の高さ[px] / (2 * tan(fovY / 2))
                                  //   距離 d にある長さ L の線分は、画面上で約 L * gScreenScale / d ピクセルになる
    float    gTargetEdgePixels;   // 適応分割: 三角形の 1 辺を、画面上でこのピクセル数くらいにする

    float    gUniformTessFactor;  // 一様分割: すべての辺と内側に使う分割係数
    uint     gTessMode;           // TESS_MODE_ADAPTIVE / TESS_MODE_UNIFORM
    uint     gFrustumCulling;     // 1 のとき、HS で視錐台の外のパッチを捨てる
    uint     gColorMode;          // 0: 地形の色, 1: 分割係数のヒートマップ

    float4   gFrustumPlanes[6];   // 視錐台の 6 平面（xyz: 内向きの法線, w: 原点からの距離）

    float3   gFogColor;           // フォグ（空）の色
    float    gFogDensity;         // フォグの濃さ

    float4   gWireColor;          // ワイヤーフレームの色（a はブレンドの不透明度）

    float    gSeaLevel;           // 海面の高さ（高さマップと同じ 0〜1 の値）
    uint     gWireUsesTessColor;  // 1 のとき、ワイヤーフレームを分割係数の色で描く
    float2   gPadding;
};

static const uint  TESS_MODE_ADAPTIVE = 0;
static const uint  TESS_MODE_UNIFORM  = 1;
static const float MAX_TESS_FACTOR    = 64.0f;   // D3D11 以降のテッセレータが扱える分割係数の上限

Texture2D<float> gHeightmap   : register(t0);    // 高さマップ（0〜1、ミップマップ付き）
SamplerState     gLinearClamp : register(s0);    // トライリニア補間 + クランプ

// ---- 各ステージの入出力 -------------------------------------------------------

// 頂点バッファの 1 頂点 = パッチの制御点（パッチの四隅）
struct VSInput
{
    float3 position : POSITION;   // ワールド座標（Y = 0 の平面上）
    float2 uv       : TEXCOORD0;  // 高さマップの UV
};

// VS の出力 = HS に入力される制御点。
// テッセレーションを使うときは VS の後にまだ DS があるので、SV_Position は出力しない。
struct VSOutput
{
    float3 positionW : POSITION;  // 高さを反映したワールド座標
    float2 uv        : TEXCOORD0;
};

// HS の制御点関数が出力する制御点（DS が OutputPatch として受け取る）
struct HSControlPoint
{
    float3 positionW : POSITION;
    float2 uv        : TEXCOORD0;
};

// HS のパッチ定数関数が出力する「分割の細かさ」。テッセレータと DS が受け取る。
// 四角形（quad）ドメインでは、辺の番号と uv の関係が次のように決まっている。
//   edges[0]: u = 0 の辺, edges[1]: v = 0 の辺, edges[2]: u = 1 の辺, edges[3]: v = 1 の辺
//   inside[0]: 内側の u 方向の分割数, inside[1]: 内側の v 方向の分割数
struct PatchConstants
{
    float edges[4]  : SV_TessFactor;
    float inside[2] : SV_InsideTessFactor;
};

// DS の出力 = ラスタライザーを経て PS に入力される値
struct DSOutput
{
    float4 positionH  : SV_Position;
    float3 positionW  : POSITION;
    float2 uv         : TEXCOORD0;
    float  tessFactor : TESSFACTOR;   // パッチの分割係数（ヒートマップ表示用）
};

// ---- 高さマップ ----------------------------------------------------------------

// 高さマップの値（0〜1）を読む。
// VS / DS には「画面上の微分」がないため、ミップレベルを自動で選ぶ Sample() は使えない。
// SampleLevel() でミップレベル 0 を明示して読む。
float SampleHeight01(float2 uv)
{
    return gHeightmap.SampleLevel(gLinearClamp, uv, 0.0f);
}

// 地表の高さ（ワールド単位）。海面より低い所は海面の高さにそろえて、平らな海にする。
float TerrainHeight(float2 uv)
{
    return max(SampleHeight01(uv), gSeaLevel) * gHeightScale;
}

// ---- 色 --------------------------------------------------------------------------

// sRGB の色をリニアに変換する（レンダーターゲットは sRGB なので、PS はリニアな色を出力する）
float3 SrgbToLinear(float3 c)
{
    return pow(abs(c), 2.2f);
}

// 分割係数（1〜64）を色にする: 青（粗い）→ 水色 → 緑 → 黄 → 赤（細かい）
float3 TessFactorColor(float tessFactor)
{
    float  t = saturate(log2(max(tessFactor, 1.0f)) / log2(MAX_TESS_FACTOR));
    float3 c = saturate(1.5f - abs(4.0f * t - float3(3.0f, 2.0f, 1.0f)));
    return SrgbToLinear(c);
}

#endif // COMMON_HLSLI
