#include "App.h"
#include "Ini.h"
#include "Log.h"
#include "Util.h"
#include "WindowFinder.h"
#include <cmath>
#include <set>

namespace fs = std::filesystem;

namespace lens {

static std::wstring FormatFloat(float v) {
    wchar_t buf[32];
    swprintf_s(buf, L"%g", v);
    return buf;
}

static const wchar_t* ShowWhenName(ShowWhen s) {
    switch (s) {
    case ShowWhen::Visible: return L"visible";
    case ShowWhen::Always: return L"always";
    default: return L"foreground";
    }
}

// Short name for presets in presets\, full path for anything else.
static std::wstring PresetRef(const fs::path& preset) {
    std::error_code ec;
    if (fs::equivalent(preset.parent_path(), DataDir() / L"presets", ec)) return preset.stem().wstring();
    return preset.wstring();
}

// "bloom, film": short names for effects in effects\, full paths for anything else.
static std::wstring EffectsRef(const std::vector<fs::path>& effects) {
    std::wstring out;
    std::error_code ec;
    for (auto& e : effects) {
        if (!out.empty()) out += L", ";
        out += fs::equivalent(e.parent_path(), DataDir() / L"effects", ec) ? e.stem().wstring() : e.wstring();
    }
    return out.empty() ? L"none" : out;
}

// One line per parameter override; later duplicates (e.g. from --param) win.
static std::vector<std::pair<std::wstring, std::wstring>> ParamEntries(const std::vector<std::pair<std::wstring, float>>& params) {
    std::vector<std::pair<std::wstring, std::wstring>> entries;
    for (auto& [name, value] : params) {
        auto it = std::find_if(entries.begin(), entries.end(), [&](auto& e) { return e.first == name; });
        if (it != entries.end()) it->second = FormatFloat(value);
        else entries.emplace_back(name, FormatFloat(value));
    }
    return entries;
}

bool App::SaveToProfile() {
    IniEditor ini;
    ini.Load(m_cfg.profilePath); // keeps the user's comments and target settings

    ini.Set(L"shader", L"preset", PresetIsNone() ? L"none" : PresetRef(m_chain.PresetPath()));
    ini.Set(L"shader", L"effects", EffectsRef(m_chain.Effects()));
    ini.Set(L"overlay", L"show_when", ShowWhenName(m_cfg.showWhen));
    ini.Set(L"overlay", L"opacity", std::to_wstring(m_cfg.opacity));
    ini.Set(L"overlay", L"fps_cap", std::to_wstring(m_cfg.fpsCap));
    ini.ReplaceKeys(L"params", ParamEntries(m_cfg.params));

    // Remove UI boxes are per game, so they only live in profiles.
    const UiRemoveSettings& ui = m_ui.Settings();
    Ini existing;
    bool hadSection = false;
    if (existing.Load(m_cfg.profilePath))
        for (auto& e : existing.Entries()) hadSection |= e.section == L"ui_remove";
    if (ui.enabled || !ui.boxes.empty() || hadSection) {
        std::vector<std::pair<std::wstring, std::wstring>> entries;
        entries.emplace_back(L"enabled", ui.enabled ? L"true" : L"false");
        entries.emplace_back(L"ai_fill", m_neural.enabled ? L"true" : L"false");
        auto fmt = [](std::initializer_list<float> vals) {
            std::wstring s;
            wchar_t buf[32];
            for (float v : vals) {
                swprintf_s(buf, L"%.4f", v);
                if (!s.empty()) s += L' ';
                s += buf;
            }
            return s;
        };
        for (size_t i = 0; i < ui.boxes.size(); ++i) {
            const UiBox& b = ui.boxes[i];
            std::wstring key = L"box" + std::to_wstring(i);
            entries.emplace_back(key, fmt({b.x, b.y, b.w, b.h}));
            if (b.manual) entries.emplace_back(key + L"_manual", fmt({b.opacity, b.color[0], b.color[1], b.color[2]}));
            if (b.keepText) entries.emplace_back(key + L"_keep_text", L"true");
            if (std::fabs(b.strength - 1.0f) > 0.004f) entries.emplace_back(key + L"_strength", fmt({b.strength}));
            if (b.recolour) // new panel: opacity, then colour
                entries.emplace_back(key + L"_recolour", fmt({b.recolourOpacity, b.recolourColor[0], b.recolourColor[1],
                                                              b.recolourColor[2]}));
            if (b.segmented) { // where a long box was cut: axis, then each later section's start
                std::wstring v = b.axis == 0 ? L"x" : L"y";
                for (size_t k = 1; k < b.sections.size(); ++k) v += L" " + fmt({b.sections[k].start});
                entries.emplace_back(key + L"_sections", v);
            }
            bool anyMeasured = false;
            for (const UiSection& sec : b.sections) anyMeasured |= sec.state != 0;
            if (anyMeasured) { // per section: state (1 panel, 2 none), linear, gain rgb, offset rgb
                std::wstring v;
                for (const UiSection& sec : b.sections) {
                    if (!v.empty()) v += L"  ";
                    v += fmt({(float)sec.state, sec.linear ? 1.0f : 0.0f, sec.gain[0], sec.gain[1], sec.gain[2],
                              sec.offset[0], sec.offset[1], sec.offset[2]});
                }
                entries.emplace_back(key + L"_measured", v);
            }
        }
        ini.ReplaceKeys(L"ui_remove", entries);
    }

    if (!ini.Save(m_cfg.profilePath)) {
        PanelStatus("Could not write " + ToUtf8(m_cfg.profilePath.filename().wstring()), true);
        return false;
    }
    m_profileTime = FileWriteTime(m_cfg.profilePath); // our own write must not trigger a hot reload
    m_panelDirty = false;
    PanelStatus("Saved to " + ToUtf8(m_cfg.profilePath.filename().wstring()));
    Log(L"Saved profile %s", m_cfg.profilePath.c_str());
    return true;
}

bool App::SaveAsGlobalDefault() {
    fs::path path = DataDir() / L"settings.ini";
    IniEditor ini;
    ini.Load(path); // keeps comments and the [hotkeys] section

    ini.Set(L"general", L"preset", PresetIsNone() ? L"none" : PresetRef(m_chain.PresetPath()));
    ini.Set(L"general", L"effects", EffectsRef(m_chain.Effects()));
    ini.Set(L"general", L"show_when", ShowWhenName(m_cfg.showWhen));
    ini.Set(L"general", L"opacity", std::to_wstring(m_cfg.opacity));
    ini.Set(L"general", L"fps_cap", std::to_wstring(m_cfg.fpsCap));
    ini.ReplaceKeys(L"params", ParamEntries(m_cfg.params));

    if (!ini.Save(path)) {
        PanelStatus("Could not write settings.ini", true);
        return false;
    }
    Log(L"Saved defaults for every game to %s", path.c_str());

    // A game's profile still wins over the defaults. Say so rather than silently surprising.
    std::vector<std::string> stillOverridden;
    if (!m_cfg.profilePath.empty()) {
        Ini profile;
        if (profile.Load(m_cfg.profilePath)) {
            auto note = [&](const std::string& what) {
                if (std::find(stillOverridden.begin(), stillOverridden.end(), what) == stillOverridden.end())
                    stillOverridden.push_back(what);
            };
            for (auto& e : profile.Entries()) {
                std::wstring k = ToLower(e.key);
                if (e.section == L"params") note("parameters");
                else if (k == L"preset") note("preset");
                else if (k == L"effects") note("effects");
                else if (k == L"show_when") note("show mode");
                else if (k == L"opacity") note("opacity");
                else if (k == L"fps_cap") note("FPS cap");
            }
        }
    }
    if (stillOverridden.empty()) {
        m_panelDirty = false;
        PanelStatus("Saved as the default for every game (settings.ini).");
    } else {
        std::string list;
        for (size_t i = 0; i < stillOverridden.size(); ++i)
            list += (i ? (i + 1 == stillOverridden.size() ? " and " : ", ") : "") + stillOverridden[i];
        PanelStatus("Saved as the default for every game. " + ToUtf8(m_cfg.profilePath.filename().wstring()) +
                    " still sets its own " + list + " for this game; use Save to profile to update it.");
    }
    return true;
}

bool App::CreateProfile(const std::wstring& rawName) {
    std::wstring name = SanitizeFileName(rawName);
    if (name.empty() || !m_tracker.IsAlive()) return false;
    fs::path dir = DataDir() / L"profiles";
    fs::path path = dir / (name + L".ini");
    std::error_code ec;
    if (fs::exists(path, ec)) {
        PanelStatus("A profile called " + ToUtf8(name) + " already exists.", true);
        return false;
    }
    fs::create_directories(dir, ec);

    // Match by executable and window class: both stay stable, unlike titles with version numbers.
    WindowInfo info = DescribeWindow(m_tracker.Hwnd());
    IniEditor ini;
    ini.AppendLine(L"description = " + (info.title.empty() ? info.exe : info.title));
    ini.Set(L"target", L"process", info.exe);
    if (!info.className.empty()) ini.Set(L"target", L"class", info.className);
    if (!ini.Save(path)) {
        PanelStatus("Could not create " + ToUtf8(path.filename().wstring()), true);
        return false;
    }

    m_cfg.profilePath = path;
    m_cfg.profileName = name;
    m_cfg.target = {};
    m_cfg.target.process = info.exe;
    m_cfg.target.className = info.className;
    m_manualTarget = false;
    m_args.push_back(L"--profile"); // so a later hot reload rebuilds from this profile
    m_args.push_back(path.wstring());
    m_newProfileName[0] = 0;
    return SaveToProfile();
}

// Writes the preset and every added effect as one preset: each file's passes in order, with
// their per-pass settings renumbered and shader paths re-based for the new file's folder.
static bool BakePasses(const std::vector<fs::path>& files, const fs::path& dst, IniEditor& out) {
    static const std::set<std::wstring> kPassKeys = {
        L"shader", L"filter_linear", L"float_framebuffer", L"srgb_framebuffer", L"scale_type", L"scale_type_x",
        L"scale_type_y", L"scale", L"scale_x", L"scale_y", L"dlss_preset", L"dlss_neural_rendering", L"xess_quality"};
    out.Set(L"", L"shaders", L"0"); // near the top; the real count is filled in below
    int total = 0;
    for (auto& f : files) {
        Ini in;
        if (!in.Load(f)) return false;
        int count = _wtoi(in.GetOr(L"", L"shaders", L"0").c_str());
        out.AppendLine(L"");
        out.AppendLine(L"# from " + f.stem().wstring());
        for (auto& e : in.Entries()) {
            if (!e.section.empty()) continue;
            size_t d = e.key.find_last_not_of(L"0123456789");
            if (d == std::wstring::npos || d + 1 == e.key.size()) continue;
            std::wstring prefix = ToLower(e.key.substr(0, d + 1));
            int idx = _wtoi(e.key.c_str() + d + 1);
            if (!kPassKeys.count(prefix) || idx < 0 || idx >= count) continue;
            std::wstring value = e.value;
            if (prefix == L"shader" && ToLower(value).rfind(L"builtin:", 0) != 0) {
                fs::path abs = (f.parent_path() / value).lexically_normal();
                fs::path rel = abs.lexically_relative(dst.parent_path());
                value = (rel.empty() ? abs : rel).generic_wstring();
            }
            out.AppendLine(prefix + std::to_wstring(total + idx) + L" = " + value);
        }
        total += count;
    }
    out.Set(L"", L"shaders", std::to_wstring(total));
    out.AppendLine(L"");
    return total > 0;
}

bool App::SavePresetAs(const std::wstring& name) {
    fs::path src = m_chain.PresetPath();
    fs::path dst = DataDir() / L"presets" / (name + L".preset");
    const std::vector<fs::path> effects = m_chain.Effects();
    const bool bake = !effects.empty();
    IniEditor ini;
    std::set<std::wstring> paramNames;
    for (auto& p : m_chain.Params()) paramNames.insert(ToLower(FromUtf8(p.name)));
    std::error_code ec;

    if (bake) {
        std::vector<fs::path> files;
        if (!src.empty()) files.push_back(src);
        files.insert(files.end(), effects.begin(), effects.end());
        ini.Set(L"", L"description", L"");
        if (!BakePasses(files, dst, ini)) {
            PanelStatus("Could not read the current preset or effects", true);
            return false;
        }
    } else if (src.empty() || !ini.Load(src)) {
        PanelStatus("Could not read the current preset", true);
        return false;
    } else {
        ini.RemoveKeysIf([&](const std::wstring& key) {
            auto k = ToLower(key);
            return k == L"description" || paramNames.count(k) > 0;
        });
    }

    // shaderN paths are relative to the preset; re-base them if the new file lives elsewhere.
    if (!bake && !fs::equivalent(src.parent_path(), dst.parent_path(), ec)) {
        Ini parsed;
        parsed.Load(src);
        int count = _wtoi(parsed.GetOr(L"", L"shaders", L"0").c_str());
        for (int i = 0; i < count; ++i) {
            auto rel = parsed.Get(L"", L"shader" + std::to_wstring(i));
            if (!rel) continue;
            fs::path abs = (src.parent_path() / *rel).lexically_normal();
            fs::path rebased = abs.lexically_relative(dst.parent_path());
            ini.Set(L"", L"shader" + std::to_wstring(i), (rebased.empty() ? abs : rebased).generic_wstring());
        }
    }

    std::wstring based = src.empty() ? L"" : src.stem().wstring();
    for (auto& e : effects) based += (based.empty() ? L"" : L" + ") + e.stem().wstring();
    ini.Set(L"", L"description", L"Saved from the ShaderLens panel (based on " + based + L")");
    for (auto& p : m_chain.Params())
        if (std::fabs(p.value - p.def) > 1e-6f) ini.Set(L"", FromUtf8(p.name), FormatFloat(p.value));

    if (!ini.Save(dst)) {
        PanelStatus("Could not write " + ToUtf8(dst.filename().wstring()), true);
        return false;
    }
    Log(L"Saved preset %s", dst.c_str());

    // The new preset now carries these values itself, so drop them as profile overrides.
    std::erase_if(m_cfg.params, [&](auto& p) { return paramNames.count(ToLower(p.first)) > 0; });
    m_presets = ListDataFiles(L"presets", L".preset");
    LoadChain(dst, {}); // the added effects are part of the new preset now
    m_newPresetName[0] = 0;
    m_panelDirty = !m_cfg.profilePath.empty(); // the profile should now point at the new preset
    PanelStatus("Saved preset " + ToUtf8(name) + (bake ? " (the added effects are built in)" : "") +
                (m_cfg.profilePath.empty() ? "" : ". Save to profile to make it the default."));
    return true;
}

} // namespace lens
