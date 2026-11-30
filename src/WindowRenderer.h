#pragma once
#include "Capture.h"
#include "Config.h"
#include "GpuTimer.h"
#include "Overlay.h"
#include "ShaderChain.h"
#include "TargetTracker.h"
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace lens {

// Messages a window's render thread posts to the app's message window.
constexpr UINT WM_LENS_WINDOW = WM_APP + 10; // wParam: one of the events below, lParam: the game HWND
constexpr UINT WM_LENS_NOTIFY = WM_APP + 11; // a tray balloon is waiting (RenderShared::TakeNotes)
enum : WPARAM {
    kWindowEnded = 1,      // the window closed, or it couldn't be captured: remove it
    kOverlayRestacked = 2, // its overlay moved in the z-order: put the settings panel back on top
};

// Everything a window's render thread needs to know from the app, as one value. The app publishes
// a new copy whenever any of it changes; each thread picks it up the next time it wakes.
struct RenderSettings {
    std::shared_ptr<const CompiledChain> chain; // null = nothing to draw
    std::vector<float> params;                   // current values, in chain->params order
    bool enabled = true;
    ShowWhen showWhen = ShowWhen::Visible;
    bool includeTitleBar = false;
    int opacity = 100;
    int fpsCap = 0;
    bool vsync = false;
    bool captureCursor = false;
    HWND panel = nullptr;     // the settings panel while it's open (counts as the game having focus)
    HWND panelGame = nullptr; // the window the panel belongs to: draws the split view, times the GPU
    bool compare = false;
    float compareSplit = 0.5f;
    bool operator==(const RenderSettings&) const = default;
};

// Shared between the app's main thread and every window's render thread.
class RenderShared {
public:
    HWND mainWnd = nullptr; // set before any render thread starts, then never changed
    HINSTANCE inst = nullptr;
    LARGE_INTEGER qpcFreq{}, qpcStart{};
    std::atomic<int> windowCount{0}; // with several, each window's log lines carry its title

    // Main thread: replaces the settings. Returns true if they changed (or `force`).
    bool Publish(RenderSettings s, bool force);
    uint64_t Version() const { return m_version.load(std::memory_order_acquire); }
    RenderSettings Get(uint64_t& version) const;

    // One pending screenshot, taken from the next frame of `target` (null: whichever comes first).
    void RequestShot(const std::wstring& path, HWND target, bool notify);
    void CancelShotFor(HWND hwnd);
    bool ShotPendingFor(HWND hwnd) const;
    bool TakeShot(HWND hwnd, std::wstring& path, bool& notify);

    // Tray balloons from render threads; the main thread shows them.
    struct Note {
        std::wstring title, text;
        bool error = false;
    };
    void Notify(const std::wstring& title, const std::wstring& text, bool error);
    std::vector<Note> TakeNotes();

private:
    mutable std::mutex m_mutex;
    RenderSettings m_settings;
    std::atomic<uint64_t> m_version{1};
    std::atomic<bool> m_shotPending{false};
    std::wstring m_shotPath;
    HWND m_shotTarget = nullptr;
    bool m_shotNotify = false;
    std::vector<Note> m_notes;
};

// Draws over one window on a thread of its own, with its own GPU device: it captures the window,
// runs the shader chain and shows the result in that window's overlay. Each window wakes the
// moment its own frame arrives, so windows never wait for each other (or for the app's tray,
// hotkeys and settings panel, which stay on the main thread).
class WindowRenderer {
public:
    WindowRenderer(HWND hwnd, std::wstring title, RenderShared& shared, bool excludeFromCapture);
    ~WindowRenderer();
    WindowRenderer(const WindowRenderer&) = delete;
    WindowRenderer& operator=(const WindowRenderer&) = delete;

    void Start();
    void Stop(); // asks the thread to finish and waits for it
    void Wake() { SetEvent(m_wake); } // settings, or this window's own switch, changed

    // Thread-safe reads and writes for the main thread.
    HWND Hwnd() const { return m_hwnd; }
    void SetOff(bool off) { m_off = off; Wake(); } // effect switched off for just this window
    bool Off() const { return m_off; }
    bool Ended() const { return m_ended; }
    bool OverlayVisible() const { return m_overlayVisible; }
    HWND OverlayHwnd() const { return m_overlayHwnd; }
    UINT ImageWidth() const { return m_imageW; }
    UINT ImageHeight() const { return m_imageH; }
    uint64_t Captured() const { return m_capturedTotal; } // frames picked up so far
    uint64_t Rendered() const { return m_renderedTotal; } // frames shown so far
    float GpuMs() const { return m_gpuMs; }

private:
    // Everything below runs on the window's own thread.
    void Run();
    bool Init();
    void Shutdown();
    void Sync(bool force);
    void Tick();
    void UpdateOverlay();
    bool PullFrame();
    void RenderFrame();
    void LogRates(ULONGLONG now);
    bool EffectOn() const { return m_set.enabled && !m_off; }
    bool PanelsGame() const { return m_set.panel && m_set.panelGame == m_hwnd; }

    const HWND m_hwnd;
    const std::wstring m_title;
    RenderShared& m_shared;
    const bool m_excludeFromCapture;
    HANDLE m_wake = nullptr;
    std::thread m_thread;

    std::atomic<bool> m_stop{false}, m_off{false}, m_ended{false}, m_overlayVisible{false};
    std::atomic<HWND> m_overlayHwnd{nullptr};
    std::atomic<UINT> m_imageW{0}, m_imageH{0};
    std::atomic<uint64_t> m_capturedTotal{0}, m_renderedTotal{0};
    std::atomic<float> m_gpuMs{0};

    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_ctx;
    HANDLE m_mmcss = nullptr;
    HANDLE m_timer = nullptr; // wakes the thread when the FPS cap lets a held-back frame through
    WindowCapture m_capture;
    TargetTracker m_tracker;
    Overlay m_overlay;
    ShaderChain m_chain;
    ShaderChain::Targets m_images;
    GpuTimer m_gpuTimer;
    RenderSettings m_set;
    uint64_t m_version = 0;

    // The client area from the newest captured frame: the shaders' input.
    ComPtr<ID3D11Texture2D> m_original;
    ComPtr<ID3D11ShaderResourceView> m_originalSrv;
    UINT m_origW = 0, m_origH = 0;
    bool m_haveFrame = false;
    bool m_needsRender = false;
    bool m_poke = false; // woken on purpose: re-check the overlay right away
    TargetGeometry m_geo{};
    UINT m_frames = 0;
    LONGLONG m_lastRenderQpc = 0;
    ULONGLONG m_captureRetry = 0, m_lastPoll = 0, m_attachTime = 0;

    // Frame-rate lines in the log: every 10 s for the first minute, then every 5 min.
    UINT m_statCapture = 0, m_statRender = 0, m_statReplaced = 0;
    double m_statWakeMs = 0, m_statWakeMax = 0, m_statWorkMs = 0, m_statWorkMax = 0; // sums and maxima
    LONGLONG m_pullQpc = 0, m_arrivalQpc = 0; // when the frame being drawn arrived / was picked up
    ULONGLONG m_statStart = 0;
};

} // namespace lens
