// 9-tap separable Gaussian blur. Before including, the pass must:
//   #pragma parameter BLUR_RADIUS ...   (pragmas are only read from the pass file itself)
//   #define BLUR_DIR float2(1, 0)  or  float2(0, 1)
#include "lens.hlsli"

float4 main(VSOut i) : SV_Target
{
    static const float w[5] = {0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216};
    float2 offset = BLUR_DIR * SourceSize.zw * BLUR_RADIUS;
    float3 col = Source.Sample(LinearSampler, i.uv).rgb * w[0];
    [unroll] for (int k = 1; k < 5; ++k) {
        col += Source.Sample(LinearSampler, i.uv + offset * k).rgb * w[k];
        col += Source.Sample(LinearSampler, i.uv - offset * k).rgb * w[k];
    }
    return float4(col, 1);
}
