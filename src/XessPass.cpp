#include "XessPass.h"
#include "Log.h"
#include "Util.h"
#include <d3dcompiler.h>
#include <algorithm>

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

const wchar_t* QualityName(int q) {
    switch (q) {
    case 100: return L"Ultra Performance";
    case 101: return L"Performance";
    case 102: return L"Balanced";
    case 103: return L"Quality";
    case 104: return L"Ultra Quality";
    case 105: return L"Ultra Quality Plus";
    case 106: return L"Native AA";
    }
    return L"?";
}

} // namespace

bool XessPass::Init(ID3D11Device* device) {
    m_device = device;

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

    // Set up the D3D12 bridge; only worth compiling the guide shaders if XeSS can actually run here.
    m_bridge.Init(device);
    if (m_bridge.Available()) m_shadersOk = CompileShaders();
    return m_shadersOk;
}

bool XessPass::CompileShaders() {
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
    if (!ok) Log(L"XeSS guide shaders failed: %s", m_error.c_str());
    return ok;
}

bool XessPass::Available() const {
    return m_bridge.Available() && m_shadersOk && !m_failed;
}

std::wstring XessPass::Status() const {
    if (!m_bridge.Available()) return m_bridge.Status();
    if (!m_shadersOk) return L"XeSS unavailable: guide shaders failed: " + m_error;
    if (m_failed) return L"XeSS stopped: " + m_error;
    std::wstring s = std::wstring(L"Intel XeSS (") + QualityName(m_lastQuality) + L")";
    if (m_haveOutput)
        s += L" running: input " + std::to_wstring(m_inW) + L"x" + std::to_wstring(m_inH) + L" -> output " +
             std::to_wstring(m_bridge.OutputW()) + L"x" + std::to_wstring(m_bridge.OutputH());
    else
        s += L" ready";
    return s;
}

void XessPass::Fail(const std::wstring& why) {
    m_failed = true;
    m_error = why;
    Log(L"XeSS stopped: %s", why.c_str());
}

bool XessPass::MakeTarget(Target& t, UINT w, UINT h, DXGI_FORMAT format) {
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

bool XessPass::EnsureTargets(UINT inW, UINT inH) {
    if (m_maskDump.tex && m_inW == inW && m_inH == inH) return true;

    bool ok = MakeTarget(m_maskDump, inW, inH, DXGI_FORMAT_R8_UNORM);
    UINT lw = inW, lh = inH;
    for (int l = 0; l < kLevels && ok; ++l) {
        lw = std::max(1u, (lw + 1) / 2);
        lh = std::max(1u, (lh + 1) / 2);
        ok = MakeTarget(m_lum[0][l], lw, lh, DXGI_FORMAT_R16_FLOAT) &&
             MakeTarget(m_lum[1][l], lw, lh, DXGI_FORMAT_R16_FLOAT) &&
             MakeTarget(m_flow[l], lw, lh, DXGI_FORMAT_R16G16B16A16_FLOAT);
    }
    if (!ok) return false;

    m_inW = inW;
    m_inH = inH;
    m_reset = true;
    m_haveOutput = false;
    return true;
}

void XessPass::Draw(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps,
                    std::initializer_list<ID3D11ShaderResourceView*> srvs,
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

void XessPass::SetGuideConstants(ID3D11DeviceContext* ctx, const Target& level, float scale, int radius,
                                 bool hasCoarse, const XessSettings& s) {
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

ID3D11ShaderResourceView* XessPass::Evaluate(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* input, UINT w, UINT h,
                                             unsigned long long inputSeq, const XessSettings& s) {
    if (!Available()) return input;
    if (m_haveOutput && inputSeq == m_lastSeq && w == m_bridge.OutputW() && h == m_bridge.OutputH() &&
        s.quality == m_lastQuality && m_lastOutput)
        return m_lastOutput;

    UINT inW = 0, inH = 0;
    if (!m_bridge.Configure(w, h, s.quality, inW, inH)) {
        Fail(m_bridge.Error());
        return input;
    }
    if (s.quality != m_lastQuality) m_reset = true;
    m_lastQuality = s.quality;
    if (!EnsureTargets(inW, inH)) {
        Fail(L"could not create guide textures for " + std::to_wstring(inW) + L"x" + std::to_wstring(inH));
        return input;
    }

    // 1. Our copy of the input, scaled to XeSS's input resolution (a straight copy in AA mode).
    SetGuideConstants(ctx, m_lum[0][0], 1, 0, false, s);
    Draw(ctx, m_psBlit.Get(), {input}, {m_bridge.ColorRTV()}, inW, inH);

    // 2. Brightness pyramid from that colour copy.
    Target* cur = m_lum[m_cur];
    Target* prev = m_lum[m_cur ^ 1];
    Draw(ctx, m_psLumaFromColor.Get(), {m_bridge.ColorSRV()}, {cur[0].rtv.Get()}, cur[0].w, cur[0].h);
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

    // 4. Full-resolution motion vectors into the bridge's shared texture (the mask is unused here).
    Draw(ctx, m_psFinalize.Get(), {m_flow[0].srv.Get()}, {m_bridge.MvRTV(), m_maskDump.rtv.Get()}, inW, inH);

    // 5. XeSS (D3D12, across the bridge).
    bool reset = m_reset || m_framesSinceReset == 0;
    ID3D11ShaderResourceView* out = m_bridge.Execute(reset);

    m_cur ^= 1;
    m_reset = false;
    ++m_framesSinceReset;
    m_lastSeq = inputSeq;
    m_haveOutput = out != nullptr;
    m_lastOutput = out;
    if (out && !m_loggedRunning) {
        m_loggedRunning = true;
        Log(L"XeSS running: input %ux%u -> output %ux%u (%s)", inW, inH, w, h, QualityName(s.quality));
    }
    return out ? out : input;
}

void XessPass::Release() {
    m_bridge.Shutdown();
    for (auto& set : m_lum)
        for (auto& t : set) t = {};
    for (auto& t : m_flow) t = {};
    m_maskDump = {};
    m_haveOutput = false;
    m_lastOutput = nullptr;
}

} // namespace lens
