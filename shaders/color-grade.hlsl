// Color grading: exposure, contrast, saturation, vibrance, temperature, tint, gamma, lift.
#include "lens.hlsli"

#pragma parameter EXPOSURE    "Exposure (stops)" 0.0  -2.0 2.0 0.05
#pragma parameter CONTRAST    "Contrast"         1.0   0.5 2.0 0.05
#pragma parameter SATURATION  "Saturation"       1.0   0.0 2.0 0.05
#pragma parameter VIBRANCE    "Vibrance"         0.0  -1.0 1.0 0.05
#pragma parameter TEMPERATURE "Temperature"      0.0  -1.0 1.0 0.05
#pragma parameter TINT        "Tint (green/magenta)" 0.0 -1.0 1.0 0.05
#pragma parameter GAMMA       "Gamma"            1.0   0.5 2.0 0.05
#pragma parameter LIFT        "Shadow lift"      0.0  -0.2 0.2 0.01

float4 main(VSOut i) : SV_Target
{
    float3 col = Source.Sample(Sampler, i.uv).rgb;

    col *= exp2(EXPOSURE);
    col += LIFT * (1.0 - col);
    col = (col - 0.5) * CONTRAST + 0.5;

    // White balance in a cheap but pleasant way.
    col *= float3(1.0 + TEMPERATURE * 0.1, 1.0 + TINT * -0.08, 1.0 - TEMPERATURE * 0.1);

    float l = Luma(col);
    col = lerp(l.xxx, col, SATURATION);

    // Vibrance boosts muted colors more than already-saturated ones.
    float sat = max(col.r, max(col.g, col.b)) - min(col.r, min(col.g, col.b));
    col = lerp(l.xxx, col, 1.0 + VIBRANCE * (1.0 - sat));

    col = pow(saturate(col), 1.0 / GAMMA);
    return float4(col, 1);
}
