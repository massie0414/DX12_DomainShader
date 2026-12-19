// =============================================================================
// 頂点シェーダー（VS）
//
//   テッセレーションを使うとき、VS は「パッチの制御点」1 つにつき 1 回だけ実行される。
//   このサンプルの制御点はパッチの四隅なので、ここでは四隅の高さだけを求めておく。
//   （HS が分割の細かさを決めたり、視錐台カリングをしたりするときに使う）
//
//   画面に出る頂点の座標を求めるのは、テッセレータの後にある DS の仕事になる。
// =============================================================================
#include "Common.hlsli"

VSOutput main(VSInput input)
{
    VSOutput output;
    output.positionW = float3(input.position.x, TerrainHeight(input.uv), input.position.z);
    output.uv        = input.uv;
    return output;
}
