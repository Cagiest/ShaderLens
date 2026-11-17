#include "UiRemover.h"
#include "Log.h"
#include "Util.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>

namespace fs = std::filesystem;

namespace lens {

namespace {

const char* kVS = R"(
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut main(uint id : SV_VertexID) {
    VSOut o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
})";

constexpr int kMax = UiRemover::kMaxBoxes;
constexpr int kSamples = 1024;          // edge samples per box per measurement (256 per side)
constexpr int kCalibW = 2 * kSamples;   // two texels per sample
constexpr int kMaxSec = UiRemover::kMaxSections;
constexpr size_t kSecPairCap = 2048;    // edge pairs kept per section (a few seconds)

// sRGB <-> linear. Captured values are 8-bit, so the forward direction is a table.
float g_toLin[256];
bool g_tablesReady = false;
void InitTables() {
    if (g_tablesReady) return;
    for (int i = 0; i < 256; ++i) {
        float c = i / 255.0f;
        g_toLin[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }
    g_tablesReady = true;
}
inline float ToLin(float c) { return g_toLin[std::clamp((int)std::lround(c * 255.0f), 0, 255)]; }
inline float ToSrgb(float c) {
    c = std::clamp(c, 0.0f, 1.0f);
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}
constexpr int kShiftN = 81;             // candidate shifts per axis (+-40 px), see ShiftCost

struct UiCB {
    float boxes[kMax][4];
    int boxInfo[kMax][4];                  // sections, axis, keep text, first section index
    float boxTint[kMax][4];                // recolour: rgb, opacity (0 = off)
    float sectRange[kMax * kMaxSec][4];    // start, end, linear blend, ready
    float sectGain[kMax * kMaxSec][4];
    float sectOffset[kMax * kMaxSec][4];
    float target[4];
    float source[4];
    int boxCount;
    float blend;
    int showMask;
    float pad;
};
static_assert(sizeof(UiCB) % 16 == 0);

// The measured box rectangles at the time a calibration readback was queued, so a box the user
// moved or deleted meanwhile doesn't receive a stale measurement.
struct PendingRects {
    int count = 0;
    float r[kMax][4] = {};
    int sections[kMax] = {};
};
PendingRects g_pending[2];

} // namespace

bool UiRemover::Init(ID3D11Device* device) {
    m_device = device;
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    device->CreateSamplerState(&sd, &m_linear);

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(UiCB);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    device->CreateBuffer(&bd, nullptr, &m_cb);

    m_ok = CompileShaders();
    if (!m_ok) Log(L"Remove UI unavailable: %s", m_error.c_str());
    return m_ok;
}

bool UiRemover::CompileShaders() {
    ComPtr<ID3DBlob> vs, errors;
    if (FAILED(D3DCompile(kVS, strlen(kVS), nullptr, nullptr, nullptr, "main", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3,
                          0, &vs, &errors)))
        return false;
    m_device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &m_vs);

    fs::path file = DataDir() / L"shaders" / L"ui-remove.hlsl";
    auto compile = [&](const char* entry, ComPtr<ID3D11PixelShader>& ps) {
        ComPtr<ID3DBlob> code, err;
        HRESULT hr = D3DCompileFromFile(file.c_str(), nullptr, nullptr, entry, "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                                        &code, &err);
        if (FAILED(hr)) {
            m_error = L"ui-remove.hlsl (" + FromUtf8(entry) + L"): " +
                      (err ? FromUtf8((const char*)err->GetBufferPointer()) : L"file not found");
            return false;
        }
        return SUCCEEDED(m_device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &ps));
    };
    return compile("Stats", m_psStats) && compile("Calibrate", m_psCalibrate) && compile("Unblend", m_psUnblend) &&
           compile("MaskStable", m_psMask) && compile("PullDown0", m_psDown0) && compile("PullDown", m_psDown) &&
           compile("PushTop", m_psTop) && compile("PushUp", m_psUp) && compile("Composite", m_psComposite) &&
           compile("Thumb", m_psThumb) && compile("ShiftCost", m_psShiftCost) && compile("ShiftPick", m_psShiftPick);
}

void UiRemover::Release() {
    for (auto* t : {&m_mean[0], &m_mean[1], &m_msq[0], &m_msq[1], &m_calib, &m_color, &m_rawMask, &m_mask[0],
                    &m_mask[1], &m_out, &m_thumb, &m_shiftCost, &m_shift})
        *t = {};
    m_pull.clear();
    m_fill.clear();
    m_calibStaging[0].Reset();
    m_calibStaging[1].Reset();
    m_meanStaging.Reset();
    m_w = m_h = 0;
}

void UiRemover::SetSettings(const UiRemoveSettings& s) {
    m_settings = s;
    if (m_settings.boxes.size() > kMax) m_settings.boxes.resize(kMax);
    for (auto& box : m_settings.boxes) {
        if (box.sections.empty()) box.sections.push_back(UiSection{});
        if ((int)box.sections.size() > kMaxSec) box.sections.resize(kMaxSec);
        UpdateSummary(box);
    }
    for (auto& m : m_motion) m = 0;
    for (auto& n : m_samples) n = 0;
    for (int b = 0; b < kMax; ++b) {
        m_secPairs[b].clear();
        m_secNext[b].clear();
        m_noPanel[b] = false;
    }
}

void UiRemover::UpdateSummary(UiBox& box) {
    int n = 0;
    float g[3] = {}, o[3] = {};
    for (const UiSection& sec : box.sections)
        if (sec.state == 1) {
            ++n;
            for (int k = 0; k < 3; ++k) {
                g[k] += sec.gain[k];
                o[k] += sec.offset[k];
            }
        }
    box.calibrated = n > 0;
    for (int k = 0; k < 3; ++k) {
        box.gain[k] = n ? g[k] / n : 1.0f;
        box.offset[k] = n ? o[k] / n : 0.0f;
    }
}

bool UiRemover::MakeTarget(Target& t, UINT w, UINT h, DXGI_FORMAT format) {
    t = {};
    D3D11_TEXTURE2D_DESC td{};
    td.Width = std::max(1u, w);
    td.Height = std::max(1u, h);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = format;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &t.tex))) return false;
    m_device->CreateRenderTargetView(t.tex.Get(), nullptr, &t.rtv);
    m_device->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv);
    t.w = td.Width;
    t.h = td.Height;
    return true;
}

void UiRemover::Clear(ID3D11DeviceContext* ctx, Target& t) {
    const float zero[4] = {};
    if (t.rtv) ctx->ClearRenderTargetView(t.rtv.Get(), zero);
}

bool UiRemover::EnsureTargets(UINT w, UINT h) {
    if (m_out.tex && m_w == w && m_h == h) return true;
    UINT sw = (w + 1) / 2, sh = (h + 1) / 2;
    bool ok = MakeTarget(m_mean[0], sw, sh, DXGI_FORMAT_R32G32B32A32_FLOAT) &&
              MakeTarget(m_mean[1], sw, sh, DXGI_FORMAT_R32G32B32A32_FLOAT) &&
              MakeTarget(m_msq[0], sw, sh, DXGI_FORMAT_R32G32B32A32_FLOAT) &&
              MakeTarget(m_msq[1], sw, sh, DXGI_FORMAT_R32G32B32A32_FLOAT) &&
              MakeTarget(m_calib, kCalibW, kMax, DXGI_FORMAT_R32G32B32A32_FLOAT) &&
              MakeTarget(m_color, w, h, DXGI_FORMAT_R8G8B8A8_UNORM) &&
              MakeTarget(m_rawMask, w, h, DXGI_FORMAT_R8G8B8A8_UNORM) &&
              MakeTarget(m_mask[0], w, h, DXGI_FORMAT_R16_FLOAT) &&
              MakeTarget(m_mask[1], w, h, DXGI_FORMAT_R16_FLOAT) &&
              MakeTarget(m_out, w, h, DXGI_FORMAT_R8G8B8A8_UNORM) &&
              MakeTarget(m_shiftCost, kShiftN, kShiftN * kMax, DXGI_FORMAT_R32_FLOAT) &&
              MakeTarget(m_shift, kMax, 1, DXGI_FORMAT_R32G32B32A32_FLOAT);
    if (!ok) return false;

    m_pull.clear();
    m_fill.clear();
    UINT lw = sw, lh = sh;
    for (int l = 0; l < 14; ++l) {
        Target p, f;
        if (!MakeTarget(p, lw, lh, DXGI_FORMAT_R16G16B16A16_FLOAT) || !MakeTarget(f, lw, lh, DXGI_FORMAT_R16G16B16A16_FLOAT))
            return false;
        m_pull.push_back(std::move(p));
        m_fill.push_back(std::move(f));
        if (lw <= 2 && lh <= 2) break;
        lw = std::max(1u, (lw + 1) / 2);
        lh = std::max(1u, (lh + 1) / 2);
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = kCalibW;
    td.Height = kMax;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (auto& s : m_calibStaging)
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &s))) return false;
    m_calibPending[0] = m_calibPending[1] = false;
    m_meanStaging.Reset();

    ComPtr<ID3D11DeviceContext> ctx;
    m_device->GetImmediateContext(&ctx);
    for (auto* t : {&m_mean[0], &m_mean[1], &m_msq[0], &m_msq[1], &m_mask[0], &m_mask[1], &m_shift}) Clear(ctx.Get(), *t);

    m_w = w;
    m_h = h;
    m_sw = sw;
    m_sh = sh;
    m_framesSeen = 0;
    m_sinceCalib = 0;
    Log(L"Remove UI: working at %ux%u", w, h);
    return true;
}

void UiRemover::Upload(ID3D11DeviceContext* ctx, UINT targetW, UINT targetH, UINT srcW, UINT srcH, float blend) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(m_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    auto* c = static_cast<UiCB*>(m.pData);
    *c = {};
    int n = (int)std::min<size_t>(m_settings.boxes.size(), kMax);
    for (int b = 0; b < n; ++b) {
        const UiBox& box = m_settings.boxes[b];
        c->boxes[b][0] = box.x;
        c->boxes[b][1] = box.y;
        c->boxes[b][2] = box.w;
        c->boxes[b][3] = box.h;
        int ns = std::clamp((int)box.sections.size(), 1, kMaxSec);
        c->boxInfo[b][0] = ns;
        c->boxInfo[b][1] = box.axis;
        c->boxInfo[b][2] = box.keepText ? 1 : 0;
        c->boxInfo[b][3] = b * kMaxSec;
        if (box.recolour) {
            for (int ch = 0; ch < 3; ++ch) c->boxTint[b][ch] = std::clamp(box.recolourColor[ch], 0.0f, 1.0f);
            c->boxTint[b][3] = std::clamp(box.recolourOpacity, 0.0f, 1.0f);
        }
        float strength = std::clamp(box.strength, 0.3f, 1.3f);
        for (int k = 0; k < ns; ++k) {
            int idx = b * kMaxSec + k;
            UiSection sec = k < (int)box.sections.size() ? box.sections[k] : UiSection{};
            c->sectRange[idx][0] = sec.start;
            c->sectRange[idx][1] = sec.end;
            for (int ch = 0; ch < 3; ++ch) c->sectGain[idx][ch] = 1;
            if (box.manual) {
                float a = std::clamp(box.opacity, 0.0f, 0.97f);
                for (int ch = 0; ch < 3; ++ch) {
                    c->sectGain[idx][ch] = 1.0f - a;
                    c->sectOffset[idx][ch] = a * box.color[ch];
                }
                c->sectRange[idx][3] = 1;
            } else if (sec.state == 1) {
                for (int ch = 0; ch < 3; ++ch) {
                    // Strength scales the measured opacity (and with it the panel colour's share).
                    float a = (1.0f - sec.gain[ch]) * strength;
                    c->sectGain[idx][ch] = std::max(1.0f - a, 0.03f);
                    c->sectOffset[idx][ch] = sec.offset[ch] * strength;
                }
                c->sectRange[idx][2] = sec.linear ? 1.0f : 0.0f;
                c->sectRange[idx][3] = 1;
            } else if (sec.state == 2) {
                c->sectRange[idx][3] = 0.25f; // decided: no panel here, the pixels are the game as-is
            }
        }
    }
    c->target[0] = (float)targetW;
    c->target[1] = (float)targetH;
    c->target[2] = 1.0f / targetW;
    c->target[3] = 1.0f / targetH;
    c->source[0] = (float)srcW;
    c->source[1] = (float)srcH;
    c->source[2] = 1.0f / srcW;
    c->source[3] = 1.0f / srcH;
    c->boxCount = n;
    c->blend = blend;
    c->showMask = debugView ? debugView : showMask ? 1 : 0;
    ctx->Unmap(m_cb.Get(), 0);
}

void UiRemover::Draw(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps,
                     std::initializer_list<ID3D11ShaderResourceView*> srvs,
                     std::initializer_list<ID3D11RenderTargetView*> rtvs, UINT w, UINT h) {
    ID3D11ShaderResourceView* nulls[7] = {};
    ctx->PSSetShaderResources(0, 7, nulls);
    ctx->OMSetRenderTargets((UINT)rtvs.size(), rtvs.begin(), nullptr);
    ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    ctx->RSSetState(nullptr);
    D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(m_vs.Get(), nullptr, 0);
    ctx->PSSetShader(ps, nullptr, 0);
    ID3D11SamplerState* s = m_linear.Get();
    ctx->PSSetSamplers(0, 1, &s);
    ID3D11Buffer* cb = m_cb.Get();
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetShaderResources(0, (UINT)srvs.size(), srvs.begin());
    ctx->Draw(3, 0);
    ctx->PSSetShaderResources(0, 7, nulls);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
}

void UiRemover::ReadCalibration(ID3D11DeviceContext* ctx) {
    InitTables();
    for (int slot = 0; slot < 2; ++slot) {
        if (!m_calibPending[slot]) continue;
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ctx->Map(m_calibStaging[slot].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) continue;
        const PendingRects& pr = g_pending[slot];
        bool fitNow = ++m_fitTick % 4 == 0; // fitting is the costly part; pairs are collected every time
        int n = std::min<int>(pr.count, (int)m_settings.boxes.size());
        for (int b = 0; b < n; ++b) {
            UiBox& box = m_settings.boxes[b];
            int ns = std::max(1, (int)box.sections.size());
            if (box.x != pr.r[b][0] || box.y != pr.r[b][1] || box.w != pr.r[b][2] || box.h != pr.r[b][3] ||
                ns != pr.sections[b]) {
                m_secPairs[b].clear(); // the box moved or was re-cut: old pairs describe somewhere else
                m_secNext[b].clear();
                continue;
            }
            if ((int)m_secPairs[b].size() != ns) {
                m_secPairs[b].assign(ns, {});
                m_secNext[b].assign(ns, 0);
            }
            const float* row = reinterpret_cast<const float*>(static_cast<const char*>(m.pData) + (size_t)b * m.RowPitch);
            int added = 0;
            size_t total = 0;
            auto& last = m_lastPair[b];
            if (last.size() != (size_t)kSamples) last.assign(kSamples, {-1, -1, -1, -1, -1, -1});
            for (int i = 0; i < kSamples; ++i) {
                const float* xs = row + (size_t)(2 * i) * 4;
                const float* ys = row + (size_t)(2 * i + 1) * 4;
                if (xs[3] < 0.5f) continue;
                ++added;
                // Keep a pair only when the picture at this spot changed since the last one kept.
                // While the camera stands still the same few pairs would pile up, and a handful of
                // repeated coincidences (a world edge right at the panel's edge) fits a false line.
                auto& lp = last[i];
                float outChange = 0, inChange = 0;
                for (int ch = 0; ch < 3; ++ch) {
                    outChange = std::max(outChange, std::fabs(xs[ch] - lp[ch]));
                    inChange = std::max(inChange, std::fabs(ys[ch] - lp[3 + ch]));
                }
                if (std::max(outChange, inChange) < 0.03f) continue;
                bool firstHere = lp[0] < 0;
                lp = {xs[0], xs[1], xs[2], ys[0], ys[1], ys[2]};
                // The world outside changed a lot but the inside didn't move at all: the inside
                // sample is on text or an icon (opaque), not on the see-through panel.
                if (!firstHere && outChange > 0.08f && inChange < 0.008f) continue;
                // Which section this edge sample belongs to: its position along the long axis.
                int side = i / 256;
                float t = ((i % 256) + 0.5f) / 256.0f;
                float u = box.axis == 0 ? (side <= 1 ? t : side == 2 ? 0.0f : 0.9999f)
                                        : (side >= 2 ? t : side == 0 ? 0.0f : 0.9999f);
                int sec = 0;
                for (int k = 1; k < ns; ++k)
                    if (u >= box.sections[k].start) sec = k;
                Pair pair{{xs[0], xs[1], xs[2]}, {ys[0], ys[1], ys[2]}};
                auto& v = m_secPairs[b][sec];
                if (v.size() < kSecPairCap) v.push_back(pair);
                else v[m_secNext[b][sec]] = pair;
                m_secNext[b][sec] = (m_secNext[b][sec] + 1) % kSecPairCap;
            }
            for (auto& v : m_secPairs[b]) total += v.size();
            m_motion[b] = (float)added;
            m_samples[b] = (float)total;
            // Wait for ~2 s of frames: a single frame can be fooled by straight world edges that
            // happen to line up with the panel.
            if (box.manual || m_framesSeen < 120 || !fitNow) continue;

            bool anyPanel = false, allDecided = true;
            for (int k = 0; k < ns; ++k) {
                UiSection& sec = box.sections[k];
                const auto& pairs = m_secPairs[b][k];
                if (pairs.size() < 300) {
                    allDecided &= sec.state != 0;
                    anyPanel |= sec.state == 1;
                    continue;
                }
                // Try both ways a game can blend UI (on the screen values, or in linear light) and
                // keep the one more edge samples agree with. Plain blending wins near-ties.
                float g[3], o[3], gl[3], ol[3];
                int inG = 0, inL = 0;
                Fit fg = FitBlend(pairs, false, g, o, inG);
                Fit fl = FitBlend(pairs, true, gl, ol, inL);
                int agreeG = fg == Fit::Ok ? CountAgreeing(pairs, false, g, o) : -1;
                int agreeL = fl == Fit::Ok ? CountAgreeing(pairs, true, gl, ol) : -1;
                const int needed = (int)(pairs.size() / 2); // at least half of the samples
                if (agreeG < needed) agreeG = -1;
                if (agreeL < needed) agreeL = -1;
                // Plain blending unless linear is clearly better; once chosen, keep the model
                // unless the other one wins by a margin (no flip-flopping between the two).
                bool lin;
                if (sec.state == 1 && sec.linear) lin = !(agreeG > agreeL + agreeL / 8 + 5);
                else lin = agreeL > agreeG + agreeG / 8 + 5;
                if (agreeG < 0 && agreeL < 0) {
                    // Only while still measuring: one muddled reading (the camera stood still in front
                    // of something flat) mustn't throw away a panel that was measured fine.
                    if (fg == Fit::NoPanel && sec.state == 0) {
                        sec.state = 2; // nothing see-through here (a gap between bars): leave it alone
                        m_newlyCalibrated = true;
                    }
                    allDecided &= sec.state != 0;
                    anyPanel |= sec.state == 1;
                    continue;
                }
                const float* G = lin ? gl : g;
                const float* O = lin ? ol : o;
                if (sec.state != 1 || sec.linear != lin) {
                    for (int ch = 0; ch < 3; ++ch) {
                        sec.gain[ch] = G[ch];
                        sec.offset[ch] = O[ch];
                    }
                    if (sec.state != 1) m_newlyCalibrated = true;
                    sec.state = 1;
                    sec.linear = lin;
                    Log(L"Remove UI: box %d section %d measured: opacity %.1f%%, offset %.3f %.3f %.3f%s (%d of %zu agree)",
                        b, k, (1.0f - G[0]) * 100.0f, O[0], O[1], O[2], lin ? L", linear blend" : L"",
                        lin ? agreeL : agreeG, pairs.size());
                } else {
                    for (int ch = 0; ch < 3; ++ch) { // follow slow changes (a bar changing colour)
                        sec.gain[ch] += 0.3f * (G[ch] - sec.gain[ch]);
                        sec.offset[ch] += 0.3f * (O[ch] - sec.offset[ch]);
                    }
                }
                anyPanel = true;
            }
            MergeAlike(b, box);
            m_noPanel[b] = allDecided && !anyPanel;
            UpdateSummary(box);
        }
        ctx->Unmap(m_calibStaging[slot].Get(), 0);
        m_calibPending[slot] = false;
    }
}

ID3D11ShaderResourceView* UiRemover::Process(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* input, UINT w, UINT h,
                                             unsigned long long seq) {
    // Statistics keep running while enabled even with no boxes yet, so the first box can snap.
    if (!m_ok || !m_settings.enabled || !w || !h) return input;
    if (!EnsureTargets(w, h)) {
        m_error = L"could not create textures";
        return input;
    }

    bool newFrame = seq != m_lastSeq;
    m_lastSeq = seq;

    if (newFrame) {
        // 1. Running statistics (exact average for the first frames, then ~4 s of memory at 160 fps).
        float blend = std::max(1.0f / (m_framesSeen + 1.0f), 1.0f / 600.0f);
        int prev = m_statCur, next = m_statCur ^ 1;
        Upload(ctx, m_sw, m_sh, w, h, blend);
        Draw(ctx, m_psStats.Get(), {input, m_mean[prev].srv.Get(), m_msq[prev].srv.Get()},
             {m_mean[next].rtv.Get(), m_msq[next].rtv.Get()}, m_sw, m_sh);
        m_statCur = next;
        ++m_framesSeen;

        // Long boxes (rows of bars) are cut at the bars' edges once ~3 s of statistics exist.
        if (m_framesSeen >= 180)
            for (int b = 0; b < (int)m_settings.boxes.size(); ++b) {
                UiBox& box = m_settings.boxes[b];
                if (!box.segmented && !box.manual && Segment(ctx, box)) {
                    m_secPairs[b].clear();
                    m_secNext[b].clear();
                    m_newlyCalibrated = true;
                }
            }

        // 2. Measure the boxes every few frames; results come back a frame or two later.
        ReadCalibration(ctx);
        if (++m_sinceCalib >= 6) {
            m_sinceCalib = 0;
            int slot = m_calibRing;
            if (!m_calibPending[slot]) {
                Upload(ctx, kCalibW, kMax, w, h, 0);
                Draw(ctx, m_psCalibrate.Get(), {input}, {m_calib.rtv.Get()}, kCalibW, kMax);
                ctx->CopyResource(m_calibStaging[slot].Get(), m_calib.tex.Get());
                PendingRects& pr = g_pending[slot];
                pr.count = (int)std::min<size_t>(m_settings.boxes.size(), kMax);
                for (int b = 0; b < pr.count; ++b) {
                    const UiBox& box = m_settings.boxes[b];
                    pr.r[b][0] = box.x;
                    pr.r[b][1] = box.y;
                    pr.r[b][2] = box.w;
                    pr.r[b][3] = box.h;
                    pr.sections[b] = std::max(1, (int)box.sections.size());
                }
                m_calibPending[slot] = true;
                m_calibRing ^= 1;
            }
        }
    }

    if (m_settings.boxes.empty()) return input; // just collecting statistics for now

    // 3. Un-blend and flag solid UI.
    Upload(ctx, w, h, w, h, 0);
    Draw(ctx, m_psUnblend.Get(), {input, m_mean[m_statCur].srv.Get(), m_msq[m_statCur].srv.Get()},
         {m_color.rtv.Get(), m_rawMask.rtv.Get()}, w, h);

    // 4. Stable mask.
    int mprev = m_maskCur, mnext = m_maskCur ^ 1;
    Draw(ctx, m_psMask.Get(), {m_rawMask.srv.Get(), m_mask[mprev].srv.Get()}, {m_mask[mnext].rtv.Get()}, w, h);
    m_maskCur = mnext;

    // 5. Push-pull fill pyramid.
    Upload(ctx, m_pull[0].w, m_pull[0].h, w, h, 0);
    Draw(ctx, m_psDown0.Get(), {m_color.srv.Get(), m_mask[m_maskCur].srv.Get()}, {m_pull[0].rtv.Get()}, m_pull[0].w,
         m_pull[0].h);
    for (size_t l = 1; l < m_pull.size(); ++l) {
        Upload(ctx, m_pull[l].w, m_pull[l].h, m_pull[l - 1].w, m_pull[l - 1].h, 0);
        Draw(ctx, m_psDown.Get(), {m_pull[l - 1].srv.Get()}, {m_pull[l].rtv.Get()}, m_pull[l].w, m_pull[l].h);
    }
    size_t top = m_pull.size() - 1;
    Draw(ctx, m_psTop.Get(), {m_pull[top].srv.Get()}, {m_fill[top].rtv.Get()}, m_fill[top].w, m_fill[top].h);
    for (size_t l = top; l-- > 0;)
        Draw(ctx, m_psUp.Get(), {m_pull[l].srv.Get(), m_fill[l + 1].srv.Get()}, {m_fill[l].rtv.Get()}, m_fill[l].w,
             m_fill[l].h);

    // 6. Line the (older) AI fill up with the scene now.
    if (m_neural) {
        Upload(ctx, kShiftN, kShiftN * kMax, w, h, 0);
        Draw(ctx, m_psShiftCost.Get(), {m_color.srv.Get(), m_mask[m_maskCur].srv.Get(), m_neural},
             {m_shiftCost.rtv.Get()}, kShiftN, kShiftN * kMax);
        Draw(ctx, m_psShiftPick.Get(), {m_shiftCost.srv.Get()}, {m_shift.rtv.Get()}, kMax, 1);
        // Debug (SHADERLENS_AI_DUMP set): log box 0's shift and match cost every ~2 s.
        static ComPtr<ID3D11Texture2D> dbg;
        static ULONGLONG lastDbg = 0;
        if (GetEnvironmentVariableW(L"SHADERLENS_AI_DUMP", nullptr, 0) && GetTickCount64() - lastDbg > 2000) {
            lastDbg = GetTickCount64();
            if (!dbg) {
                D3D11_TEXTURE2D_DESC td{};
                m_shift.tex->GetDesc(&td);
                td.Usage = D3D11_USAGE_STAGING;
                td.BindFlags = 0;
                td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                m_device->CreateTexture2D(&td, nullptr, &dbg);
            }
            ctx->CopyResource(dbg.Get(), m_shift.tex.Get());
            D3D11_MAPPED_SUBRESOURCE mm;
            if (SUCCEEDED(ctx->Map(dbg.Get(), 0, D3D11_MAP_READ, 0, &mm))) {
                const float* f = static_cast<const float*>(mm.pData);
                Log(L"AI shift box0: (%.0f, %.0f) cost %.4f", f[0], f[1], f[2]);
                ctx->Unmap(dbg.Get(), 0);
            }
        }
    }

    // 7. Final image.
    Upload(ctx, w, h, w, h, 0);
    Draw(ctx, m_psComposite.Get(),
         {m_color.srv.Get(), m_mask[m_maskCur].srv.Get(), m_fill[0].srv.Get(), m_neural, m_rawMask.srv.Get(),
          m_shift.srv.Get(), input},
         {m_out.rtv.Get()}, w, h);
    return m_out.srv.Get();
}

// Robust fit of  inside = gain * outside + offset  over a section's edge pairs, either on the
// captured values or in linear light. Alpha blending has one opacity for all channels, so the gain
// is shared (found on luminance with RANSAC: the line most pairs agree on wins, pairs where the
// surface didn't continue across the edge are ignored), and the offset (the panel's tint) is per
// channel: the median over the agreeing pairs.
UiRemover::Fit UiRemover::FitBlend(const std::vector<Pair>& pairs, bool linear, float gain[3], float offset[3],
                                   int& inliers) {
    const size_t n = pairs.size();
    if (n < 50) return Fit::None;
    auto conv = [&](float v) { return linear ? ToLin(v) : v; };
    std::vector<float> X(n * 3), Y(n * 3), lx(n), ly(n);
    for (size_t i = 0; i < n; ++i) {
        for (int c = 0; c < 3; ++c) {
            X[i * 3 + c] = conv(pairs[i].x[c]);
            Y[i * 3 + c] = conv(pairs[i].y[c]);
        }
        lx[i] = 0.2126f * X[i * 3] + 0.7152f * X[i * 3 + 1] + 0.0722f * X[i * 3 + 2];
        ly[i] = 0.2126f * Y[i * 3] + 0.7152f * Y[i * 3 + 1] + 0.0722f * Y[i * 3 + 2];
    }
    auto rnd = [&] {
        m_rng ^= m_rng << 13;
        m_rng ^= m_rng >> 17;
        m_rng ^= m_rng << 5;
        return m_rng;
    };
    const float tol = linear ? 0.012f : 0.02f;
    const float minSpread = linear ? 0.03f : 0.08f;
    const size_t subset = std::min<size_t>(n, 1024);
    const size_t stride = std::max<size_t>(1, n / subset);
    float bestG = 0, bestO = 0;
    size_t bestCount = 0;
    for (int it = 0; it < 250; ++it) {
        size_t i = rnd() % n, j = rnd() % n;
        float dx = lx[i] - lx[j];
        if (std::fabs(dx) < minSpread) continue;
        float g = (ly[i] - ly[j]) / dx;
        if (g < 0.03f || g > 1.0f) continue;
        float o = ly[i] - g * lx[i];
        if (o < -0.02f || o > 1.0f) continue;
        size_t count = 0;
        for (size_t k = rnd() % stride; k < n; k += stride) count += std::fabs(ly[k] - (g * lx[k] + o)) < tol;
        if (count > bestCount) { bestCount = count; bestG = g; bestO = o; }
    }
    if (!bestCount) return Fit::None;

    std::vector<size_t> in;
    for (int pass = 0; pass < 2; ++pass) {
        in.clear();
        double sx = 0, sy = 0, sxx = 0, sxy = 0;
        for (size_t k = 0; k < n; ++k)
            if (std::fabs(ly[k] - (bestG * lx[k] + bestO)) < tol) {
                in.push_back(k);
                sx += lx[k]; sy += ly[k]; sxx += (double)lx[k] * lx[k]; sxy += (double)lx[k] * ly[k];
            }
        double m = (double)in.size();
        if (m < 100) return Fit::None;
        double vx = sxx / m - (sx / m) * (sx / m);
        if (vx < (linear ? 0.0005 : 0.002)) return Fit::None; // too little variety to pin the line
        bestG = (float)std::clamp((sxy / m - (sx / m) * (sy / m)) / vx, 0.03, 1.0);
        bestO = (float)(sy / m - bestG * (sx / m));
    }
    if (in.size() < n / 4) return Fit::None; // no clear majority yet
    // Most pairs say "inside == outside": nothing see-through here (a gap, or opaque UI).
    // Below ~8% opacity there is nothing worth removing, and such weak fits are mostly noise.
    if (bestG > 0.92f) return Fit::NoPanel;
    // Above ~85% opacity next to nothing of the game shows through, and un-blending would multiply
    // every error by 7x or more. Such readings are also what a box gets when the strip just outside
    // it is more UI (a row of bars right under a top bar). Either way: leave that part alone.
    if (bestG < 0.15f) return Fit::NoPanel;

    std::vector<float> d(in.size());
    for (int c = 0; c < 3; ++c) {
        for (size_t k = 0; k < in.size(); ++k) d[k] = Y[in[k] * 3 + c] - bestG * X[in[k] * 3 + c];
        std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end());
        gain[c] = bestG;
        offset[c] = std::clamp(d[d.size() / 2], 0.0f, 1.0f);
    }
    inliers = (int)in.size();
    return Fit::Ok;
}

// How many pairs a blend model explains, judged on the captured values (so both models compare fairly).
int UiRemover::CountAgreeing(const std::vector<Pair>& pairs, bool linear, const float gain[3],
                             const float offset[3]) const {
    int count = 0;
    for (const Pair& p : pairs) {
        float worst = 0;
        for (int c = 0; c < 3; ++c) {
            float pred = linear ? ToSrgb(gain[c] * ToLin(p.x[c]) + offset[c]) : gain[c] * p.x[c] + offset[c];
            worst = std::max(worst, std::fabs(p.y[c] - pred));
        }
        count += worst < 0.025f;
    }
    return count;
}

void UiRemover::UpdateThumbnail(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* input, UINT w, UINT h, bool result) {
    if (!m_ok || !w || !h) return;
    UINT tw = 640, th = std::max(1u, (UINT)std::lround(640.0 * h / w));
    if (!m_thumb.tex || m_thumb.w != tw || m_thumb.h != th)
        if (!MakeTarget(m_thumb, tw, th, DXGI_FORMAT_R8G8B8A8_UNORM)) return;
    ID3D11ShaderResourceView* src = (result && m_out.srv && m_w == w && m_h == h) ? m_out.srv.Get() : input;
    Upload(ctx, tw, th, w, h, 0);
    Draw(ctx, m_psThumb.Get(), {src}, {m_thumb.rtv.Get()}, tw, th);
}

bool UiRemover::ReadMeanLuma(ID3D11DeviceContext* ctx, std::vector<float>& lum) {
    if (!m_mean[m_statCur].tex || m_framesSeen < 2) return false;
    if (!m_meanStaging) {
        D3D11_TEXTURE2D_DESC td{};
        m_mean[0].tex->GetDesc(&td);
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_meanStaging))) return false;
    }
    ctx->CopyResource(m_meanStaging.Get(), m_mean[m_statCur].tex.Get());
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(m_meanStaging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    const int W = (int)m_sw, H = (int)m_sh;
    lum.resize((size_t)W * H);
    for (int y = 0; y < H; ++y) {
        const float* row = reinterpret_cast<const float*>(static_cast<const char*>(m.pData) + (size_t)y * m.RowPitch);
        for (int x = 0; x < W; ++x)
            lum[(size_t)y * W + x] = 0.2126f * row[x * 4] + 0.7152f * row[x * 4 + 1] + 0.0722f * row[x * 4 + 2];
    }
    ctx->Unmap(m_meanStaging.Get(), 0);
    return true;
}

// Neighbouring sections that measured the same are one panel that was cut by mistake (a straight
// edge in the world behind it, seen while the camera stood still): join them again, so the panel
// is measured as a whole and nothing changes at the false cut.
void UiRemover::MergeAlike(int b, UiBox& box) {
    // Only measured panels: "no panel" stretches stay apart, so a wrong verdict on one of them can't
    // spread over its neighbours.
    auto alike = [](const UiSection& p, const UiSection& q) {
        if (p.state != 1 || q.state != 1 || p.linear != q.linear) return false;
        for (int ch = 0; ch < 3; ++ch)
            if (std::fabs(p.gain[ch] - q.gain[ch]) > 0.05f || std::fabs(p.offset[ch] - q.offset[ch]) > 0.03f)
                return false;
        return true;
    };
    auto& pairs = m_secPairs[b];
    bool merged = false;
    for (size_t k = 0; k + 1 < box.sections.size();) {
        UiSection& p = box.sections[k];
        const UiSection& q = box.sections[k + 1];
        if (!alike(p, q)) {
            ++k;
            continue;
        }
        if (p.state == 1) { // weight by how much of the box each covers
            float wp = p.end - p.start, wq = q.end - q.start, sum = std::max(wp + wq, 1e-6f);
            for (int ch = 0; ch < 3; ++ch) {
                p.gain[ch] = (p.gain[ch] * wp + q.gain[ch] * wq) / sum;
                p.offset[ch] = (p.offset[ch] * wp + q.offset[ch] * wq) / sum;
            }
        }
        p.end = q.end;
        box.sections.erase(box.sections.begin() + (std::ptrdiff_t)k + 1);
        if (k + 1 < pairs.size()) {
            auto& into = pairs[k];
            for (const Pair& pr : pairs[k + 1])
                if (into.size() < kSecPairCap) into.push_back(pr);
            pairs.erase(pairs.begin() + (std::ptrdiff_t)k + 1);
            m_secNext[b].erase(m_secNext[b].begin() + (std::ptrdiff_t)k + 1);
            m_secNext[b][k] = into.size() % kSecPairCap;
        }
        merged = true;
    }
    if (merged) {
        Log(L"Remove UI: box %d: sections that measured the same were joined (%zu left)", b, box.sections.size());
        m_newlyCalibrated = true;
    }
}

// Cuts a long box (a row or column of bars) into sections at the bars' edges, found as straight
// lines across the box in the long-term average image (UI stays put, the world averages out).
bool UiRemover::Segment(ID3D11DeviceContext* ctx, UiBox& box) {
    float pw = box.w * m_w, ph = box.h * m_h;
    float aspect = pw / std::max(ph, 1.0f);
    box.segmented = true;
    if (aspect < 3.0f && aspect > 1.0f / 3.0f) { // not long: one section
        box.axis = 0;
        box.sections = {UiSection{}};
        return true;
    }
    std::vector<float> lum;
    if (!ReadMeanLuma(ctx, lum)) {
        box.segmented = false;
        return false;
    }
    const int W = (int)m_sw, H = (int)m_sh;
    auto L = [&](int x, int y) { return lum[(size_t)std::clamp(y, 0, H - 1) * W + std::clamp(x, 0, W - 1)]; };
    box.axis = aspect >= 3.0f ? 0 : 1;
    bool ax = box.axis == 0;
    int a0 = (int)std::lround((ax ? box.x : box.y) * (ax ? W : H));
    int a1 = (int)std::lround((ax ? box.x + box.w : box.y + box.h) * (ax ? W : H));
    int b0 = (int)std::lround((ax ? box.y : box.x) * (ax ? H : W));
    int b1 = (int)std::lround((ax ? box.y + box.h : box.x + box.w) * (ax ? H : W));
    const int thick = b1 - b0;
    int margin = std::max(1, thick / 10);
    int len = a1 - a0;
    box.sections = {UiSection{}};
    if (len < 16) return true;

    // A panel's edge is a straight step across (almost) its whole height that stays changed on
    // both sides. Letters don't qualify: they never reach the panel's top and bottom (padding), and
    // a letter's stroke is a thin line, so a few texels further on it's the panel colour again.
    const int kSkip = 2, kWin = 4;
    auto at = [&](int a, int b) { return ax ? L(a0 + a, b) : L(b, a0 + a); };
    std::vector<float> score(len, 0.0f);
    // Text sits in the middle with some padding, so a real edge must also run through the rows right
    // next to the box's two long sides (in thin bars, small text otherwise fills most of the height).
    std::vector<signed char> sgn(std::max(thick, 0));
    auto stepSign = [&](int a, int b, float* wOut) {
        float d = at(a, b) - at(a - 1, b);
        float left = 0, right = 0;
        for (int k = 0; k < kWin; ++k) {
            left += at(a - 1 - kSkip - k, b);
            right += at(a + kSkip + k, b);
        }
        float w = (right - left) / kWin;
        if (wOut) *wOut = w;
        return (signed char)(d > 0.01f && w > 0.01f ? 1 : d < -0.01f && w < -0.01f ? -1 : 0);
    };
    for (int a = kSkip + kWin + 1; a < len - kSkip - kWin; ++a) {
        if (thick < 4) break;
        double sum = 0;
        int cnt = 0, pos = 0, neg = 0;
        for (int b = b0; b < b1; ++b) {
            float w = 0;
            sgn[b - b0] = stepSign(a, b, &w);
            if (b < b0 + margin || b >= b1 - margin) continue; // the count skips the outermost rows
            sum += w;
            pos += sgn[b - b0] > 0;
            neg += sgn[b - b0] < 0;
            ++cnt;
        }
        bool across = cnt >= 2 && std::max(pos, neg) >= cnt * 17 / 20;
        if (across) { // ...but the edge itself must run through them (the box's own first/last 2 rows)
            signed char s = pos >= neg ? 1 : -1;
            across = (sgn[0] == s || sgn[1] == s) && (sgn[thick - 1] == s || sgn[thick - 2] == s);
        }
        score[a] = across ? (float)std::fabs(sum / cnt) : 0.0f;
    }
    // Panels in a row are at least about as long as the row is thick; anything shorter between two
    // cuts is an icon or a glyph, not a panel of its own.
    const int minLen = std::max(6, thick * 2 / 3);
    std::vector<int> peaks;
    for (int a = 3; a < len - 3; ++a)
        if (score[a] > 0.02f && score[a] >= score[a - 1] && score[a] >= score[a + 1]) peaks.push_back(a);
    std::sort(peaks.begin(), peaks.end(), [&](int p, int q) { return score[p] > score[q]; });
    std::vector<int> cuts;
    for (int pk : peaks) {
        if ((int)cuts.size() >= kMaxSec - 1) break;
        bool tooClose = false;
        for (int c : cuts) tooClose |= std::abs(c - pk) < minLen;
        if (!tooClose) cuts.push_back(pk);
    }
    std::sort(cuts.begin(), cuts.end());
    box.sections.clear();
    int prev = 0;
    for (size_t i = 0; i <= cuts.size(); ++i) {
        int end = i < cuts.size() ? cuts[i] : len;
        if (end - prev < 4 && i < cuts.size()) continue; // too thin to measure: merge into the next
        UiSection sec;
        sec.start = (float)prev / len;
        sec.end = (float)end / len;
        box.sections.push_back(sec);
        prev = end;
    }
    if (box.sections.empty()) box.sections.push_back(UiSection{});
    box.sections.back().end = 1.0f;
    std::wstring cutList;
    for (size_t k = 1; k < box.sections.size(); ++k) {
        wchar_t one[16];
        swprintf_s(one, L" %.3f", box.sections[k].start);
        cutList += one;
    }
    Log(L"Remove UI: long box cut into %zu section%s at its panels' edges%s%s", box.sections.size(),
        box.sections.size() == 1 ? L"" : L"s", cutList.empty() ? L"" : L", at", cutList.c_str());
    return true;
}

bool UiRemover::SnapBox(ID3D11DeviceContext* ctx, UiBox& box) {
    std::vector<float> lum;
    if (!ReadMeanLuma(ctx, lum)) return false;
    const int W = (int)m_sw, H = (int)m_sh;
    auto L = [&](int x, int y) { return lum[(size_t)std::clamp(y, 0, H - 1) * W + std::clamp(x, 0, W - 1)]; };

    int x0 = (int)std::lround(box.x * W), x1 = (int)std::lround((box.x + box.w) * W);
    int y0 = (int)std::lround(box.y * H), y1 = (int)std::lround((box.y + box.h) * H);
    const int R = 8; // search +-8 statistics texels (16 screen pixels)

    // Signed mean step across a vertical line between columns c-1 and c (rows a..b), or a horizontal one.
    auto stepV = [&](int c, int a, int b) {
        double s = 0;
        int n = 0;
        for (int y = a; y < b; ++y, ++n) s += L(c, y) - L(c - 1, y);
        return n ? (float)(s / n) : 0.0f;
    };
    auto stepH = [&](int r, int a, int b) {
        double s = 0;
        int n = 0;
        for (int x = a; x < b; ++x, ++n) s += L(x, r) - L(x, r - 1);
        return n ? (float)(s / n) : 0.0f;
    };
    // Picks the strongest step; prefers an almost-as-strong one further out (the outer edge of an outline).
    auto pick = [&](int base, bool outwardIsNegative, auto stepAt) {
        float best = 0;
        int bestPos = base;
        for (int d = -R; d <= R; ++d) {
            float s = std::fabs(stepAt(base + d));
            if (s > best) { best = s; bestPos = base + d; }
        }
        if (best < 0.015f) return base;
        int outer = bestPos;
        for (int d = -R; d <= R; ++d) {
            int pos = base + d;
            bool further = outwardIsNegative ? pos < outer : pos > outer;
            if (further && std::fabs(stepAt(pos)) >= 0.6f * best) outer = pos;
        }
        return outer;
    };
    int my = std::max(1, (y1 - y0) / 10), mx = std::max(1, (x1 - x0) / 10);
    // An edge near the frame's border stays on it: a panel touching the edge of the game window
    // (Roblox's top bar) has no outline there, and the search would latch onto a line inside it.
    const int nearBorder = R + 2;
    int nx0 = x0 <= nearBorder ? 0 : pick(x0, true, [&](int c) { return stepV(c, y0 + my, y1 - my); });
    int nx1 = x1 >= W - nearBorder ? W : pick(x1, false, [&](int c) { return stepV(c, y0 + my, y1 - my); });
    int ny0 = y0 <= nearBorder ? 0 : pick(y0, true, [&](int r) { return stepH(r, x0 + mx, x1 - mx); });
    int ny1 = y1 >= H - nearBorder ? H : pick(y1, false, [&](int r) { return stepH(r, x0 + mx, x1 - mx); });
    if (nx1 - nx0 < 4 || ny1 - ny0 < 4) return false;

    box.x = (float)nx0 / W;
    box.y = (float)ny0 / H;
    box.w = (float)(nx1 - nx0) / W;
    box.h = (float)(ny1 - ny0) / H;
    return true;
}

void UiRemover::ForgetCalibration(int b) {
    if (b < 0 || b >= (int)m_settings.boxes.size()) return;
    UiBox& box = m_settings.boxes[b];
    box.segmented = false; // cut again once the statistics have settled
    box.axis = 0;
    box.sections = {UiSection{}};
    UpdateSummary(box);
    m_noPanel[b] = false;
    m_secPairs[b].clear();
    m_secNext[b].clear();
}

std::string UiRemover::BoxStatus(int b) const {
    if (b < 0 || b >= (int)m_settings.boxes.size()) return {};
    const UiBox& box = m_settings.boxes[b];
    char buf[200];
    if (box.manual) {
        snprintf(buf, sizeof buf, "Manual: opacity %d%%", (int)std::lround(box.opacity * 100));
        return buf;
    }
    if (m_noPanel[b])
        return "No usable see-through panel along this box's edges (none, nearly solid, or more UI right "
               "outside it: box that UI too). Make the box hug one panel's outline, or set its look by hand.";
    int panels = 0, gaps = 0, lin = 0;
    for (const UiSection& sec : box.sections) {
        panels += sec.state == 1;
        gaps += sec.state == 2;
        lin += sec.state == 1 && sec.linear;
    }
    if (!panels) {
        if (m_motion[b] < 1)
            return "Measuring: no usable edge yet. Make the box hug the panel's outline (Snap to edges).";
        snprintf(buf, sizeof buf, "Measuring... (%d edge samples; moving the camera helps)", (int)m_samples[b]);
        return buf;
    }
    float g = (box.gain[0] + box.gain[1] + box.gain[2]) / 3.0f;
    float a = 1.0f - g;
    int rgb[3];
    for (int k = 0; k < 3; ++k)
        rgb[k] = a > 0.02f ? std::clamp((int)std::lround(box.offset[k] / a * 255.0f), 0, 255) : 0;
    int len = snprintf(buf, sizeof buf, "Measured: opacity %d%%, colour #%02X%02X%02X", (int)std::lround(a * 100),
                       rgb[0], rgb[1], rgb[2]);
    if (box.sections.size() > 1)
        len += snprintf(buf + len, sizeof buf - len, " (%d of %zu sections are panels%s)", panels,
                        box.sections.size(), gaps ? ", the rest left as is" : "");
    if (lin && len < (int)sizeof buf) snprintf(buf + len, sizeof buf - len, ", linear blend");
    return buf;
}

} // namespace lens
