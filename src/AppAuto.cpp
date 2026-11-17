#include "App.h"
#include "Log.h"
#include "Util.h"

namespace fs = std::filesystem;

namespace lens {

// Reads just the [target] of every profile that allows auto-attach.
void App::RefreshAutoProfiles() {
    m_autoProfiles.clear();
    for (auto& path : ListDataFiles(L"profiles", L".ini")) {
        Config c;
        std::wstring err;
        if (!LoadConfigFile(c, path, err) || !c.autoAttach || c.target.Empty()) continue;
        m_autoProfiles.push_back({path, c.target});
    }
    m_autoProfilesTime = GetTickCount64();
}

std::wstring App::AutoProfileNames() const {
    std::wstring names;
    for (size_t i = 0; i < m_autoProfiles.size(); ++i)
        names += (i ? L", " : L"") + m_autoProfiles[i].path.stem().wstring();
    return names;
}

bool App::TryAutoAttach() {
    if (GetTickCount64() - m_autoProfilesTime > 5000) RefreshAutoProfiles(); // pick up new/edited profiles
    if (m_autoProfiles.empty()) return false;

    auto windows = EnumerateCandidateWindows();
    HWND fg = GetForegroundWindow();
    HWND fallback = nullptr;
    fs::path fallbackProfile;
    long long fallbackArea = -1;

    // The game you're looking at wins; otherwise the first profile's largest matching window.
    for (auto& profile : m_autoProfiles) {
        for (auto& w : windows) {
            if (!MatchesTarget(profile.target, w)) continue;
            if (w.hwnd == fg) {
                HWND target = w.hwnd;
                fs::path p = profile.path;
                if (!ActivateProfile(p)) return false;
                AttachToWindow(target, false);
                return true;
            }
            long long area = (long long)(w.rect.right - w.rect.left) * (w.rect.bottom - w.rect.top);
            if (fallbackProfile.empty() || (profile.path == fallbackProfile && area > fallbackArea)) {
                fallback = w.hwnd;
                fallbackProfile = profile.path;
                fallbackArea = area;
            }
        }
    }
    if (!fallback) return false;
    if (!ActivateProfile(fallbackProfile)) return false;
    AttachToWindow(fallback, false);
    return true;
}

// Rebuilds the config as if the user had passed --profile on the command line, so the profile,
// settings.ini and any other options combine exactly the same way, and hot reload keeps working.
bool App::ActivateProfile(const fs::path& profile) {
    std::vector<std::wstring> args = m_baseArgs;
    args.push_back(L"--profile");
    args.push_back(profile.wstring());
    std::vector<wchar_t*> argv;
    for (auto& a : args) argv.push_back(a.data());
    Config cfg;
    std::wstring err;
    if (!BuildConfig((int)argv.size(), argv.data(), cfg, err)) {
        Log(L"Auto mode: could not load %s: %s", profile.filename().c_str(), err.c_str());
        return false;
    }

    UnregisterHotkeys();
    m_cfg = std::move(cfg);
    m_args = std::move(args);
    RegisterHotkeys();
    m_profileTime = FileWriteTime(m_cfg.profilePath);
    m_overlay.SetOpacity(m_cfg.opacity);
    ApplyPresetSetting(); // also applies the profile's [params]
    Log(L"Auto mode: using profile %s", profile.filename().c_str());
    return true;
}

void App::RestoreBaseConfig() {
    std::vector<wchar_t*> argv;
    for (auto& a : m_baseArgs) argv.push_back(a.data());
    Config cfg;
    std::wstring err;
    if (!BuildConfig((int)argv.size(), argv.data(), cfg, err)) return;
    UnregisterHotkeys();
    m_cfg = std::move(cfg);
    m_args = m_baseArgs;
    RegisterHotkeys();
    m_overlay.SetOpacity(m_cfg.opacity);
    m_autoProfilesTime = 0; // re-read profiles on the next search
}

} // namespace lens
