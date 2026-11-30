#pragma once
#include <windows.h>
#include <d3d11_1.h>
#include <wrl/client.h>
#include <filesystem>
#include <memory>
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
    bool filterLinear = true;
    bool hasScale = false;
    ScaleType typeX = ScaleType::Source, typeY = ScaleType::Source;
    float scaleX = 1, scaleY = 1;
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
};

// A loaded chain in a form that belongs to no GPU device: the compiled bytecode and settings of
// every pass. Each window's render thread builds its own working copy from it on its own device
// (ShaderChain::Build), without reading or compiling anything. Never changed once published.
struct CompiledChain {
    struct Pass {
        PassDesc desc;
        int stage = 0;
        ComPtr<ID3DBlob> code;
        std::vector<int> paramIndex;
    };
    std::vector<Pass> passes;
    std::vector<ShaderParam> params;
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
        m_compiled.reset();
    }

    // What Load produced, for other devices (null after Clear or before any Load).
    std::shared_ptr<const CompiledChain> Compiled() const { return m_compiled; }
    // Makes this chain (on its own device) a copy of `compiled`.
    bool Build(const CompiledChain& compiled, std::wstring& err);
    const std::vector<std::filesystem::path>& Effects() const { return m_effects; }
    // 0 = the preset, k = Effects()[k - 1].
    int PassStage(size_t i) const { return m_passes[i].stage; }
    // What a pass runs: the shader's full path in lower case.
    std::wstring PassSource(size_t i) const { return ToLowerPath(m_passes[i].desc.shader); }
    // The same for every pass a preset/effect file declares, without compiling anything.
    static std::vector<std::wstring> FileSources(const std::filesystem::path& file);
    static std::wstring ToLowerPath(const std::filesystem::path& p);

    bool SetParam(const std::wstring& name, float value);
    const std::vector<ShaderParam>& Params() const { return m_params; }
    std::vector<ShaderParam>& Params() { return m_params; } // values are read every frame
    const std::filesystem::path& PresetPath() const { return m_presetPath; }
    size_t PassCount() const { return m_passes.size(); }
    std::wstring PassName(size_t i) const { return m_passes[i].desc.shader.stem().wstring(); }
    const std::vector<int>& PassParams(size_t i) const { return m_passes[i].paramIndex; }

    // Draws the unprocessed image over the left `split` fraction of the output, with a divider line.
    void DrawOriginalSplit(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* original, UINT origW, UINT origH,
                           ID3D11RenderTargetView* output, UINT outW, UINT outH, float split);

    // True if the preset, a shader or an #include changed on disk since Load.
    bool FilesChanged() const;
    // Marks the current on-disk state as seen (after a failed reload, so we don't retry in a loop).
    void AcknowledgeChanges();

    // The in-between images of one output (one window). Each window keeps its own, so several
    // windows of different sizes share the compiled chain without resizing these every frame.
    struct Targets {
        struct Image {
            ComPtr<ID3D11Texture2D> tex;
            ComPtr<ID3D11RenderTargetView> rtv;
            ComPtr<ID3D11ShaderResourceView> srv;
            UINT w = 0, h = 0;
            DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        };
        std::vector<Image> images; // one per pass
    };

    void Render(ID3D11DeviceContext* ctx, Targets& targets, ID3D11ShaderResourceView* original, UINT origW,
                UINT origH, ID3D11RenderTargetView* output, UINT outW, UINT outH, UINT frameCount, float time);

private:
    struct Pass {
        PassDesc desc;
        int stage = 0;
        ComPtr<ID3DBlob> code;
        ComPtr<ID3D11PixelShader> ps;
        std::vector<int> paramIndex; // cbuffer slot -> m_params index
        ComPtr<ID3D11Buffer> paramCB;
    };
    bool CreateParamBuffer(Pass& pass);

    bool CompilePass(Pass& pass, std::vector<ShaderParam>& params,
                     std::vector<std::filesystem::path>& watched, std::wstring& err);
    // Reads one preset/effect file and appends its passes (tagged with `stage`).
    bool LoadStage(const std::filesystem::path& file, int stage, std::vector<Pass>& passes,
                   std::vector<ShaderParam>& params, std::vector<std::filesystem::path>& watched, std::wstring& err);
    void EnsureTarget(Targets::Image& img, DXGI_FORMAT format, UINT w, UINT h);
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
    ComPtr<ID3D11RasterizerState> m_scissorRS;

    std::filesystem::path m_presetPath;
    std::vector<std::filesystem::path> m_effects;
    std::vector<Pass> m_passes;
    std::vector<ShaderParam> m_params;
    std::vector<std::pair<std::filesystem::path, unsigned long long>> m_watched;
    std::shared_ptr<const CompiledChain> m_compiled;
};

} // namespace lens
