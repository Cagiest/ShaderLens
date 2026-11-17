#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <filesystem>

namespace lens {

enum class ShowWhen { Foreground, Visible, Always };
enum class OnTargetExit { Wait, Quit };

// How to find the window to attach to. Every non-empty field must match.
// process/title/class accept wildcards (* ?) and alternatives separated by '|'.
struct TargetSpec {
    std::wstring process;
    std::wstring title;
    std::wstring className;
    HWND hwnd = nullptr;
    DWORD pid = 0;
    bool Empty() const { return process.empty() && title.empty() && className.empty() && !hwnd && !pid; }
};

// A profile ShaderLens watches for when started without a target (e.g. by double-click).
struct AutoProfile {
    std::filesystem::path path;
    TargetSpec target;
};

struct Hotkey {
    UINT mods = 0;
    UINT vk = 0;
    std::wstring text;
    bool Valid() const { return vk != 0; }
};

struct Config {
    std::filesystem::path profilePath;
    std::wstring profileName;

    TargetSpec target;
    bool autoAttach = true; // profile opts in/out of being picked automatically
    std::wstring preset;
    std::vector<std::wstring> effects; // effects\<name>.preset, stacked after the preset in order
    std::vector<std::pair<std::wstring, float>> params;

    ShowWhen showWhen = ShowWhen::Visible;
    OnTargetExit onExit = OnTargetExit::Wait;
    bool onExitExplicit = false;
    bool wait = true;
    int waitTimeoutSec = 0;

    std::wstring launch, launchArgs, launchDir;

    bool vsync = true;
    int fpsCap = 0;
    int opacity = 100;
    bool excludeFromCapture = false;
    bool includeTitleBar = false;
    bool captureCursor = false;
    bool hotkeys = true;
    bool tray = true;
    bool hotReload = true;
    bool startDisabled = false;
    bool streamline = true; // load NVIDIA Streamline for builtin:dlss when present

    Hotkey hkToggle, hkNext, hkPrev, hkReload, hkQuit, hkScreenshot, hkPanel;
    std::wstring dumpFrame;     // save the first shaded frame to this PNG
    std::wstring panelSnapshot; // render the settings panel to this PNG, then exit

    // One-shot CLI commands
    bool help = false, listWindows = false, listPresets = false, listProfiles = false;
};

bool ParseHotkey(const std::wstring& text, Hotkey& out);
bool ApplyConfigKey(Config& cfg, const std::wstring& section, const std::wstring& key,
                    const std::wstring& value, std::wstring& err);
bool LoadConfigFile(Config& cfg, const std::filesystem::path& path, std::wstring& err);

// Defaults -> settings.ini -> profile -> command line.
bool BuildConfig(int argc, wchar_t** argv, Config& cfg, std::wstring& err);

// Resolves "name", "name.ext" or a path against cwd, then <exe>/<folder>/.
std::filesystem::path ResolveDataPath(const std::wstring& nameOrPath, const wchar_t* folder, const wchar_t* ext);
std::vector<std::filesystem::path> ListDataFiles(const wchar_t* folder, const wchar_t* ext);

std::wstring UsageText();

} // namespace lens
