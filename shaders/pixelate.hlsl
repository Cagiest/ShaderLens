// Retro look: chunky pixels, reduced color depth and ordered (Bayer) dithering.
#include "lens.hlsli"

#pragma parameter PIXEL_SIZE   "Pixel size"          4.0 1.0 16.0 1.0
#pragma parameter COLOR_LEVELS "Levels per channel"  6.0 2.0 32.0 1.0
#pragma parameter DITHER       "Dither strength"     0.6 0.0 1.0  0.05

static const float Bayer4[16] = {
     0.0,  8.0,  2.0, 10.0,
    12.0,  4.0, 14.0,  6.0,
     3.0, 11.0,  1.0,  9.0,
    15.0,  7.0, 13.0,  5.0 };

float4 main(VSOut i) : SV_Target
{
    float2 cell = floor(i.pos.xy / PIXEL_SIZE);
    float2 center = (cell + 0.5) * PIXEL_SIZE / OutputSize.xy;
    float3 col = Source.Sample(PointSampler, center).rgb;

    uint2 b = (uint2)cell % 4;
    float threshold = (Bayer4[b.y * 4 + b.x] + 0.5) / 16.0 - 0.5;
    float levels = COLOR_LEVELS - 1.0;
    col = floor(col * levels + 0.5 + threshold * DITHER) / levels;

    return float4(saturate(col), 1);
}
