#include "App.h"
#include "Ini.h"
#include "Log.h"
#include "Util.h"
#include "WindowFinder.h"
#include <imgui.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>

namespace fs = std::filesystem;

namespace lens {

static const ImVec4 kAccent(0.40f, 0.62f, 1.00f, 1.00f);
static const ImVec4 kChanged(1.00f, 0.78f, 0.35f, 1.00f);
static const ImVec4 kError(1.00f, 0.45f, 0.45f, 1.00f);

static bool Differs(float a, float b) { return std::fabs(a - b) > 1e-6f; }

void App::TogglePanel() {
    if (m_boxEditor.IsOpen()) { // the panel hotkey also finishes box drawing
        m_boxEditor.Close();
        OpenPanel();
        return;
    }
    if (m_panel.IsOpen()) ClosePanel(true);
    else OpenPanel();
}

void App::OpenPanel(bool takeFocus) {
    RECT area{};
    HWND dpiSource = nullptr;
    TargetGeometry g;
    if (m_tracker.IsAlive() && !IsIconic(m_tracker.Hwnd()) && m_tracker.GetGeometry(m_cfg.includeTitleBar, g)) {
        area = g.overlayRect;
        dpiSource = m_tracker.Hwnd();
    } else {
        POINT pt;
        GetCursorPos(&pt);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi);
        area = mi.rcWork;
    }
    m_presets = ListDataFiles(L"presets", L".preset");
    RefreshEffectList();
    m_panelCloseRequested = false;
    m_panel.Open(m_inst, m_device.Get(), m_ctx.Get(), area, dpiSource, takeFocus);
    m_captureCount = m_renderCount = 0;
    m_fpsWindowStart = GetTickCount64();
    m_lastPoll = 0; // re-check overlay visibility now that the panel holds focus
    PlacePanel();
}

void App::PlacePanel() {
    if (!m_panel.IsOpen() || !m_tracker.IsAlive()) return; // not attached: it stays where it opened
    HWND game = m_tracker.Hwnd();
    TargetGeometry g{};
    bool show = !IsIconic(game) && IsWindowVisible(game) && !IsWindowCloaked(game) &&
                m_tracker.GetGeometry(m_cfg.includeTitleBar, g);
    if (show && m_cfg.showWhen == ShowWhen::Foreground) {
        // Goes away with the game when you switch apps; our own windows (the panel, the tray
        // menu) count as the game.
        HWND fg = GetForegroundWindow();
        DWORD pid = 0;
        if (fg) GetWindowThreadProcessId(fg, &pid);
        show = fg == game || pid == GetCurrentProcessId();
    }
    m_panel.Follow(show ? &g.overlayRect : nullptr);
    if (!show) return;
    // UpdateOverlay has already put the overlay above the game; the panel goes above both.
    m_panel.KeepAbove(m_overlay.Visible() ? m_overlay.Hwnd() : game, m_cfg.showWhen != ShowWhen::Visible);
}

void App::ClosePanel(bool returnFocusToGame) {
    if (!m_panel.IsOpen()) return;
    m_confirmOverwrite = false;
    // Hand focus back first so the game (not some random window) becomes active.
    if (returnFocusToGame && m_tracker.IsAlive()) SetForegroundWindow(m_tracker.Hwnd());
    m_panel.Close();
    if (m_compare) { m_compare = false; m_needsRender = true; }
    m_lastPoll = 0;
}

void App::RenderPanel() {
    if (!m_panel.IsOpen()) return;
    if (m_panel.ConsumeCloseRequest()) { ClosePanel(true); return; } // user clicked the panel's X

    ULONGLONG now = GetTickCount64();
    if (now - m_fpsWindowStart >= 1000) {
        double secs = (double)(now - m_fpsWindowStart) / 1000.0;
        m_captureFps = (int)std::lround(m_captureCount / secs);
        m_renderFps = (int)std::lround(m_renderCount / secs);
        m_captureCount = m_renderCount = 0;
        m_fpsWindowStart = now;
    }
    m_panel.Frame([this] { DrawPanel(); });
    if (m_boxEditRequested) {
        m_boxEditRequested = false;
        StartBoxEditing();
        return;
    }
    if (m_panelCloseRequested) {
        m_panelCloseRequested = false;
        ClosePanel(true);
    }
}

void App::PanelStatus(const std::string& text, bool error) {
    m_panelStatus = text;
    m_panelStatusError = error;
    m_panelStatusTime = GetTickCount64();
}

void App::SetParamOverride(const std::string& name, float value) {
    std::wstring w = FromUtf8(name);
    bool found = false;
    for (auto& [n, v] : m_cfg.params)
        if (n == w) { v = value; found = true; }
    if (!found) m_cfg.params.emplace_back(w, value);
    m_needsRender = true;
    m_panelDirty = true;
}

void App::RemoveParamOverride(const std::string& name) {
    std::wstring w = FromUtf8(name);
    std::erase_if(m_cfg.params, [&](auto& p) { return p.first == w; });
    m_needsRender = true;
    m_panelDirty = true;
}

void App::DrawPanel() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    std::string title = "ShaderLens";
    if (!m_targetTitle.empty()) title += "  \xC2\xB7  " + ToUtf8(m_targetTitle);
    title += "###ShaderLensPanel";

    bool open = true;
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin(title.c_str(), &open, flags)) {
        ImGui::PushItemWidth(-ImGui::GetFontSize() * 4.5f); // leave room for labels

        if (!m_tracker.IsAlive()) DrawAttachSection();

        ImGui::SeparatorText("Effect");
        bool enabled = m_enabled;
        if (ImGui::Checkbox("Enabled", &enabled)) SetEnabled(enabled);
        if (m_cfg.hkToggle.Valid()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", ToUtf8(m_cfg.hkToggle.text).c_str());
        }

        const char* noneLabel = m_chain.Effects().empty() ? "None (off)" : "None";
        std::string current = PresetIsNone() ? noneLabel : ToUtf8(m_chain.PresetPath().stem().wstring());
        if (ImGui::BeginCombo("Preset", current.c_str())) {
            bool none = PresetIsNone();
            if (ImGui::Selectable(noneLabel, none) && !none) {
                ClearPreset(true);
                m_panelDirty = true;
            }
            if (none) ImGui::SetItemDefaultFocus();
            ImGui::Separator();
            for (auto& p : m_presets) {
                bool selected = p == m_chain.PresetPath();
                if (ImGui::Selectable(ToUtf8(p.stem().wstring()).c_str(), selected) && !selected) {
                    if (LoadPreset(p, true)) m_panelDirty = true;
                    else PanelStatus("That preset failed to compile; see ShaderLens.log", true);
                }
                if (selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        DrawEffects();

        const char* modes[] = {"Only while the game is focused", "Whenever the game is visible", "Always on top"};
        int mode = (int)m_cfg.showWhen;
        if (ImGui::Combo("Show", &mode, modes, IM_ARRAYSIZE(modes))) {
            m_cfg.showWhen = (ShowWhen)mode;
            m_overlay.Hide();
            UpdateOverlay();
            m_panelDirty = true;
        }
        if (ImGui::SliderInt("Opacity", &m_cfg.opacity, 1, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
            m_overlay.SetOpacity(m_cfg.opacity);
            m_panelDirty = true;
        }
        if (ImGui::SliderInt("FPS cap", &m_cfg.fpsCap, 0, 240, m_cfg.fpsCap == 0 ? "off" : "%d fps",
                             ImGuiSliderFlags_AlwaysClamp))
            m_panelDirty = true;

        DrawParameters();

        DrawUiRemoveSection();

        ImGui::SeparatorText("Compare");
        if (ImGui::Checkbox("Split view (left side = original)", &m_compare)) m_needsRender = true;
        if (m_compare && ImGui::SliderFloat("Split", &m_compareSplit, 0.0f, 1.0f, "%.2f")) m_needsRender = true;

        ImGui::SeparatorText("Performance");
        if (ImGui::BeginTable("perf", 2)) {
            auto row = [](const char* label, const std::string& value) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", label);
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(value.c_str());
            };
            char buf[96];
            snprintf(buf, sizeof buf, "%.2f ms", m_gpuTimer.Milliseconds());
            row("Shader GPU time", buf);
            snprintf(buf, sizeof buf, "%d / s", m_captureFps);
            row("Game frames", buf);
            snprintf(buf, sizeof buf, "%d / s", m_renderFps);
            row("Overlay frames", buf);
            snprintf(buf, sizeof buf, "%u x %u, %zu pass%s", m_origW, m_origH, m_chain.PassCount(),
                     m_chain.PassCount() == 1 ? "" : "es");
            row("Image", buf);
            ImGui::EndTable();
        }
        if (m_chain.UsesDlss()) {
            bool ok = m_dlss.Available();
            ImGui::PushStyleColor(ImGuiCol_Text, ok ? kAccent : kError);
            ImGui::TextWrapped("%s", ToUtf8(m_dlss.Status()).c_str());
            ImGui::PopStyleColor();
        }
        if (m_chain.UsesXess()) {
            bool ok = m_xess.Available();
            ImGui::PushStyleColor(ImGuiCol_Text, ok ? kAccent : kError);
            ImGui::TextWrapped("%s", ToUtf8(m_xess.Status()).c_str());
            ImGui::PopStyleColor();
            if (ok) {
                static const char* kQLabels[] = {"Native AA (sharpest)", "Ultra Quality Plus", "Ultra Quality",
                                                 "Quality", "Balanced", "Performance", "Ultra Performance"};
                static const int kQValues[] = {106, 105, 104, 103, 102, 101, 100};
                int cur = m_chain.XessQuality();
                int sel = 0;
                for (int k = 0; k < 7; ++k)
                    if (kQValues[k] == cur) sel = k;
                ImGui::SetNextItemWidth(220);
                if (ImGui::Combo("XeSS quality", &sel, kQLabels, 7)) m_chain.SetXessQuality(kQValues[sel]);
            }
        }

        DrawSaveSection();

        ImGui::Spacing();
        ImGui::TextDisabled("Esc%s%s closes this panel", m_cfg.hkPanel.Valid() ? " or " : "",
                            ToUtf8(m_cfg.hkPanel.text).c_str());
        ImGui::PopItemWidth();

        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ImGui::IsAnyItemActive() &&
            !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId))
            open = false;
    }
    ImGui::End();
    if (!open) m_panelCloseRequested = true;
}

// Shown only while nothing is attached: without a window there's no image to shade, which
// otherwise looks like "the shaders don't work".
void App::DrawAttachSection() {
    ImGui::PushStyleColor(ImGuiCol_Text, kChanged);
    std::string msg = (m_autoMode && !m_autoProfiles.empty())
        ? "Not attached yet. Waiting for: " + ToUtf8(AutoProfileNames()) +
              ". Start one of those games, or pick any window below."
        : "Not attached to a window, so the effect has nothing to work on. Pick a window below.";
    ImGui::TextWrapped("%s", msg.c_str());
    ImGui::PopStyleColor();

    ImGui::SetNextItemWidth(-FLT_MIN);
    HWND chosen = nullptr;
    if (ImGui::BeginCombo("##attach", "Attach to a window...")) {
        if (ImGui::IsWindowAppearing()) m_panelWindows = EnumerateCandidateWindows();
        for (size_t i = 0; i < m_panelWindows.size(); ++i) {
            const WindowInfo& w = m_panelWindows[i];
            std::string label = ToUtf8(w.title.empty() ? L"(untitled)" : w.title) + "   [" + ToUtf8(w.exe) +
                                "]##win" + std::to_string(i);
            if (ImGui::Selectable(label.c_str())) chosen = w.hwnd;
        }
        ImGui::EndCombo();
    }
    if (chosen && IsWindow(chosen)) {
        // If it's a game we have a profile for, use that profile's settings too.
        WindowInfo info = DescribeWindow(chosen);
        bool viaProfile = false;
        for (const AutoProfile& p : m_autoProfiles) {
            if (!MatchesTarget(p.target, info)) continue;
            fs::path path = p.path;
            viaProfile = ActivateProfile(path);
            break;
        }
        AttachToWindow(chosen, !viaProfile);
    }
}

void App::RefreshEffectList() {
    m_effectList.clear();
    for (auto& p : ListDataFiles(L"effects", L".preset")) {
        EffectInfo e;
        e.path = p;
        Ini ini;
        if (ini.Load(p)) {
            e.name = ToUtf8(ini.GetOr(L"", L"name", L""));
            e.desc = ToUtf8(ini.GetOr(L"", L"description", L""));
        }
        if (e.name.empty()) e.name = ToUtf8(p.stem().wstring());
        e.sources = ShaderChain::FileSources(p);
        m_effectList.push_back(std::move(e));
    }
    std::sort(m_effectList.begin(), m_effectList.end(), [](auto& a, auto& b) { return a.name < b.name; });
}

std::string App::EffectName(const fs::path& effect) const {
    for (auto& e : m_effectList)
        if (e.path == effect) return e.name;
    return ToUtf8(effect.stem().wstring());
}

void App::DrawEffects() {
    const std::vector<fs::path>& effects = m_chain.Effects();
    if (m_effectList.empty()) RefreshEffectList();
    // What the preset itself already runs, so the same effect isn't stacked twice.
    std::vector<std::wstring> presetSources;
    for (size_t i = 0; i < m_chain.PassCount(); ++i)
        if (m_chain.PassStage(i) == 0) presetSources.push_back(m_chain.PassSource(i));
    auto inPreset = [&](const std::vector<std::wstring>& sources) {
        if (sources.empty() || presetSources.empty()) return false;
        for (auto& s : sources)
            if (std::find(presetSources.begin(), presetSources.end(), s) == presetSources.end()) return false;
        return true;
    };

    std::vector<fs::path> next = effects;
    bool changed = false;
    if (!effects.empty()) ImGui::TextDisabled("Added effects");
    const float button = ImGui::GetFrameHeight();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    for (size_t i = 0; i < effects.size(); ++i) {
        ImGui::PushID((int)i);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%zu.", i + 1);
        ImGui::SameLine();
        ImGui::TextUnformatted(EffectName(effects[i]).c_str());
        auto info = std::find_if(m_effectList.begin(), m_effectList.end(), [&](auto& e) { return e.path == effects[i]; });
        if (info != m_effectList.end() && inPreset(info->sources)) {
            ImGui::SameLine();
            ImGui::TextColored(kChanged, "(also in the preset)");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The preset already runs this, so it is applied twice with the same sliders.\n"
                                  "Remove it here, or pick another preset.");
        }
        ImGui::SameLine(ImGui::GetContentRegionMax().x - 3 * button - 2 * spacing);
        ImGui::BeginDisabled(i == 0);
        if (ImGui::ArrowButton("up", ImGuiDir_Up)) { std::swap(next[i], next[i - 1]); changed = true; }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Run earlier");
        ImGui::SameLine();
        ImGui::BeginDisabled(i + 1 == effects.size());
        if (ImGui::ArrowButton("down", ImGuiDir_Down)) { std::swap(next[i], next[i + 1]); changed = true; }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Run later");
        ImGui::SameLine();
        if (ImGui::Button("x", ImVec2(button, button))) {
            next.erase(std::find(next.begin(), next.end(), effects[i]));
            changed = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove this effect");
        ImGui::PopID();
    }

    if (ImGui::Button("+ Add effect")) {
        RefreshEffectList(); // pick up effect files added while the panel was open
        ImGui::OpenPopup("add_effect");
    }
    ImGui::SameLine();
    ImGui::TextDisabled(effects.empty() ? "stack effects on top of the preset" : "run after the preset, top first");
    if (ImGui::BeginPopup("add_effect")) {
        if (m_effectList.empty()) ImGui::TextDisabled("No effects found in the effects folder.");
        for (auto& e : m_effectList) {
            bool added = std::find(effects.begin(), effects.end(), e.path) != effects.end();
            bool preset = inPreset(e.sources);
            ImGui::BeginDisabled(added || preset);
            std::string label = e.name + (added ? "  (added)" : preset ? "  (in the preset)" : "");
            if (ImGui::Selectable(label.c_str())) {
                next.push_back(e.path);
                changed = true;
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !e.desc.empty())
                ImGui::SetTooltip("%s%s", e.desc.c_str(),
                                  preset ? "\n\nThe preset already runs this; its sliders are under Parameters." : "");
        }
        ImGui::EndPopup();
    }

    if (changed) {
        bool added = next.size() > effects.size();
        std::string name = added ? EffectName(next.back()) : "";
        if (SetEffects(next) && added)
            PanelStatus("Added " + name + ". Its sliders are under Parameters.");
    }
}

void App::DrawParameters() {
    auto& params = m_chain.Params();
    ImGui::SeparatorText("Parameters");
    if (params.empty()) {
        ImGui::TextDisabled(m_chain.PassCount() > 0 ? "Nothing here has adjustable parameters."
                            : m_ui.Active() ? "No preset or effect: only Remove UI is applied.\nPick a preset or add an effect above."
                                            : "No preset or effect, so the game is shown as-is.\nPick a preset or add an effect above.");
        return;
    }

    bool anyChanged = false;
    for (auto& p : params) anyChanged |= Differs(p.value, p.presetValue);
    ImGui::BeginDisabled(!anyChanged);
    if (ImGui::SmallButton("Reset all")) {
        for (auto& p : params) {
            p.value = p.presetValue;
            RemoveParamOverride(p.name);
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("Ctrl+click a slider to type a value");

    // The preset's parameters grouped by pass, then one group per added effect. A parameter
    // shared by several passes is listed once, under the first.
    struct Group {
        std::string label;
        int stage;
        std::vector<int> params;
    };
    std::vector<Group> groups;
    std::vector<bool> listed(params.size(), false);
    for (size_t pass = 0; pass < m_chain.PassCount(); ++pass) {
        std::vector<int> mine;
        for (int idx : m_chain.PassParams(pass))
            if (!listed[idx]) { listed[idx] = true; mine.push_back(idx); }
        if (mine.empty()) continue;
        int stage = m_chain.PassStage(pass);
        if (stage > 0 && !groups.empty() && groups.back().stage == stage) {
            groups.back().params.insert(groups.back().params.end(), mine.begin(), mine.end());
            continue;
        }
        std::string label = stage == 0 ? ToUtf8(m_chain.PassName(pass))
                                        : "Effect: " + EffectName(m_chain.Effects()[stage - 1]);
        groups.push_back({label, stage, mine});
    }

    for (size_t g = 0; g < groups.size(); ++g) {
        const std::vector<int>& mine = groups[g].params;
        std::string header = groups[g].label + "##group" + std::to_string(g);
        if (!ImGui::CollapsingHeader(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) continue;
        if (!ImGui::BeginTable(("params" + std::to_string(g)).c_str(), 3, ImGuiTableFlags_SizingStretchProp)) continue;
        ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, 0.42f);
        ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.58f);
        ImGui::TableSetupColumn("reset", ImGuiTableColumnFlags_WidthFixed);

        for (int idx : mine) {
            ShaderParam& p = params[idx];
            bool changed = Differs(p.value, p.presetValue);
            ImGui::PushID(idx);
            ImGui::TableNextRow();

            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            if (changed) ImGui::PushStyleColor(ImGuiCol_Text, kChanged);
            ImGui::TextUnformatted(ToUtf8(p.desc).c_str());
            if (changed) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s\nRange %g to %g\nPreset value %g", p.name.c_str(), p.min, p.max, p.presetValue);

            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            int decimals = p.step >= 1 ? 0 : p.step >= 0.1f ? 1 : p.step >= 0.01f ? 2 : p.step >= 0.001f ? 3 : 4;
            char fmt[8];
            snprintf(fmt, sizeof fmt, "%%.%df", decimals);
            if (ImGui::SliderFloat("##value", &p.value, p.min, p.max, fmt, ImGuiSliderFlags_AlwaysClamp))
                SetParamOverride(p.name, p.value);

            ImGui::TableNextColumn();
            ImGui::BeginDisabled(!changed);
            if (ImGui::SmallButton("Reset")) {
                p.value = p.presetValue;
                RemoveParamOverride(p.name);
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

void App::DrawSaveSection() {
    ImGui::SeparatorText("Save");
    float inputWidth = ImGui::GetContentRegionAvail().x * 0.58f;

    if (!m_cfg.profilePath.empty()) {
        if (ImGui::Button("Save to profile")) SaveToProfile();
        ImGui::SameLine();
        ImGui::TextDisabled("%s", ToUtf8(m_cfg.profilePath.filename().wstring()).c_str());
    } else {
        ImGui::SetNextItemWidth(inputWidth);
        ImGui::InputTextWithHint("##profile", "profile name, e.g. my-game", m_newProfileName, sizeof m_newProfileName);
        ImGui::SameLine();
        ImGui::BeginDisabled(!m_tracker.IsAlive() || !m_newProfileName[0]);
        if (ImGui::Button("Create profile")) CreateProfile(FromUtf8(m_newProfileName));
        ImGui::EndDisabled();
        if (!m_tracker.IsAlive()) ImGui::TextDisabled("Attach to a window first to make a profile for it.");
    }

    if (ImGui::Button("Save as default for all games")) SaveAsGlobalDefault();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Writes the preset, show mode, opacity, FPS cap and parameters to\n"
                          "settings.ini, which every game uses unless its profile says otherwise.");
    ImGui::SameLine();
    ImGui::TextDisabled("settings.ini");

    ImGui::SetNextItemWidth(inputWidth);
    if (ImGui::InputTextWithHint("##preset", "new preset name", m_newPresetName, sizeof m_newPresetName))
        m_confirmOverwrite = false;
    ImGui::SameLine();
    std::wstring presetName = SanitizeFileName(FromUtf8(m_newPresetName));
    std::error_code ec;
    bool exists = !presetName.empty() && fs::exists(DataDir() / L"presets" / (presetName + L".preset"), ec);
    ImGui::BeginDisabled(presetName.empty() || m_chain.PassCount() == 0);
    if (ImGui::Button(exists && m_confirmOverwrite ? "Overwrite?##savepreset" : "Save as preset##savepreset")) {
        if (exists && !m_confirmOverwrite) {
            m_confirmOverwrite = true;
            PanelStatus("A preset with that name exists. Click Overwrite? to replace it.");
        } else {
            m_confirmOverwrite = false;
            SavePresetAs(presetName);
        }
    }
    ImGui::EndDisabled();

    if (m_panelDirty) ImGui::TextColored(kChanged, "Unsaved changes");
    if (!m_panelStatus.empty() && GetTickCount64() - m_panelStatusTime < 6000) {
        ImGui::PushStyleColor(ImGuiCol_Text, m_panelStatusError ? kError : kAccent);
        ImGui::TextWrapped("%s", m_panelStatus.c_str());
        ImGui::PopStyleColor();
    }
}

void App::DrawUiRemoveSection() {
    ImGui::SeparatorText("Remove UI");
    if (!m_ui.ShadersOk()) {
        ImGui::PushStyleColor(ImGuiCol_Text, kError);
        ImGui::TextWrapped("Unavailable: %s", ToUtf8(m_ui.Error()).c_str());
        ImGui::PopStyleColor();
        return;
    }
    UiRemoveSettings& s = m_ui.Settings();
    auto changed = [&] {
        m_panelDirty = true;
        m_needsRender = true;
        UpdateOverlay(); // Remove UI alone (preset None) still needs the overlay
    };

    if (ImGui::Checkbox("Remove translucent UI", &s.enabled)) changed();
    ImGui::TextDisabled("Box each group of see-through panels, then move the camera a little");
    ImGui::TextDisabled("so ShaderLens can measure them.");
    if (ImGui::Button("Draw boxes on the game (full size)")) m_boxEditRequested = true;
    ImGui::TextDisabled("or drag on the small preview below:");

    ID3D11ShaderResourceView* thumb = m_ui.Thumbnail();
    if (!thumb || !m_origW || !m_origH) {
        ImGui::TextDisabled("Waiting for the game image...");
        return;
    }

    // Preview of the game; boxes are drawn and edited on it.
    float width = ImGui::GetContentRegionAvail().x;
    ImVec2 size(width, width * (float)m_origH / (float)m_origW);
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##uipreview", size);
    bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddImage((ImTextureID)(intptr_t)thumb, p0, ImVec2(p0.x + size.x, p0.y + size.y));
    dl->AddRect(p0, ImVec2(p0.x + size.x, p0.y + size.y), IM_COL32(90, 90, 90, 255));

    auto toUv = [&](ImVec2 p) {
        return ImVec2(std::clamp((p.x - p0.x) / size.x, 0.0f, 1.0f), std::clamp((p.y - p0.y) / size.y, 0.0f, 1.0f));
    };
    auto toScreen = [&](float u, float v) { return ImVec2(p0.x + u * size.x, p0.y + v * size.y); };

    for (int i = 0; i < (int)s.boxes.size(); ++i) {
        const UiBox& b = s.boxes[i];
        ImVec2 a = toScreen(b.x, b.y), c = toScreen(b.x + b.w, b.y + b.h);
        ImU32 col = i == m_uiSelected ? IM_COL32(102, 158, 255, 255)
                    : (b.calibrated || b.manual) ? IM_COL32(90, 220, 120, 255)
                                                 : IM_COL32(255, 200, 80, 255);
        dl->AddRect(a, c, col, 0, 0, i == m_uiSelected ? 2.5f : 1.5f);
        char label[8];
        snprintf(label, sizeof label, "%d", i + 1);
        dl->AddText(ImVec2(a.x + 3, a.y + 1), col, label);
    }

    ImVec2 mouse = ImGui::GetIO().MousePos;
    if (ImGui::IsItemActivated()) {
        ImVec2 uv = toUv(mouse);
        m_uiDragging = true;
        m_uiDragX = uv.x;
        m_uiDragY = uv.y;
    }
    if (m_uiDragging) {
        ImVec2 uv = toUv(mouse);
        float x0 = std::min(m_uiDragX, uv.x), x1 = std::max(m_uiDragX, uv.x);
        float y0 = std::min(m_uiDragY, uv.y), y1 = std::max(m_uiDragY, uv.y);
        dl->AddRect(toScreen(x0, y0), toScreen(x1, y1), IM_COL32(255, 255, 255, 220), 0, 0, 1.5f);
        if (ImGui::IsItemDeactivated()) {
            m_uiDragging = false;
            bool isClick = (x1 - x0) * size.x < 5 && (y1 - y0) * size.y < 5;
            if (isClick) {
                m_uiSelected = -1; // click: select the box under the cursor (last drawn wins)
                for (int i = 0; i < (int)s.boxes.size(); ++i) {
                    const UiBox& b = s.boxes[i];
                    if (uv.x >= b.x && uv.x <= b.x + b.w && uv.y >= b.y && uv.y <= b.y + b.h) m_uiSelected = i;
                }
            } else if ((int)s.boxes.size() < UiRemover::kMaxBoxes) {
                UiBox b;
                b.x = x0;
                b.y = y0;
                b.w = x1 - x0;
                b.h = y1 - y0;
                m_ui.SnapBox(m_ctx.Get(), b);
                s.boxes.push_back(b);
                m_uiSelected = (int)s.boxes.size() - 1;
                if (!s.enabled) s.enabled = true;
                changed();
            } else {
                PanelStatus("At most 8 boxes", true);
            }
        }
    }
    if (hovered && !m_uiDragging) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    if (ImGui::Checkbox("Preview the result", &m_uiThumbResult)) m_uiThumbTime = 0;
    ImGui::SameLine();
    if (ImGui::Checkbox("Show detected text", &m_ui.showMask)) m_needsRender = true;

    if (ImGui::Checkbox("AI fill for text (MI-GAN)", &m_neural.enabled)) changed();
    ImGui::PushStyleColor(ImGuiCol_Text, m_neural.Ready() || !m_neural.enabled ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled)
                                                                              : kChanged);
    ImGui::TextWrapped("%s", m_neural.Status().c_str());
    ImGui::PopStyleColor();

    if (m_ui.ConsumeNewlyCalibrated()) m_panelDirty = true;

    if (s.boxes.empty()) return;
    // Box settings are always on show: the selected box (the first one if none was clicked), and
    // with several boxes a row of buttons to pick which one.
    if (m_uiSelected < 0 || m_uiSelected >= (int)s.boxes.size()) m_uiSelected = 0;
    if (s.boxes.size() > 1) {
        for (int i = 0; i < (int)s.boxes.size(); ++i) {
            char label[16];
            snprintf(label, sizeof label, "Box %d", i + 1);
            if (i) ImGui::SameLine();
            if (ImGui::RadioButton(label, m_uiSelected == i)) m_uiSelected = i;
        }
        ImGui::TextDisabled("(or click a box on the preview)");
    }

    UiBox& box = s.boxes[m_uiSelected];
    ImGui::Text("Box %d", m_uiSelected + 1);
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, (box.calibrated || box.manual) ? kAccent : kChanged);
    ImGui::TextWrapped("%s", m_ui.BoxStatus(m_uiSelected).c_str());
    ImGui::PopStyleColor();

    if (ImGui::Button("Snap to edges")) {
        if (m_ui.SnapBox(m_ctx.Get(), box)) {
            m_ui.ForgetCalibration(m_uiSelected);
            changed();
        } else {
            PanelStatus("No clear panel outline found near the box", true);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Measure again")) {
        m_ui.ForgetCalibration(m_uiSelected);
        changed();
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete")) {
        s.boxes.erase(s.boxes.begin() + m_uiSelected);
        m_uiSelected = -1;
        changed();
        return;
    }

    if (ImGui::Checkbox("Keep the text (remove only the see-through background)", &box.keepText)) changed();
    if (!box.manual) {
        float pct = box.strength * 100.0f;
        if (ImGui::SliderFloat("Strength", &pct, 30.0f, 130.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
            box.strength = pct / 100.0f;
            changed();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("How much of the measured panel to take out. Lower it if the area under the\n"
                              "panel looks brighter or more washed out than its surroundings.");
    }
    if (ImGui::Checkbox("Recolour the panel", &box.recolour)) changed();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Takes the game's panel out and draws a new one in your colour and opacity.\n"
                          "Turn on \"Keep the text\" too to keep the text on top of it.\n"
                          "Only parts measured as see-through panels are recoloured.");
    if (box.recolour) {
        ImGui::Indent();
        if (ImGui::ColorEdit3("New colour", box.recolourColor)) changed();
        float pct = box.recolourOpacity * 100.0f;
        if (ImGui::SliderFloat("New opacity", &pct, 0.0f, 100.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
            box.recolourOpacity = pct / 100.0f;
            changed();
        }
        if (s.boxes.size() > 1 && ImGui::Button("Use this look for all boxes")) {
            for (UiBox& other : s.boxes) {
                other.recolour = true;
                for (int ch = 0; ch < 3; ++ch) other.recolourColor[ch] = box.recolourColor[ch];
                other.recolourOpacity = box.recolourOpacity;
            }
            changed();
        }
        ImGui::Unindent();
    }
    if (ImGui::Checkbox("Set the panel's look by hand", &box.manual)) changed();
    if (box.manual) {
        float pct = box.opacity * 100.0f;
        if (ImGui::SliderFloat("Panel opacity", &pct, 1.0f, 97.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
            box.opacity = pct / 100.0f;
            changed();
        }
        if (ImGui::ColorEdit3("Panel colour", box.color, ImGuiColorEditFlags_NoInputs)) changed();
    }
}

void App::StartBoxEditing() {
    TargetGeometry g;
    if (!m_tracker.IsAlive() || IsIconic(m_tracker.Hwnd()) || !m_tracker.GetGeometry(m_cfg.includeTitleBar, g)) {
        PanelStatus("The game window isn't available to draw on", true);
        return;
    }
    ClosePanel(false);
    m_ui.Settings().enabled = true; // collect image statistics so new boxes can snap to outlines
    bool ok = m_boxEditor.Open(
        m_inst, g.overlayRect, &m_ui.Settings().boxes,
        [this](UiBox& b) { m_ui.SnapBox(m_ctx.Get(), b); },
        [this](int i) {
            const auto& boxes = m_ui.Settings().boxes;
            if (i < 0 || i >= (int)boxes.size()) return 0;
            if (boxes[i].calibrated || boxes[i].manual) return 1;
            return m_ui.NoPanel(i) ? 2 : 0;
        },
        !m_boxEditTest);
    if (!ok) {
        OpenPanel();
        PanelStatus("Could not open the box editor", true);
        return;
    }
    m_needsRender = true;
    UpdateOverlay();
}

void App::PollBoxEditor() {
    if (!m_boxEditor.IsOpen()) return;
    if (m_boxEditor.ConsumeChanged()) {
        m_panelDirty = true;
        m_needsRender = true;
        UpdateOverlay();
    }
    ULONGLONG now = GetTickCount64();
    if (now - m_boxEditorRefresh > 300) { // box colours follow their measurement state
        m_boxEditorRefresh = now;
        m_boxEditor.Refresh();
    }
    if (m_boxEditor.ConsumeFinished()) {
        // Come back to the panel with the box you were last working on selected.
        int sel = m_boxEditor.Selected();
        int count = (int)m_ui.Settings().boxes.size();
        m_uiSelected = sel >= 0 && sel < count ? sel : count - 1;
        m_boxEditor.Close();
        m_needsRender = true;
        UpdateOverlay();
        if (!m_boxEditTest) OpenPanel();
    }
}

} // namespace lens
