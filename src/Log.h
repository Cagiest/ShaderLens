#pragma once
#include <string>

namespace lens {

void LogInit(const std::wstring& path);
void Log(const wchar_t* fmt, ...);

// Console output for CLI commands (--help, --list-windows). Attaches to the parent
// console if launched from a terminal; otherwise falls back to a message box.
bool ConsoleAttach();
void ConsolePrint(const std::wstring& text);

} // namespace lens
