// Bloom step 1: keep only the bright parts (run at reduced resolution).
#include "lens.hlsli"

#pragma parameter BLOOM_THRESHOLD "Bloom threshold" 0.65 0.0 1.0 0.05

float4 main(VSOut i) : SV_Target
{
    float3 col = Source.Sample(LinearSampler, i.uv).rgb;
    float l = Luma(col);
    float knee = smoothstep(BLOOM_THRESHOLD, min(1.0, BLOOM_THRESHOLD + 0.25), l);
    return float4(col * knee, 1);
}
