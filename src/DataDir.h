#pragma once
#include <filesystem>

namespace lens {

// Where shaders\, presets\, effects\, profiles\, settings.ini, the log and screenshots live.
//  * Folder install (a shaders\ folder next to ShaderLens.exe): that folder, as always.
//  * The exe on its own: %LOCALAPPDATA%\ShaderLens, filled from the copies built into the exe.
std::filesystem::path DataDir();

// Run once at startup, before any settings are read. For the exe on its own, unpacks the built-in
// files into DataDir(): missing ones are written, ones the user never changed are updated to this
// version, and ones the user edited (settings, saved profiles, tweaked shaders) are left alone.
void PrepareDataDir();

} // namespace lens
