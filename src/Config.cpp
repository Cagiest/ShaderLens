#include "Config.h"
#include "Ini.h"
#include "Log.h"
#include "Util.h"
#include <map>

namespace fs = std::filesystem;

namespace lens {

bool ParseHotkey(const std::wstring& text, Hotkey& out) {
    out = {};
    out.text = Trim(text);
    auto lower = ToLower(out.text);
    if (lower.empty() || lower == L"none" || lower == L"off") return true;

    static const std::map<std::wstring, UINT> named = {
        {L"left", VK_LEFT}, {L"right", VK_RIGHT}, {L"up", VK_UP}, {L"down", VK_DOWN},
        {L"pageup", VK_PRIOR}, {L"pagedown", VK_NEXT}, {L"home", VK_HOME}, {L"end", VK_END},
        {L"insert", VK_INSERT}, {L"delete", VK_DELETE}, {L"space", VK_SPACE}, {L"tab", VK_TAB},
        {L"enter", VK_RETURN}, {L"backspace", VK_BACK}, {L"pause", VK_PAUSE}, {L"scrolllock", VK_SCROLL},
        {L"plus", VK_OEM_PLUS}, {L"minus", VK_OEM_MINUS}, {L"comma", VK_OEM_COMMA}, {L"period", VK_OEM_PERIOD},
    };

    UINT mods = MOD_NOREPEAT;
    UINT vk = 0;
    for (auto& part : Split(lower, L'+')) {
        if (part == L"ctrl" || part == L"control") mods |= MOD_CONTROL;
        else if (part == L"alt") mods |= MOD_ALT;
        else if (part == L"shift") mods |= MOD_SHIFT;
        else if (part == L"win") mods |= MOD_WIN;
        else if (part.size() == 1 && std::iswalnum(part[0])) vk = (UINT)std::towupper(part[0]);
        else if (part.size() >= 2 && part[0] == L'f' && std::iswdigit(part[1])) {
            int n = _wtoi(part.c_str() + 1);
            if (n < 1 || n > 24) return false;
            vk = VK_F1 + n - 1;
        } else if (part.rfind(L"numpad", 0) == 0 && part.size() == 7 && std::iswdigit(part[6])) {
            vk = VK_NUMPAD0 + (part[6] - L'0');
        } else if (auto it = named.find(part); it != named.end()) vk = it->second;
        else return false;
    }
    if (!vk) return false;
    out.mods = mods;
    out.vk = vk;
    return true;
}

static bool ParseInt(const std::wstring& v, int& out) {
    wchar_t* end = nullptr;
    long n = wcstol(v.c_str(), &end, 0);
    if (end == v.c_str()) return false;
    out = (int)n;
    return true;
}

bool ApplyConfigKey(Config& cfg, const std::wstring& sectionIn, const std::wstring& keyIn,
                    const std::wstring& value, std::wstring& err) {
    std::wstring section = ToLower(sectionIn);
    std::wstring key = ToLower(keyIn);
    std::replace(key.begin(), key.end(), L'-', L'_');

    if (section == L"params") {
        cfg.params.emplace_back(keyIn, (float)_wtof(value.c_str()));
        return true;
    }
    if (section == L"ui_remove") return true; // Remove UI was removed; old profiles may still have it
    if (section == L"hotkeys") {
        Hotkey* hk = key == L"toggle" ? &cfg.hkToggle
                   : key == L"next_preset" ? &cfg.hkNext
                   : key == L"prev_preset" ? &cfg.hkPrev
                   : key == L"reload" ? &cfg.hkReload
                   : key == L"quit" ? &cfg.hkQuit
                   : key == L"screenshot" ? &cfg.hkScreenshot
                   : key == L"panel" ? &cfg.hkPanel : nullptr;
        if (!hk) { err = L"unknown hotkey '" + keyIn + L"'"; return false; }
        if (!ParseHotkey(value, *hk)) { err = L"bad hotkey '" + value + L"'"; return false; }
        return true;
    }

    int n = 0;
    if (key == L"process") cfg.target.process = value;
    else if (key == L"title") cfg.target.title = value;
    else if (key == L"class") cfg.target.className = value;
    else if (key == L"hwnd") cfg.target.hwnd = (HWND)(ULONG_PTR)wcstoull(value.c_str(), nullptr, 0);
    else if (key == L"pid") cfg.target.pid = (DWORD)wcstoul(value.c_str(), nullptr, 0);
    else if (key == L"auto_attach") cfg.autoAttach = ParseBool(value, true);
    else if (key == L"preset") cfg.preset = value;
    else if (key == L"effects") { // comma-separated, in order; empty = none
        cfg.effects.clear();
        for (auto& e : Split(value, L',')) {
            std::wstring name = Trim(e);
            if (!name.empty() && ToLower(name) != L"none") cfg.effects.push_back(name);
        }
    }
    else if (key == L"show_when") {
        auto v = ToLower(value);
        if (v == L"foreground" || v == L"focused" || v == L"focus") cfg.showWhen = ShowWhen::Foreground;
        else if (v == L"visible") cfg.showWhen = ShowWhen::Visible;
        else if (v == L"always") cfg.showWhen = ShowWhen::Always;
        else { err = L"show_when must be foreground|visible|always"; return false; }
    } else if (key == L"on_exit") {
        auto v = ToLower(value);
        if (v == L"wait") cfg.onExit = OnTargetExit::Wait;
        else if (v == L"quit" || v == L"exit") cfg.onExit = OnTargetExit::Quit;
        else { err = L"on_exit must be wait|quit"; return false; }
        cfg.onExitExplicit = true;
    } else if (key == L"wait") cfg.wait = ParseBool(value, true);
    else if (key == L"wait_timeout") { if (!ParseInt(value, cfg.waitTimeoutSec)) { err = L"bad wait_timeout"; return false; } }
    else if (key == L"launch") cfg.launch = value;
    else if (key == L"launch_args") cfg.launchArgs = value;
    else if (key == L"launch_dir") cfg.launchDir = value;
    else if (key == L"vsync") cfg.vsync = ParseBool(value, true);
    else if (key == L"fps_cap") { if (!ParseInt(value, cfg.fpsCap)) { err = L"bad fps_cap"; return false; } }
    else if (key == L"opacity") {
        if (!ParseInt(value, n) || n < 1 || n > 100) { err = L"opacity must be 1-100"; return false; }
        cfg.opacity = n;
    } else if (key == L"exclude_from_capture") cfg.excludeFromCapture = ParseBool(value);
    else if (key == L"include_titlebar") cfg.includeTitleBar = ParseBool(value);
    else if (key == L"capture_cursor") cfg.captureCursor = ParseBool(value);
    else if (key == L"hotkeys") cfg.hotkeys = ParseBool(value, true);
    else if (key == L"tray") cfg.tray = ParseBool(value, true);
    else if (key == L"hot_reload") cfg.hotReload = ParseBool(value, true);
    else if (key == L"start_disabled") cfg.startDisabled = ParseBool(value);
    else if (key == L"streamline") { /* DLSS was removed; accepted so old settings load quietly */ }
    else if (key == L"dump_frame") cfg.dumpFrame = value;
    else if (key == L"panel_snapshot") cfg.panelSnapshot = value;
    else if (key == L"name" || key == L"description") { /* informational */ }
    else { err = L"unknown setting '" + keyIn + L"'"; return false; }
    return true;
}

bool LoadConfigFile(Config& cfg, const fs::path& path, std::wstring& err) {
    Ini ini;
    if (!ini.Load(path)) { err = L"cannot read " + path.wstring(); return false; }
    for (auto& e : ini.Entries()) {
        std::wstring keyErr;
        if (!ApplyConfigKey(cfg, e.section, e.key, e.value, keyErr))
            Log(L"%s: %s (ignored)", path.filename().c_str(), keyErr.c_str());
    }
    return true;
}

fs::path ResolveDataPath(const std::wstring& nameOrPath, const wchar_t* folder, const wchar_t* ext) {
    if (nameOrPath.empty()) return {};
    std::error_code ec;
    fs::path p(nameOrPath);
    if (fs::is_regular_file(p, ec)) return fs::absolute(p, ec);
    fs::path base = DataDir() / folder;
    if (fs::is_regular_file(base / p, ec)) return base / p;
    fs::path withExt = base / (nameOrPath + ext);
    if (fs::is_regular_file(withExt, ec)) return withExt;
    return {};
}

std::vector<fs::path> ListDataFiles(const wchar_t* folder, const wchar_t* ext) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(DataDir() / folder, ec))
        if (e.is_regular_file() && ToLower(e.path().extension().wstring()) == ext) out.push_back(e.path());
    std::sort(out.begin(), out.end());
    return out;
}

bool BuildConfig(int argc, wchar_t** argv, Config& cfg, std::wstring& err) {
    ParseHotkey(L"Ctrl+Alt+S", cfg.hkToggle);
    ParseHotkey(L"Ctrl+Alt+Right", cfg.hkNext);
    ParseHotkey(L"Ctrl+Alt+Left", cfg.hkPrev);
    ParseHotkey(L"Ctrl+Alt+R", cfg.hkReload);
    ParseHotkey(L"Ctrl+Alt+Q", cfg.hkQuit);
    ParseHotkey(L"Ctrl+Alt+P", cfg.hkScreenshot);
    ParseHotkey(L"Ctrl+Alt+O", cfg.hkPanel);

    std::error_code ec;
    fs::path settings = DataDir() / L"settings.ini";
    if (fs::exists(settings, ec)) LoadConfigFile(cfg, settings, err);
    err.clear();

    // Flags that take no value, mapped to (key, value).
    static const std::map<std::wstring, std::pair<std::wstring, std::wstring>> flags = {
        {L"wait", {L"wait", L"1"}}, {L"no-wait", {L"wait", L"0"}},
        {L"vsync", {L"vsync", L"1"}}, {L"no-vsync", {L"vsync", L"0"}}, {L"no-hotkeys", {L"hotkeys", L"0"}},
        {L"no-tray", {L"tray", L"0"}}, {L"no-hot-reload", {L"hot_reload", L"0"}},
        {L"exclude-from-capture", {L"exclude_from_capture", L"1"}},
        {L"include-titlebar", {L"include_titlebar", L"1"}},
        {L"capture-cursor", {L"capture_cursor", L"1"}},
        {L"start-disabled", {L"start_disabled", L"1"}},
    };

    // Pass 1: find the profile (--profile X, or a bare first argument).
    std::vector<std::pair<std::wstring, std::wstring>> args; // (name, value)
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"-h" || a == L"--help" || a == L"/?") { cfg.help = true; continue; }
        if (a == L"--list-windows") { cfg.listWindows = true; continue; }
        if (a == L"--list-presets") { cfg.listPresets = true; continue; }
        if (a == L"--list-profiles") { cfg.listProfiles = true; continue; }
        if (a.rfind(L"--", 0) != 0) {
            if (i == 1) { args.emplace_back(L"profile", a); continue; }
            err = L"unexpected argument '" + a + L"'";
            return false;
        }
        std::wstring name = a.substr(2), value;
        size_t eq = name.find(L'=');
        if (eq != std::wstring::npos) { value = name.substr(eq + 1); name = name.substr(0, eq); }
        else if (flags.count(name)) { args.emplace_back(name, L""); continue; }
        else if (i + 1 < argc) value = argv[++i];
        else { err = L"missing value for --" + name; return false; }
        args.emplace_back(name, value);
    }

    for (auto& [name, value] : args) {
        if (name != L"profile") continue;
        cfg.profilePath = ResolveDataPath(value, L"profiles", L".ini");
        if (cfg.profilePath.empty()) { err = L"profile not found: " + value; return false; }
        cfg.profileName = cfg.profilePath.stem().wstring();
        if (!LoadConfigFile(cfg, cfg.profilePath, err)) return false;
    }

    // Pass 2: everything else overrides the profile.
    bool targetFromCli = false;
    for (auto& [name, value] : args) {
        if (name == L"profile") continue;
        if (auto f = flags.find(name); f != flags.end()) {
            ApplyConfigKey(cfg, L"", f->second.first, f->second.second, err);
            continue;
        }
        if (name == L"param") {
            size_t eq = value.find(L'=');
            if (eq == std::wstring::npos) { err = L"--param expects NAME=VALUE"; return false; }
            cfg.params.emplace_back(Trim(value.substr(0, eq)), (float)_wtof(value.c_str() + eq + 1));
            continue;
        }
        if (name.rfind(L"hotkey-", 0) == 0) {
            if (!ApplyConfigKey(cfg, L"hotkeys", name.substr(7), value, err)) return false;
            continue;
        }
        if (name == L"process" || name == L"title" || name == L"class" || name == L"hwnd" || name == L"pid") {
            if (!targetFromCli) { cfg.target = {}; targetFromCli = true; } // CLI target replaces profile target
        }
        if (!ApplyConfigKey(cfg, L"", name, value, err)) { err = L"--" + name + L": " + err; return false; }
    }

    // Launching a game usually means "quit when the game quits".
    if (!cfg.launch.empty() && !cfg.onExitExplicit) cfg.onExit = OnTargetExit::Quit;
    return true;
}

std::wstring UsageText() {
    return LR"(ShaderLens - per-window shader overlay

Usage: ShaderLens [profile] [options]

Target (all given fields must match; wildcards * ? and alternatives a|b allowed):
  --profile <name|path>     Load profiles\<name>.ini (or a bare first argument)
  --process <exe>           e.g. RobloxPlayerBeta.exe, javaw.exe|java.exe
  --title <pattern>         Window title, e.g. "Minecraft*"
  --class <pattern>         Window class, e.g. GLFW30
  --hwnd <handle>           Exact window handle (hex ok: 0x1234)
  --pid <id>                Exact process id

Shader:
  --preset <name|path>      presets\<name>.preset, or "none" (the default: overlay off)
  --effects a,b,...         Stack effects\<name>.preset after the preset, in order (or "none")
  --param NAME=VALUE        Override a shader parameter (repeatable)

Behaviour:
  --show-when <mode>        foreground (default) | visible | always
  --wait / --no-wait        Wait for the target window to appear (default: wait)
  --wait-timeout <sec>      Give up waiting after N seconds (0 = forever)
  --on-exit <wait|quit>     When the target closes (default: wait; quit with --launch)
  --launch <path|uri>       Start a game/launcher/shortcut, then attach to it
  --launch-args <args>      Arguments for --launch
  --launch-dir <dir>        Working directory for --launch
  --start-disabled          Start with the effect toggled off

Output:
  --fps-cap <n>             Limit overlay redraws per second (0 = unlimited)
  --vsync                   Wait for the next refresh before showing each frame (adds lag)
  --opacity <1-100>         Blend the effect over the original game image
  --include-titlebar        Cover the whole window instead of the client area
  --capture-cursor          Include the mouse cursor in the captured image
  --exclude-from-capture    Hide the overlay from screenshots/recorders
  --dump-frame <file.png>   Save the first shaded frame (screenshot hotkey: Ctrl+Alt+P)
  --panel-snapshot <file.png>  Render the settings panel to an image and exit

Controls:
  --no-hotkeys  --no-tray  --no-hot-reload
  --hotkey-<toggle|next_preset|prev_preset|reload|quit|screenshot|panel> "Ctrl+Alt+X"
  Settings panel: Ctrl+Alt+O (or the tray menu)

Info:
  --list-windows  --list-presets  --list-profiles  --help
  --validate                Compile every preset and report shader errors

Examples:
  ShaderLens roblox
  ShaderLens minecraft-java --preset crt-classic --param SCANLINE_STRENGTH=0.6
  ShaderLens --process notepad.exe --preset retro-pixel --show-when visible
  ShaderLens --launch "C:\Games\MyGame.exe" --preset vivid
)";
}

} // namespace lens
