// Unit test for the INI editor used by the settings panel's Save buttons.
// Build & run: tests\run_tests.bat
#include "../src/Ini.h"
#include "../src/Util.h"
#include <cstdio>

using namespace lens;
namespace fs = std::filesystem;

static int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL line %d: %s\n", __LINE__, #cond); ++g_failures; } } while (0)

int wmain() {
    fs::path dir = fs::temp_directory_path() / L"shaderlens_ini_test";
    fs::create_directories(dir);
    fs::path file = dir / L"profile.ini";

    // A hand-written profile with comments, blank lines and an existing [params] section.
    IniEditor ed;
    ed.SetText(L"description = My game\r\n\r\n[target]\r\nprocess = game.exe   ; the exe\r\n\r\n"
               L"[shader]\r\n# pick one\r\npreset = crt-classic\r\n\r\n"
               L"[params]\r\n# tuned by hand\r\nSCANLINE_STRENGTH = 0.4\r\nOLD_PARAM = 1\r\n");
    ed.Set(L"shader", L"preset", L"vivid");                      // replace existing
    ed.Set(L"overlay", L"show_when", L"visible");                // new section
    ed.ReplaceKeys(L"params", {{L"SHARPNESS", L"0.45"}, {L"VIBRANCE", L"0.3"}});
    CHECK(ed.Save(file));

    Ini ini;
    CHECK(ini.Load(file));
    CHECK(ini.GetOr(L"", L"description", L"") == L"My game");
    CHECK(ini.GetOr(L"target", L"process", L"") == L"game.exe");   // untouched, trailing comment stripped on read
    CHECK(ini.GetOr(L"shader", L"preset", L"") == L"vivid");
    CHECK(ini.GetOr(L"overlay", L"show_when", L"") == L"visible");
    CHECK(ini.GetOr(L"params", L"SHARPNESS", L"") == L"0.45");
    CHECK(ini.GetOr(L"params", L"VIBRANCE", L"") == L"0.3");
    CHECK(ini.Get(L"params", L"SCANLINE_STRENGTH") == nullptr);   // replaced section drops old keys
    CHECK(ini.Get(L"params", L"OLD_PARAM") == nullptr);

    std::wstring text;
    ReadTextFile(file, text);
    CHECK(text.find(L"# pick one") != std::wstring::npos);         // comments survive
    CHECK(text.find(L"# tuned by hand") != std::wstring::npos);
    CHECK(text.find(L"; the exe") != std::wstring::npos);
    // The [shader] section keeps its preset line in place (no duplicate appended).
    CHECK(text.find(L"preset = vivid") != std::wstring::npos && text.find(L"preset = crt-classic") == std::wstring::npos);

    // Preset-style file (no sections): remove overrides, set keys in the top-level section.
    IniEditor preset;
    preset.SetText(L"description = old\nshaders = 1\nshader0 = ../shaders/crt.hlsl\nCURVATURE = 0.08\n");
    preset.RemoveKeysIf([](const std::wstring& k) { return ToLower(k) == L"description" || k == L"CURVATURE"; });
    preset.Set(L"", L"description", L"new");
    preset.Set(L"", L"GLOW", L"0.3");
    fs::path pfile = dir / L"x.preset";
    CHECK(preset.Save(pfile));
    Ini p;
    p.Load(pfile);
    CHECK(p.GetOr(L"", L"shaders", L"") == L"1");
    CHECK(p.GetOr(L"", L"shader0", L"") == L"../shaders/crt.hlsl");
    CHECK(p.Get(L"", L"CURVATURE") == nullptr);
    CHECK(p.GetOr(L"", L"description", L"") == L"new");
    CHECK(p.GetOr(L"", L"GLOW", L"") == L"0.3");

    // Missing file starts empty and creates sections as needed.
    IniEditor fresh;
    CHECK(!fresh.Load(dir / L"does-not-exist.ini"));
    fresh.Set(L"target", L"process", L"a.exe");
    CHECK(fresh.Save(dir / L"fresh.ini"));
    Ini f;
    f.Load(dir / L"fresh.ini");
    CHECK(f.GetOr(L"target", L"process", L"") == L"a.exe");

    CHECK(SanitizeFileName(L"  My Game: v2 / test  ") == L"My Game- v2 - test");
    CHECK(SanitizeFileName(L"..") == L"");

    fs::remove_all(dir);
    std::printf(g_failures ? "%d FAILURE(S)\n" : "All INI editor tests passed\n", g_failures);
    return g_failures ? 1 : 0;
}
