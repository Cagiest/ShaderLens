#pragma once
#include "Capture.h"
#include "Config.h"
#include "GpuTimer.h"
#include "Overlay.h"
#include "Panel.h"
#include "DlssPass.h"
#include "XessPass.h"
#include "Streamline.h"
#include "ShaderChain.h"
#include "TargetTracker.h"
#include "Tray.h"
#include "UiRemover.h"
#include "NeuralFill.h"
#include "UiBoxEditor.h"
#include "WindowFinder.h"
#include <filesystem>
#include <string>
#include <vector>

namespace lens {

class App {
public:
    int Run(HINSTANCE inst, std::vector<std::wstring> args, Config cfg);

private:
    // App.cpp: core loop
    bool InitD3D();
    bool CreateMessageWindow();
    void Tick();
    void TryAttach();
    void AttachToWindow(HWND hwnd, bool manual);
    void DetachTarget();
    void UpdateOverlay();
    bool PullFrame();
    bool PrepareOriginal(UINT& w, UINT& h); // crops the latest frame into m_original
    void RenderFrame();
    void ApplyUiRemoveSetting();          // reads [ui_remove] from the profile (or settings.ini)
    bool OverlayWanted() const { return m_chain.PassCount() > 0 || m_ui.Active() || m_boxEditor.IsOpen(); }
    void StartBoxEditing();               // full-size Remove UI box editor over the game
    void PollBoxEditor();
    void LaunchTarget();
    void CheckHotReload();

    // Auto mode (started without a target): attach to any running game that has a profile.
    void RefreshAutoProfiles();
    bool TryAutoAttach();
    bool ActivateProfile(const std::filesystem::path& profile);
    void RestoreBaseConfig();
    std::wstring AutoProfileNames() const;

    // AppUi.cpp: presets, hotkeys, tray menu, commands
    // Preset (empty = none) plus the added effects; on failure the current chain stays.
    bool LoadChain(const std::filesystem::path& preset, std::vector<std::filesystem::path> effects);
    bool LoadPreset(const std::filesystem::path& path, bool quiet); // keeps the added effects
    void ClearPreset(bool quiet);       // the built-in "None" preset (added effects stay)
    bool SetEffects(const std::vector<std::filesystem::path>& effects);
    void ApplyPresetSetting();          // loads m_cfg.preset ("none"/empty = None)
    bool PresetIsNone() const { return m_chain.PresetPath().empty(); }
    void CyclePreset(int dir);
    void SetEnabled(bool enabled);
    void ReloadProfile();
    void RegisterHotkeys();
    void UnregisterHotkeys();
    void PollHotkeys();
    void FireHotkey(int id, bool viaPoll);
    const Hotkey* HotkeyFor(int id) const;
    void ShowTrayMenu();
    void OnCommand(UINT id);
    void UpdateTooltip();
    void RequestScreenshot();
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    // AppPanel.cpp: in-game settings panel
    void TogglePanel();
    void OpenPanel(bool takeFocus = true);
    void ClosePanel(bool returnFocusToGame);
    void PlacePanel(); // keeps the open panel inside the game, hidden while the game is
    void RenderPanel();
    void DrawPanel();
    void DrawParameters();
    void DrawEffects();                   // added effects: list, reorder, remove, "Add effect"
    void RefreshEffectList();
    std::string EffectName(const std::filesystem::path& effect) const;
    void DrawAttachSection();
    void DrawSaveSection();
    void DrawUiRemoveSection();
    void SetParamOverride(const std::string& name, float value);
    void RemoveParamOverride(const std::string& name);
    bool SaveToProfile();
    bool SaveAsGlobalDefault();
    bool CreateProfile(const std::wstring& name);
    bool SavePresetAs(const std::wstring& name);
    void PanelStatus(const std::string& text, bool error = false);

    Config m_cfg;
    std::vector<std::wstring> m_args;
    HINSTANCE m_inst = nullptr;
    HWND m_msgWnd = nullptr;
    UINT m_taskbarCreatedMsg = 0;
    bool m_running = true;
    int m_exitCode = 0;

    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_ctx;
    Overlay m_overlay;
    WindowCapture m_capture;
    TargetTracker m_tracker;
    ShaderChain m_chain;
    Tray m_tray;
    Streamline m_streamline;
    DlssPass m_dlss;
    XessPass m_xess;
    UiRemover m_ui;
    NeuralFill m_neural;
    UiBoxEditor m_boxEditor;
    bool m_boxEditRequested = false;
    bool m_boxEditTest = false;           // SHADERLENS_TEST_BOXEDITOR: open after attaching, never take focus
    bool m_boxEditTestDone = false;
    bool m_panelTest = false;             // SHADERLENS_TEST_PANEL: open the panel after attaching, without focus
    ULONGLONG m_boxEditorRefresh = 0;
    unsigned long long m_captureSeq = 0; // bumps on every new game frame

    // Remove UI section of the panel
    int m_uiSelected = -1;
    bool m_uiDragging = false;
    float m_uiDragX = 0, m_uiDragY = 0;  // drag start, 0..1 of the image
    bool m_uiThumbResult = false;        // preview shows the result instead of the original
    ULONGLONG m_uiThumbTime = 0;

    // Latest captured frame (full window) and the cropped client area fed to the shaders.
    ComPtr<ID3D11Texture2D> m_frameCopy;
    UINT m_frameW = 0, m_frameH = 0;
    ComPtr<ID3D11Texture2D> m_original;
    ComPtr<ID3D11ShaderResourceView> m_originalSrv;
    UINT m_origW = 0, m_origH = 0;
    bool m_haveFrame = false;
    TargetGeometry m_geo{};

    bool m_enabled = true;
    bool m_needsRender = false;
    bool m_manualTarget = false;
    std::wstring m_targetTitle;
    std::wstring m_pendingShot; // PNG path to write on the next rendered frame
    UINT m_frameCount = 0;
    LARGE_INTEGER m_qpcFreq{}, m_qpcStart{};
    ULONGLONG m_lastSearch = 0, m_lastPoll = 0, m_lastReloadCheck = 0, m_waitStart = 0;
    LONGLONG m_lastRenderQpc = 0;
    bool m_searchedOnce = false;
    DWORD m_launchedPid = 0;
    unsigned long long m_profileTime = 0;

    std::vector<std::filesystem::path> m_presets;
    struct EffectInfo {
        std::filesystem::path path;
        std::string name, desc;
        std::vector<std::wstring> sources; // ShaderChain::FileSources
    };
    std::vector<EffectInfo> m_effectList; // effects\*.preset, for "Add effect"
    std::vector<HWND> m_menuWindows;
    bool m_autoMode = false;
    std::vector<std::wstring> m_baseArgs;  // command line before any auto-picked profile
    std::vector<AutoProfile> m_autoProfiles;
    ULONGLONG m_autoProfilesTime = 0;
    std::vector<WindowInfo> m_panelWindows; // "Attach to window" list in the panel
    bool m_hotkeyHeld[16] = {};         // poll fallback: was the combo down last loop?
    ULONGLONG m_hotkeyFired[16] = {};   // last time each hotkey ran (de-duplicates the two paths)

    // Settings panel state
    Panel m_panel;
    GpuTimer m_gpuTimer;
    bool m_compare = false;
    float m_compareSplit = 0.5f;
    bool m_panelDirty = false;
    bool m_panelCloseRequested = false;
    bool m_confirmOverwrite = false;
    char m_newPresetName[64] = {};
    char m_newProfileName[64] = {};
    std::string m_panelStatus;
    bool m_panelStatusError = false;
    ULONGLONG m_panelStatusTime = 0;
    UINT m_captureCount = 0, m_renderCount = 0;
    int m_captureFps = 0, m_renderFps = 0;
    ULONGLONG m_fpsWindowStart = 0;
    // Frame-rate lines in the log: every 10 s for the first minute after attaching, then every 5 min.
    UINT m_statCapture = 0, m_statRender = 0;
    ULONGLONG m_statStart = 0, m_attachTime = 0;
};

} // namespace lens
