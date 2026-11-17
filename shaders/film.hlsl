// Film look: chromatic aberration, animated grain, vignette, optional letterbox bars.
#include "lens.hlsli"

#pragma parameter ABERRATION "Chromatic aberration" 0.0015 0.0 0.01 0.0005
#pragma parameter GRAIN      "Film grain"           0.04   0.0 0.2  0.01
#pragma parameter FILM_VIGNETTE "Vignette"          0.35   0.0 1.0  0.05
#pragma parameter LETTERBOX  "Letterbox bars (0 = off)" 0.0 0.0 0.2 0.01

float4 main(VSOut i) : SV_Target
{
    float2 uv = i.uv;
    if (uv.y < LETTERBOX || uv.y > 1.0 - LETTERBOX) return float4(0, 0, 0, 1);

    float2 dir = uv - 0.5;
    float3 col;
    col.r = Source.Sample(LinearSampler, uv + dir * ABERRATION).r;
    col.g = Source.Sample(LinearSampler, uv).g;
    col.b = Source.Sample(LinearSampler, uv - dir * ABERRATION).b;

    float n = Hash12(i.pos.xy + frac(Time * 7.31) * 1000.0) - 0.5;
    col += n * GRAIN;

    float v = smoothstep(0.85, 0.2, length(dir) * (0.6 + FILM_VIGNETTE));
    col *= lerp(1.0, v, FILM_VIGNETTE);

    return float4(saturate(col), 1);
}
