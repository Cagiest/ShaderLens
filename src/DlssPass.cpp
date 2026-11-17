#include "DlssPass.h"
#include "Log.h"
#include "Streamline.h"
#include "Util.h"
#include <d3dcompiler.h>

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

const char* kBlit = R"(
Texture2D Source : register(t0);
SamplerState LinearClamp : register(s0);
float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    return float4(Source.SampleLevel(LinearClamp, uv, 0).rgb, 1);
})";

struct GuideCB {
    float levelSize[4];
    float levelScale;
    int radius;
    float stillBias;
    float smoothness;
    int hasCoarse;
    float pad[3];
};
static_assert(sizeof(GuideCB) == 48);

const wchar_t* PresetName(int p) {
    switch (p) {
    case 10: return L"J";
    case 11: return L"K";
    case 12: return L"L";
    case 13: return L"M";
    }
    return L"default";
}

} // namespace

bool DlssPass::Init(ID3D11Device* device, Streamline* sl) {
    m_device = device;
    m_sl = sl;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    device->CreateSamplerState(&sd, &m_linear);

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(GuideCB);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    device->CreateBuffer(&bd, nullptr, &m_cb);

    // Only worth compiling the guide shaders if DLSS can actually run here.
    if (m_sl && m_sl->DlssReady()) m_shadersOk = CompileShaders();
    return m_shadersOk;
}

bool DlssPass::CompileShaders() {
    auto compileSrc = [&](const char* src, const char* target, ComPtr<ID3DBlob>& out) {
        ComPtr<ID3DBlob> errors;
        HRESULT hr = D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, "main", target,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &out, &errors);
        if (FAILED(hr) && errors) m_error = FromUtf8((const char*)errors->GetBufferPointer());
        return SUCCEEDED(hr);
    };
    fs::path file = DataDir() / L"shaders" / L"dlss-guides.hlsl";
    auto compileFile = [&](const char* entry, ComPtr<ID3D11PixelShader>& ps) {
        ComPtr<ID3DBlob> code, errors;
        HRESULT hr = D3DCompileFromFile(file.c_str(), nullptr, nullptr, entry, "ps_5_0",
                                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
        if (FAILED(hr)) {
            m_error = L"dlss-guides.hlsl (" + FromUtf8(entry) + L"): " +
                      (errors ? FromUtf8((const char*)errors->GetBufferPointer()) : L"file not found");
            return false;
        }
        return SUCCEEDED(m_device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &ps));
    };

    ComPtr<ID3DBlob> vs, blit;
    if (!compileSrc(kVS, "vs_5_0", vs) || !compileSrc(kBlit, "ps_5_0", blit)) return false;
    m_device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &m_vs);
    m_device->CreatePixelShader(blit->GetBufferPointer(), blit->GetBufferSize(), nullptr, &m_psBlit);
    bool ok = compileFile("LumaFromColor", m_psLumaFromColor) && compileFile("LumaDown", m_psLumaDown) &&
              compileFile("Flow", m_psFlow) && compileFile("Finalize", m_psFinalize);
    if (!ok) Log(L"DLSS guide shaders failed: %s", m_error.c_str());
    return ok;
}

bool DlssPass::Available() const {
    return m_sl && m_sl->DlssReady() && m_shadersOk && !m_failed;
}

std::wstring DlssPass::Status() const {
    if (!m_sl || !m_sl->DlssReady()) return L"DLSS unavailable: " + (m_sl ? m_sl->Status() : L"not set up");
    if (!m_shadersOk) return L"DLSS unavailable: guide shaders failed: " + m_error;
    if (m_failed) return L"DLSS stopped: " + m_error;
    std::wstring s = L"DLSS DLAA (preset " + std::wstring(PresetName(m_lastPreset)) + L")";
    s += m_haveOutput ? L" running at " + std::to_wstring(m_w) + L"x" + std::to_wstring(m_h) : L" ready";
    if (m_nrRequested)
        s += L". Neural rendering (DLSS 5) was requested but isn't available: NVIDIA hasn't published its API in "
             L"the Streamline SDK yet.";
    return s;
}

void DlssPass::Fail(const std::wstring& why) {
    m_failed = true;
    m_error = why;
    Log(L"DLSS stopped: %s", why.c_str());
}

bool DlssPass::MakeTarget(Target& t, UINT w, UINT h, DXGI_FORMAT format, UINT extraBind) {
    t = {};
    D3D11_TEXTURE2D_DESC td{};
    td.Width = std::max(1u, w);
    td.Height = std::max(1u, h);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = format;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (extraBind ? extraBind : D3D11_BIND_RENDER_TARGET);
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &t.tex))) return false;
    if (td.BindFlags & D3D11_BIND_RENDER_TARGET) m_device->CreateRenderTargetView(t.tex.Get(), nullptr, &t.rtv);
    m_device->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv);
    t.w = td.Width;
    t.h = td.Height;
    return true;
}

bool DlssPass::EnsureTargets(UINT w, UINT h) {
    if (m_color.tex && m_w == w && m_h == h) return true;
    bool ok = MakeTarget(m_color, w, h, DXGI_FORMAT_R8G8B8A8_UNORM) &&
              MakeTarget(m_mv, w, h, DXGI_FORMAT_R16G16_FLOAT) &&
              MakeTarget(m_mask, w, h, DXGI_FORMAT_R8_UNORM) &&
              MakeTarget(m_depth, w, h, DXGI_FORMAT_R32_FLOAT) &&
              MakeTarget(m_output, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_UNORDERED_ACCESS);
    UINT lw = w, lh = h;
    for (int l = 0; l < kLevels && ok; ++l) {
        lw = std::max(1u, (lw + 1) / 2);
        lh = std::max(1u, (lh + 1) / 2);
        ok = MakeTarget(m_lum[0][l], lw, lh, DXGI_FORMAT_R16_FLOAT) && MakeTarget(m_lum[1][l], lw, lh, DXGI_FORMAT_R16_FLOAT) &&
             MakeTarget(m_flow[l], lw, lh, DXGI_FORMAT_R16G16B16A16_FLOAT);
    }
    if (!ok) return false;

    // No real depth exists in a captured frame: a flat plane, so DLSS relies on motion and colour.
    ComPtr<ID3D11DeviceContext> ctx;
    m_device->GetImmediateContext(&ctx);
    const float half[4] = {0.5f, 0.5f, 0.5f, 0.5f};
    ctx->ClearRenderTargetView(m_depth.rtv.Get(), half);

    m_w = w;
    m_h = h;
    m_reset = true;
    m_haveOutput = false;
    return true;
}

void DlssPass::Draw(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps, std::initializer_list<ID3D11ShaderResourceView*> srvs,
                    std::initializer_list<ID3D11RenderTargetView*> rtvs, UINT w, UINT h) {
    ID3D11ShaderResourceView* nulls[3] = {};
    ctx->PSSetShaderResources(0, 3, nulls);
    ctx->OMSetRenderTargets((UINT)rtvs.size(), rtvs.begin(), nullptr);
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
    ctx->PSSetShaderResources(0, 3, nulls);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
}

void DlssPass::SetGuideConstants(ID3D11DeviceContext* ctx, const Target& level, float scale, int radius,
                                 bool hasCoarse, const DlssSettings& s) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(m_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    auto* c = static_cast<GuideCB*>(m.pData);
    *c = {};
    c->levelSize[0] = (float)level.w;
    c->levelSize[1] = (float)level.h;
    c->levelSize[2] = 1.0f / level.w;
    c->levelSize[3] = 1.0f / level.h;
    c->levelScale = scale;
    c->radius = radius;
    c->stillBias = std::clamp(s.stillBias, 0.0f, 0.9f);
    c->smoothness = std::max(0.0f, s.smoothness);
    c->hasCoarse = hasCoarse ? 1 : 0;
    ctx->Unmap(m_cb.Get(), 0);
}

ID3D11ShaderResourceView* DlssPass::Evaluate(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* input, UINT w, UINT h,
                                             unsigned long long inputSeq, const DlssSettings& s) {
    if (s.neuralRendering && !m_nrRequested) {
        m_nrRequested = true;
        Log(L"DLSS neural rendering (DLSS 5) requested, but NVIDIA hasn't published its API in the Streamline "
            L"SDK; running DLAA only");
    }
    if (!Available()) return input;
    if (m_haveOutput && inputSeq == m_lastSeq && w == m_w && h == m_h) return m_output.srv.Get();
    if (!EnsureTargets(w, h)) {
        Fail(L"could not create textures for " + std::to_wstring(w) + L"x" + std::to_wstring(h));
        return input;
    }
    if (s.preset != m_lastPreset) m_reset = true;
    m_lastPreset = s.preset;

    // 1. Our own copy of the input (DLSS and the guides read from it).
    SetGuideConstants(ctx, m_color, 1, 0, false, s);
    Draw(ctx, m_psBlit.Get(), {input}, {m_color.rtv.Get()}, w, h);

    // 2. Brightness pyramid for this frame.
    Target* cur = m_lum[m_cur];
    Target* prev = m_lum[m_cur ^ 1];
    Draw(ctx, m_psLumaFromColor.Get(), {m_color.srv.Get()}, {cur[0].rtv.Get()}, cur[0].w, cur[0].h);
    for (int l = 1; l < kLevels; ++l)
        Draw(ctx, m_psLumaDown.Get(), {cur[l - 1].srv.Get()}, {cur[l].rtv.Get()}, cur[l].w, cur[l].h);

    // 3. Motion: coarse-to-fine against the previous frame's pyramid.
    bool haveHistory = !m_reset && m_framesSinceReset > 0;
    if (haveHistory) {
        for (int l = kLevels - 1; l >= 0; --l) {
            bool coarsest = l == kLevels - 1;
            SetGuideConstants(ctx, m_flow[l], (float)(2 << l), coarsest ? 4 : 2, !coarsest, s);
            Draw(ctx, m_psFlow.Get(), {cur[l].srv.Get(), prev[l].srv.Get(), coarsest ? nullptr : m_flow[l + 1].srv.Get()},
                 {m_flow[l].rtv.Get()}, m_flow[l].w, m_flow[l].h);
        }
    } else {
        const float zero[4] = {};
        ctx->ClearRenderTargetView(m_flow[0].rtv.Get(), zero);
    }
    Draw(ctx, m_psFinalize.Get(), {m_flow[0].srv.Get()}, {m_mv.rtv.Get(), m_mask.rtv.Get()}, w, h);

    // 4. DLSS.
    bool ok = RunDlss(ctx, w, h, s);
    ctx->ClearState(); // DLSS leaves compute state bound; every later pass sets what it needs

    m_cur ^= 1;
    m_reset = false;
    ++m_framesSinceReset;
    m_lastSeq = inputSeq;
    m_haveOutput = ok;
    if (ok && !m_loggedRunning) {
        m_loggedRunning = true;
        Log(L"DLSS DLAA running at %ux%u (preset %s)", w, h, PresetName(s.preset));
    }
    return ok ? m_output.srv.Get() : input;
}

bool DlssPass::RunDlss(ID3D11DeviceContext* ctx, UINT w, UINT h, const DlssSettings& s) {
    bool reset = m_reset || m_framesSinceReset == 0;
    sl::FrameToken* token = nullptr;
    uint32_t index = m_frameIndex++;
    sl::Result r = m_sl->getNewFrameToken(token, &index);
    if (r != sl::Result::eOk || !token) { Fail(L"slGetNewFrameToken failed (code " + std::to_wstring((int)r) + L")"); return false; }

    sl::ViewportHandle viewport(0u);

    // No camera exists for a captured image: identity matrices, motion is purely in screen space.
    sl::Constants c{};
    sl::float4x4 identity;
    for (uint32_t i = 0; i < 4; ++i)
        identity[i] = sl::float4(i == 0 ? 1.f : 0.f, i == 1 ? 1.f : 0.f, i == 2 ? 1.f : 0.f, i == 3 ? 1.f : 0.f);
    c.cameraViewToClip = c.clipToCameraView = c.clipToLensClip = c.clipToPrevClip = c.prevClipToClip = identity;
    c.jitterOffset = sl::float2(0, 0);
    c.mvecScale = sl::float2(1.0f / w, 1.0f / h); // our vectors are in pixels
    c.cameraPinholeOffset = sl::float2(0, 0);
    c.cameraPos = sl::float3(0, 0, 0);
    c.cameraUp = sl::float3(0, 1, 0);
    c.cameraRight = sl::float3(1, 0, 0);
    c.cameraFwd = sl::float3(0, 0, 1);
    c.cameraNear = 0.1f;
    c.cameraFar = 1000.0f;
    c.cameraFOV = 1.0f;
    c.cameraAspectRatio = (float)w / (float)h;
    c.depthInverted = sl::Boolean::eFalse;
    c.cameraMotionIncluded = sl::Boolean::eTrue;
    c.motionVectors3D = sl::Boolean::eFalse;
    c.reset = reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    c.orthographicProjection = sl::Boolean::eFalse;
    c.motionVectorsDilated = sl::Boolean::eFalse;
    c.motionVectorsJittered = sl::Boolean::eFalse;
    if ((r = m_sl->setConstants(c, *token, viewport)) != sl::Result::eOk) {
        Fail(L"slSetConstants failed (code " + std::to_wstring((int)r) + L")");
        return false;
    }

    sl::DLSSOptions o{};
    o.mode = sl::DLSSMode::eDLAA;
    o.outputWidth = w;
    o.outputHeight = h;
    o.colorBuffersHDR = sl::Boolean::eFalse; // captured frames are SDR
    o.useAutoExposure = sl::Boolean::eTrue;
    o.dlaaPreset = static_cast<sl::DLSSPreset>(s.preset);
    if ((r = m_sl->dlssSetOptions(viewport, o)) != sl::Result::eOk) {
        Fail(L"slDLSSSetOptions failed (code " + std::to_wstring((int)r) + L")");
        return false;
    }

    // D3D11 has no resource states; 0 (COMMON) for every tag.
    sl::Resource colorIn(sl::ResourceType::eTex2d, m_color.tex.Get(), 0u);
    sl::Resource colorOut(sl::ResourceType::eTex2d, m_output.tex.Get(), 0u);
    sl::Resource depth(sl::ResourceType::eTex2d, m_depth.tex.Get(), 0u);
    sl::Resource mvec(sl::ResourceType::eTex2d, m_mv.tex.Get(), 0u);
    sl::Resource mask(sl::ResourceType::eTex2d, m_mask.tex.Get(), 0u);
    sl::ResourceTag tags[] = {
        sl::ResourceTag(&colorIn, sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eOnlyValidNow),
        sl::ResourceTag(&colorOut, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eOnlyValidNow),
        sl::ResourceTag(&depth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent),
        sl::ResourceTag(&mvec, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow),
        sl::ResourceTag(&mask, sl::kBufferTypeBiasCurrentColorHint, sl::ResourceLifecycle::eOnlyValidNow),
    };
    if ((r = m_sl->setTagForFrame(*token, viewport, tags, (uint32_t)std::size(tags), ctx)) != sl::Result::eOk) {
        Fail(L"slSetTagForFrame failed (code " + std::to_wstring((int)r) + L")");
        return false;
    }

    const sl::BaseStructure* inputs[] = {&viewport};
    if ((r = m_sl->evaluateFeature(sl::kFeatureDLSS, *token, inputs, 1, ctx)) != sl::Result::eOk) {
        Fail(L"slEvaluateFeature(DLSS) failed (code " + std::to_wstring((int)r) + L")");
        return false;
    }
    return true;
}

void DlssPass::Release() {
    if (m_sl && m_sl->DlssReady() && m_haveOutput && m_sl->freeResources)
        m_sl->freeResources(sl::kFeatureDLSS, sl::ViewportHandle(0u));
    m_color = m_mv = m_mask = m_depth = m_output = {};
    for (auto& set : m_lum)
        for (auto& t : set) t = {};
    for (auto& t : m_flow) t = {};
    m_haveOutput = false;
}

} // namespace lens
