#include "Log.h"
#include "Util.h"
#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace lens {

static std::mutex g_logMutex;
static HANDLE g_logFile = INVALID_HANDLE_VALUE;
static HANDLE g_console = nullptr;

void LogInit(const std::wstring& path) {
    std::lock_guard lock(g_logMutex);
    if (g_logFile != INVALID_HANDLE_VALUE) CloseHandle(g_logFile);
    g_logFile = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
}

void Log(const wchar_t* fmt, ...) {
    wchar_t buf[2048];
    va_list args;
    va_start(args, fmt);
    _vsnwprintf_s(buf, _TRUNCATE, fmt, args);
    va_end(args);

    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t line[2200];
    swprintf_s(line, L"[%02d:%02d:%02d.%03d] %s\r\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, buf);

    std::lock_guard lock(g_logMutex);
    OutputDebugStringW(line);
    if (g_logFile != INVALID_HANDLE_VALUE) {
        std::string u = ToUtf8(line);
        DWORD written;
        WriteFile(g_logFile, u.data(), (DWORD)u.size(), &written, nullptr);
    }
}

bool ConsoleAttach() {
    if (g_console) return true;
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return false;
    g_console = GetStdHandle(STD_OUTPUT_HANDLE);
    ConsolePrint(L"\r\n");
    return g_console != nullptr && g_console != INVALID_HANDLE_VALUE;
}

void ConsolePrint(const std::wstring& text) {
    if (g_console && g_console != INVALID_HANDLE_VALUE) {
        DWORD written;
        if (!WriteConsoleW(g_console, text.c_str(), (DWORD)text.size(), &written, nullptr)) {
            // Redirected to a file/pipe: write UTF-8 instead.
            std::string u = ToUtf8(text);
            WriteFile(g_console, u.data(), (DWORD)u.size(), &written, nullptr);
        }
    } else {
        MessageBoxW(nullptr, text.c_str(), L"ShaderLens", MB_OK | MB_ICONINFORMATION);
    }
}

} // namespace lens
