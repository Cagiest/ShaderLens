// Translucent-UI removal (ShaderLens "Remove UI").
//
// A translucent UI panel is drawn over the game as   captured = gain * scene + offset   (per colour
// channel; gain = 1 - panel opacity, offset = opacity * panel colour). Inside a box the user drew,
// once gain and offset are known the scene is recovered exactly:  scene = (captured - offset) / gain.
//
// gain and offset are measured from motion: just outside the box the world is seen clean, just
// inside it is seen through the panel, and over time both spots see the same kind of content. So
// the temporal spread (standard deviation) inside is gain x the spread outside, and the means differ
// by the offset. Per-pixel running statistics make that measurement cheap and stable.
//
// Solid parts of the UI (text, outlines, icons) can't be un-blended: they're detected as pixels the
// panel model can't explain and filled from the surrounding recovered scene (push-pull), or by the
// neural fill when it is available.
//
//   Stats       running mean / mean-square of the frame at half resolution
//   Calibrate   one texel pair per box: measured gain (+ motion level) and offset (+ sample count)
//   Unblend     recovered colour + raw "solid UI" mask
//   MaskStable  dilated, temporally smoothed mask
//   PullDown0 / PullDown / PushTop / PushUp   push-pull fill pyramid
//   Composite   final image (optionally with the mask shown in red)
//   Thumb       copy for the panel's preview (alpha forced to 1)

#define MAX_BOXES 8
#define MAX_SECTIONS 16

cbuffer UiConstants : register(b0)
{
    float4 Boxes[MAX_BOXES];        // x, y, w, h in 0..1 of the frame
    int4   BoxInfo[MAX_BOXES];      // sections, axis (0 = along x), keep text, first section index
    float4 BoxTint[MAX_BOXES];      // recolour: rgb, opacity (0 = off)
    // Long boxes (rows of bars) are cut into sections, each with its own measured blend.
    float4 SectRange[MAX_BOXES * MAX_SECTIONS];  // start, end (along the axis), linear blend, ready
    float4 SectGain[MAX_BOXES * MAX_SECTIONS];   // rgb gain
    float4 SectOffset[MAX_BOXES * MAX_SECTIONS]; // rgb offset
    float4 Target;             // w, h, 1/w, 1/h of the texture being written
    float4 Source;             // w, h, 1/w, 1/h of Tex0
    int    BoxCount;
    float  Blend;              // running-statistics weight of the new frame
    int    ShowMask;
    float  _pad;
};

Texture2D<float4> Tex0 : register(t0);
Texture2D<float4> Tex1 : register(t1);
Texture2D<float4> Tex2 : register(t2);
Texture2D<float4> Tex3 : register(t3);
Texture2D<float4> Tex4 : register(t4);
Texture2D<float4> Tex5 : register(t5);
Texture2D<float4> Tex6 : register(t6);
SamplerState LinearClamp : register(s0);

struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float Luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

float4 LoadClamped(Texture2D<float4> t, int2 p, float2 size)
{
    return t.Load(int3(clamp(p, int2(0, 0), int2(size) - 1), 0));
}

float3 SrgbToLin(float3 c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
float3 LinToSrgb(float3 c) { c = saturate(c); return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055; }

// SectRange.w: 1 = see-through panel measured, 0.25 = no panel there (leave as is), 0 = measuring.
float3 UnblendWith(float3 c, int idx)
{
    bool lin = SectRange[idx].z > 0.5;
    float3 s = ((lin ? SrgbToLin(c) : c) - SectOffset[idx].rgb) / SectGain[idx].rgb;
    return lin ? LinToSrgb(s) : saturate(s);
}

// Same, for an edge sample: false when the pixel isn't the panel over the game (text, an icon), so
// it can't stand in for the clean game next to another box.
bool UnblendSample(inout float3 c, int idx)
{
    bool lin = SectRange[idx].z > 0.5;
    float3 s = ((lin ? SrgbToLin(c) : c) - SectOffset[idx].rgb) / SectGain[idx].rgb;
    if (any(s < -0.04) || any(s > 1.04)) return false;
    c = lin ? LinToSrgb(s) : saturate(s);
    return true;
}

int SectionAt(int b, float2 uv)
{
    int4 info = BoxInfo[b];
    float4 r = Boxes[b];
    float u = info.y == 0 ? (uv.x - r.x) / r.z : (uv.y - r.y) / r.w;
    int s = 0;
    [loop] for (int k = 1; k < info.x; ++k)
        if (u >= SectRange[info.w + k].x) s = k;
    return info.w + s;
}

int BoxAt(float2 uv)
{
    int found = -1;
    [loop] for (int b = 0; b < BoxCount; ++b)
    {
        float4 r = Boxes[b];
        if (uv.x >= r.x && uv.y >= r.y && uv.x < r.x + r.z && uv.y < r.y + r.w) found = b;
    }
    return found;
}

// ---------------------------------------------------------------------------------------------
// Running statistics. Target is half resolution, so one bilinear tap at the texel centre averages
// the 2x2 full-resolution pixels under it. Tex0 = frame, Tex1 = previous mean, Tex2 = previous
// mean of squares.
struct StatsOut { float4 mean : SV_Target0; float4 msq : SV_Target1; };

StatsOut Stats(VSOut i)
{
    float3 c = Tex0.SampleLevel(LinearClamp, i.uv, 0).rgb;
    float3 m = Tex1.Load(int3(i.pos.xy, 0)).rgb;
    float3 q = Tex2.Load(int3(i.pos.xy, 0)).rgb;
    StatsOut o;
    o.mean = float4(lerp(m, c, Blend), 1);
    o.msq = float4(lerp(q, c * c, Blend), 1);
    return o;
}

float3 StatMean(float2 uv) { return Tex0.SampleLevel(LinearClamp, uv, 0).rgb; }
float3 StatSigma(float2 uv)
{
    float3 m = Tex0.SampleLevel(LinearClamp, uv, 0).rgb;
    float3 q = Tex1.SampleLevel(LinearClamp, uv, 0).rgb;
    return sqrt(max(q - m * m, 0));
}

// ---------------------------------------------------------------------------------------------
// Edge samples for measuring the panels. The world is continuous across a panel's edge, so a pixel
// a few px outside the edge (seen clean, x) and one a few px inside (seen through the panel, y)
// usually show the same surface:  y = gain * x + offset.  This pass only collects the pairs; the
// CPU keeps a few seconds of them per box and fits the line robustly (RANSAC), which ignores the
// pairs where the surface did not continue across the edge.
//
// Target is (2 * 1024) x MAX_BOXES: row = box, two texels per sample: (x.rgb, usable) and (y.rgb).
// A pair is "usable" when both sides are flat along the edge normal. Tex0 = frame, Source = frame size.
float4 Calibrate(VSOut i) : SV_Target
{
    int px = (int)i.pos.x;
    int b = (int)i.pos.y;
    int s = px >> 1;
    bool wantY = (px & 1) != 0;
    if (b >= BoxCount) return 0;

    float4 box = Boxes[b];
    float2 size = Source.xy;
    int side = s / 256;
    float t = ((s % 256) + 0.5) / 256.0;
    float2 e, nIn;
    if (side == 0)      { e = box.xy + float2(box.z * t, 0);     nIn = float2(0, 1); }
    else if (side == 1) { e = box.xy + float2(box.z * t, box.w); nIn = float2(0, -1); }
    else if (side == 2) { e = box.xy + float2(0, box.w * t);     nIn = float2(1, 0); }
    else                { e = box.xy + float2(box.z, box.w * t); nIn = float2(-1, 0); }

    float2 ep = e * size;
    // Outside: 3 and 7 px out. Inside: 5 and 9 px in (past a thin outline).
    float2 o1 = ep - nIn * 3.0, o2 = ep - nIn * 7.0, i1 = ep + nIn * 5.0, i2 = ep + nIn * 9.0;
    if (any(o2 < 0) || any(o2 >= size)) return 0; // the box touches the frame edge here

    float3 x = Tex0.Load(int3(o1, 0)).rgb, x2 = Tex0.Load(int3(o2, 0)).rgb;
    float3 y = Tex0.Load(int3(i1, 0)).rgb, y2 = Tex0.Load(int3(i2, 0)).rgb;

    // The "outside" sample may itself be under another boxed panel (bars right below a top bar).
    // Then it isn't the clean game: un-blend it with that box's own measurement first, or skip the
    // pair while that box is still being measured.
    float2 uo1 = o1 / size, uo2 = o2 / size;
    int ob1 = BoxAt(uo1), ob2 = BoxAt(uo2);
    if ((ob1 >= 0 && ob1 != b) || (ob2 >= 0 && ob2 != b))
    {
        if (ob1 >= 0 && ob1 != b)
        {
            int si = SectionAt(ob1, uo1);
            if (SectRange[si].w < 0.1) return 0;
            if (SectRange[si].w > 0.5 && !UnblendSample(x, si)) return 0;
        }
        if (ob2 >= 0 && ob2 != b)
        {
            int si = SectionAt(ob2, uo2);
            if (SectRange[si].w < 0.1) return 0;
            if (SectRange[si].w > 0.5 && !UnblendSample(x2, si)) return 0;
        }
    }
    float3 dx = abs(x - x2), dy = abs(y - y2);
    bool flat = max(dx.r, max(dx.g, dx.b)) <= 0.035 && max(dy.r, max(dy.g, dy.b)) <= 0.035;
    return wantY ? float4(y, 0) : float4(x, flat ? 1.0 : 0.0);
}

// ---------------------------------------------------------------------------------------------
// Recovers the scene inside boxes and flags pixels the panel model can't explain.
// Tex0 = frame (full res), Tex1 = mean, Tex2 = mean of squares (half res).
// mask: r = solid (any test), g = this frame out of range, b = long-term mean out of range,
// a = still while the scene moves (the separate tests are for the debug view).
struct UnblendOut { float4 color : SV_Target0; float4 mask : SV_Target1; };

UnblendOut Unblend(VSOut i)
{
    float3 c = Tex0.Load(int3(i.pos.xy, 0)).rgb;
    UnblendOut o;
    o.color = float4(c, 1);
    o.mask = 0;

    int b = BoxAt(i.uv);
    if (b < 0) return o;
    int idx = SectionAt(b, i.uv);
    float4 range = SectRange[idx];
    if (range.w < 0.5) return o; // still measuring, or no see-through panel here: leave it as is

    bool lin = range.z > 0.5; // the game blends this UI in linear light
    float3 g = SectGain[idx].rgb;
    float3 off = SectOffset[idx].rgb;
    float3 scene = ((lin ? SrgbToLin(c) : c) - off) / g;

    // 8-bit capture noise is amplified by 1/gain, so allow a little slack before calling it solid.
    float gmin = min(g.r, min(g.g, g.b));
    float tol = 0.035 + 0.012 / gmin;
    bool frameOut = any(scene < -tol) || any(scene > 1.0 + tol);

    // The long-term mean catches solid UI whose colour happens to be in range. Text is static, so
    // only trust it where the pixel looks like its mean right now: a bar that just changed colour
    // isn't text, its mean simply hasn't caught up yet.
    float3 mu = Tex1.SampleLevel(LinearClamp, i.uv, 0).rgb;
    float3 meanScene = ((lin ? SrgbToLin(mu) : mu) - off) / g;
    float3 dm = abs(c - mu);
    bool steady = max(dm.r, max(dm.g, dm.b)) < 0.06;
    bool meanOut = steady && (any(meanScene < -tol) || any(meanScene > 1.0 + tol));

    o.color = float4(lin ? LinToSrgb(scene) : saturate(scene), 1);
    o.mask = float4((frameOut || meanOut) ? 1.0 : 0.0, frameOut, meanOut, 0);
    return o;
}

// Tex0 = raw mask, Tex1 = previous stable mask. Grows the mask by 3 px (covers anti-aliased text
// edges, which are too faint to detect themselves) and smooths it over time so it doesn't flicker.
float MaskStable(VSOut i) : SV_Target
{
    int2 p = int2(i.pos.xy);
    float m = 0;
    [unroll] for (int y = -3; y <= 3; ++y)
        [unroll] for (int x = -3; x <= 3; ++x)
            if (x * x + y * y <= 10)
                m = max(m, LoadClamped(Tex0, p + int2(x, y), Source.xy).r);
    float prev = Tex1.Load(int3(p, 0)).r;
    return lerp(prev, m, 0.35);
}

bool IsSolid(float m) { return m > 0.4; }

// ---------------------------------------------------------------------------------------------
// Push-pull fill: average the valid (non-solid) pixels down a pyramid, then fill holes on the way
// back up from the coarser level. Levels store colour premultiplied by validity.

// Tex0 = recovered colour (full), Tex1 = stable mask (full); Source = full size.
float4 PullDown0(VSOut i) : SV_Target
{
    int2 p = int2(i.pos.xy) * 2;
    float4 acc = 0;
    [unroll] for (int y = 0; y < 2; ++y)
        [unroll] for (int x = 0; x < 2; ++x)
        {
            float3 c = LoadClamped(Tex0, p + int2(x, y), Source.xy).rgb;
            float v = IsSolid(LoadClamped(Tex1, p + int2(x, y), Source.xy).r) ? 0.0 : 1.0;
            acc += float4(c * v, v);
        }
    return acc / 4;
}

// Tex0 = finer premultiplied level; Source = its size.
float4 PullDown(VSOut i) : SV_Target
{
    int2 p = int2(i.pos.xy) * 2;
    float4 acc = 0;
    [unroll] for (int y = 0; y < 2; ++y)
        [unroll] for (int x = 0; x < 2; ++x)
            acc += LoadClamped(Tex0, p + int2(x, y), Source.xy);
    return acc / 4;
}

// Coarsest level: un-premultiply. Tex0 = premultiplied level.
float4 PushTop(VSOut i) : SV_Target
{
    float4 v = Tex0.Load(int3(i.pos.xy, 0));
    return float4(v.a > 1e-5 ? v.rgb / v.a : 0, 1);
}

// Tex0 = this level (premultiplied), Tex1 = coarser level, already filled.
float4 PushUp(VSOut i) : SV_Target
{
    float4 fine = Tex0.Load(int3(i.pos.xy, 0));
    float3 coarse = Tex1.SampleLevel(LinearClamp, i.uv, 0).rgb;
    return float4(fine.rgb + (1.0 - fine.a) * coarse, 1);
}

// ---------------------------------------------------------------------------------------------
// Motion compensation for the AI fill. The AI result is a full picture of the scene around the
// text as it was when the worker started (alpha 1 = real pixels it was given, 0.5 = pixels it
// invented). By the time it arrives the camera may have moved, so find, per box, the shift that
// best lines that old picture up with the scene now, and sample it shifted.

#define SHIFT_R 40
#define SHIFT_N (2 * SHIFT_R + 1)

// Target: SHIFT_N x (SHIFT_N * MAX_BOXES). Pixel = one candidate shift for one box; value = mean
// colour difference over a grid of real (not text) pixels. Tex0 = recovered colour, Tex1 = stable
// mask, Tex2 = AI fill. Source = frame size.
float ShiftCost(VSOut i) : SV_Target
{
    int2 px = int2(i.pos.xy);
    int b = px.y / SHIFT_N;
    if (b >= BoxCount) return 1e9;
    int2 s = int2(px.x, px.y % SHIFT_N) - SHIFT_R;

    float4 box = Boxes[b] * Source.xyxy; // pixels
    float cost = 0, count = 0;
    [loop] for (int gy = 0; gy < 10; ++gy)
    {
        [loop] for (int gx = 0; gx < 24; ++gx)
        {
            int2 q = int2(box.xy + (float2(gx, gy) + 0.5) / float2(24, 10) * box.zw);
            if (Tex1.Load(int3(q, 0)).r > 0.3) continue;            // text now: no real pixel
            float4 n = LoadClamped(Tex2, q - s, Source.xy);
            if (n.a < 0.9) continue;                                // invented by the AI, or none
            float3 d = abs(n.rgb - Tex0.Load(int3(q, 0)).rgb);
            cost += d.r + d.g + d.b;
            count += 1;
        }
    }
    return count >= 24 ? cost / (3 * count) : 1e9;
}

// Target: MAX_BOXES x 1 = (shift x, shift y, cost, 1). Tex0 = ShiftCost result.
float4 ShiftPick(VSOut i) : SV_Target
{
    int b = (int)i.pos.x;
    float best = 1e9;
    int2 bestS = 0;
    [loop] for (int y = 0; y < SHIFT_N; ++y)
        [loop] for (int x = 0; x < SHIFT_N; ++x)
        {
            int2 s = int2(x, y) - SHIFT_R;
            // A tiny preference for small shifts, so a still scene doesn't wander on ties.
            float c = Tex0.Load(int3(x, b * SHIFT_N + y, 0)).r + 0.0004 * length(float2(s));
            if (c < best) { best = c; bestS = s; }
        }
    return float4(bestS, best, 1);
}

// ---------------------------------------------------------------------------------------------
// Tex0 = recovered colour, Tex1 = stable mask, Tex2 = push-pull fill (half res),
// Tex3 = AI fill (a: 1 = real pixel, 0.5 = invented, 0 = none; unbound reads as 0),
// Tex4 = raw mask, Tex5 = per-box AI shift, Tex6 = the captured frame (for "keep the text").
float4 Composite(VSOut i) : SV_Target
{
    int2 p = int2(i.pos.xy);
    float3 c = Tex0.Load(int3(p, 0)).rgb;
    float m = Tex1.Load(int3(p, 0)).r;
    float3 fill = Tex2.SampleLevel(LinearClamp, i.uv, 0).rgb;

    // AI fill: computed a few frames ago on a worker thread, shifted by the motion since (ShiftPick).
    // Its result also contains the scene around the text as it was then, so check that, shifted,
    // it still matches the scene now; if not (the camera turned, zoomed...), use the instant fill.
    int b = BoxAt(i.uv);
    float4 sh = b >= 0 ? Tex5.Load(int3(b, 0, 0)) : float4(0, 0, 1e9, 0);
    int2 shift = int2(sh.xy);
    float4 neural = LoadClamped(Tex3, p - shift, Target.xy);
    if (m > 0.3 && neural.a > 0.25)
    {
        // sh.z = mean colour difference between the shifted AI picture and the scene now, over the
        // whole box (real pixels only). Small: it still fits. Large: the view changed too much.
        float fresh = 1.0 - smoothstep(0.05, 0.14, sh.z);
        fill = lerp(fill, neural.rgb, fresh);
    }

    float w = smoothstep(0.3, 0.55, m);
    float3 o = lerp(c, fill, w);
    // "Keep the text": solid UI (this frame's raw detection, not the grown mask) is shown exactly as
    // the game drew it (Tex6 = captured frame); only the see-through background is removed.
    if (b >= 0 && BoxInfo[b].z > 0)
    {
        float solid = Tex4.Load(int3(p, 0)).r;
        o = solid > 0.5 ? Tex6.Load(int3(p, 0)).rgb : c;
        w = solid;
    }
    // Recolour: a new panel over the recovered scene, only where a see-through panel was measured
    // (never over gaps or parts left alone), and under the kept text.
    if (b >= 0 && BoxTint[b].a > 0 && SectRange[SectionAt(b, i.uv)].w > 0.5)
    {
        bool keptText = BoxInfo[b].z > 0 && Tex4.Load(int3(p, 0)).r > 0.5;
        if (!keptText) o = lerp(o, BoxTint[b].rgb, BoxTint[b].a);
    }
    if (ShowMask == 1) o = lerp(o, float3(1, 0.1, 0.1), 0.65 * w);
    if (ShowMask == 3) // debug: the shifted AI layer (magenta = none), invented pixels brightened
        o = neural.a > 0.25 ? neural.rgb * (neural.a < 0.9 ? 1.3 : 1.0) : float3(1, 0, 1);
    if (ShowMask == 2) // debug: red = this frame out of range, green = mean out of range, blue = still
    {
        float4 raw = Tex4.Load(int3(p, 0));
        o = lerp(c * 0.35, raw.gba, any(raw.gba > 0.5) ? 1.0 : 0.0);
    }
    return float4(o, 1);
}

float4 Thumb(VSOut i) : SV_Target
{
    return float4(Tex0.SampleLevel(LinearClamp, i.uv, 0).rgb, 1);
}
