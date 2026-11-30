#include "App.h"
#include "Ini.h"
#include "Log.h"
#include "Util.h"
#include "WindowFinder.h"
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <sstream>

namespace fs = std::filesystem;

namespace lens {

constexpr UINT WM_TRAY = WM_APP + 1;

enum : UINT {
    HK_TOGGLE = 1, HK_NEXT, HK_PREV, HK_RELOAD, HK_QUIT, HK_SCREENSHOT, HK_PANEL,

    ID_TOGGLE = 100, ID_RELOAD, ID_EXIT, ID_DETACH, ID_SCREENSHOT, ID_PANEL, ID_PRESET_NONE,
    ID_SHOW_FG, ID_SHOW_VISIBLE, ID_SHOW_ALWAYS,
    ID_OPEN_FOLDER, ID_EDIT_PROFILE, ID_EDIT_PRESET,
    ID_PRESET_BASE = 1000,
    ID_WINDOW_BASE = 3000,
};

bool App::LoadChain(const fs::path& preset, std::vector<fs::path> effects) {
    if (preset.empty() && effects.empty()) {
        if (m_chain.PassCount()) Log(L"Preset: none (overlay off)");
        m_chain.Clear();
    } else {
        std::wstring err;
        if (!m_chain.Load(preset, effects, err)) {
            m_chain.AcknowledgeChanges(); // don't retry until the file changes again
            Log(L"Preset error: %s", err.c_str());
            m_tray.Notify(L"Shader error", err.substr(0, 250), true);
            PanelStatus("Shader error (see ShaderLens.log): " + ToUtf8(err.substr(0, 200)), true);
            return false;
        }
        for (auto& [name, value] : m_cfg.params)
            if (!m_chain.SetParam(name, value)) Log(L"Parameter %s not used by this preset", name.c_str());
    }
    RequestRender();
    UpdateTooltip();
    UpdateOverlays(); // brings the overlays up (or hides them) right away
    return true;
}

bool App::LoadPreset(const fs::path& path, bool quiet) {
    if (!LoadChain(path, m_chain.Effects())) return false; // added effects stay on
    if (!quiet) m_tray.Notify(L"Preset", path.stem().wstring());
    return true;
}

void App::ClearPreset(bool quiet) {
    bool effects = !m_chain.Effects().empty();
    LoadChain({}, m_chain.Effects());
    if (!quiet) m_tray.Notify(L"Preset", effects ? L"None (added effects stay on)" : L"None (effect off)");
}

bool App::SetEffects(const std::vector<fs::path>& effects) {
    if (!LoadChain(m_chain.PresetPath(), effects)) return false;
    m_panelDirty = true;
    return true;
}

void App::ApplyPresetSetting() {
    std::vector<fs::path> effects;
    for (auto& e : m_cfg.effects) {
        fs::path p = ResolveDataPath(e, L"effects", L".preset");
        if (p.empty()) Log(L"Effect '%s' not found; skipped", e.c_str());
        else if (std::find(effects.begin(), effects.end(), p) == effects.end()) effects.push_back(p);
    }
    fs::path preset;
    std::wstring name = Trim(m_cfg.preset);
    if (!name.empty() && ToLower(name) != L"none") {
        preset = ResolveDataPath(name, L"presets", L".preset");
        if (preset.empty()) {
            Log(L"Preset '%s' not found; no preset applied", name.c_str());
            m_tray.Notify(L"Preset not found", name, true);
        }
    }
    // A broken effect must not take the preset down with it.
    if (!LoadChain(preset, effects) && !effects.empty()) LoadChain(preset, {});
}

void App::CyclePreset(int dir) {
    m_presets = ListDataFiles(L"presets", L".preset");
    int n = (int)m_presets.size() + 1; // slot 0 is None
    int cur = 0;
    for (int i = 0; i < (int)m_presets.size(); ++i)
        if (m_presets[i] == m_chain.PresetPath()) cur = i + 1;
    int next = ((cur + dir) % n + n) % n;
    if (next == 0) ClearPreset(false);
    else LoadPreset(m_presets[next - 1], false);
}

void App::SetEnabled(bool enabled) {
    m_enabled = enabled;
    if (m_enabled) { // "on" means on everywhere, including windows switched off on their own
        for (auto& w : m_windows) w->renderer->SetOff(false);
        RequestRender();
    }
    UpdateOverlays();
    UpdateTooltip();
}

// The toggle hotkey: with several windows it switches just the one you're using; otherwise (or
// when everything is off) it switches the effect as a whole.
void App::ToggleEffect() {
    GameWindow* w = m_windows.size() > 1 && m_enabled ? FocusedWindow() : nullptr;
    if (!w) { SetEnabled(!m_enabled); return; }
    bool off = !w->renderer->Off();
    w->renderer->SetOff(off);
    Log(L"Effect %s for \"%s\"", off ? L"off" : L"on", w->title.c_str());
    UpdateTooltip();
}

void App::ReloadProfile() {
    Config cfg;
    std::vector<wchar_t*> argv;
    for (auto& a : m_args) argv.push_back(a.data());
    std::wstring err;
    if (!BuildConfig((int)argv.size(), argv.data(), cfg, err)) {
        m_tray.Notify(L"Profile error", err, true);
        return;
    }
    Log(L"Profile changed, reloading");
    bool targetChanged = cfg.target.process != m_cfg.target.process || cfg.target.title != m_cfg.target.title ||
                         cfg.target.className != m_cfg.target.className;
    UnregisterHotkeys();
    m_cfg = std::move(cfg);
    RegisterHotkeys();
    PublishSettings();
    if (targetChanged) { // windows matched by the old target go; ones you picked by hand stay
        std::vector<HWND> matched;
        for (auto& w : m_windows)
            if (!w->manual) matched.push_back(w->hwnd);
        for (HWND h : matched) RemoveWindow(h);
    }

    ApplyPresetSetting();
    UpdateOverlays();
}

void App::RegisterHotkeys() {
    if (!m_cfg.hotkeys) return;
    auto reg = [&](int id, const Hotkey& hk) {
        if (hk.Valid() && !RegisterHotKey(m_msgWnd, id, hk.mods, hk.vk))
            Log(L"Hotkey %s is taken by another app", hk.text.c_str());
    };
    reg(HK_TOGGLE, m_cfg.hkToggle);
    reg(HK_NEXT, m_cfg.hkNext);
    reg(HK_PREV, m_cfg.hkPrev);
    reg(HK_RELOAD, m_cfg.hkReload);
    reg(HK_QUIT, m_cfg.hkQuit);
    reg(HK_SCREENSHOT, m_cfg.hkScreenshot);
    reg(HK_PANEL, m_cfg.hkPanel);
}

void App::UnregisterHotkeys() {
    for (int id = HK_TOGGLE; id <= HK_PANEL; ++id) UnregisterHotKey(m_msgWnd, id);
}

const Hotkey* App::HotkeyFor(int id) const {
    switch (id) {
    case HK_TOGGLE: return &m_cfg.hkToggle;
    case HK_NEXT: return &m_cfg.hkNext;
    case HK_PREV: return &m_cfg.hkPrev;
    case HK_RELOAD: return &m_cfg.hkReload;
    case HK_QUIT: return &m_cfg.hkQuit;
    case HK_SCREENSHOT: return &m_cfg.hkScreenshot;
    case HK_PANEL: return &m_cfg.hkPanel;
    }
    return nullptr;
}

// Some games register their keyboard with RIDEV_NOHOTKEYS, which silently blocks RegisterHotKey
// while they have focus. As a fallback we also poll the physical key state every loop (the
// approach OBS uses). FireHotkey de-duplicates, so a press caught by both paths runs once.
void App::PollHotkeys() {
    if (!m_cfg.hotkeys) return;
    auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
    bool ctrl = down(VK_CONTROL), alt = down(VK_MENU), shift = down(VK_SHIFT), win = down(VK_LWIN) || down(VK_RWIN);
    for (int id = HK_TOGGLE; id <= HK_PANEL; ++id) {
        const Hotkey* hk = HotkeyFor(id);
        bool pressed = hk && hk->Valid() && down((int)hk->vk) &&
                       ctrl == ((hk->mods & MOD_CONTROL) != 0) && alt == ((hk->mods & MOD_ALT) != 0) &&
                       shift == ((hk->mods & MOD_SHIFT) != 0) && win == ((hk->mods & MOD_WIN) != 0);
        if (pressed && !m_hotkeyHeld[id]) FireHotkey(id, true);
        m_hotkeyHeld[id] = pressed;
    }
}

void App::FireHotkey(int id, bool viaPoll) {
    if (id < HK_TOGGLE || id > HK_PANEL) return;
    ULONGLONG now = GetTickCount64();
    if (now - m_hotkeyFired[id] < 300) return; // the other path already handled this press
    m_hotkeyFired[id] = now;
    const Hotkey* hk = HotkeyFor(id);
    Log(L"Hotkey %s (%s)", hk ? hk->text.c_str() : L"?", viaPoll ? L"key poll" : L"RegisterHotKey");

    switch (id) {
    case HK_TOGGLE: ToggleEffect(); break;
    case HK_NEXT: CyclePreset(+1); break;
    case HK_PREV: CyclePreset(-1); break;
    case HK_RELOAD: if (m_chain.PassCount()) LoadChain(m_chain.PresetPath(), m_chain.Effects()); break;
    case HK_QUIT: m_running = false; break;
    case HK_SCREENSHOT: if (AnyOverlayVisible()) RequestScreenshot(); break;
    case HK_PANEL: TogglePanel(); break;
    }
}

void App::RequestScreenshot() {
    fs::path dir = DataDir() / L"screenshots";
    std::error_code ec;
    fs::create_directories(dir, ec);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf_s(name, L"ShaderLens_%04d%02d%02d_%02d%02d%02d.png", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    GameWindow* w = FocusedWindow(); // the window you're using; otherwise the first one drawn
    m_shared.RequestShot((dir / name).wstring(), w && w->renderer->OverlayVisible() ? w->hwnd : nullptr, true);
    RequestRender();
}

void App::UpdateTooltip() {
    std::wstring tip = L"ShaderLens";
    if (!m_chain.PresetPath().empty()) tip += L" - " + m_chain.PresetPath().stem().wstring();
    if (size_t n = m_chain.Effects().size()) tip += L" + " + std::to_wstring(n) + (n == 1 ? L" effect" : L" effects");
    std::wstring attached = AttachedSummary();
    tip += attached.empty() ? L"\nWaiting for window" : L"\n" + attached;
    if (!m_enabled) tip += L" (off)";
    m_tray.SetTooltip(tip);
}

static std::wstring MenuLabel(const std::wstring& text, const Hotkey& hk) {
    return hk.Valid() ? text + L"\t" + hk.text : text;
}

void App::ShowTrayMenu() {
    HMENU menu = CreatePopupMenu();

    std::wstring status = m_windows.empty() ? L"Waiting for target window..."
                          : m_windows.size() == 1 ? L"Attached: " + m_windows.front()->title
                                                  : L"Attached to " + std::to_wstring(m_windows.size()) + L" windows";
    if (status.size() > 60) status = status.substr(0, 57) + L"...";
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, status.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | MF_DEFAULT, ID_PANEL, MenuLabel(L"Settings panel...", m_cfg.hkPanel).c_str());
    AppendMenuW(menu, MF_STRING | (m_enabled ? MF_CHECKED : 0), ID_TOGGLE,
                MenuLabel(L"Effect enabled", m_cfg.hkToggle).c_str());

    HMENU presets = CreatePopupMenu();
    m_presets = ListDataFiles(L"presets", L".preset");
    AppendMenuW(presets, MF_STRING | (PresetIsNone() ? MF_CHECKED : 0), ID_PRESET_NONE, L"None (off)");
    AppendMenuW(presets, MF_SEPARATOR, 0, nullptr);
    for (size_t i = 0; i < m_presets.size() && i < 1000; ++i)
        AppendMenuW(presets, MF_STRING | (m_presets[i] == m_chain.PresetPath() ? MF_CHECKED : 0),
                    ID_PRESET_BASE + (UINT)i, m_presets[i].stem().c_str());
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)presets, L"Preset");

    HMENU windows = CreatePopupMenu();
    m_menuWindows.clear();
    for (auto& w : EnumerateCandidateWindows()) {
        if (m_menuWindows.size() >= 40) break;
        std::wstring label = w.title.empty() ? L"(untitled)" : w.title;
        if (label.size() > 50) label = label.substr(0, 47) + L"...";
        label += L"  [" + w.exe + L"]";
        AppendMenuW(windows, MF_STRING | (WindowFor(w.hwnd) ? MF_CHECKED : 0),
                    ID_WINDOW_BASE + (UINT)m_menuWindows.size(), label.c_str());
        m_menuWindows.push_back(w.hwnd);
    }
    AppendMenuW(windows, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(windows, MF_STRING | (m_windows.empty() ? MF_GRAYED : 0), ID_DETACH,
                m_windows.size() > 1 ? L"Detach all" : L"Detach");
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)windows, L"Attach to window");

    HMENU show = CreatePopupMenu();
    auto radio = [&](UINT id, ShowWhen mode, const wchar_t* text) {
        AppendMenuW(show, MF_STRING | (m_cfg.showWhen == mode ? MF_CHECKED : 0), id, text);
    };
    radio(ID_SHOW_FG, ShowWhen::Foreground, L"Only while the game is focused");
    radio(ID_SHOW_VISIBLE, ShowWhen::Visible, L"Whenever the game is visible");
    radio(ID_SHOW_ALWAYS, ShowWhen::Always, L"Always on top");
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)show, L"Show overlay");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (AnyOverlayVisible() ? 0 : MF_GRAYED), ID_SCREENSHOT,
                MenuLabel(L"Save screenshot", m_cfg.hkScreenshot).c_str());
    AppendMenuW(menu, MF_STRING, ID_RELOAD, MenuLabel(L"Reload shaders", m_cfg.hkReload).c_str());
    AppendMenuW(menu, MF_STRING | (m_chain.PresetPath().empty() ? MF_GRAYED : 0), ID_EDIT_PRESET, L"Edit current preset");
    AppendMenuW(menu, MF_STRING | (m_cfg.profilePath.empty() ? MF_GRAYED : 0), ID_EDIT_PROFILE, L"Edit profile");
    AppendMenuW(menu, MF_STRING, ID_OPEN_FOLDER, L"Open ShaderLens folder");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_EXIT, MenuLabel(L"Exit", m_cfg.hkQuit).c_str());

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(m_msgWnd);
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, m_msgWnd, nullptr);
    PostMessageW(m_msgWnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (cmd) OnCommand(cmd);
}

void App::OnCommand(UINT id) {
    auto edit = [](const fs::path& p) {
        ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + p.wstring() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
    };
    if (id >= ID_WINDOW_BASE && id < ID_WINDOW_BASE + m_menuWindows.size()) {
        // Ticking a window adds it; unticking it stops drawing over it (and it won't rejoin).
        HWND h = m_menuWindows[id - ID_WINDOW_BASE];
        if (WindowFor(h)) {
            if (m_windows.size() == 1) { OnCommand(ID_DETACH); return; }
            RemoveWindow(h);
            m_excluded.push_back(h);
            Log(L"Detached one window by hand");
        } else if (IsWindow(h)) {
            AddWindow(h, true);
        }
        return;
    }
    if (id >= ID_PRESET_BASE && id < ID_PRESET_BASE + m_presets.size()) {
        LoadPreset(m_presets[id - ID_PRESET_BASE], true);
        return;
    }
    switch (id) {
    case ID_TOGGLE: SetEnabled(!m_enabled); break;
    case ID_SCREENSHOT: RequestScreenshot(); break;
    case ID_PANEL: OpenPanel(); break;
    case ID_PRESET_NONE: ClearPreset(true); break;
    case ID_RELOAD: if (m_chain.PassCount()) LoadChain(m_chain.PresetPath(), m_chain.Effects()); break;
    case ID_DETACH:
        DetachAll();
        m_excluded.clear();
        m_cfg.target = {};
        m_launchedPid = 0;
        m_autoMode = false; // an explicit Detach means "stop"; don't jump straight back on
        break;
    case ID_SHOW_FG: m_cfg.showWhen = ShowWhen::Foreground; UpdateOverlays(); break;
    case ID_SHOW_VISIBLE: m_cfg.showWhen = ShowWhen::Visible; UpdateOverlays(); break;
    case ID_SHOW_ALWAYS: m_cfg.showWhen = ShowWhen::Always; UpdateOverlays(); break;
    case ID_EDIT_PRESET: edit(m_chain.PresetPath()); break;
    case ID_EDIT_PROFILE: edit(m_cfg.profilePath); break;
    case ID_OPEN_FOLDER: ShellExecuteW(nullptr, L"open", DataDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
    case ID_EXIT: m_running = false; break;
    }
}

LRESULT CALLBACK App::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
    }
    auto app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    return app ? app->HandleMessage(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT App::HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == m_taskbarCreatedMsg && m_taskbarCreatedMsg) { // Explorer restarted
        if (m_cfg.tray) { m_tray.Destroy(); m_tray.Create(m_msgWnd, WM_TRAY); UpdateTooltip(); }
        return 0;
    }
    switch (msg) {
    case WM_TRAY:
        switch (LOWORD(lp)) {
        case WM_CONTEXTMENU:
        case WM_RBUTTONUP:
        case NIN_SELECT:
        case NIN_KEYSELECT: ShowTrayMenu(); break;
        }
        return 0;
    case WM_HOTKEY:
        FireHotkey((int)wp, false);
        return 0;
    case WM_LENS_WINDOW: // from a window's render thread
        if (wp == kOverlayRestacked) PlacePanel(); // its overlay moved above the panel
        return 0;                                  // (kWindowEnded: the next Tick removes it)
    case WM_LENS_NOTIFY:
        for (auto& n : m_shared.TakeNotes()) m_tray.Notify(n.title, n.text, n.error);
        return 0;
    case WM_CLOSE:
        m_running = false;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace lens
