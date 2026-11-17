// Contrast-adaptive sharpening: sharpens soft edges a lot and already-crisp ones a little,
// so it adds clarity without halos. Good first step before upscaling-style effects.
#include "lens.hlsli"

#pragma parameter SHARPNESS "Sharpness" 0.6 0.0 1.0 0.05

float4 main(VSOut i) : SV_Target
{
    float2 px = SourceSize.zw;
    float3 c = Source.Sample(PointSampler, i.uv).rgb;
    float3 n = Source.Sample(PointSampler, i.uv + float2(0, -px.y)).rgb;
    float3 s = Source.Sample(PointSampler, i.uv + float2(0,  px.y)).rgb;
    float3 e = Source.Sample(PointSampler, i.uv + float2( px.x, 0)).rgb;
    float3 w = Source.Sample(PointSampler, i.uv + float2(-px.x, 0)).rgb;

    float3 mn = min(c, min(min(n, s), min(e, w)));
    float3 mx = max(c, max(max(n, s), max(e, w)));

    // Amount shrinks where local contrast is already high.
    float3 amp = sqrt(saturate(min(mn, 1.0 - mx) / max(mx, 1e-4)));
    float peak = -1.0 / lerp(8.0, 5.0, SHARPNESS);
    float3 wgt = amp * peak;

    float3 col = (c + (n + s + e + w) * wgt) / (1.0 + 4.0 * wgt);
    return float4(saturate(col), 1);
}
