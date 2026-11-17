#include "App.h"
#include "Config.h"
#include "Ini.h"
#include "Log.h"
#include "Util.h"
#include "WindowFinder.h"
#include <shellapi.h>
#include <winrt/base.h>

using namespace lens;

static void ListWindows() {
    std::wstring out = L"Attachable windows:\n";
    for (auto& w : EnumerateCandidateWindows()) {
        wchar_t line[1024];
        swprintf_s(line, L"  hwnd=0x%08IX  %-24s  class=%-20s  %dx%d  \"%s\"\n", (ULONG_PTR)w.hwnd,
                   w.exe.c_str(), w.className.c_str(), w.rect.right - w.rect.left, w.rect.bottom - w.rect.top,
                   w.title.c_str());
        out += line;
    }
    out += L"\nUse e.g. --process <exe>, --title \"<title>\" or --hwnd <hwnd>.\n";
    ConsolePrint(out);
}

static void ListFiles(const wchar_t* folder, const wchar_t* ext, const wchar_t* header) {
    std::wstring out = header;
    for (auto& p : ListDataFiles(folder, ext)) {
        out += L"  " + p.stem().wstring();
        Ini ini;
        if (ini.Load(p)) {
            std::wstring desc = ini.GetOr(L"", L"description", ini.GetOr(L"target", L"description", L""));
            if (!desc.empty()) out += L"  -  " + desc;
        }
        out += L"\n";
    }
    ConsolePrint(out);
}

// Compiles every preset without attaching to anything. Handy while writing shaders.
static int ValidatePresets() {
    ComPtr<ID3D11Device> device;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                 nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr))) {
        ConsolePrint(L"Could not create a D3D11 device.\n");
        return 1;
    }
    int failures = 0;
    for (auto& p : ListDataFiles(L"presets", L".preset")) {
        ShaderChain chain;
        std::wstring err;
        bool ok = chain.Init(device.Get()) && chain.Load(p, err);
        std::wstring line = (ok ? L"  OK    " : L"  FAIL  ") + p.stem().wstring();
        if (ok) {
            line += L"  (" + std::to_wstring(chain.PassCount()) + L" passes; params:";
            for (auto& prm : chain.Params()) line += L" " + FromUtf8(prm.name);
            line += L")";
        }
        ConsolePrint(line + L"\n" + (ok ? L"" : err + L"\n"));
        failures += ok ? 0 : 1;
    }
    for (auto& p : ListDataFiles(L"effects", L".preset")) {
        ShaderChain chain;
        std::wstring err;
        bool ok = chain.Init(device.Get()) && chain.Load({}, {p}, err);
        ConsolePrint((ok ? L"  OK    effect " : L"  FAIL  effect ") + p.stem().wstring() + L"\n" + (ok ? L"" : err + L"\n"));
        failures += ok ? 0 : 1;
    }
    return failures ? 1 : 0;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    // Physical pixels everywhere, so overlay and capture line up on scaled/mixed-DPI monitors.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args(argv, argv + argc);
    LocalFree(argv);

    // The exe on its own: unpack the built-in shaders, presets, effects, profiles and settings.
    PrepareDataDir();

    if (argc >= 2 && args[1] == L"--validate") {
        ConsoleAttach();
        return ValidatePresets();
    }

    std::vector<wchar_t*> argPtrs;
    for (auto& a : args) argPtrs.push_back(a.data());

    Config cfg;
    std::wstring err;
    bool ok = BuildConfig(argc, argPtrs.data(), cfg, err);

    if (!ok || cfg.help || cfg.listWindows || cfg.listPresets || cfg.listProfiles) {
        ConsoleAttach();
        if (!ok) { ConsolePrint(L"Error: " + err + L"\n\nRun with --help for usage.\n"); return 1; }
        if (cfg.help) ConsolePrint(UsageText());
        if (cfg.listWindows) ListWindows();
        if (cfg.listPresets) ListFiles(L"presets", L".preset", L"Presets:\n");
        if (cfg.listProfiles) ListFiles(L"profiles", L".ini", L"Profiles:\n");
        return 0;
    }

    LogInit((DataDir() / L"ShaderLens.log").wstring());
    Log(L"ShaderLens starting (profile: %s)", cfg.profileName.empty() ? L"none" : cfg.profileName.c_str());

    winrt::init_apartment(winrt::apartment_type::single_threaded);
    App app;
    int code = app.Run(inst, args, std::move(cfg));
    Log(L"ShaderLens exiting (%d)", code);
    return code;
}
