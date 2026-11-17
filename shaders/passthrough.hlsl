#include "lens.hlsli"

float4 main(VSOut i) : SV_Target
{
    return float4(Source.Sample(Sampler, i.uv).rgb, 1);
}
