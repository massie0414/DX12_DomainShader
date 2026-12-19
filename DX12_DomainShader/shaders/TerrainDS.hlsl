// =============================================================================
// ドメインシェーダー（DS）
//
//   テッセレータが生成した分割位置（ドメイン座標 uv）1 つにつき 1 回実行され、
//   その位置の頂点座標を求める。
//     1. パッチの四隅（制御点）を uv で双一次補間して、地面上の位置と高さマップの UV を求める
//     2. 高さマップから高さを読み、頂点を持ち上げる（ディスプレイスメントマッピング）
//     3. ビュー・プロジェクション変換をして、ラスタライザーに渡す
//
//   テッセレーションを使わない普通の描画で VS がしていた仕事を、DS が受け持つ。
// =============================================================================
#include "Common.hlsli"

[domain("quad")]   // HS と同じドメインを指定する
DSOutput main(PatchConstants patchConstants,              // HS のパッチ定数関数の出力
              float2 domainUV : SV_DomainLocation,          // テッセレータが生成した位置（0〜1）
              const OutputPatch<HSControlPoint, 4> patch)   // HS の制御点関数の出力
{
    // 1. 四隅を双一次補間する
    //    [0] (0,0) --- [1] (1,0)
    //     |             |
    //    [2] (0,1) --- [3] (1,1)
    float3 position = lerp(lerp(patch[0].positionW, patch[1].positionW, domainUV.x),
                           lerp(patch[2].positionW, patch[3].positionW, domainUV.x),
                           domainUV.y);
    float2 uv       = lerp(lerp(patch[0].uv, patch[1].uv, domainUV.x),
                           lerp(patch[2].uv, patch[3].uv, domainUV.x),
                           domainUV.y);

    // 2. 高さマップで Y を決める。
    //    四隅の高さを補間するのではなく、この位置の高さを高さマップから読み直すのがポイント。
    //    分割が細かいほど、高さマップの細かい起伏まで形に表れる。
    position.y = TerrainHeight(uv);

    // 3. クリップ空間へ変換する
    DSOutput output;
    output.positionH  = mul(float4(position, 1.0f), gViewProj);
    output.positionW  = position;
    output.uv         = uv;
    output.tessFactor = max(patchConstants.inside[0], patchConstants.inside[1]);
    return output;
}
