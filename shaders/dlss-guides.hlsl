// Guide inputs for the builtin:dlss pass. ShaderLens only sees finished frames, so instead of the
// game's real motion vectors and depth we estimate motion from the image itself:
//
//   LumaFromColor / LumaDown   build a brightness pyramid (1/2, 1/4, 1/8, 1/16 of full size)
//   Flow                       coarse-to-fine block matching, one draw per level
//   Finalize                   full-resolution motion vectors (pixels) + "don't trust me" mask
//
// Motion vectors follow the DLSS convention: they point from a pixel in the current frame to
// where that content was in the previous frame (prev = cur + mv), in full-resolution pixels.

cbuffer GuideConstants : register(b0)
{
    float4 LevelSize;   // w, h, 1/w, 1/h of the level being written
    float  LevelScale;  // full-res pixels per level pixel (2, 4, 8, 16)
    int    Radius;      // search radius in level pixels
    float  StillBias;   // 0..0.5: how strongly "no motion" wins ties (keeps HUD/UI from smearing)
    float  Smoothness;  // penalty per pixel of deviation from the coarser level's guess
    int    HasCoarse;   // 0 on the coarsest level
    float3 _pad;
};

Texture2D<float4> Tex0 : register(t0);
Texture2D<float4> Tex1 : register(t1);
Texture2D<float4> Tex2 : register(t2);
SamplerState LinearClamp : register(s0);

struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float Luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

// Half-size brightness from the colour image: one bilinear tap at a 2x2 corner = the 2x2 average.
float LumaFromColor(VSOut i) : SV_Target
{
    return Luma(Tex0.SampleLevel(LinearClamp, i.uv, 0).rgb);
}

float LumaDown(VSOut i) : SV_Target
{
    return Tex0.SampleLevel(LinearClamp, i.uv, 0).r;
}

float SampleLum(Texture2D<float4> t, int2 p)
{
    int2 size = int2(LevelSize.xy);
    return t.Load(int3(clamp(p, int2(0, 0), size - 1), 0)).r;
}

// Mean absolute brightness difference over a 3x3 block.
float BlockCost(int2 p, int2 offset)
{
    float sum = 0;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x)
            sum += abs(SampleLum(Tex0, p + int2(x, y)) - SampleLum(Tex1, p + int2(x, y) + offset));
    return sum / 9.0;
}

// Tex0 = current brightness, Tex1 = previous brightness, Tex2 = coarser level's flow.
float4 Flow(VSOut i) : SV_Target
{
    int2 p = int2(i.pos.xy);
    float2 guess = 0;
    if (HasCoarse)
        guess = Tex2.SampleLevel(LinearClamp, i.uv, 0).xy / LevelScale; // full-res px -> level px
    int2 center = int2(round(guess));

    // The smoothness penalty is measured in FULL-resolution pixels, so on coarse levels a far-away
    // look-alike match (repeating textures) can't win cheaply over the nearest consistent one.
    float penaltyPerLevelPx = Smoothness * LevelScale;

    // Zero motion is always a candidate, with a bonus, so still content stays still.
    float bestCost = BlockCost(p, int2(0, 0)) * (1.0 - StillBias) + penaltyPerLevelPx * length(guess);
    int2 best = int2(0, 0);

    [loop] for (int y = -Radius; y <= Radius; ++y)
    {
        [loop] for (int x = -Radius; x <= Radius; ++x)
        {
            int2 cand = center + int2(x, y);
            if (all(cand == 0)) continue;
            float cost = BlockCost(p, cand) + penaltyPerLevelPx * length(float2(cand) - guess);
            if (cost < bestCost) { bestCost = cost; best = cand; }
        }
    }
    return float4(float2(best) * LevelScale, bestCost, 1);
}

struct FinalOut
{
    float2 mv   : SV_Target0; // R16G16_FLOAT, full-resolution pixels
    float  mask : SV_Target1; // R8_UNORM, 1 = motion estimate not trustworthy here
};

// Tex0 = finest flow (half resolution).
FinalOut Finalize(VSOut i)
{
    float w, h;
    Tex0.GetDimensions(w, h);
    float2 texel = 1.0 / float2(w, h);
    float4 f = Tex0.SampleLevel(LinearClamp, i.uv, 0);

    // Where neighbouring vectors disagree sharply (object edges, or an ambiguous match), history
    // reprojection would leave seams, so ask DLSS to lean on the current frame there.
    float disagreement = 0;
    disagreement = max(disagreement, length(Tex0.SampleLevel(LinearClamp, i.uv + float2(texel.x, 0), 0).xy - f.xy));
    disagreement = max(disagreement, length(Tex0.SampleLevel(LinearClamp, i.uv - float2(texel.x, 0), 0).xy - f.xy));
    disagreement = max(disagreement, length(Tex0.SampleLevel(LinearClamp, i.uv + float2(0, texel.y), 0).xy - f.xy));
    disagreement = max(disagreement, length(Tex0.SampleLevel(LinearClamp, i.uv - float2(0, texel.y), 0).xy - f.xy));

    FinalOut o;
    o.mv = f.xy;
    float poorMatch = saturate((f.z - 0.02) / 0.06);
    float seam = saturate((disagreement - 2.0) / 6.0); // pixels
    o.mask = max(poorMatch, seam);
    return o;
}
