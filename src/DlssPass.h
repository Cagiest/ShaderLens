#pragma once
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <string>

namespace lens {

using Microsoft::WRL::ComPtr;
class Streamline;

struct DlssSettings {
    int preset = 11;          // sl::DLSSPreset: J=10, K=11 (default for DLAA), L=12, M=13
    float stillBias = 0.2f;   // motion estimation: how strongly "no motion" wins (protects HUD/UI)
    float smoothness = 0.002f;
    bool neuralRendering = false; // DLSS 5 slot: requested by the preset, not available yet
};

// The builtin:dlss preset step: runs NVIDIA DLSS in DLAA mode on a captured frame.
//
// A game hands DLSS its real motion vectors and depth. ShaderLens only has the finished image, so
// this pass makes its own guides first (shaders\dlss-guides.hlsl): motion vectors from
// coarse-to-fine block matching against the previous frame, a mask where that estimate is
// unreliable, and a flat depth stand-in.
class DlssPass {
public:
    bool Init(ID3D11Device* device, Streamline* sl);
    void Release(); // before Streamline shuts down

    // Returns the DLSS result (w x h), or `input` unchanged if DLSS isn't available. A repeated
    // `inputSeq` (no new game frame) reuses the last result instead of re-running DLSS.
    ID3D11ShaderResourceView* Evaluate(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* input, UINT w, UINT h,
                                       unsigned long long inputSeq, const DlssSettings& settings);
    void Reset() { m_reset = true; }

    bool Available() const;
    std::wstring Status() const;

private:
    struct Target {
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11RenderTargetView> rtv;
        ComPtr<ID3D11ShaderResourceView> srv;
        UINT w = 0, h = 0;
    };
    static constexpr int kLevels = 4; // brightness pyramid at 1/2, 1/4, 1/8, 1/16

    bool CompileShaders();
    bool EnsureTargets(UINT w, UINT h);
    bool MakeTarget(Target& t, UINT w, UINT h, DXGI_FORMAT format, UINT extraBind = 0);
    void Draw(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps, std::initializer_list<ID3D11ShaderResourceView*> srvs,
              std::initializer_list<ID3D11RenderTargetView*> rtvs, UINT w, UINT h);
    void SetGuideConstants(ID3D11DeviceContext* ctx, const Target& level, float scale, int radius, bool hasCoarse,
                           const DlssSettings& s);
    bool RunDlss(ID3D11DeviceContext* ctx, UINT w, UINT h, const DlssSettings& s);
    void Fail(const std::wstring& why);

    ComPtr<ID3D11Device> m_device;
    Streamline* m_sl = nullptr;
    ComPtr<ID3D11VertexShader> m_vs;
    ComPtr<ID3D11PixelShader> m_psBlit, m_psLumaFromColor, m_psLumaDown, m_psFlow, m_psFinalize;
    ComPtr<ID3D11SamplerState> m_linear;
    ComPtr<ID3D11Buffer> m_cb;

    Target m_color, m_mv, m_mask, m_depth, m_output;
    Target m_lum[2][kLevels]; // current / previous pyramids, swapped every frame
    Target m_flow[kLevels];
    int m_cur = 0;
    UINT m_w = 0, m_h = 0;

    bool m_shadersOk = false;
    bool m_failed = false;
    bool m_reset = true;
    bool m_haveOutput = false;
    bool m_loggedRunning = false;
    bool m_nrRequested = false;
    unsigned long long m_lastSeq = ~0ull;
    unsigned m_framesSinceReset = 0;
    uint32_t m_frameIndex = 0;
    int m_lastPreset = 11;
    std::wstring m_error;
};

} // namespace lens
