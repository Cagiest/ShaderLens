// Bloom step 3: add the blurred highlights (Source) back onto the full-res game image (Original).
#include "lens.hlsli"

#pragma parameter BLOOM_INTENSITY "Bloom intensity" 0.6 0.0 2.0 0.05

float4 main(VSOut i) : SV_Target
{
    float3 base = Original.Sample(PointSampler, i.uv).rgb;
    float3 glow = Source.Sample(LinearSampler, i.uv).rgb;
    // Screen blend keeps highlights from clipping harshly.
    float3 col = 1.0 - (1.0 - base) * (1.0 - glow * BLOOM_INTENSITY);
    return float4(col, 1);
}
