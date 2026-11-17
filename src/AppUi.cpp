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
    m_needsRender = true;
    UpdateTooltip();
    UpdateOverlay(); // brings the overlay up (or hides it) right away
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

void App::ApplyUiRemoveSetting() {
    UiRemoveSettings s;
    fs::path path = m_cfg.profilePath.empty() ? DataDir() / L"settings.ini" : m_cfg.profilePath;
    Ini ini;
    if (ini.Load(path)) {
        if (auto v = ini.Get(L"ui_remove", L"enabled")) s.enabled = ParseBool(*v);
        for (int i = 0; i < UiRemover::kMaxBoxes; ++i) {
            std::wstring key = L"box" + std::to_wstring(i);
            auto v = ini.Get(L"ui_remove", key);
            if (!v) continue;
            UiBox b;
            if (swscanf_s(v->c_str(), L"%f %f %f %f", &b.x, &b.y, &b.w, &b.h) != 4 || b.w <= 0 || b.h <= 0) continue;
            if (auto m = ini.Get(L"ui_remove", key + L"_manual")) {
                float a, r, g, bl;
                if (swscanf_s(m->c_str(), L"%f %f %f %f", &a, &r, &g, &bl) == 4) {
                    b.manual = true;
                    b.opacity = a;
                    b.color[0] = r;
                    b.color[1] = g;
                    b.color[2] = bl;
                }
            }
            if (auto k = ini.Get(L"ui_remove", key + L"_keep_text")) b.keepText = ParseBool(*k);
            if (auto k = ini.Get(L"ui_remove", key + L"_strength")) b.strength = std::clamp((float)_wtof(k->c_str()), 0.3f, 1.3f);
            auto numbers = [](const std::wstring& text) {
                std::vector<float> out;
                std::wistringstream in(text);
                float f;
                while (in >> f) out.push_back(f);
                return out;
            };
            if (auto c = ini.Get(L"ui_remove", key + L"_recolour")) { // opacity, then r g b (0..1)
                std::vector<float> rc = numbers(*c);
                if (rc.size() >= 4) {
                    b.recolour = true;
                    b.recolourOpacity = std::clamp(rc[0], 0.0f, 1.0f);
                    for (int ch = 0; ch < 3; ++ch) b.recolourColor[ch] = std::clamp(rc[1 + ch], 0.0f, 1.0f);
                }
            }
            if (auto c = ini.Get(L"ui_remove", key + L"_sections")) {
                std::wstring text = Trim(*c);
                b.axis = !text.empty() && (text[0] == L'y' || text[0] == L'Y') ? 1 : 0;
                std::vector<float> starts = numbers(text.substr(text.empty() ? 0 : 1));
                b.sections.clear();
                float prev = 0;
                for (float st : starts) {
                    if (st <= prev || st >= 1 || (int)b.sections.size() >= UiRemover::kMaxSections - 1) continue;
                    UiSection sec;
                    sec.start = prev;
                    sec.end = st;
                    b.sections.push_back(sec);
                    prev = st;
                }
                UiSection last;
                last.start = prev;
                last.end = 1;
                b.sections.push_back(last);
                b.segmented = true;
            }
            if (auto c = ini.Get(L"ui_remove", key + L"_measured")) {
                std::vector<float> vals = numbers(*c);
                for (size_t k = 0; k < b.sections.size() && (k + 1) * 8 <= vals.size(); ++k) {
                    const float* f = &vals[k * 8];
                    UiSection& sec = b.sections[k];
                    sec.state = std::clamp((int)std::lround(f[0]), 0, 2);
                    sec.linear = f[1] > 0.5f;
                    for (int ch = 0; ch < 3; ++ch) {
                        sec.gain[ch] = f[2 + ch];
                        sec.offset[ch] = f[5 + ch];
                    }
                }
            } else if (auto old = ini.Get(L"ui_remove", key + L"_blend")) { // older profiles: one blend per box
                std::vector<float> v6 = numbers(*old);
                // A saved "no panel" reading (gain ~1) is meaningless: measure again instead.
                if (v6.size() == 6 && (v6[0] + v6[1] + v6[2]) / 3 < 0.95f) {
                    UiSection& sec = b.sections[0];
                    sec.state = 1;
                    for (int k = 0; k < 3; ++k) {
                        sec.gain[k] = v6[k];
                        sec.offset[k] = v6[3 + k];
                    }
                }
            }
            s.boxes.push_back(b);
        }
    }
    m_ui.SetSettings(s);
    if (auto v = ini.Get(L"ui_remove", L"show_mask")) { // debug/testing aid; "tests" colours each text test
        std::wstring mode = ToLower(Trim(*v));
        m_ui.debugView = mode == L"tests" ? 2 : mode == L"ai" ? 3 : 0;
        m_ui.showMask = !m_ui.debugView && ParseBool(*v);
    }
    m_neural.enabled = true;
    if (auto v = ini.Get(L"ui_remove", L"ai_fill")) m_neural.enabled = ParseBool(*v, true);
    m_uiSelected = -1;
    if (s.enabled && !s.boxes.empty())
        Log(L"Remove UI: %zu box%s from %s", s.boxes.size(), s.boxes.size() == 1 ? L"" : L"es", path.filename().c_str());
}

void App::ApplyPresetSetting() {
    ApplyUiRemoveSetting(); // per-game UI boxes live next to the preset choice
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
    if (m_enabled) m_needsRender = true;
    UpdateOverlay();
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
    m_overlay.SetOpacity(m_cfg.opacity);
    if (targetChanged && !m_manualTarget) DetachTarget();

    ApplyPresetSetting();
    UpdateOverlay();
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
    case HK_TOGGLE: SetEnabled(!m_enabled); break;
    case HK_NEXT: CyclePreset(+1); break;
    case HK_PREV: CyclePreset(-1); break;
    case HK_RELOAD: if (m_chain.PassCount()) LoadChain(m_chain.PresetPath(), m_chain.Effects()); break;
    case HK_QUIT: m_running = false; break;
    case HK_SCREENSHOT: if (m_overlay.Visible()) RequestScreenshot(); break;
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
    m_pendingShot = (dir / name).wstring();
    m_needsRender = true;
}

void App::UpdateTooltip() {
    std::wstring tip = L"ShaderLens";
    if (!m_chain.PresetPath().empty()) tip += L" - " + m_chain.PresetPath().stem().wstring();
    if (size_t n = m_chain.Effects().size()) tip += L" + " + std::to_wstring(n) + (n == 1 ? L" effect" : L" effects");
    tip += m_targetTitle.empty() ? L"\nWaiting for window" : L"\n" + m_targetTitle;
    if (!m_enabled) tip += L" (off)";
    m_tray.SetTooltip(tip);
}

static std::wstring MenuLabel(const std::wstring& text, const Hotkey& hk) {
    return hk.Valid() ? text + L"\t" + hk.text : text;
}

void App::ShowTrayMenu() {
    HMENU menu = CreatePopupMenu();

    std::wstring status = m_targetTitle.empty() ? L"Waiting for target window..." : L"Attached: " + m_targetTitle;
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
        AppendMenuW(windows, MF_STRING | (w.hwnd == m_tracker.Hwnd() ? MF_CHECKED : 0),
                    ID_WINDOW_BASE + (UINT)m_menuWindows.size(), label.c_str());
        m_menuWindows.push_back(w.hwnd);
    }
    AppendMenuW(windows, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(windows, MF_STRING | (m_tracker.Hwnd() ? 0 : MF_GRAYED), ID_DETACH, L"Detach");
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
    AppendMenuW(menu, MF_STRING | (m_overlay.Visible() ? 0 : MF_GRAYED), ID_SCREENSHOT,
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
        HWND h = m_menuWindows[id - ID_WINDOW_BASE];
        if (IsWindow(h)) AttachToWindow(h, true);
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
        DetachTarget();
        m_cfg.target = {};
        m_launchedPid = 0;
        m_autoMode = false; // an explicit Detach means "stop"; don't jump straight back on
        break;
    case ID_SHOW_FG: m_cfg.showWhen = ShowWhen::Foreground; UpdateOverlay(); break;
    case ID_SHOW_VISIBLE: m_cfg.showWhen = ShowWhen::Visible; m_overlay.Hide(); UpdateOverlay(); break;
    case ID_SHOW_ALWAYS: m_cfg.showWhen = ShowWhen::Always; m_overlay.Hide(); UpdateOverlay(); break;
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
    case WM_CLOSE:
        m_running = false;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace lens
