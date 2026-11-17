// ShaderLens shared definitions. Include from every pass:  #include "lens.hlsli"
//
// Writing a pass:
//   #pragma parameter MY_PARAM "Shown name" default min max step
//   float4 main(VSOut i) : SV_Target { ... use MY_PARAM directly ... }
// Parameters become floats automatically; no cbuffer to declare.

#ifndef LENS_HLSLI
#define LENS_HLSLI

cbuffer Builtins : register(b0)
{
    float4 SourceSize;   // input of this pass: w, h, 1/w, 1/h
    float4 OriginalSize; // captured game image (client area)
    float4 OutputSize;   // render target of this pass
    float4 ViewportSize; // the overlay window
    uint   FrameCount;
    float  Time;         // seconds since ShaderLens started
    uint   PassIndex;
    uint   PassCount;
};

Texture2D Source   : register(t0); // previous pass (or the game image for pass 0)
Texture2D Original : register(t1); // the unprocessed game image, always available

SamplerState Sampler       : register(s0); // per-pass filter (filter_linearN in the preset)
SamplerState LinearSampler : register(s1);
SamplerState PointSampler  : register(s2);

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

float Luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

float3 ToLinear(float3 c) { return pow(saturate(c), 2.2); }
float3 ToGamma(float3 c)  { return pow(saturate(c), 1.0 / 2.2); }

float Hash12(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

#endif
