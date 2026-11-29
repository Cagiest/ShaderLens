#pragma once
#include "Capture.h"
#include "Config.h"
#include "GpuTimer.h"
#include "Overlay.h"
#include "Panel.h"
#include "ShaderChain.h"
#include "TargetTracker.h"
#include "Tray.h"
#include "WindowFinder.h"
#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace lens {

// One window ShaderLens draws over: its capture, its glass layer (the overlay) and the images the
// shaders work on. Every window that matches the target (e.g. each open Roblox) gets one; they all
// share the settings and the compiled shader chain.
struct GameWindow {
    HWND hwnd = nullptr;
    std::wstring title;  // for the log, the tray and the panel
    bool manual = false; // picked by hand, not matched by the target or profile
    bool off = false;    // effect switched off for just this window (toggle hotkey while it's focused)

    WindowCapture capture;
    TargetTracker tracker;
    Overlay overlay;
    ShaderChain::Targets images; // the chain's in-between images, sized for this window

    // The client area from the newest captured frame: the shaders' input.
    ComPtr<ID3D11Texture2D> original;
    ComPtr<ID3D11ShaderResourceView> originalSrv;
    UINT origW = 0, origH = 0;
    bool haveFrame = false;
    bool needsRender = false;
    TargetGeometry geo{};
    UINT frames = 0;
    LONGLONG lastRenderQpc = 0;
    ULONGLONG captureRetry = 0; // last failed capture start (retried every 2 s)
    ULONGLONG lastPoll = 0, attachTime = 0;

    // Frame-rate lines in the log: every 10 s for the first minute after attaching, then every 5 min.
    UINT statCapture = 0, statRender = 0, statReplaced = 0;
    double statWakeMs = 0, statWakeMax = 0, statWorkMs = 0, statWorkMax = 0; // sums and maxima
    LONGLONG pullQpc = 0, arrivalQpc = 0; // when the frame being drawn arrived / was picked up
    ULONGLONG statStart = 0;
};

class App {
public:
    int Run(HINSTANCE inst, std::vector<std::wstring> args, Config cfg);

private:
    // App.cpp: core loop
    bool InitD3D();
    bool CreateMessageWindow();
    void Tick();
    void TryAttach();
    GameWindow* AddWindow(HWND hwnd, bool manual); // starts drawing over one more window
    void RemoveWindow(HWND hwnd);
    void DetachAll();
    void JoinMatchingWindows();           // adds the target's other windows (a second Roblox, ...)
    TargetSpec JoinSpec() const;          // what other windows must match to join; empty = none
    GameWindow* WindowFor(HWND hwnd) const;
    GameWindow* FocusedWindow() const;    // the attached window you're using (or the panel's), if any
    GameWindow* PanelWindow() const;      // the window the settings panel belongs to
    void TickWindow(GameWindow& w, ULONGLONG now, LONGLONG& timerWait, bool& polled);
    void LogRates(GameWindow& w, ULONGLONG now);
    void UpdateOverlay(GameWindow& w);
    void UpdateOverlays();
    bool PullFrame(GameWindow& w);        // copies the window's client area of the newest frame into w.original
    void RenderFrame(GameWindow& w);
    void RequestRender() { for (auto& w : m_windows) w->needsRender = true; }
    void HideOverlays() { for (auto& w : m_windows) w->overlay.Hide(); }
    bool AnyOverlayVisible() const;
    bool IsExcluded(HWND h) const { return std::find(m_excluded.begin(), m_excluded.end(), h) != m_excluded.end(); }
    void ApplyOpacity() { for (auto& w : m_windows) w->overlay.SetOpacity(m_cfg.opacity); }
    std::wstring AttachedSummary() const; // "Roblox", "Roblox + 1 more window", or empty
    void RaisePriority();
    bool OverlayWanted() const { return m_chain.PassCount() > 0; }
    bool EffectOn(const GameWindow& w) const { return m_enabled && !w.off; }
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
    void ToggleEffect();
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
    ShaderChain m_chain;
    Tray m_tray;
    bool m_panelTest = false;             // SHADERLENS_TEST_PANEL: open the panel after attaching, without focus

    static constexpr size_t kMaxWindows = 16;
    std::vector<std::unique_ptr<GameWindow>> m_windows; // first = the one attached first
    std::vector<HWND> m_excluded;         // matching windows you detached by hand: they don't rejoin
    HWND m_panelGame = nullptr;           // the window the settings panel is over
    ULONGLONG m_lastJoinScan = 0;

    bool m_enabled = true;
    std::wstring m_pendingShot; // PNG path to write on the next rendered frame
    HWND m_shotGame = nullptr;  // ...of this window (null = the first one drawn)
    UINT m_frameCount = 0;
    LARGE_INTEGER m_qpcFreq{}, m_qpcStart{};
    ULONGLONG m_lastSearch = 0, m_lastReloadCheck = 0, m_waitStart = 0;
    HANDLE m_renderTimer = nullptr;        // wakes the loop when the FPS cap lets a held-back frame through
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
    UINT m_captureCount = 0, m_renderCount = 0; // the panel's window, for its frame rates
    int m_captureFps = 0, m_renderFps = 0;
    ULONGLONG m_fpsWindowStart = 0;
    ULONGLONG m_attachTime = 0;           // when the first window was attached
};

} // namespace lens
