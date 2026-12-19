// =============================================================================
// ワイヤーフレーム用のピクセルシェーダー
//
//   FillMode = WIREFRAME の PSO で使う。テッセレータが生成した三角形の辺がそのまま見える。
// =============================================================================
#include "Common.hlsli"

float4 main(DSOutput input) : SV_Target
{
    if (gWireUsesTessColor != 0)
    {
        return float4(TessFactorColor(input.tessFactor), gWireColor.a);
    }
    return gWireColor;
}
