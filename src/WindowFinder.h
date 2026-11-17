#pragma once
#include "Config.h"
#include <windows.h>
#include <string>
#include <vector>

namespace lens {

struct WindowInfo {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    std::wstring title;
    std::wstring className;
    std::wstring exe; // file name only, e.g. "javaw.exe"
    RECT rect{};
};

std::wstring GetProcessExeName(DWORD pid);
bool IsWindowCloaked(HWND hwnd);
WindowInfo DescribeWindow(HWND hwnd);

// Visible, uncloaked, top-level, non-tool windows that aren't ours.
std::vector<WindowInfo> EnumerateCandidateWindows();
bool MatchesTarget(const TargetSpec& spec, const WindowInfo& w);

// Picks the largest matching window (games often have small splash/helper windows).
HWND FindTargetWindow(const TargetSpec& spec, WindowInfo* out = nullptr);

} // namespace lens
