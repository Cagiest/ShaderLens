// CRT look: virtual low-res scanlines, aperture-grille mask, curvature, vignette, bloom-ish glow.
#include "lens.hlsli"

#pragma parameter CRT_LINES        "Virtual scanline count"   360  120 1080 10
#pragma parameter SCANLINE_STRENGTH "Scanline strength"       0.45 0.0  1.0  0.05
#pragma parameter SCANLINE_BEAM    "Beam width (bright areas)" 0.6 0.2  1.0  0.05
#pragma parameter MASK_STRENGTH    "Aperture mask strength"   0.25 0.0  1.0  0.05
#pragma parameter MASK_SIZE        "Mask size (px)"           3.0  1.0  6.0  1.0
#pragma parameter CURVATURE        "Screen curvature"         0.03 0.0  0.2  0.01
#pragma parameter VIGNETTE         "Vignette"                 0.25 0.0  1.0  0.05
#pragma parameter GLOW             "Glow"                     0.15 0.0  1.0  0.05
#pragma parameter CRT_BRIGHTNESS   "Brightness boost"         1.15 0.5  2.0  0.05

float2 Curve(float2 uv)
{
    uv = uv * 2.0 - 1.0;
    float2 off = abs(uv.yx) * CURVATURE;
    uv = uv + uv * off * off * 4.0;
    return uv * 0.5 + 0.5;
}

float4 main(VSOut i) : SV_Target
{
    float2 uv = Curve(i.uv);
    if (any(uv < 0.0) || any(uv > 1.0)) return float4(0, 0, 0, 1);

    float3 col = Source.Sample(Sampler, uv).rgb;

    // Soft glow: cheap 4-tap blur mixed in.
    float2 px = SourceSize.zw * 2.5;
    float3 blur = Source.Sample(LinearSampler, uv + float2( px.x, 0)).rgb
                + Source.Sample(LinearSampler, uv + float2(-px.x, 0)).rgb
                + Source.Sample(LinearSampler, uv + float2(0,  px.y)).rgb
                + Source.Sample(LinearSampler, uv + float2(0, -px.y)).rgb;
    col += blur * 0.25 * GLOW;

    // Scanlines: brighter pixels get wider beams, like a real CRT.
    float scanPos = frac(uv.y * CRT_LINES);
    float beam = lerp(SCANLINE_BEAM, 1.0, Luma(col));
    float scan = exp(-pow((scanPos - 0.5) / (0.5 * beam), 2.0) * 2.0);
    col *= lerp(1.0, scan, SCANLINE_STRENGTH);

    // Aperture grille: RGB stripes in output pixels.
    int stripe = (int)(i.pos.x / MASK_SIZE) % 3;
    float3 mask = stripe == 0 ? float3(1, 0.7, 0.7) : stripe == 1 ? float3(0.7, 1, 0.7) : float3(0.7, 0.7, 1);
    col *= lerp(float3(1, 1, 1), mask, MASK_STRENGTH);

    // Vignette
    float2 v = uv * (1.0 - uv);
    col *= lerp(1.0, saturate(pow(v.x * v.y * 15.0, 0.25)), VIGNETTE);

    return float4(col * CRT_BRIGHTNESS, 1);
}
