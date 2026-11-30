#include "App.h"
#include "Log.h"
#include "Util.h"
#include "WindowFinder.h"
#include <shellapi.h>

namespace fs = std::filesystem;

namespace lens {

constexpr UINT WM_TRAY = WM_APP + 1;

int App::Run(HINSTANCE inst, std::vector<std::wstring> args, Config cfg) {
    m_inst = inst;
    m_args = std::move(args);
    m_cfg = std::move(cfg);
    m_enabled = !m_cfg.startDisabled;
    if (!m_cfg.dumpFrame.empty()) {
        m_cfg.dumpFrame = fs::absolute(m_cfg.dumpFrame).wstring();
        m_shared.RequestShot(m_cfg.dumpFrame, nullptr, false); // the first window's first frames
    }
    QueryPerformanceFrequency(&m_shared.qpcFreq);
    QueryPerformanceCounter(&m_shared.qpcStart);
    if (!m_cfg.profilePath.empty()) m_profileTime = FileWriteTime(m_cfg.profilePath);

    if (!InitD3D() || !CreateMessageWindow()) return 1;
    m_shared.mainWnd = m_msgWnd;
    m_shared.inst = m_inst;
    RaisePriority();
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
        // Frames are drawn by each window's own thread; this loop runs the tray, hotkeys and the
        // settings panel. 16 ms while the panel is open; otherwise often enough for the hotkey
        // poll to catch a quick tap.
        DWORD timeout = m_panel.IsOpen() ? 16 : ((m_cfg.hotkeys || !m_windows.empty()) ? 50 : 250);
        MsgWaitForMultipleObjectsEx(0, nullptr, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);

        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { m_running = false; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (m_running) PollHotkeys();
        if (m_running) Tick();
        if (m_running) RenderPanel();
        if (m_running) PublishSettings(); // e.g. a parameter slider moved in the panel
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
            uint64_t shown = 0;
            for (auto& w : m_windows) shown += w->renderer->Rendered();
            if (elapsed > 1500 && (shown > 0 || elapsed > 4000)) {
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
    return m_exitCode;
}

// Each window's render thread raises its own priority (see WindowRenderer::Init). This thread
// only runs the tray, hotkeys and settings panel, so it just keeps the process ahead of ordinary
// background work, and the panel's GPU queue short.
void App::RaisePriority() {
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    ComPtr<IDXGIDevice1> dxgi;
    if (SUCCEEDED(m_device.As(&dxgi))) dxgi->SetMaximumFrameLatency(1);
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

    // A window whose thread ended (it closed, or couldn't be captured) goes; the others carry on.
    for (size_t i = m_windows.size(); i-- > 0;)
        if (m_windows[i]->renderer->Ended()) RemoveWindow(m_windows[i]->hwnd);
    if (m_windows.empty()) {
        if (m_cfg.onExit == OnTargetExit::Quit) m_running = false;
        else if (m_autoMode) RestoreBaseConfig(); // go back to watching for any profiled game
        m_waitStart = now;
        return;
    }
    // Another window of the same game or app (a second Roblox, a new browser window) joins in.
    // Its setup happens on its own thread, so this never holds up the windows already drawn.
    if (now - m_lastJoinScan >= 1000) {
        m_lastJoinScan = now;
        std::erase_if(m_excluded, [](HWND h) { return !IsWindow(h); });
        JoinMatchingWindows();
    }
    if (m_panel.IsOpen()) PlacePanel(); // follows the game while it moves; cheap when nothing changed
}

void App::PublishSettings(bool force) {
    RenderSettings s;
    s.chain = m_chain.Compiled();
    s.params.reserve(m_chain.Params().size());
    for (auto& p : m_chain.Params()) s.params.push_back(p.value);
    s.enabled = m_enabled;
    s.showWhen = m_cfg.showWhen;
    s.includeTitleBar = m_cfg.includeTitleBar;
    s.opacity = m_cfg.opacity;
    s.fpsCap = m_cfg.fpsCap;
    s.vsync = m_cfg.vsync;
    s.captureCursor = m_cfg.captureCursor;
    if (m_panel.IsOpen()) {
        s.panel = m_panel.Hwnd();
        if (GameWindow* g = PanelWindow()) s.panelGame = g->hwnd;
        s.compare = m_compare;
        s.compareSplit = m_compareSplit;
    }
    m_shared.windowCount = (int)m_windows.size();
    if (m_shared.Publish(std::move(s), force))
        for (auto& w : m_windows) w->renderer->Wake();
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
    LARGE_INTEGER t0, t1, freq;
    QueryPerformanceCounter(&t0);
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
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&freq);
    static double slowest = 0;
    double ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
    if (ms > std::max(1.0, slowest * 1.5)) {
        slowest = ms;
        Log(L"Window scan took %.2f ms", ms);
    }
}

GameWindow* App::AddWindow(HWND hwnd, bool manual) {
    if (!IsWindow(hwnd)) return nullptr;
    if (GameWindow* w = WindowFor(hwnd)) {
        if (manual) w->manual = true;
        return w;
    }
    if (manual) std::erase(m_excluded, hwnd);
    else if (IsExcluded(hwnd)) return nullptr;
    if (m_windows.size() >= kMaxWindows) {
        Log(L"Already drawing over %zu windows; not adding another", m_windows.size());
        return nullptr;
    }

    WindowInfo info = DescribeWindow(hwnd);
    auto w = std::make_unique<GameWindow>();
    w->hwnd = hwnd;
    w->manual = manual;
    w->title = info.title.empty() ? info.exe : info.title;
    bool first = m_windows.empty();
    if (first) m_attachTime = GetTickCount64();
    Log(L"Attached to \"%s\" (%s, class %s, hwnd 0x%p)%s", info.title.c_str(), info.exe.c_str(),
        info.className.c_str(), hwnd, first ? L"" : L", alongside the other windows");
    if (first) m_tray.Notify(L"Attached", w->title + L" (" + info.exe + L")");
    w->renderer = std::make_unique<WindowRenderer>(hwnd, w->title, m_shared, m_cfg.excludeFromCapture);
    m_windows.push_back(std::move(w));
    PublishSettings(); // the window count, before the new thread reads the settings
    m_windows.back()->renderer->Start();
    UpdateTooltip();
    return m_windows.back().get();
}

void App::RemoveWindow(HWND hwnd) {
    auto it = std::find_if(m_windows.begin(), m_windows.end(), [&](auto& w) { return w->hwnd == hwnd; });
    if (it == m_windows.end()) return;
    m_shared.CancelShotFor(hwnd);
    m_windows.erase(it); // stops its thread, which closes its capture and overlay
    if (m_panelGame == hwnd) m_panelGame = m_windows.empty() ? nullptr : m_windows.front()->hwnd;
    PublishSettings();
    UpdateTooltip();
    PlacePanel();
}

void App::DetachAll() {
    for (auto& w : m_windows) m_shared.CancelShotFor(w->hwnd);
    m_windows.clear();
    m_panelGame = nullptr;
    PublishSettings();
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

bool App::AnyOverlayVisible() const {
    for (auto& w : m_windows)
        if (w->renderer->OverlayVisible()) return true;
    return false;
}

std::wstring App::AttachedSummary() const {
    const GameWindow* main = PanelWindow();
    if (!main) return {};
    std::wstring s = main->title;
    if (size_t more = m_windows.size() - 1)
        s += L" + " + std::to_wstring(more) + (more == 1 ? L" more window" : L" more windows");
    return s;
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
