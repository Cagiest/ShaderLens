#include "App.h"
#include "Log.h"
#include "Screenshot.h"
#include "Util.h"
#include "WindowFinder.h"
#include <avrt.h>
#include <shellapi.h>

namespace fs = std::filesystem;

namespace lens {

constexpr UINT WM_TRAY = WM_APP + 1;

int App::Run(HINSTANCE inst, std::vector<std::wstring> args, Config cfg) {
    m_inst = inst;
    m_args = std::move(args);
    m_cfg = std::move(cfg);
    m_enabled = !m_cfg.startDisabled;
    m_pendingShot = m_cfg.dumpFrame.empty() ? L"" : fs::absolute(m_cfg.dumpFrame).wstring();
    m_cfg.dumpFrame = m_pendingShot;
    QueryPerformanceFrequency(&m_qpcFreq);
    QueryPerformanceCounter(&m_qpcStart);
    if (!m_cfg.profilePath.empty()) m_profileTime = FileWriteTime(m_cfg.profilePath);

    if (!InitD3D() || !CreateMessageWindow()) return 1;
    RaisePriority();
    m_renderTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!m_renderTimer) m_renderTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    if (!m_chain.Init(m_device.Get())) return 1;
    m_panelTest = GetEnvironmentVariableW(L"SHADERLENS_TEST_PANEL", nullptr, 0) > 0;

    if (m_cfg.tray) {
        m_tray.Create(m_msgWnd, WM_TRAY);
        UpdateTooltip();
    }
    RegisterHotkeys();

    m_presets = ListDataFiles(L"presets", L".preset");
    ApplyPresetSetting();

    if (!m_cfg.launch.empty()) LaunchTarget();

    // Started without a target (e.g. double-clicked): watch for any game that has a profile.
    m_baseArgs = m_args;
    m_autoMode = m_cfg.target.Empty() && !m_launchedPid && m_cfg.panelSnapshot.empty();
    if (m_autoMode) RefreshAutoProfiles();

    if (m_cfg.target.Empty() && !m_launchedPid) {
        if (m_autoMode && !m_autoProfiles.empty()) {
            Log(L"Auto mode: waiting for %s", AutoProfileNames().c_str());
            m_tray.Notify(L"ShaderLens is running",
                          L"It attaches by itself when one of these starts: " + AutoProfileNames() +
                          L". Or right-click the tray icon to pick any window.");
        } else if (!m_cfg.tray) {
            ConsoleAttach();
            ConsolePrint(L"No target window given. Use --process/--title/--profile, or run with the tray enabled.\n");
            return 2;
        } else {
            m_tray.Notify(L"ShaderLens is running", L"No target set. Right-click the tray icon and pick a window.");
        }
    }
    m_waitStart = GetTickCount64();

    while (m_running) {
        // Wake the moment any window delivers a frame: each is drawn as soon as it arrives.
        HANDLE handles[kMaxWindows + 1];
        DWORD count = 0;
        for (auto& w : m_windows)
            if (w->capture.Running()) handles[count++] = w->capture.FrameEvent();
        if (m_renderTimer) handles[count++] = m_renderTimer; // a frame held back by the FPS cap
        // 16 ms while working; otherwise often enough for the hotkey poll to catch a quick tap.
        DWORD timeout = (!m_windows.empty() || m_panel.IsOpen()) ? 16 : (m_cfg.hotkeys ? 50 : 250);
        MsgWaitForMultipleObjectsEx(count, handles, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);

        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { m_running = false; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (m_running) PollHotkeys();
        if (m_running) Tick();
        if (m_running) RenderPanel();
        bool attached = !m_windows.empty();
        if (m_panelTest && attached && !m_panel.IsOpen() && GetTickCount64() - m_attachTime > 2000) {
            m_panelTest = false;
            OpenPanel(false);
        }
        // SHADERLENS_TEST_SAVE=<name>: save to the profile, then as preset <name>, then quit (testing).
        if (attached && GetTickCount64() - m_attachTime > 2000) {
            static bool saveTestDone = false;
            wchar_t name[64];
            if (!saveTestDone && GetEnvironmentVariableW(L"SHADERLENS_TEST_SAVE", name, 64)) {
                saveTestDone = true;
                bool ok = SaveToProfile() && SavePresetAs(name);
                Log(L"Save test: %s", ok ? L"ok" : L"failed");
                m_running = false;
            }
        }

        if (!m_cfg.panelSnapshot.empty()) {
            ULONGLONG elapsed = GetTickCount64() - m_waitStart;
            if (elapsed > 1500 && (m_frameCount > 0 || elapsed > 4000)) {
                GameWindow* pw = PanelWindow();
                bool ok = m_panel.Snapshot(m_inst, m_device.Get(), m_ctx.Get(), pw ? pw->hwnd : nullptr,
                                           [this] { DrawPanel(); }, fs::absolute(m_cfg.panelSnapshot).wstring());
                m_exitCode = ok ? 0 : 1;
                m_running = false;
            }
        }
    }

    ClosePanel(false);
    UnregisterHotkeys();
    DetachAll();
    m_tray.Destroy();
    if (m_msgWnd) DestroyWindow(m_msgWnd);
    if (m_renderTimer) CloseHandle(m_renderTimer);
    return m_exitCode;
}

// The overlay is a few microseconds of work per frame, but it has to happen the moment a frame
// arrives: a late wake-up is a missed frame (a stutter) or a frame of lag. So the render thread
// gets scheduling priority over ordinary background work, and the GPU queues at most one frame.
void App::RaisePriority() {
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    DWORD task = 0;
    if (!AvSetMmThreadCharacteristicsW(L"Games", &task)) // MMCSS: the scheduler class games use
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    ComPtr<IDXGIDevice1> dxgi;
    if (SUCCEEDED(m_device.As(&dxgi))) {
        dxgi->SetMaximumFrameLatency(1);
        // Run our tiny GPU work ahead of the game's when both are queued. Positive values need a
        // privilege ordinary users usually lack; then the default (0) stays and nothing breaks.
        HRESULT hr = dxgi->SetGPUThreadPriority(7);
        Log(L"GPU priority: %s", SUCCEEDED(hr) ? L"raised" : L"normal (not permitted)");
    }
}

bool App::InitD3D() {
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
    if (FAILED(hr)) { Log(L"D3D11CreateDevice failed: 0x%08X", (unsigned)hr); return false; }
    return true;
}

bool App::CreateMessageWindow() {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = m_inst;
    wc.lpszClassName = L"ShaderLensMain";
    RegisterClassExW(&wc);
    m_msgWnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"ShaderLens", WS_POPUP,
                               0, 0, 0, 0, nullptr, nullptr, m_inst, this);
    m_taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");
    return m_msgWnd != nullptr;
}

void App::LaunchTarget() {
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.lpFile = m_cfg.launch.c_str();
    sei.lpParameters = m_cfg.launchArgs.empty() ? nullptr : m_cfg.launchArgs.c_str();
    std::wstring dir = m_cfg.launchDir;
    std::error_code ec;
    if (dir.empty() && fs::is_regular_file(m_cfg.launch, ec)) dir = fs::path(m_cfg.launch).parent_path().wstring();
    sei.lpDirectory = dir.empty() ? nullptr : dir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        Log(L"Launch failed (%lu): %s", GetLastError(), m_cfg.launch.c_str());
        m_tray.Notify(L"Launch failed", m_cfg.launch, true);
        return;
    }
    if (sei.hProcess) {
        m_launchedPid = GetProcessId(sei.hProcess);
        CloseHandle(sei.hProcess);
    }
    Log(L"Launched %s (pid %lu)", m_cfg.launch.c_str(), m_launchedPid);
}

void App::Tick() {
    ULONGLONG now = GetTickCount64();
    CheckHotReload();

    if (m_windows.empty()) {
        if (now - m_lastSearch >= 500) {
            m_lastSearch = now;
            TryAttach();
            if (m_windows.empty() && !m_searchedOnce && !m_cfg.wait && !m_cfg.target.Empty()) {
                m_exitCode = 3;
                m_running = false;
                ConsoleAttach();
                ConsolePrint(L"Target window not found (use --wait to wait for it, or --list-windows).\n");
            }
            m_searchedOnce = true;
        }
        if (m_windows.empty() && m_cfg.waitTimeoutSec > 0 && now - m_waitStart > (ULONGLONG)m_cfg.waitTimeoutSec * 1000) {
            Log(L"Gave up waiting for target after %d s", m_cfg.waitTimeoutSec);
            m_exitCode = 3;
            m_running = false;
        }
        return;
    }

    // A window that closed takes its overlay with it; the others carry on.
    for (size_t i = m_windows.size(); i-- > 0;) {
        if (m_windows[i]->tracker.IsAlive()) continue;
        Log(L"Window closed: \"%s\"", m_windows[i]->title.c_str());
        RemoveWindow(m_windows[i]->hwnd);
    }
    if (m_windows.empty()) {
        if (m_cfg.onExit == OnTargetExit::Quit) m_running = false;
        else if (m_autoMode) RestoreBaseConfig(); // go back to watching for any profiled game
        m_waitStart = now;
        return;
    }
    // Another window of the same game or app (a second Roblox, a new browser window) joins in.
    if (now - m_lastJoinScan >= 1000) {
        m_lastJoinScan = now;
        std::erase_if(m_excluded, [](HWND h) { return !IsWindow(h); });
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        JoinMatchingWindows();
        QueryPerformanceCounter(&t1);
        // It runs between frames on the render thread, so it must stay well under a frame.
        static double slowest = 0;
        double ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / (double)m_qpcFreq.QuadPart;
        if (ms > std::max(1.0, slowest * 1.5)) {
            slowest = ms;
            Log(L"Window scan took %.2f ms (including setting up any window that joined)", ms);
        }
    }

    LONGLONG timerWait = 0;
    bool polled = false;
    for (auto& w : m_windows) TickWindow(*w, now, timerWait, polled);
    if (polled) PlacePanel();
    if (timerWait > 0 && m_renderTimer) {
        // Draw a held-back frame the moment the cap allows, not whenever the loop next wakes (that
        // could be the next game frame, which would make this one a dropped frame).
        LARGE_INTEGER due;
        due.QuadPart = -std::max<LONGLONG>(1, timerWait * 10000000 / m_qpcFreq.QuadPart); // relative, 100 ns
        SetWaitableTimer(m_renderTimer, &due, 0, nullptr, nullptr, FALSE);
    }
}

void App::TickWindow(GameWindow& w, ULONGLONG now, LONGLONG& timerWait, bool& polled) {
    // Capture only while there is something to draw: with preset None (or the effect off) the game
    // runs exactly as without ShaderLens, with no capture cost at all.
    bool want = EffectOn(w) && OverlayWanted();
    if (want && !w.capture.Running() && now - w.captureRetry >= 2000) {
        w.captureRetry = now;
        if (w.capture.Start(m_device.Get(), w.hwnd, m_cfg.captureCursor)) w.captureRetry = 0;
    } else if (!want && w.capture.Running()) {
        w.capture.Stop();
        w.haveFrame = false;
        w.overlay.Hide();
        Log(L"Capture paused for \"%s\": nothing to draw (preset None, or the effect is off)", w.title.c_str());
    }

    bool newFrame = PullFrame(w);
    bool dirty = w.tracker.ConsumeDirty();
    LogRates(w, now);
    if (dirty || (newFrame && !w.overlay.Visible()) || now - w.lastPoll >= 100) {
        w.lastPoll = now;
        UpdateOverlay(w);
        polled = true;
    }

    if (w.overlay.Visible() && (newFrame || w.needsRender)) {
        if (m_cfg.fpsCap > 0) {
            // QueryPerformanceCounter, not GetTickCount64: the tick clock only advances every
            // ~15.6 ms, which silently capped the overlay at 64 fps.
            LARGE_INTEGER q;
            QueryPerformanceCounter(&q);
            LONGLONG minGap = m_qpcFreq.QuadPart / m_cfg.fpsCap;
            // 10% slack so a cap equal to the game's own rate doesn't drop frames to jitter.
            LONGLONG wait = minGap * 9 / 10 - (q.QuadPart - w.lastRenderQpc);
            if (wait > 0) {
                w.needsRender = true;
                if (timerWait <= 0 || wait < timerWait) timerWait = wait;
                return;
            }
        }
        RenderFrame(w);
    }
}

void App::LogRates(GameWindow& w, ULONGLONG now) {
    if (now < w.statStart) return; // attached after this tick began
    ULONGLONG every = now - w.attachTime < 60000 ? 10000 : 300000;
    if (now - w.statStart < every) return;
    double secs = (double)(now - w.statStart) / 1000.0;
    w.statReplaced += w.capture.TakeReplacedCount();
    if (secs > 0) {
        UINT n = std::max<UINT>(1, w.statRender);
        std::wstring who = m_windows.size() > 1 ? L" [" + w.title.substr(0, 40) + L"]" : L"";
        Log(L"Rates%s: game %.0f fps, overlay %.0f fps%s; %u frames replaced before drawing; "
            L"wake-up %.2f ms avg (max %.1f), frame work %.2f ms avg (max %.1f)",
            who.c_str(), (w.statCapture + w.statReplaced) / secs, w.statRender / secs,
            w.overlay.Visible() ? L"" : L" (overlay hidden)", w.statReplaced,
            w.statWakeMs / n, w.statWakeMax, w.statWorkMs / n, w.statWorkMax);
    }
    w.statCapture = w.statRender = w.statReplaced = 0;
    w.statWakeMs = w.statWakeMax = w.statWorkMs = w.statWorkMax = 0;
    w.statStart = now;
}

TargetSpec App::JoinSpec() const {
    TargetSpec spec = m_cfg.target;
    if (spec.Empty() && m_launchedPid) spec.pid = m_launchedPid;
    return spec;
}

void App::TryAttach() {
    if (m_autoMode && m_cfg.target.Empty() && !m_launchedPid) {
        if (TryAutoAttach()) JoinMatchingWindows();
        return;
    }
    TargetSpec spec = JoinSpec();
    if (spec.Empty()) return;
    if (HWND h = FindTargetWindow(spec))
        if (AddWindow(h, false)) JoinMatchingWindows();
}

void App::JoinMatchingWindows() {
    TargetSpec spec = JoinSpec();
    if (spec.Empty() || spec.hwnd || m_windows.size() >= kMaxWindows) return; // a handle names one window
    for (auto& info : EnumerateCandidateWindows()) {
        if (m_windows.size() >= kMaxWindows) break;
        if (WindowFor(info.hwnd) || !MatchesTarget(spec, info)) continue;
        // Only main windows: not a dialog or popup belonging to another visible window (an
        // invisible owner is just a framework's hidden helper), and not a small splash screen.
        if (HWND owner = GetWindow(info.hwnd, GW_OWNER); owner && IsWindowVisible(owner)) continue;
        RECT c{};
        if (!GetClientRect(info.hwnd, &c) || c.right < 320 || c.bottom < 200) continue;
        AddWindow(info.hwnd, false);
    }
}

GameWindow* App::AddWindow(HWND hwnd, bool manual) {
    if (!IsWindow(hwnd)) return nullptr;
    if (GameWindow* w = WindowFor(hwnd)) {
        if (manual) w->manual = true;
        return w;
    }
    if (manual) std::erase(m_excluded, hwnd);
    else if (std::find(m_excluded.begin(), m_excluded.end(), hwnd) != m_excluded.end()) return nullptr;
    if (m_windows.size() >= kMaxWindows) {
        Log(L"Already drawing over %zu windows; not adding another", m_windows.size());
        return nullptr;
    }

    WindowInfo info = DescribeWindow(hwnd);
    auto w = std::make_unique<GameWindow>();
    w->hwnd = hwnd;
    w->manual = manual;
    w->title = info.title.empty() ? info.exe : info.title;
    if (!w->overlay.Create(m_inst, m_device.Get(), m_cfg.excludeFromCapture, m_cfg.opacity)) return nullptr;
    if (!w->capture.Start(m_device.Get(), hwnd, m_cfg.captureCursor)) {
        m_tray.Notify(L"Cannot capture window", info.title, true);
        return nullptr;
    }
    w->tracker.Attach(hwnd);
    w->attachTime = w->statStart = GetTickCount64();
    bool first = m_windows.empty();
    if (first) m_attachTime = w->attachTime;
    Log(L"Attached to \"%s\" (%s, class %s, hwnd 0x%p)%s", info.title.c_str(), info.exe.c_str(),
        info.className.c_str(), hwnd, first ? L"" : L", alongside the other windows");
    if (first) m_tray.Notify(L"Attached", w->title + L" (" + info.exe + L")");
    m_windows.push_back(std::move(w));
    UpdateTooltip();
    return m_windows.back().get();
}

void App::RemoveWindow(HWND hwnd) {
    auto it = std::find_if(m_windows.begin(), m_windows.end(), [&](auto& w) { return w->hwnd == hwnd; });
    if (it == m_windows.end()) return;
    m_windows.erase(it); // stops its capture and hooks, and closes its overlay
    if (m_panelGame == hwnd) m_panelGame = m_windows.empty() ? nullptr : m_windows.front()->hwnd;
    if (m_shotGame == hwnd) m_shotGame = nullptr;
    UpdateTooltip();
    PlacePanel();
}

void App::DetachAll() {
    m_windows.clear();
    m_panelGame = m_shotGame = nullptr;
    UpdateTooltip();
}

GameWindow* App::WindowFor(HWND hwnd) const {
    if (!hwnd) return nullptr;
    for (auto& w : m_windows)
        if (w->hwnd == hwnd) return w.get();
    return nullptr;
}

GameWindow* App::FocusedWindow() const {
    HWND fg = GetForegroundWindow();
    if (GameWindow* w = WindowFor(fg)) return w;
    if (fg && m_panel.IsOpen() && fg == m_panel.Hwnd()) return PanelWindow();
    return nullptr;
}

GameWindow* App::PanelWindow() const {
    if (GameWindow* w = WindowFor(m_panelGame)) return w;
    return m_windows.empty() ? nullptr : m_windows.front().get();
}

std::wstring App::AttachedSummary() const {
    const GameWindow* main = PanelWindow();
    if (!main) return {};
    std::wstring s = main->title;
    if (size_t more = m_windows.size() - 1)
        s += L" + " + std::to_wstring(more) + (more == 1 ? L" more window" : L" more windows");
    return s;
}

void App::UpdateOverlays() {
    for (auto& w : m_windows) UpdateOverlay(*w);
}

void App::UpdateOverlay(GameWindow& w) {
    TargetGeometry g{};
    bool panelsGame = m_panel.IsOpen() && PanelWindow() == &w;
    // No preset ("None") means no overlay at all: the game is shown directly, with no added latency.
    bool show = EffectOn(w) && OverlayWanted() && w.haveFrame &&
                w.tracker.ShouldShow(m_cfg.showWhen, panelsGame ? m_panel.Hwnd() : nullptr) &&
                w.tracker.GetGeometry(m_cfg.includeTitleBar, g);
    if (!show) { w.overlay.Hide(); return; }

    if (!EqualRect(&g.overlayRect, &w.geo.overlayRect) || !EqualRect(&g.cropInFrame, &w.geo.cropInFrame))
        w.needsRender = true;
    w.geo = g;
    w.overlay.SetBounds(g.overlayRect);

    bool topmost = m_cfg.showWhen != ShowWhen::Visible;
    if (!w.overlay.Visible()) {
        RenderFrame(w); // draw before showing so there's never a stale/black flash
        w.overlay.Show(w.hwnd, topmost);
        if (panelsGame) PlacePanel(); // back on top of the overlay
    } else if (!topmost && GetWindow(w.hwnd, GW_HWNDPREV) != w.overlay.Hwnd()) {
        w.overlay.Show(w.hwnd, false); // keep z-order just above the game
        if (panelsGame) PlacePanel();
    }
}

bool App::PullFrame(GameWindow& w) {
    return w.capture.ConsumeLatest([&](ID3D11Texture2D* tex, SIZE content) {
        // Copy just the window's client area straight out of the capture surface: one copy per frame.
        D3D11_TEXTURE2D_DESC d;
        tex->GetDesc(&d);
        LONG fw = std::min<LONG>(content.cx, (LONG)d.Width), fh = std::min<LONG>(content.cy, (LONG)d.Height);
        if (IsRectEmpty(&w.geo.cropInFrame)) w.tracker.GetGeometry(m_cfg.includeTitleBar, w.geo);
        RECT c = w.geo.cropInFrame;
        c.left = std::clamp<LONG>(c.left, 0, fw);
        c.top = std::clamp<LONG>(c.top, 0, fh);
        c.right = std::clamp<LONG>(c.right, c.left, fw);
        c.bottom = std::clamp<LONG>(c.bottom, c.top, fh);
        UINT cw = (UINT)(c.right - c.left), ch = (UINT)(c.bottom - c.top);
        if (!cw || !ch) return;

        if (!w.original || w.origW != cw || w.origH != ch) {
            w.originalSrv.Reset();
            w.original.Reset();
            D3D11_TEXTURE2D_DESC td{};
            td.Width = cw;
            td.Height = ch;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(m_device->CreateTexture2D(&td, nullptr, &w.original))) return;
            m_device->CreateShaderResourceView(w.original.Get(), nullptr, &w.originalSrv);
            w.origW = cw;
            w.origH = ch;
        }
        D3D11_BOX box{(UINT)c.left, (UINT)c.top, 0, (UINT)c.right, (UINT)c.bottom, 1};
        m_ctx->CopySubresourceRegion(w.original.Get(), 0, 0, 0, 0, tex, 0, &box);
        w.haveFrame = true;
        if (PanelWindow() == &w) ++m_captureCount;
        ++w.statCapture;
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        w.pullQpc = q.QuadPart;
        w.arrivalQpc = w.capture.LastArrivalQpc();
    });
}

void App::RenderFrame(GameWindow& w) {
    if (!w.overlay.BackBuffer() || !w.haveFrame || !w.originalSrv) return;

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    float time = (float)((double)(now.QuadPart - m_qpcStart.QuadPart) / (double)m_qpcFreq.QuadPart);

    // Only pay for GPU timing while someone is looking at the number.
    bool panelsGame = m_panel.IsOpen() && PanelWindow() == &w;
    if (panelsGame) m_gpuTimer.Begin(m_device.Get(), m_ctx.Get());
    m_chain.Render(m_ctx.Get(), w.images, w.originalSrv.Get(), w.origW, w.origH, w.overlay.BackBuffer(),
                   w.overlay.Width(), w.overlay.Height(), w.frames++, time);
    if (panelsGame) m_gpuTimer.End(m_ctx.Get());
    if (m_compare && panelsGame)
        m_chain.DrawOriginalSplit(m_ctx.Get(), w.originalSrv.Get(), w.origW, w.origH, w.overlay.BackBuffer(),
                                  w.overlay.Width(), w.overlay.Height(), m_compareSplit);
    if (panelsGame) ++m_renderCount;
    ++w.statRender;
    ++m_frameCount;

    // Grab the back buffer before Present (flip-discard leaves it undefined afterwards).
    // Skip the first few frames so capture has settled.
    // SHADERLENS_DUMP_AFTER=<ms> delays --dump-frame (testing).
    static const ULONGLONG dumpAfter = [] {
        wchar_t v[32];
        return GetEnvironmentVariableW(L"SHADERLENS_DUMP_AFTER", v, 32) ? (ULONGLONG)_wtoi64(v) : 0ull;
    }();
    bool shotHere = !m_pendingShot.empty() && (!m_shotGame || m_shotGame == w.hwnd);
    if (shotHere && w.frames > 5 && GetTickCount64() - w.attachTime >= dumpAfter) {
        bool ok = SaveTexturePng(m_device.Get(), m_ctx.Get(), w.overlay.BackBufferTexture().Get(), m_pendingShot);
        if (m_pendingShot != m_cfg.dumpFrame)
            m_tray.Notify(ok ? L"Screenshot saved" : L"Screenshot failed", fs::path(m_pendingShot).filename().wstring(), !ok);
        m_pendingShot.clear();
        m_shotGame = nullptr;
        shotHere = false;
    }
    w.overlay.Present(m_cfg.vsync);
    w.needsRender = shotHere; // keep drawing until a pending screenshot is taken
    w.lastRenderQpc = now.QuadPart;

    // Stats for the log: how late we picked the frame up, and how long it took to get it on screen.
    if (w.pullQpc) {
        LARGE_INTEGER done;
        QueryPerformanceCounter(&done);
        double toMs = 1000.0 / (double)m_qpcFreq.QuadPart;
        double wake = w.arrivalQpc && w.arrivalQpc <= w.pullQpc ? (w.pullQpc - w.arrivalQpc) * toMs : 0;
        double work = (done.QuadPart - w.pullQpc) * toMs;
        w.statWakeMs += wake;
        w.statWakeMax = std::max(w.statWakeMax, wake);
        w.statWorkMs += work;
        w.statWorkMax = std::max(w.statWorkMax, work);
        w.pullQpc = 0;
    }
}

void App::CheckHotReload() {
    if (!m_cfg.hotReload) return;
    ULONGLONG now = GetTickCount64();
    if (now - m_lastReloadCheck < 500) return;
    m_lastReloadCheck = now;

    if (!m_cfg.profilePath.empty() && FileWriteTime(m_cfg.profilePath) != m_profileTime) {
        m_profileTime = FileWriteTime(m_cfg.profilePath);
        ReloadProfile();
        return;
    }
    if (m_chain.PassCount() > 0 && m_chain.FilesChanged()) {
        Log(L"Shader files changed, reloading");
        LoadChain(m_chain.PresetPath(), m_chain.Effects());
    }
}

} // namespace lens
