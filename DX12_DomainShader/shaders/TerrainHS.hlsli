// =============================================================================
// ハルシェーダー（HS）
//
//   HS は 2 つの関数でできている。
//     1. パッチ定数関数（ConstantHS）: パッチ 1 つにつき 1 回実行され、
//        分割の細かさ（テッセレーション係数）を決める
//     2. 制御点関数（main）           : 出力する制御点 1 つにつき 1 回実行され、
//        DS に渡す制御点を出力する
//
//   テッセレーション係数を受け取った固定機能のテッセレータが、パッチ内の分割位置
//   （ドメイン座標 uv）を生成し、その 1 点ごとにドメインシェーダー（DS）が実行される。
//
//   partitioning 属性（分割方法）はコンパイル時に決まる値なので、このファイルは
//   TerrainHS_Integer.hlsl などから PARTITIONING を定義してインクルードし、
//   分割方法ごとに別のハルシェーダーとしてコンパイルしている。
// =============================================================================
#include "Common.hlsli"

// PARTITIONING を定義してからインクルードすること
#ifndef PARTITIONING
#error "Define PARTITIONING before including TerrainHS.hlsli"
#endif

// ---- 辺の分割係数 -----------------------------------------------------------------
// 辺の両端の 2 点だけから計算する。隣り合うパッチが共有する辺は必ず同じ係数になるので、
// パッチの境目で頂点の位置がずれて、ひび割れ（クラック）ができることがない。
float EdgeTessFactor(float3 p0, float3 p1)
{
    // 一様分割: すべての辺を同じ係数にする
    float factor = gUniformTessFactor;

    if (gTessMode == TESS_MODE_ADAPTIVE)
    {
        // 適応分割: 辺を直径とする球が画面上で何ピクセルになるかを見積もり、
        // 三角形の 1 辺が約 gTargetEdgePixels ピクセルになるように分割数を決める。
        // 球で見積もるので、辺を見る角度に関係なく、カメラからの距離だけで値が決まる。
        float3 center     = (p0 + p1) * 0.5f;
        float  diameter   = distance(p0, p1);
        float  distToEye  = max(distance(center, gCameraPos), 1e-3f);
        float  edgePixels = diameter * gScreenScale / distToEye;
        factor = clamp(edgePixels / gTargetEdgePixels, 1.0f, MAX_TESS_FACTOR);
    }
    return factor;
}

// ---- 視錐台カリング ---------------------------------------------------------------
// 軸に平行な箱（中心 center、半分の大きさ extents）が視錐台の完全に外にあれば true
bool IsOutsideFrustum(float3 center, float3 extents)
{
    bool outside = false;

    [unroll]
    for (int i = 0; i < 6; ++i)
    {
        float4 plane  = gFrustumPlanes[i];
        float  radius = dot(extents, abs(plane.xyz));   // 箱を平面の法線方向に投影したときの半径
        outside = outside || (dot(plane.xyz, center) + plane.w < -radius);
    }
    return outside;
}

// パッチ全体が視錐台の外にあれば true
bool IsPatchOutsideFrustum(InputPatch<VSOutput, 4> patch)
{
    // パッチの XZ の範囲は四隅で決まる。内側の高さは四隅より高い（低い）ことがあるので、
    // Y は「海面 〜 高さの最大値」という余裕を持った範囲にする。
    float3 minP = min(min(patch[0].positionW, patch[1].positionW), min(patch[2].positionW, patch[3].positionW));
    float3 maxP = max(max(patch[0].positionW, patch[1].positionW), max(patch[2].positionW, patch[3].positionW));
    minP.y = gSeaLevel * gHeightScale;
    maxP.y = gHeightScale;

    return IsOutsideFrustum((minP + maxP) * 0.5f, (maxP - minP) * 0.5f);
}

// ---- パッチ定数関数 ---------------------------------------------------------------
// 制御点の並び（C++ 側のインデックスバッファで決めている）
//
//   [0] (u=0, v=0) ---- [1] (u=1, v=0)
//    |                    |
//   [2] (u=0, v=1) ---- [3] (u=1, v=1)
//
PatchConstants ConstantHS(InputPatch<VSOutput, 4> patch)
{
    PatchConstants output;

    output.edges[0] = EdgeTessFactor(patch[0].positionW, patch[2].positionW);   // u = 0 の辺
    output.edges[1] = EdgeTessFactor(patch[0].positionW, patch[1].positionW);   // v = 0 の辺
    output.edges[2] = EdgeTessFactor(patch[1].positionW, patch[3].positionW);   // u = 1 の辺
    output.edges[3] = EdgeTessFactor(patch[2].positionW, patch[3].positionW);   // v = 1 の辺

    // 内側の分割数は、同じ向きに伸びる 2 辺のうち細かい方に合わせる。
    // （v = 0 と v = 1 の辺は u 方向に伸びているので、u 方向の分割数に使う）
    output.inside[0] = max(output.edges[1], output.edges[3]);   // u 方向
    output.inside[1] = max(output.edges[0], output.edges[2]);   // v 方向

    if (gFrustumCulling != 0 && IsPatchOutsideFrustum(patch))
    {
        // 係数が 0 のパッチはテッセレータが捨てる（DS も PS も実行されない）
        output.edges[0] = output.edges[1] = output.edges[2] = output.edges[3] = 0.0f;
        output.inside[0] = output.inside[1] = 0.0f;
    }
    return output;
}

// ---- 制御点関数 -------------------------------------------------------------------
// このサンプルでは、制御点をそのまま DS に渡すだけ。
// （ベジェ曲面などを使う場合は、ここで制御点を計算し直すこともある）
[domain("quad")]                    // 四角形のパッチ（ドメイン座標は uv の 2 次元）
[partitioning(PARTITIONING)]        // 分割方法: "integer" / "fractional_even" / "fractional_odd"
[outputtopology("triangle_cw")]     // テッセレータが出力する三角形の頂点の並び（時計回り）
[outputcontrolpoints(4)]            // 出力する制御点の数（= この関数の実行回数）
[patchconstantfunc("ConstantHS")]   // パッチ定数関数の名前
[maxtessfactor(64.0f)]              // 分割係数の上限
HSControlPoint main(InputPatch<VSOutput, 4> patch, uint i : SV_OutputControlPointID)
{
    HSControlPoint output;
    output.positionW = patch[i].positionW;
    output.uv        = patch[i].uv;
    return output;
}
