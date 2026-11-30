#include "ShaderChain.h"
#include "Ini.h"
#include "Log.h"
#include "Util.h"
#include <d3dcompiler.h>
#include <cstring>

namespace fs = std::filesystem;

namespace lens {

namespace {

const char* kVertexShader = R"(
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut main(uint id : SV_VertexID) {
    VSOut o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
})";

const char* kBlitShader = R"(
Texture2D Source : register(t0);
SamplerState LinearSampler : register(s1);
float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    return float4(Source.Sample(LinearSampler, uv).rgb, 1);
})";

struct Builtins {
    float sourceSize[4];
    float originalSize[4];
    float outputSize[4];
    float viewportSize[4];
    UINT frameCount;
    float time;
    UINT passIndex;
    UINT passCount;
};
static_assert(sizeof(Builtins) % 16 == 0);

// Resolves #include against the shader's folder, then the shared shaders/ folder,
// and remembers every file it opened for hot reload.
class IncludeHandler : public ID3DInclude {
public:
    std::vector<fs::path> dirs;
    std::vector<fs::path>* opened = nullptr;

    HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR fileName, LPCVOID, LPCVOID* data, UINT* bytes) override {
        fs::path rel = FromUtf8(fileName);
        for (auto& d : dirs) {
            fs::path p = d / rel;
            std::error_code ec;
            if (!fs::is_regular_file(p, ec)) continue;
            std::wstring text;
            if (!ReadTextFile(p, text)) continue;
            std::string u = ToUtf8(text);
            char* buf = new char[u.size() + 1];
            memcpy(buf, u.c_str(), u.size() + 1);
            *data = buf;
            *bytes = (UINT)u.size();
            if (opened) opened->push_back(p);
            return S_OK;
        }
        return E_FAIL;
    }
    HRESULT __stdcall Close(LPCVOID data) override {
        delete[] static_cast<const char*>(data);
        return S_OK;
    }
};

bool ParseParameterPragma(const std::wstring& line, ShaderParam& p) {
    // #pragma parameter NAME "Description" default min max [step]
    const wchar_t* s = line.c_str();
    s = wcsstr(s, L"parameter");
    if (!s) return false;
    s += 9;
    while (iswspace(*s)) ++s;
    const wchar_t* nameStart = s;
    while (*s && (iswalnum(*s) || *s == L'_')) ++s;
    if (s == nameStart) return false;
    p.name = ToUtf8(std::wstring(nameStart, s));
    while (iswspace(*s)) ++s;
    if (*s == L'"') {
        const wchar_t* end = wcschr(s + 1, L'"');
        if (!end) return false;
        p.desc.assign(s + 1, end);
        s = end + 1;
    }
    float v[4] = {0, 0, 1, 0.01f};
    int n = 0;
    while (n < 4) {
        wchar_t* end = nullptr;
        float f = wcstof(s, &end);
        if (end == s) break;
        v[n++] = f;
        s = end;
    }
    if (n < 3) return false;
    p.def = p.value = v[0];
    p.min = v[1];
    p.max = v[2];
    p.step = v[3];
    if (p.desc.empty()) p.desc = FromUtf8(p.name);
    return true;
}

ComPtr<ID3DBlob> Compile(const std::string& src, const std::string& name, const char* target,
                         ID3DInclude* include, std::wstring& err) {
    ComPtr<ID3DBlob> code, errors;
    UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_ENABLE_STRICTNESS;
    HRESULT hr = D3DCompile(src.data(), src.size(), name.c_str(), nullptr, include, "main", target,
                            flags, 0, &code, &errors);
    if (FAILED(hr)) {
        err = errors ? FromUtf8(std::string((const char*)errors->GetBufferPointer(), errors->GetBufferSize()))
                     : L"D3DCompile failed";
        return nullptr;
    }
    return code;
}

ScaleType ParseScaleType(const std::wstring& v) {
    auto l = ToLower(v);
    if (l == L"viewport") return ScaleType::Viewport;
    if (l == L"absolute") return ScaleType::Absolute;
    return ScaleType::Source;
}

UINT ScaledSize(ScaleType t, float scale, UINT source, UINT viewport) {
    float v = t == ScaleType::Absolute ? scale
            : t == ScaleType::Viewport ? viewport * scale
            : source * scale;
    return (UINT)std::max(1.0f, std::round(v));
}

} // namespace

bool ShaderChain::Init(ID3D11Device* device) {
    m_device = device;
    std::wstring err;
    auto vs = Compile(kVertexShader, "fullscreen_vs", "vs_5_0", nullptr, err);
    auto blit = Compile(kBlitShader, "blit_ps", "ps_5_0", nullptr, err);
    if (!vs || !blit) { Log(L"Internal shader compile failed: %s", err.c_str()); return false; }
    device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &m_vs);
    device->CreatePixelShader(blit->GetBufferPointer(), blit->GetBufferSize(), nullptr, &m_blit);

    D3D11_SAMPLER_DESC sd{};
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    device->CreateSamplerState(&sd, &m_linear);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    device->CreateSamplerState(&sd, &m_point);

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = TRUE;
    device->CreateRasterizerState(&rd, &m_scissorRS);

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(Builtins);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    return SUCCEEDED(device->CreateBuffer(&bd, nullptr, &m_builtins));
}

bool ShaderChain::CompilePass(Pass& pass, std::vector<ShaderParam>& params,
                              std::vector<fs::path>& watched, std::wstring& err) {
    std::wstring text;
    if (!ReadTextFile(pass.desc.shader, text)) { err = L"cannot read " + pass.desc.shader.wstring(); return false; }
    watched.push_back(pass.desc.shader);

    // Pull out parameter pragmas (blanking the line keeps error line numbers right).
    std::vector<ShaderParam> local;
    std::wstring body;
    for (auto& line : Split(text, L'\n')) {
        std::wstring t = Trim(line);
        if (t.rfind(L"#pragma", 0) == 0 && t.find(L"parameter") != std::wstring::npos) {
            ShaderParam p;
            if (ParseParameterPragma(t, p)) local.push_back(p);
            else Log(L"%s: bad parameter pragma: %s", pass.desc.shader.filename().c_str(), t.c_str());
            body += L"\n";
        } else {
            body += line + L"\n";
        }
    }

    std::string file = ToUtf8(pass.desc.shader.filename().wstring());
    std::string src;
    if (!local.empty()) {
        src += "cbuffer Params : register(b1) {\n";
        for (auto& p : local) src += "    float " + p.name + ";\n";
        src += "};\n";
    }
    src += "#line 1 \"" + file + "\"\n" + ToUtf8(body);

    IncludeHandler inc;
    inc.dirs = {pass.desc.shader.parent_path(), DataDir() / L"shaders"};
    inc.opened = &watched;
    auto code = Compile(src, file, "ps_5_0", &inc, err);
    if (!code) return false;
    if (FAILED(m_device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &pass.ps))) {
        err = L"CreatePixelShader failed for " + pass.desc.shader.wstring();
        return false;
    }
    pass.code = code;

    // Parameters with the same name are shared across passes, like RetroArch.
    for (auto& p : local) {
        int idx = -1;
        for (size_t i = 0; i < params.size(); ++i)
            if (params[i].name == p.name) { idx = (int)i; break; }
        if (idx < 0) { idx = (int)params.size(); params.push_back(p); }
        pass.paramIndex.push_back(idx);
    }
    return CreateParamBuffer(pass);
}

bool ShaderChain::CreateParamBuffer(Pass& pass) {
    pass.paramCB.Reset();
    if (pass.paramIndex.empty()) return true;
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = (UINT)((pass.paramIndex.size() * 4 + 15) & ~15u);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    return SUCCEEDED(m_device->CreateBuffer(&bd, nullptr, &pass.paramCB));
}

bool ShaderChain::Build(const CompiledChain& compiled, std::wstring& err) {
    std::vector<Pass> passes(compiled.passes.size());
    for (size_t i = 0; i < passes.size(); ++i) {
        const CompiledChain::Pass& src = compiled.passes[i];
        Pass& p = passes[i];
        p.desc = src.desc;
        p.stage = src.stage;
        p.code = src.code;
        p.paramIndex = src.paramIndex;
        if (!src.code || FAILED(m_device->CreatePixelShader(src.code->GetBufferPointer(), src.code->GetBufferSize(),
                                                            nullptr, &p.ps)) ||
            !CreateParamBuffer(p)) {
            err = L"could not create " + src.desc.shader.filename().wstring() + L" on this GPU device";
            return false;
        }
    }
    m_passes = std::move(passes);
    m_params = compiled.params;
    m_presetPath.clear();
    m_effects.clear();
    m_watched.clear();
    m_compiled.reset();
    return true;
}

bool ShaderChain::Load(const fs::path& presetPath, const std::vector<fs::path>& effects, std::wstring& err) {
    std::vector<Pass> passes;
    std::vector<ShaderParam> params;
    std::vector<fs::path> watched;
    if (!presetPath.empty() && !LoadStage(presetPath, 0, passes, params, watched, err)) return false;
    for (size_t k = 0; k < effects.size(); ++k) {
        std::wstring stageErr;
        if (!LoadStage(effects[k], (int)k + 1, passes, params, watched, stageErr)) {
            err = L"effect " + effects[k].stem().wstring() + L": " + stageErr;
            return false;
        }
    }
    for (auto& p : params) p.presetValue = p.value;

    m_passes = std::move(passes);
    m_params = std::move(params);
    m_presetPath = presetPath;
    m_effects = effects;
    m_watched.clear();
    for (auto& p : watched) m_watched.emplace_back(p, FileWriteTime(p));
    auto compiled = std::make_shared<CompiledChain>();
    for (auto& p : m_passes) compiled->passes.push_back({p.desc, p.stage, p.code, p.paramIndex});
    compiled->params = m_params;
    m_compiled = std::move(compiled);
    std::wstring names;
    for (auto& e : effects) names += (names.empty() ? L"" : L", ") + e.stem().wstring();
    Log(L"Loaded preset %s%s%s (%zu passes, %zu params)", presetPath.empty() ? L"none" : presetPath.filename().c_str(),
        names.empty() ? L"" : L" + effects ", names.c_str(), m_passes.size(), m_params.size());
    return true;
}

bool ShaderChain::LoadStage(const fs::path& presetPath, int stage, std::vector<Pass>& allPasses,
                            std::vector<ShaderParam>& params, std::vector<fs::path>& watched, std::wstring& err) {
    Ini ini;
    if (!ini.Load(presetPath)) { err = L"cannot read " + presetPath.wstring(); return false; }
    auto get = [&](const std::wstring& key) { return ini.Get(L"", key); };

    int count = 0;
    if (auto v = get(L"shaders")) count = _wtoi(v->c_str());
    if (count <= 0) { err = presetPath.filename().wstring() + L" has no 'shaders = N' entry"; return false; }

    std::vector<Pass> passes(count);
    for (auto& p : passes) p.stage = stage;
    watched.push_back(presetPath);
    fs::path base = presetPath.parent_path();

    for (int i = 0; i < count; ++i) {
        std::wstring n = std::to_wstring(i);
        PassDesc& d = passes[i].desc;
        auto shader = get(L"shader" + n);
        if (!shader) { err = L"preset is missing shader" + n; return false; }

        if (ToLower(Trim(*shader)).rfind(L"builtin:", 0) == 0) {
            err = L"shader" + n + L" = " + *shader + L": built-in steps (DLSS, XeSS) were removed from ShaderLens";
            return false;
        }
        d.shader = (base / *shader).lexically_normal();

        if (auto v = get(L"filter_linear" + n)) d.filterLinear = ParseBool(*v, true);
        if (auto v = get(L"float_framebuffer" + n); v && ParseBool(*v)) d.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        if (auto v = get(L"srgb_framebuffer" + n); v && ParseBool(*v)) d.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;

        if (auto v = get(L"scale_type" + n)) { d.hasScale = true; d.typeX = d.typeY = ParseScaleType(*v); }
        if (auto v = get(L"scale_type_x" + n)) { d.hasScale = true; d.typeX = ParseScaleType(*v); }
        if (auto v = get(L"scale_type_y" + n)) { d.hasScale = true; d.typeY = ParseScaleType(*v); }
        if (auto v = get(L"scale" + n)) d.scaleX = d.scaleY = (float)_wtof(v->c_str());
        if (auto v = get(L"scale_x" + n)) d.scaleX = (float)_wtof(v->c_str());
        if (auto v = get(L"scale_y" + n)) d.scaleY = (float)_wtof(v->c_str());

        std::wstring passErr;
        if (!CompilePass(passes[i], params, watched, passErr)) {
            err = d.shader.filename().wstring() + L":\n" + passErr;
            return false;
        }
    }

    // Any other key that names one of this file's parameters overrides its default (slangp style).
    std::vector<bool> mine(params.size(), false);
    for (auto& p : passes)
        for (int idx : p.paramIndex) mine[idx] = true;
    for (auto& e : ini.Entries()) {
        std::string key = ToUtf8(e.key);
        for (size_t k = 0; k < params.size(); ++k)
            if (mine[k] && params[k].name == key) params[k].value = (float)_wtof(e.value.c_str());
    }
    for (auto& p : passes) allPasses.push_back(std::move(p));
    return true;
}

std::wstring ShaderChain::ToLowerPath(const fs::path& p) {
    std::error_code ec;
    return ToLower(fs::absolute(p, ec).lexically_normal().wstring());
}

std::vector<std::wstring> ShaderChain::FileSources(const fs::path& file) {
    std::vector<std::wstring> out;
    Ini ini;
    if (!ini.Load(file)) return out;
    int count = _wtoi(ini.GetOr(L"", L"shaders", L"0").c_str());
    for (int i = 0; i < count; ++i) {
        auto s = ini.Get(L"", L"shader" + std::to_wstring(i));
        if (!s) continue;
        std::wstring v = ToLower(Trim(*s));
        out.push_back(v.rfind(L"builtin:", 0) == 0 ? v : ToLowerPath(file.parent_path() / *s));
    }
    return out;
}

bool ShaderChain::SetParam(const std::wstring& name, float value) {
    std::string n = ToUtf8(name);
    for (auto& p : m_params)
        if (p.name == n) { p.value = value; return true; }
    return false;
}

bool ShaderChain::FilesChanged() const {
    for (auto& [path, time] : m_watched)
        if (FileWriteTime(path) != time) return true;
    return false;
}

void ShaderChain::DrawOriginalSplit(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* original, UINT origW,
                                    UINT origH, ID3D11RenderTargetView* output, UINT outW, UINT outH, float split) {
    LONG x = (LONG)(std::clamp(split, 0.0f, 1.0f) * outW);
    if (x > 0) {
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->IASetInputLayout(nullptr);
        ctx->VSSetShader(m_vs.Get(), nullptr, 0);
        D3D11_RECT scissor{0, 0, x, (LONG)outH};
        ctx->RSSetState(m_scissorRS.Get());
        ctx->RSSetScissorRects(1, &scissor);
        DrawPass(ctx, m_blit.Get(), nullptr, original, origW, origH, original, origW, origH,
                 output, outW, outH, outW, outH, true, 0, 0, 0);
        ctx->RSSetState(nullptr);
    }
    // 2px divider so it's obvious where the comparison is.
    ComPtr<ID3D11DeviceContext1> ctx1;
    if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1)))) {
        const float white[4] = {1, 1, 1, 1};
        D3D11_RECT line{std::max<LONG>(0, x - 1), 0, std::min<LONG>((LONG)outW, x + 1), (LONG)outH};
        ctx1->ClearView(output, white, &line, 1);
    }
}

void ShaderChain::AcknowledgeChanges() {
    for (auto& [path, time] : m_watched) time = FileWriteTime(path);
}

void ShaderChain::EnsureTarget(Targets::Image& img, DXGI_FORMAT format, UINT w, UINT h) {
    if (img.tex && img.w == w && img.h == h && img.format == format) return;
    img = {};
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = format;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &img.tex))) return;
    m_device->CreateRenderTargetView(img.tex.Get(), nullptr, &img.rtv);
    m_device->CreateShaderResourceView(img.tex.Get(), nullptr, &img.srv);
    img.w = w;
    img.h = h;
    img.format = format;
}

void ShaderChain::DrawPass(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps, ID3D11Buffer* paramCB,
                           ID3D11ShaderResourceView* src, UINT srcW, UINT srcH,
                           ID3D11ShaderResourceView* original, UINT origW, UINT origH,
                           ID3D11RenderTargetView* rtv, UINT w, UINT h, UINT vpW, UINT vpH,
                           bool linear, UINT frameCount, float time, UINT passIndex) {
    ID3D11ShaderResourceView* nullSrv[2] = {};
    ctx->PSSetShaderResources(0, 2, nullSrv);
    // Set every time: the settings panel draws with the same device context between frames.
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(m_vs.Get(), nullptr, 0);
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
    ctx->RSSetViewports(1, &vp);

    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ctx->Map(m_builtins.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        auto* b = static_cast<Builtins*>(m.pData);
        auto fill = [](float* v, UINT x, UINT y) { v[0] = (float)x; v[1] = (float)y; v[2] = 1.0f / x; v[3] = 1.0f / y; };
        fill(b->sourceSize, srcW, srcH);
        fill(b->originalSize, origW, origH);
        fill(b->outputSize, w, h);
        fill(b->viewportSize, vpW, vpH);
        b->frameCount = frameCount;
        b->time = time;
        b->passIndex = passIndex;
        b->passCount = (UINT)m_passes.size();
        ctx->Unmap(m_builtins.Get(), 0);
    }
    ID3D11Buffer* cbs[2] = {m_builtins.Get(), paramCB};
    ctx->PSSetConstantBuffers(0, paramCB ? 2 : 1, cbs);

    ID3D11ShaderResourceView* srvs[2] = {src, original};
    ctx->PSSetShaderResources(0, 2, srvs);
    ID3D11SamplerState* samplers[3] = {linear ? m_linear.Get() : m_point.Get(), m_linear.Get(), m_point.Get()};
    ctx->PSSetSamplers(0, 3, samplers);
    ctx->PSSetShader(ps, nullptr, 0);
    ctx->Draw(3, 0);
    ctx->PSSetShaderResources(0, 2, nullSrv);
}

void ShaderChain::Render(ID3D11DeviceContext* ctx, Targets& targets, ID3D11ShaderResourceView* original,
                         UINT origW, UINT origH, ID3D11RenderTargetView* output, UINT outW, UINT outH,
                         UINT frameCount, float time) {
    if (targets.images.size() != m_passes.size()) targets.images.resize(m_passes.size());
    ID3D11ShaderResourceView* src = original;
    UINT srcW = origW, srcH = origH;
    bool wroteOutput = false;
    // Each stage (the preset, then each added effect) sees the image entering it as `Original`.
    int stage = -1;
    ID3D11ShaderResourceView* stageIn = original;
    UINT stageW = origW, stageH = origH;

    for (size_t i = 0; i < m_passes.size(); ++i) {
        Pass& p = m_passes[i];
        bool last = i + 1 == m_passes.size();
        if (p.stage != stage) {
            stage = p.stage;
            stageIn = src;
            stageW = srcW;
            stageH = srcH;
        }

        PassDesc d = p.desc;
        if (!d.hasScale) {
            d.typeX = d.typeY = last ? ScaleType::Viewport : ScaleType::Source;
            d.scaleX = d.scaleY = 1;
        }
        UINT w = ScaledSize(d.typeX, d.scaleX, srcW, outW);
        UINT h = ScaledSize(d.typeY, d.scaleY, srcH, outH);
        bool direct = last && w == outW && h == outH && d.format == DXGI_FORMAT_R8G8B8A8_UNORM;

        if (p.paramCB) {
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(ctx->Map(p.paramCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                float* f = static_cast<float*>(m.pData);
                for (size_t k = 0; k < p.paramIndex.size(); ++k) f[k] = m_params[p.paramIndex[k]].value;
                ctx->Unmap(p.paramCB.Get(), 0);
            }
        }

        ID3D11RenderTargetView* rtv = output;
        Targets::Image& img = targets.images[i];
        if (!direct) {
            EnsureTarget(img, d.format, w, h);
            if (!img.rtv) return; // out of video memory: skip this frame
            rtv = img.rtv.Get();
        }
        DrawPass(ctx, p.ps.Get(), p.paramCB.Get(), src, srcW, srcH, stageIn, stageW, stageH,
                 rtv, w, h, outW, outH, d.filterLinear, frameCount, time, (UINT)i);

        if (direct) { wroteOutput = true; break; }
        src = img.srv.Get();
        srcW = w;
        srcH = h;
    }

    // Last pass rendered at its own resolution (or there are no passes): stretch to the window.
    if (!wroteOutput)
        DrawPass(ctx, m_blit.Get(), nullptr, src, srcW, srcH, original, origW, origH,
                 output, outW, outH, outW, outH, true, frameCount, time, (UINT)m_passes.size());
}

} // namespace lens
