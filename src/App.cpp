#include "App.h"
#include "Log.h"
#include "Screenshot.h"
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
    m_pendingShot = m_cfg.dumpFrame.empty() ? L"" : fs::absolute(m_cfg.dumpFrame).wstring();
    m_cfg.dumpFrame = m_pendingShot;
    QueryPerformanceFrequency(&m_qpcFreq);
    QueryPerformanceCounter(&m_qpcStart);
    if (!m_cfg.profilePath.empty()) m_profileTime = FileWriteTime(m_cfg.profilePath);

    if (!InitD3D() || !CreateMessageWindow()) return 1;

    // NVIDIA Streamline (for builtin:dlss) has to start before the overlay swap chain exists.
    // Without it, or without an RTX GPU, everything else works the same.
    if (m_cfg.streamline) m_streamline.Init(ExeDir() / L"streamline", m_device.Get());
    if (!m_overlay.Create(inst, m_device.Get(), m_cfg.excludeFromCapture, m_cfg.opacity,
                          m_streamline.SwapChainFactory()))
        return 1;
    if (!m_chain.Init(m_device.Get())) return 1;
    m_dlss.Init(m_device.Get(), &m_streamline);
    m_chain.SetDlss(&m_dlss);
    // Intel XeSS (for builtin:xess). Runs on any D3D12 GPU via its own private D3D12 device; if XeSS
    // or D3D12 isn't available here, builtin:xess passes become a pass-through.
    m_xess.Init(m_device.Get());
    m_chain.SetXess(&m_xess);
    m_ui.Init(m_device.Get());
    m_boxEditTest = GetEnvironmentVariableW(L"SHADERLENS_TEST_BOXEDITOR", nullptr, 0) > 0;
    m_panelTest = GetEnvironmentVariableW(L"SHADERLENS_TEST_PANEL", nullptr, 0) > 0;
    m_neural.Start(m_device.Get()); // loads ONNX Runtime + MI-GAN in the background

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
        HANDLE handles[1];
        DWORD count = 0;
        if (m_capture.Running()) handles[count++] = m_capture.FrameEvent();
        // 16 ms while working; otherwise often enough for the hotkey poll to catch a quick tap.
        DWORD timeout = (m_tracker.Hwnd() || m_panel.IsOpen()) ? 16 : (m_cfg.hotkeys ? 50 : 250);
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
        if (m_running) PollBoxEditor();
        if (m_boxEditTest && !m_boxEditTestDone && m_tracker.IsAlive() && GetTickCount64() - m_attachTime > 3000) {
            m_boxEditTestDone = true;
            StartBoxEditing();
        }
        if (m_panelTest && m_tracker.IsAlive() && !m_panel.IsOpen() && GetTickCount64() - m_attachTime > 2000) {
            m_panelTest = false;
            OpenPanel(false);
        }
        // SHADERLENS_TEST_SAVE=<name>: save to the profile, then as preset <name>, then quit (testing).
        if (m_tracker.IsAlive() && GetTickCount64() - m_attachTime > 2000) {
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
            ULONGLONG settle = m_ui.Active() ? 5000 : 1500; // let Remove UI measure its panels first
            if (elapsed > settle && (m_frameCount > 0 || elapsed > settle + 2500)) {
                if (m_uiSelected < 0 && !m_ui.Settings().boxes.empty()) m_uiSelected = 0;
                bool ok = m_panel.Snapshot(m_inst, m_device.Get(), m_ctx.Get(), m_tracker.Hwnd(),
                                           [this] { DrawPanel(); }, fs::absolute(m_cfg.panelSnapshot).wstring());
                m_exitCode = ok ? 0 : 1;
                m_running = false;
            }
        }
    }

    ClosePanel(false);
    UnregisterHotkeys();
    DetachTarget();
    m_tray.Destroy();
    if (m_msgWnd) DestroyWindow(m_msgWnd);
    // Streamline must shut down before the swap chain / device it wrapped go away, and after
    // the resources it was handed are released.
    m_overlay.Destroy();
    m_dlss.Release();
    m_xess.Release();
    m_boxEditor.Close();
    m_neural.Stop();
    m_ui.Release();
    m_streamline.Shutdown();
    return m_exitCode;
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

    if (!m_tracker.Hwnd()) {
        if (now - m_lastSearch >= 500) {
            m_lastSearch = now;
            TryAttach();
            if (!m_tracker.Hwnd() && !m_searchedOnce && !m_cfg.wait && !m_cfg.target.Empty()) {
                m_exitCode = 3;
                m_running = false;
                ConsoleAttach();
                ConsolePrint(L"Target window not found (use --wait to wait for it, or --list-windows).\n");
            }
            m_searchedOnce = true;
        }
        if (!m_tracker.Hwnd() && m_cfg.waitTimeoutSec > 0 && now - m_waitStart > (ULONGLONG)m_cfg.waitTimeoutSec * 1000) {
            Log(L"Gave up waiting for target after %d s", m_cfg.waitTimeoutSec);
            m_exitCode = 3;
            m_running = false;
        }
        return;
    }

    if (!m_tracker.IsAlive()) {
        Log(L"Target window closed");
        DetachTarget();
        if (m_cfg.onExit == OnTargetExit::Quit) m_running = false;
        else if (m_autoMode) RestoreBaseConfig(); // go back to watching for any profiled game
        m_waitStart = now;
        return;
    }

    bool newFrame = PullFrame();
    bool dirty = m_tracker.ConsumeDirty();

    ULONGLONG statEvery = now - m_attachTime < 60000 ? 10000 : 300000;
    if (now - m_statStart >= statEvery) {
        double secs = (double)(now - m_statStart) / 1000.0;
        if (m_statStart && secs > 0)
            Log(L"Rates: game %.0f fps, overlay %.0f fps%s", m_statCapture / secs, m_statRender / secs,
                m_overlay.Visible() ? L"" : L" (overlay hidden)");
        m_statCapture = m_statRender = 0;
        m_statStart = now;
    }
    if (dirty || (newFrame && !m_overlay.Visible()) || now - m_lastPoll >= 100) {
        m_lastPoll = now;
        UpdateOverlay();
        PlacePanel();
    }

    // The panel's Remove UI preview still needs the game image while the overlay is off.
    if (!m_overlay.Visible() && m_panel.IsOpen() && newFrame && now - m_uiThumbTime >= 66) {
        UINT w = 0, h = 0;
        if (PrepareOriginal(w, h)) {
            m_uiThumbTime = now;
            m_ui.UpdateThumbnail(m_ctx.Get(), m_originalSrv.Get(), w, h, false);
        }
    }

    if (m_overlay.Visible() && (newFrame || m_needsRender)) {
        if (m_cfg.fpsCap > 0) {
            // QueryPerformanceCounter, not GetTickCount64: the tick clock only advances every
            // ~15.6 ms, which silently capped the overlay at 64 fps.
            LARGE_INTEGER q;
            QueryPerformanceCounter(&q);
            LONGLONG minGap = m_qpcFreq.QuadPart / m_cfg.fpsCap;
            // 10% slack so a cap equal to the game's own rate doesn't drop frames to jitter.
            if (q.QuadPart - m_lastRenderQpc < minGap * 9 / 10) {
                m_needsRender = true; // draw it on a later tick
                return;
            }
        }
        RenderFrame();
    }
}

void App::TryAttach() {
    if (m_autoMode && m_cfg.target.Empty() && !m_launchedPid) {
        TryAutoAttach();
        return;
    }
    TargetSpec spec = m_cfg.target;
    if (spec.Empty()) {
        if (!m_launchedPid) return;
        spec.pid = m_launchedPid;
    }
    if (HWND h = FindTargetWindow(spec)) AttachToWindow(h, false);
}

void App::AttachToWindow(HWND hwnd, bool manual) {
    DetachTarget();
    WindowInfo info = DescribeWindow(hwnd);
    if (!m_capture.Start(m_device.Get(), hwnd, m_cfg.captureCursor)) {
        m_tray.Notify(L"Cannot capture window", info.title, true);
        return;
    }
    m_tracker.Attach(hwnd);
    m_manualTarget = manual;
    m_attachTime = m_statStart = GetTickCount64();
    m_statCapture = m_statRender = 0;
    m_targetTitle = info.title.empty() ? info.exe : info.title;
    Log(L"Attached to \"%s\" (%s, class %s, hwnd 0x%p)", info.title.c_str(), info.exe.c_str(),
        info.className.c_str(), hwnd);
    m_tray.Notify(L"Attached", m_targetTitle + L" (" + info.exe + L")");
    UpdateTooltip();
}

void App::DetachTarget() {
    m_capture.Stop();
    m_tracker.Detach();
    m_overlay.Hide();
    m_haveFrame = false;
    m_frameCopy.Reset();
    m_manualTarget = false;
    m_targetTitle.clear();
    m_geo = {};
    UpdateTooltip();
}

void App::UpdateOverlay() {
    TargetGeometry g{};
    HWND panel = m_panel.IsOpen() ? m_panel.Hwnd() : nullptr;
    // No preset ("None") means no overlay at all: the game is shown directly, with no added latency.
    bool show = m_enabled && OverlayWanted() && m_haveFrame && m_tracker.ShouldShow(m_cfg.showWhen, panel) &&
                m_tracker.GetGeometry(m_cfg.includeTitleBar, g);
    if (!show) { m_overlay.Hide(); return; }

    if (!EqualRect(&g.overlayRect, &m_geo.overlayRect) || !EqualRect(&g.cropInFrame, &m_geo.cropInFrame))
        m_needsRender = true;
    m_geo = g;
    m_overlay.SetBounds(g.overlayRect);

    bool topmost = m_cfg.showWhen != ShowWhen::Visible;
    if (!m_overlay.Visible()) {
        RenderFrame(); // draw before showing so there's never a stale/black flash
        m_overlay.Show(m_tracker.Hwnd(), topmost);
        PlacePanel(); // back on top of the overlay
    } else if (!topmost && GetWindow(m_tracker.Hwnd(), GW_HWNDPREV) != m_overlay.Hwnd()) {
        m_overlay.Show(m_tracker.Hwnd(), false); // keep z-order just above the game
        PlacePanel();
    }
}

bool App::PullFrame() {
    return m_capture.ConsumeLatest([&](ID3D11Texture2D* tex, SIZE content) {
        D3D11_TEXTURE2D_DESC d;
        tex->GetDesc(&d);
        D3D11_TEXTURE2D_DESC cur{};
        if (m_frameCopy) m_frameCopy->GetDesc(&cur);
        if (!m_frameCopy || cur.Width != d.Width || cur.Height != d.Height) {
            D3D11_TEXTURE2D_DESC nd = d;
            nd.Usage = D3D11_USAGE_DEFAULT;
            nd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            nd.CPUAccessFlags = 0;
            nd.MiscFlags = 0;
            m_frameCopy.Reset();
            m_device->CreateTexture2D(&nd, nullptr, &m_frameCopy);
        }
        m_ctx->CopyResource(m_frameCopy.Get(), tex);
        m_frameW = (UINT)std::min<LONG>(content.cx, (LONG)d.Width);
        m_frameH = (UINT)std::min<LONG>(content.cy, (LONG)d.Height);
        m_haveFrame = true;
        ++m_captureCount;
        ++m_statCapture;
        ++m_captureSeq;
    });
}

bool App::PrepareOriginal(UINT& w, UINT& h) {
    if (!m_haveFrame || !m_frameCopy) return false;
    TargetGeometry g = m_geo;
    if (IsRectEmpty(&g.cropInFrame) && !m_tracker.GetGeometry(m_cfg.includeTitleBar, g)) return false;
    RECT c = g.cropInFrame;
    c.left = std::clamp<LONG>(c.left, 0, (LONG)m_frameW);
    c.top = std::clamp<LONG>(c.top, 0, (LONG)m_frameH);
    c.right = std::clamp<LONG>(c.right, c.left, (LONG)m_frameW);
    c.bottom = std::clamp<LONG>(c.bottom, c.top, (LONG)m_frameH);
    w = (UINT)(c.right - c.left);
    h = (UINT)(c.bottom - c.top);
    if (!w || !h) return false;

    if (!m_original || m_origW != w || m_origH != h) {
        m_originalSrv.Reset();
        m_original.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_original))) return false;
        m_device->CreateShaderResourceView(m_original.Get(), nullptr, &m_originalSrv);
        m_origW = w;
        m_origH = h;
    }
    D3D11_BOX box{(UINT)c.left, (UINT)c.top, 0, (UINT)c.right, (UINT)c.bottom, 1};
    m_ctx->CopySubresourceRegion(m_original.Get(), 0, 0, 0, 0, m_frameCopy.Get(), 0, &box);
    return true;
}

void App::RenderFrame() {
    if (!m_overlay.BackBuffer()) return;
    UINT w = 0, h = 0;
    if (!PrepareOriginal(w, h)) return;

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    float time = (float)((double)(now.QuadPart - m_qpcStart.QuadPart) / (double)m_qpcFreq.QuadPart);

    // Only pay for GPU timing while someone is looking at the number.
    bool timing = m_panel.IsOpen();
    if (timing) m_gpuTimer.Begin(m_device.Get(), m_ctx.Get());
    // Remove UI runs first, so every preset (and DLSS/XeSS) sees the cleaned image.
    m_ui.SetNeuralFill(m_neural.Output());
    ID3D11ShaderResourceView* src = m_ui.Process(m_ctx.Get(), m_originalSrv.Get(), w, h, m_captureSeq);
    if (m_boxEditor.IsOpen()) src = m_originalSrv.Get(); // show the real UI while boxes are being drawn
    m_neural.Update(m_ctx.Get(), m_ui, m_captureSeq);
    if ((m_panel.IsOpen() || !m_cfg.panelSnapshot.empty()) && GetTickCount64() - m_uiThumbTime >= 66) {
        m_uiThumbTime = GetTickCount64();
        m_ui.UpdateThumbnail(m_ctx.Get(), m_originalSrv.Get(), w, h, m_uiThumbResult);
    }
    m_chain.Render(m_ctx.Get(), src, w, h, m_overlay.BackBuffer(),
                   m_overlay.Width(), m_overlay.Height(), m_frameCount++, time, m_captureSeq);
    if (timing) m_gpuTimer.End(m_ctx.Get());
    if (m_compare)
        m_chain.DrawOriginalSplit(m_ctx.Get(), m_originalSrv.Get(), w, h, m_overlay.BackBuffer(),
                                  m_overlay.Width(), m_overlay.Height(), m_compareSplit);
    ++m_renderCount;
    ++m_statRender;

    // Grab the back buffer before Present (flip-discard leaves it undefined afterwards).
    // Skip the first few frames so capture has settled.
    // SHADERLENS_DUMP_AFTER=<ms> delays --dump-frame (testing: let Remove UI measure first).
    static const ULONGLONG dumpAfter = [] {
        wchar_t v[32];
        return GetEnvironmentVariableW(L"SHADERLENS_DUMP_AFTER", v, 32) ? (ULONGLONG)_wtoi64(v) : 0ull;
    }();
    if (!m_pendingShot.empty() && m_frameCount > 5 && GetTickCount64() - m_attachTime >= dumpAfter) {
        bool ok = SaveTexturePng(m_device.Get(), m_ctx.Get(), m_overlay.BackBufferTexture().Get(), m_pendingShot);
        if (m_pendingShot != m_cfg.dumpFrame)
            m_tray.Notify(ok ? L"Screenshot saved" : L"Screenshot failed", fs::path(m_pendingShot).filename().wstring(), !ok);
        m_pendingShot.clear();
    }
    m_overlay.Present(m_cfg.vsync);
    m_needsRender = !m_pendingShot.empty(); // keep drawing until a pending screenshot is taken
    m_lastRenderQpc = now.QuadPart;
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
