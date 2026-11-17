#pragma once
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <string>
#include <vector>

namespace lens {

using Microsoft::WRL::ComPtr;

// One stretch of a box measured on its own. A long box (a row of bars) is cut into sections at the
// bars' edges, so each bar gets its own look and the gaps between them are left alone.
struct UiSection {
    float start = 0, end = 1; // along the box's long axis, 0..1 of the box
    int state = 0;            // 0 = measuring, 1 = see-through panel measured, 2 = no panel here
    bool linear = false;      // the game blends this UI in linear light (detected)
    float gain[3] = {1, 1, 1};
    float offset[3] = {0, 0, 0};
};

// One translucent UI panel (or a group of panels that share a look) the user boxed in the panel.
struct UiBox {
    float x = 0, y = 0, w = 0, h = 0; // 0..1 of the captured client area

    // Manual blend (used when `manual`): panel opacity and colour.
    bool manual = false;
    float opacity = 0.5f;
    float color[3] = {0.1f, 0.1f, 0.1f};

    // Show text/icons/outlines inside the box as the game drew them; remove only the background.
    bool keepText = false;
    // Scales the measured opacity: below 1 removes less (if the result looks too bright).
    float strength = 1.0f;
    // Recolour: after the panel is taken out, draw a new one in this colour and opacity (the text
    // stays on top when keepText is on).
    bool recolour = false;
    float recolourColor[3] = {0.1f, 0.1f, 0.1f};
    float recolourOpacity = 0.5f;

    // Measured blend per section:  captured = gain * scene + offset  per channel. Saved in the
    // profile so the next session can un-blend straight away.
    int axis = 0;             // sections run along x (0) or y (1)
    bool segmented = false;   // sections were cut at the panels' edges (long boxes only)
    std::vector<UiSection> sections = {UiSection{}};

    // Summary of the sections, for the panel and editor: any section measured, average blend.
    bool calibrated = false;
    float gain[3] = {1, 1, 1};
    float offset[3] = {0, 0, 0};
};

struct UiRemoveSettings {
    bool enabled = false;
    std::vector<UiBox> boxes;
};

// "Remove UI": takes translucent UI panels out of the captured image by reversing their blend,
// and fills the solid parts (text, outlines, icons) from the recovered scene around them.
// Runs on the captured frame before the preset's shader chain. See shaders\ui-remove.hlsl.
class UiRemover {
public:
    static constexpr int kMaxBoxes = 8;
    static constexpr int kMaxSections = 16; // per box

    bool Init(ID3D11Device* device);
    void Release();

    UiRemoveSettings& Settings() { return m_settings; }
    void SetSettings(const UiRemoveSettings& s);
    bool Active() const { return m_settings.enabled && !m_settings.boxes.empty() && m_ok; }
    bool ShadersOk() const { return m_ok; }
    const std::wstring& Error() const { return m_error; }

    // The frame with UI removed, or `input` itself when inactive.
    ID3D11ShaderResourceView* Process(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* input, UINT w, UINT h,
                                      unsigned long long seq);

    // Debug view: solid UI that gets filled is tinted red.
    bool showMask = false;
    int debugView = 0; // developer views: 2 = each text test in its own colour, 3 = the AI layer

    // Panel helpers -------------------------------------------------------------------------
    // A small copy of `input` (or of the last result) for the panel's preview, alpha forced to 1.
    void UpdateThumbnail(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* input, UINT w, UINT h, bool result);
    ID3D11ShaderResourceView* Thumbnail() const { return m_thumb.srv.Get(); }
    // Moves a box's edges onto the strongest straight outline nearby (needs a few frames of stats).
    bool SnapBox(ID3D11DeviceContext* ctx, UiBox& box);
    void ForgetCalibration(int box);
    // Human-readable state of one box ("Measuring...", "Opacity 52%").
    std::string BoxStatus(int box) const;
    // The box's edges don't sit on a see-through panel (see FitBlend).
    bool NoPanel(int box) const { return box >= 0 && box < kMaxBoxes && m_noPanel[box]; }
    // Camera-motion level at the box from the latest measurement (0 = nothing moving).
    float BoxMotion(int box) const { return box >= 0 && box < kMaxBoxes ? m_motion[box] : 0; }
    // True once after a box became measured, so the panel can mark the profile unsaved.
    bool ConsumeNewlyCalibrated() { bool v = m_newlyCalibrated; m_newlyCalibrated = false; return v; }

    // Neural fill (optional): an RGBA texture at the frame's size, a = coverage.
    void SetNeuralFill(ID3D11ShaderResourceView* srv) { m_neural = srv; }
    // The stable solid-UI mask (R16F, frame size) and recovered colour, for the neural fill.
    ID3D11ShaderResourceView* MaskSrv() const { return m_mask[m_maskCur].srv.Get(); }
    ID3D11Texture2D* MaskTex() const { return m_mask[m_maskCur].tex.Get(); }
    ID3D11Texture2D* ColorTex() const { return m_color.tex.Get(); }
    UINT Width() const { return m_w; }
    UINT Height() const { return m_h; }

private:
    struct Target {
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11RenderTargetView> rtv;
        ComPtr<ID3D11ShaderResourceView> srv;
        UINT w = 0, h = 0;
    };

    bool CompileShaders();
    bool MakeTarget(Target& t, UINT w, UINT h, DXGI_FORMAT format);
    bool EnsureTargets(UINT w, UINT h);
    void Upload(ID3D11DeviceContext* ctx, UINT targetW, UINT targetH, UINT srcW, UINT srcH, float blend);
    void Draw(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps, std::initializer_list<ID3D11ShaderResourceView*> srvs,
              std::initializer_list<ID3D11RenderTargetView*> rtvs, UINT w, UINT h);
    void ReadCalibration(ID3D11DeviceContext* ctx);
    void Clear(ID3D11DeviceContext* ctx, Target& t);

    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11VertexShader> m_vs;
    ComPtr<ID3D11PixelShader> m_psStats, m_psCalibrate, m_psUnblend, m_psMask, m_psDown0, m_psDown, m_psTop, m_psUp,
        m_psComposite, m_psThumb, m_psShiftCost, m_psShiftPick;
    ComPtr<ID3D11SamplerState> m_linear;
    ComPtr<ID3D11Buffer> m_cb;

    Target m_mean[2], m_msq[2];
    int m_statCur = 0;
    Target m_calib;
    ComPtr<ID3D11Texture2D> m_calibStaging[2];
    bool m_calibPending[2] = {};
    int m_calibRing = 0;
    Target m_color, m_rawMask, m_mask[2];
    int m_maskCur = 0;
    std::vector<Target> m_pull, m_fill;
    Target m_out, m_thumb;
    Target m_shiftCost, m_shift; // AI-fill motion compensation
    ComPtr<ID3D11Texture2D> m_meanStaging;
    ID3D11ShaderResourceView* m_neural = nullptr;

    UINT m_w = 0, m_h = 0, m_sw = 0, m_sh = 0;
    unsigned long long m_lastSeq = ~0ull;
    unsigned m_framesSeen = 0;
    unsigned m_sinceCalib = 0;
    float m_motion[kMaxBoxes] = {};
    float m_samples[kMaxBoxes] = {};
    std::vector<std::array<float, 6>> m_lastPair[kMaxBoxes]; // per edge sample: the last pair kept
    // Edge pairs (outside x, inside y) collected over the last few seconds, per section.
    struct Pair { float x[3], y[3]; };
    std::vector<std::vector<Pair>> m_secPairs[kMaxBoxes]; // per section
    std::vector<size_t> m_secNext[kMaxBoxes];
    enum class Fit { None, NoPanel, Ok };
    Fit FitBlend(const std::vector<Pair>& pairs, bool linear, float gain[3], float offset[3], int& inliers);
    int CountAgreeing(const std::vector<Pair>& pairs, bool linear, const float gain[3], const float offset[3]) const;
    void UpdateSummary(UiBox& box);
    bool Segment(ID3D11DeviceContext* ctx, UiBox& box); // cut a long box at its panels' edges
    void MergeAlike(int b, UiBox& box);                 // join neighbouring sections that measured the same
    bool ReadMeanLuma(ID3D11DeviceContext* ctx, std::vector<float>& lum); // half-res long-term mean
    unsigned m_rng = 0x9E3779B9u;
    unsigned m_fitTick = 0;
    bool m_noPanel[kMaxBoxes] = {};
    bool m_newlyCalibrated = false;
    bool m_ok = false;
    std::wstring m_error;
    UiRemoveSettings m_settings;
};

} // namespace lens
