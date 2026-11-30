#include "WindowRenderer.h"
#include "Log.h"
#include "Screenshot.h"
#include <avrt.h>
#include <winrt/base.h>
#include <algorithm>

namespace lens {

// ---------------------------------------------------------------------------------------------
// RenderShared

bool RenderShared::Publish(RenderSettings s, bool force) {
    std::lock_guard lock(m_mutex);
    if (!force && s == m_settings) return false;
    m_settings = std::move(s);
    m_version.fetch_add(1, std::memory_order_release);
    return true;
}

RenderSettings RenderShared::Get(uint64_t& version) const {
    std::lock_guard lock(m_mutex);
    version = m_version.load(std::memory_order_relaxed);
    return m_settings;
}

void RenderShared::RequestShot(const std::wstring& path, HWND target, bool notify) {
    std::lock_guard lock(m_mutex);
    m_shotPath = path;
    m_shotTarget = target;
    m_shotNotify = notify;
    m_shotPending = true;
}

void RenderShared::CancelShotFor(HWND hwnd) {
    std::lock_guard lock(m_mutex);
    if (m_shotPending && m_shotTarget == hwnd) m_shotPending = false;
}

bool RenderShared::ShotPendingFor(HWND hwnd) const {
    if (!m_shotPending.load(std::memory_order_acquire)) return false; // the usual case: no lock
    std::lock_guard lock(m_mutex);
    return m_shotPending && (!m_shotTarget || m_shotTarget == hwnd);
}

bool RenderShared::TakeShot(HWND hwnd, std::wstring& path, bool& notify) {
    std::lock_guard lock(m_mutex);
    if (!m_shotPending || (m_shotTarget && m_shotTarget != hwnd)) return false;
    path = std::move(m_shotPath);
    notify = m_shotNotify;
    m_shotPending = false;
    return true;
}

void RenderShared::Notify(const std::wstring& title, const std::wstring& text, bool error) {
    {
        std::lock_guard lock(m_mutex);
        m_notes.push_back({title, text, error});
    }
    PostMessageW(mainWnd, WM_LENS_NOTIFY, 0, 0);
}

std::vector<RenderShared::Note> RenderShared::TakeNotes() {
    std::lock_guard lock(m_mutex);
    return std::exchange(m_notes, {});
}

// ---------------------------------------------------------------------------------------------
// WindowRenderer: setup and the thread's loop

WindowRenderer::WindowRenderer(HWND hwnd, std::wstring title, RenderShared& shared, bool excludeFromCapture)
    : m_hwnd(hwnd), m_title(std::move(title)), m_shared(shared), m_excludeFromCapture(excludeFromCapture) {
    m_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

WindowRenderer::~WindowRenderer() {
    Stop();
    if (m_wake) CloseHandle(m_wake);
}

void WindowRenderer::Start() {
    m_thread = std::thread([this] { Run(); });
}

void WindowRenderer::Stop() {
    m_stop = true;
    if (m_wake) SetEvent(m_wake);
    if (m_thread.joinable()) m_thread.join();
}

void WindowRenderer::Run() {
    SetThreadDescription(GetCurrentThread(), L"ShaderLens window");
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    if (Init()) {
        while (!m_stop) {
            // Sleep until this window's frame arrives (or the FPS cap's timer, or the app pokes us).
            HANDLE handles[3];
            DWORD count = 0;
            handles[count++] = m_wake;
            if (m_capture.Running()) handles[count++] = m_capture.FrameEvent();
            if (m_timer) handles[count++] = m_timer;
            DWORD r = MsgWaitForMultipleObjectsEx(count, handles, 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (r == WAIT_OBJECT_0) m_poke = true;

            // This thread owns the overlay window and the window's WinEvent hooks.
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (m_stop) break;
            if (!m_tracker.IsAlive()) {
                Log(L"Window closed: \"%s\"", m_title.c_str());
                break;
            }
            Sync(false);
            Tick();
        }
    }
    Shutdown();
    m_ended = true;
    if (!m_stop) PostMessageW(m_shared.mainWnd, WM_LENS_WINDOW, kWindowEnded, (LPARAM)m_hwnd);
    winrt::uninit_apartment();
}

bool WindowRenderer::Init() {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#ifdef _DEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                                   (UINT)std::size(levels), D3D11_SDK_VERSION, &m_device, nullptr, &m_ctx);
#ifdef _DEBUG
    if (FAILED(hr)) // debug layer not installed
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                               levels, (UINT)std::size(levels), D3D11_SDK_VERSION, &m_device, nullptr, &m_ctx);
#endif
    if (FAILED(hr)) {
        Log(L"\"%s\": D3D11CreateDevice failed: 0x%08X", m_title.c_str(), (unsigned)hr);
        return false;
    }

    // The work per frame is tiny, but it has to happen the moment the frame arrives: a late
    // wake-up is a missed frame (a stutter) or a frame of lag. So this thread gets the scheduling
    // class games use, and its GPU queues at most one frame.
    DWORD task = 0;
    m_mmcss = AvSetMmThreadCharacteristicsW(L"Games", &task);
    if (!m_mmcss) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    ComPtr<IDXGIDevice1> dxgi;
    if (SUCCEEDED(m_device.As(&dxgi))) {
        dxgi->SetMaximumFrameLatency(1);
        // Run our tiny GPU work ahead of the game's when both are queued. Positive values need a
        // privilege ordinary users usually lack; then the default (0) stays and nothing breaks.
        HRESULT gp = dxgi->SetGPUThreadPriority(7);
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true)) Log(L"GPU priority: %s", SUCCEEDED(gp) ? L"raised" : L"normal (not permitted)");
    }
    m_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!m_timer) m_timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);

    if (!m_chain.Init(m_device.Get())) return false;
    Sync(true);
    if (!m_overlay.Create(m_shared.inst, m_device.Get(), m_excludeFromCapture, m_set.opacity)) return false;
    m_overlayHwnd = m_overlay.Hwnd();
    m_tracker.Attach(m_hwnd);
    if (!m_capture.Start(m_device.Get(), m_hwnd, m_set.captureCursor)) {
        m_shared.Notify(L"Cannot capture window", m_title, true);
        return false;
    }
    m_attachTime = m_statStart = GetTickCount64();
    return true;
}

void WindowRenderer::Shutdown() {
    // Window handles and hooks belong to this thread, so they go here, not in the destructor.
    m_capture.Stop();
    m_tracker.Detach();
    m_overlay.Destroy();
    m_overlayVisible = false;
    m_overlayHwnd = nullptr;
    m_images = {};
    m_originalSrv.Reset();
    m_original.Reset();
    if (m_ctx) {
        m_ctx->ClearState();
        m_ctx->Flush();
    }
    if (m_timer) {
        CloseHandle(m_timer);
        m_timer = nullptr;
    }
    if (m_mmcss) {
        AvRevertMmThreadCharacteristics(m_mmcss);
        m_mmcss = nullptr;
    }
}

// Picks up settings the app published since we last looked.
void WindowRenderer::Sync(bool force) {
    if (!force && m_shared.Version() == m_version) return;
    RenderSettings s = m_shared.Get(m_version);
    if (force || s.chain != m_set.chain) {
        std::wstring err;
        if (!s.chain) {
            m_chain.Clear();
        } else if (!m_chain.Build(*s.chain, err)) {
            Log(L"\"%s\": %s", m_title.c_str(), err.c_str());
            m_chain.Clear();
        }
        m_images = {};
    }
    auto& params = m_chain.Params();
    if (params.size() == s.params.size())
        for (size_t i = 0; i < params.size(); ++i) params[i].value = s.params[i];
    if (m_overlay.Hwnd() && s.opacity != m_set.opacity) m_overlay.SetOpacity(s.opacity);
    if (!force && s.showWhen != m_set.showWhen) m_overlay.Hide(); // shown again with the new stacking
    m_set = std::move(s);
    m_needsRender = true;
    m_poke = true;
}

// ---------------------------------------------------------------------------------------------
// WindowRenderer: per-frame work

void WindowRenderer::Tick() {
    ULONGLONG now = GetTickCount64();

    // Capture only while there is something to draw: with preset None (or the effect off) the game
    // runs exactly as without ShaderLens, with no capture cost at all.
    bool want = EffectOn() && m_chain.PassCount() > 0;
    if (want && !m_capture.Running() && now - m_captureRetry >= 2000) {
        m_captureRetry = now;
        if (m_capture.Start(m_device.Get(), m_hwnd, m_set.captureCursor)) m_captureRetry = 0;
    } else if (!want && m_capture.Running()) {
        m_capture.Stop();
        m_haveFrame = false;
        m_overlay.Hide();
        Log(L"Capture paused for \"%s\": nothing to draw (preset None, or the effect is off)", m_title.c_str());
    }

    bool newFrame = PullFrame();
    bool dirty = m_tracker.ConsumeDirty() || m_poke;
    m_poke = false;
    LogRates(now);
    if (dirty || (newFrame && !m_overlay.Visible()) || now - m_lastPoll >= 100) {
        m_lastPoll = now;
        UpdateOverlay();
    }

    if (m_overlay.Visible() && (newFrame || m_needsRender || m_shared.ShotPendingFor(m_hwnd))) {
        if (m_set.fpsCap > 0) {
            // QueryPerformanceCounter, not GetTickCount64: the tick clock only advances every
            // ~15.6 ms, which silently capped the overlay at 64 fps.
            LARGE_INTEGER q;
            QueryPerformanceCounter(&q);
            LONGLONG minGap = m_shared.qpcFreq.QuadPart / m_set.fpsCap;
            // 10% slack so a cap equal to the game's own rate doesn't drop frames to jitter.
            LONGLONG wait = minGap * 9 / 10 - (q.QuadPart - m_lastRenderQpc);
            if (wait > 0) {
                // Draw it the moment the cap allows, not whenever the thread next wakes (that could
                // be the next game frame, which would make this one a dropped frame).
                m_needsRender = true;
                LARGE_INTEGER due;
                due.QuadPart = -std::max<LONGLONG>(1, wait * 10000000 / m_shared.qpcFreq.QuadPart); // relative, 100 ns
                if (m_timer) SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE);
                m_overlayVisible = m_overlay.Visible();
                return;
            }
        }
        RenderFrame();
    }
    m_overlayVisible = m_overlay.Visible();
}

void WindowRenderer::UpdateOverlay() {
    TargetGeometry g{};
    bool panelsGame = PanelsGame();
    // No preset ("None") means no overlay at all: the game is shown directly, with no added latency.
    bool show = EffectOn() && m_chain.PassCount() > 0 && m_haveFrame &&
                m_tracker.ShouldShow(m_set.showWhen, panelsGame ? m_set.panel : nullptr) &&
                m_tracker.GetGeometry(m_set.includeTitleBar, g);
    if (!show) {
        m_overlay.Hide();
        m_overlayVisible = false;
        return;
    }

    if (!EqualRect(&g.overlayRect, &m_geo.overlayRect) || !EqualRect(&g.cropInFrame, &m_geo.cropInFrame))
        m_needsRender = true;
    m_geo = g;
    m_overlay.SetBounds(g.overlayRect);

    bool topmost = m_set.showWhen != ShowWhen::Visible;
    bool restacked = false;
    if (!m_overlay.Visible()) {
        RenderFrame(); // draw before showing so there's never a stale/black flash
        m_overlay.Show(m_hwnd, topmost);
        restacked = true;
    } else if (!topmost && GetWindow(m_hwnd, GW_HWNDPREV) != m_overlay.Hwnd()) {
        m_overlay.Show(m_hwnd, false); // keep z-order just above the game
        restacked = true;
    }
    m_overlayVisible = true;
    // The settings panel sits above this overlay; the app puts it back on top.
    if (restacked && panelsGame) PostMessageW(m_shared.mainWnd, WM_LENS_WINDOW, kOverlayRestacked, (LPARAM)m_hwnd);
}

bool WindowRenderer::PullFrame() {
    return m_capture.ConsumeLatest([&](ID3D11Texture2D* tex, SIZE content) {
        // Copy just the window's client area straight out of the capture surface: one copy per frame.
        D3D11_TEXTURE2D_DESC d;
        tex->GetDesc(&d);
        LONG fw = std::min<LONG>(content.cx, (LONG)d.Width), fh = std::min<LONG>(content.cy, (LONG)d.Height);
        if (IsRectEmpty(&m_geo.cropInFrame)) m_tracker.GetGeometry(m_set.includeTitleBar, m_geo);
        RECT c = m_geo.cropInFrame;
        c.left = std::clamp<LONG>(c.left, 0, fw);
        c.top = std::clamp<LONG>(c.top, 0, fh);
        c.right = std::clamp<LONG>(c.right, c.left, fw);
        c.bottom = std::clamp<LONG>(c.bottom, c.top, fh);
        UINT cw = (UINT)(c.right - c.left), ch = (UINT)(c.bottom - c.top);
        if (!cw || !ch) return;

        if (!m_original || m_origW != cw || m_origH != ch) {
            m_originalSrv.Reset();
            m_original.Reset();
            D3D11_TEXTURE2D_DESC td{};
            td.Width = cw;
            td.Height = ch;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_original))) return;
            m_device->CreateShaderResourceView(m_original.Get(), nullptr, &m_originalSrv);
            m_origW = cw;
            m_origH = ch;
            m_imageW = cw;
            m_imageH = ch;
        }
        D3D11_BOX box{(UINT)c.left, (UINT)c.top, 0, (UINT)c.right, (UINT)c.bottom, 1};
        m_ctx->CopySubresourceRegion(m_original.Get(), 0, 0, 0, 0, tex, 0, &box);
        m_haveFrame = true;
        m_capturedTotal.fetch_add(1, std::memory_order_relaxed);
        ++m_statCapture;
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        m_pullQpc = q.QuadPart;
        m_arrivalQpc = m_capture.LastArrivalQpc();
    });
}

void WindowRenderer::RenderFrame() {
    if (!m_overlay.BackBuffer() || !m_haveFrame || !m_originalSrv) return;

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    float time = (float)((double)(now.QuadPart - m_shared.qpcStart.QuadPart) / (double)m_shared.qpcFreq.QuadPart);

    // Only pay for GPU timing while someone is looking at the number.
    bool panelsGame = PanelsGame();
    if (panelsGame) m_gpuTimer.Begin(m_device.Get(), m_ctx.Get());
    m_chain.Render(m_ctx.Get(), m_images, m_originalSrv.Get(), m_origW, m_origH, m_overlay.BackBuffer(),
                   m_overlay.Width(), m_overlay.Height(), m_frames++, time);
    if (panelsGame) {
        m_gpuTimer.End(m_ctx.Get());
        m_gpuMs = m_gpuTimer.Milliseconds();
    }
    if (m_set.compare && panelsGame)
        m_chain.DrawOriginalSplit(m_ctx.Get(), m_originalSrv.Get(), m_origW, m_origH, m_overlay.BackBuffer(),
                                  m_overlay.Width(), m_overlay.Height(), m_set.compareSplit);
    ++m_statRender;

    // Grab the back buffer before Present (flip-discard leaves it undefined afterwards).
    // Skip the first few frames so capture has settled.
    // SHADERLENS_DUMP_AFTER=<ms> delays --dump-frame (testing).
    static const ULONGLONG dumpAfter = [] {
        wchar_t v[32];
        return GetEnvironmentVariableW(L"SHADERLENS_DUMP_AFTER", v, 32) ? (ULONGLONG)_wtoi64(v) : 0ull;
    }();
    std::wstring shot;
    bool notify = false;
    if (m_frames > 5 && GetTickCount64() - m_attachTime >= dumpAfter && m_shared.ShotPendingFor(m_hwnd) &&
        m_shared.TakeShot(m_hwnd, shot, notify)) {
        bool ok = SaveTexturePng(m_device.Get(), m_ctx.Get(), m_overlay.BackBufferTexture().Get(), shot);
        if (notify) m_shared.Notify(ok ? L"Screenshot saved" : L"Screenshot failed", std::filesystem::path(shot).filename().wstring(), !ok);
    }
    m_overlay.Present(m_set.vsync);
    m_renderedTotal.fetch_add(1, std::memory_order_relaxed);
    m_needsRender = m_shared.ShotPendingFor(m_hwnd); // keep drawing until a pending screenshot is taken
    m_lastRenderQpc = now.QuadPart;

    // Stats for the log: how late we picked the frame up, and how long it took to get it on screen.
    if (m_pullQpc) {
        LARGE_INTEGER done;
        QueryPerformanceCounter(&done);
        double toMs = 1000.0 / (double)m_shared.qpcFreq.QuadPart;
        double wake = m_arrivalQpc && m_arrivalQpc <= m_pullQpc ? (m_pullQpc - m_arrivalQpc) * toMs : 0;
        double work = (done.QuadPart - m_pullQpc) * toMs;
        m_statWakeMs += wake;
        m_statWakeMax = std::max(m_statWakeMax, wake);
        m_statWorkMs += work;
        m_statWorkMax = std::max(m_statWorkMax, work);
        m_pullQpc = 0;
    }
}

void WindowRenderer::LogRates(ULONGLONG now) {
    ULONGLONG every = now - m_attachTime < 60000 ? 10000 : 300000;
    if (now - m_statStart < every) return;
    double secs = (double)(now - m_statStart) / 1000.0;
    m_statReplaced += m_capture.TakeReplacedCount();
    if (secs > 0) {
        UINT n = std::max<UINT>(1, m_statRender);
        std::wstring who = m_shared.windowCount > 1 ? L" [" + m_title.substr(0, 40) + L"]" : L"";
        Log(L"Rates%s: game %.0f fps, overlay %.0f fps%s; %u frames replaced before drawing; "
            L"wake-up %.2f ms avg (max %.1f), frame work %.2f ms avg (max %.1f)",
            who.c_str(), (m_statCapture + m_statReplaced) / secs, m_statRender / secs,
            m_overlay.Visible() ? L"" : L" (overlay hidden)", m_statReplaced,
            m_statWakeMs / n, m_statWakeMax, m_statWorkMs / n, m_statWorkMax);
    }
    m_statCapture = m_statRender = m_statReplaced = 0;
    m_statWakeMs = m_statWakeMax = m_statWorkMs = m_statWorkMax = 0;
    m_statStart = now;
}

} // namespace lens
