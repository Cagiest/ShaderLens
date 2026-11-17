#pragma once
#include <windows.h>
#include <d3d11_1.h>
#include <wrl/client.h>
#include "DlssPass.h"
#include "XessPass.h"
#include <filesystem>
#include <string>
#include <vector>

namespace lens {

using Microsoft::WRL::ComPtr;

// Declared in shaders with RetroArch syntax:
//   #pragma parameter NAME "Description" default min max step
// and used directly as a float in HLSL (ShaderLens generates the cbuffer).
struct ShaderParam {
    std::string name;
    std::wstring desc;
    float def = 0, min = 0, max = 1, step = 0.01f, value = 0;
    float presetValue = 0; // value after the preset's overrides; what "Reset" returns to
};

enum class ScaleType { Source, Viewport, Absolute };

struct PassDesc {
    std::filesystem::path shader;
    std::string builtin;  // "dlss" / "xess" for `shaderN = builtin:...`, empty for HLSL passes
    DlssSettings dlss;
    XessSettings xess;
    bool filterLinear = true;
    bool hasScale = false;
    ScaleType typeX = ScaleType::Source, typeY = ScaleType::Source;
    float scaleX = 1, scaleY = 1;
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
};

// A multi-pass post-processing chain loaded from a .preset file (slangp-style keys).
class ShaderChain {
public:
    bool Init(ID3D11Device* device);

    // Compiles the preset (empty path = no preset) followed by each added effect. Effects are
    // small presets in the same format (effects\*.preset), stacked after the preset in order;
    // inside an effect, `Original` is the image entering that effect, so e.g. bloom adds its glow
    // to whatever came before it. On failure the previous chain stays active and `err` holds
    // the compiler output, so a typo during live editing never blanks the game.
    bool Load(const std::filesystem::path& preset, const std::vector<std::filesystem::path>& effects,
              std::wstring& err);
    bool Load(const std::filesystem::path& preset, std::wstring& err) { return Load(preset, {}, err); }

    // Unloads everything: no preset and no effects. PresetPath() becomes empty.
    void Clear() {
        m_passes.clear();
        m_params.clear();
        m_presetPath.clear();
        m_effects.clear();
        m_watched.clear();
    }
    const std::vector<std::filesystem::path>& Effects() const { return m_effects; }
    // 0 = the preset, k = Effects()[k - 1].
    int PassStage(size_t i) const { return m_passes[i].stage; }
    // What a pass runs: "builtin:dlss" / "builtin:xess", or the shader's full path in lower case.
    std::wstring PassSource(size_t i) const {
        const PassDesc& d = m_passes[i].desc;
        return d.builtin.empty() ? ToLowerPath(d.shader) : L"builtin:" + std::wstring(d.builtin.begin(), d.builtin.end());
    }
    // The same for every pass a preset/effect file declares, without compiling anything.
    static std::vector<std::wstring> FileSources(const std::filesystem::path& file);
    static std::wstring ToLowerPath(const std::filesystem::path& p);

    bool SetParam(const std::wstring& name, float value);
    const std::vector<ShaderParam>& Params() const { return m_params; }
    std::vector<ShaderParam>& Params() { return m_params; } // values are read every frame
    const std::filesystem::path& PresetPath() const { return m_presetPath; }
    size_t PassCount() const { return m_passes.size(); }
    std::wstring PassName(size_t i) const {
        const std::string& b = m_passes[i].desc.builtin;
        if (b == "dlss") return L"NVIDIA DLSS (DLAA)";
        if (b == "xess") return L"Intel XeSS";
        return m_passes[i].desc.shader.stem().wstring();
    }
    // The builtin steps used by `builtin:dlss` / `builtin:xess` passes (owned by the app; may be unavailable).
    void SetDlss(DlssPass* dlss) { m_dlss = dlss; }
    void SetXess(XessPass* xess) { m_xess = xess; }
    bool UsesDlss() const {
        for (auto& p : m_passes)
            if (p.desc.builtin == "dlss") return true;
        return false;
    }
    bool UsesXess() const {
        for (auto& p : m_passes)
            if (p.desc.builtin == "xess") return true;
        return false;
    }
    int XessQuality() const {
        for (auto& p : m_passes)
            if (p.desc.builtin == "xess") return p.desc.xess.quality;
        return 106;
    }
    void SetXessQuality(int q) {
        for (auto& p : m_passes)
            if (p.desc.builtin == "xess") p.desc.xess.quality = q;
        if (m_xess) m_xess->Reset();
    }
    const std::vector<int>& PassParams(size_t i) const { return m_passes[i].paramIndex; }

    // Draws the unprocessed image over the left `split` fraction of the output, with a divider line.
    void DrawOriginalSplit(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* original, UINT origW, UINT origH,
                           ID3D11RenderTargetView* output, UINT outW, UINT outH, float split);

    // True if the preset, a shader or an #include changed on disk since Load.
    bool FilesChanged() const;
    // Marks the current on-disk state as seen (after a failed reload, so we don't retry in a loop).
    void AcknowledgeChanges();

    // inputSeq changes whenever the game delivered a new frame (temporal steps like DLSS use it).
    void Render(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* original, UINT origW, UINT origH,
                ID3D11RenderTargetView* output, UINT outW, UINT outH, UINT frameCount, float time,
                unsigned long long inputSeq = 0);

private:
    struct Pass {
        PassDesc desc;
        int stage = 0;
        ComPtr<ID3D11PixelShader> ps;
        std::vector<int> paramIndex; // cbuffer slot -> m_params index
        ComPtr<ID3D11Buffer> paramCB;
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11RenderTargetView> rtv;
        ComPtr<ID3D11ShaderResourceView> srv;
        UINT w = 0, h = 0;
    };

    bool CompilePass(Pass& pass, std::vector<ShaderParam>& params,
                     std::vector<std::filesystem::path>& watched, std::wstring& err);
    // Reads one preset/effect file and appends its passes (tagged with `stage`).
    bool LoadStage(const std::filesystem::path& file, int stage, std::vector<Pass>& passes,
                   std::vector<ShaderParam>& params, std::vector<std::filesystem::path>& watched, std::wstring& err);
    void EnsureTarget(Pass& pass, UINT w, UINT h);
    void DrawPass(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps, ID3D11Buffer* paramCB,
                  ID3D11ShaderResourceView* src, UINT srcW, UINT srcH,
                  ID3D11ShaderResourceView* original, UINT origW, UINT origH,
                  ID3D11RenderTargetView* rtv, UINT w, UINT h, UINT vpW, UINT vpH,
                  bool linear, UINT frameCount, float time, UINT passIndex);

    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11VertexShader> m_vs;
    ComPtr<ID3D11PixelShader> m_blit;
    ComPtr<ID3D11SamplerState> m_linear, m_point;
    ComPtr<ID3D11Buffer> m_builtins;
    DlssPass* m_dlss = nullptr;
    XessPass* m_xess = nullptr;
    ComPtr<ID3D11RasterizerState> m_scissorRS;

    std::filesystem::path m_presetPath;
    std::vector<std::filesystem::path> m_effects;
    std::vector<Pass> m_passes;
    std::vector<ShaderParam> m_params;
    std::vector<std::pair<std::filesystem::path, unsigned long long>> m_watched;
};

} // namespace lens
