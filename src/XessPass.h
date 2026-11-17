#pragma once
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <string>
#include "XessBridge.h"

namespace lens {

using Microsoft::WRL::ComPtr;

struct XessSettings {
    int quality = 106;        // xess_quality_settings_t: AA=106 (native), QUALITY=103, BALANCED=102, PERFORMANCE=101
    float stillBias = 0.2f;   // motion estimation: how strongly "no motion" wins (protects HUD/UI)
    float smoothness = 0.002f;
};

// The builtin:xess preset step: runs Intel XeSS Super Resolution on a captured frame.
//
// Like the DLSS pass, a game would hand XeSS its real motion vectors and depth; ShaderLens only has
// the finished image, so this pass estimates motion from the picture (shaders\dlss-guides.hlsl) and
// uses a flat depth stand-in. XeSS itself is a Direct3D 12 technology, run through XessBridge; this
// class owns the D3D11 guide generation and renders the inputs straight into the bridge's shared
// textures. From the chain's point of view input and output are the same size (like DLAA): the
// quality setting only changes the resolution XeSS reconstructs from internally.
class XessPass {
public:
    bool Init(ID3D11Device* device);
    void Release();

    ID3D11ShaderResourceView* Evaluate(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* input, UINT w, UINT h,
                                       unsigned long long inputSeq, const XessSettings& settings);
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
    static constexpr int kLevels = 4; // brightness pyramid at 1/2, 1/4, 1/8, 1/16 of the input

    bool CompileShaders();
    bool EnsureTargets(UINT inW, UINT inH);
    bool MakeTarget(Target& t, UINT w, UINT h, DXGI_FORMAT format);
    void Draw(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps, std::initializer_list<ID3D11ShaderResourceView*> srvs,
              std::initializer_list<ID3D11RenderTargetView*> rtvs, UINT w, UINT h);
    void SetGuideConstants(ID3D11DeviceContext* ctx, const Target& level, float scale, int radius, bool hasCoarse,
                           const XessSettings& s);
    void Fail(const std::wstring& why);

    ComPtr<ID3D11Device> m_device;
    XessBridge m_bridge;
    ComPtr<ID3D11VertexShader> m_vs;
    ComPtr<ID3D11PixelShader> m_psBlit, m_psLumaFromColor, m_psLumaDown, m_psFlow, m_psFinalize;
    ComPtr<ID3D11SamplerState> m_linear;
    ComPtr<ID3D11Buffer> m_cb;

    Target m_lum[2][kLevels]; // current / previous pyramids, swapped every frame
    Target m_flow[kLevels];
    Target m_maskDump;        // Finalize writes a trust mask we don't use here; this catches it
    int m_cur = 0;
    UINT m_inW = 0, m_inH = 0;

    bool m_shadersOk = false;
    bool m_failed = false;
    bool m_reset = true;
    bool m_haveOutput = false;
    bool m_loggedRunning = false;
    ID3D11ShaderResourceView* m_lastOutput = nullptr;
    unsigned long long m_lastSeq = ~0ull;
    unsigned m_framesSinceReset = 0;
    int m_lastQuality = 106;
    std::wstring m_error;
};

} // namespace lens
