#include "WindowFinder.h"
#include "Util.h"
#include <dwmapi.h>

namespace lens {

std::wstring GetProcessExeName(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    wchar_t buf[MAX_PATH * 2];
    DWORD size = (DWORD)std::size(buf);
    std::wstring name;
    if (QueryFullProcessImageNameW(h, 0, buf, &size)) {
        std::wstring full(buf, size);
        size_t slash = full.find_last_of(L"\\/");
        name = slash == std::wstring::npos ? full : full.substr(slash + 1);
    }
    CloseHandle(h);
    return name;
}

bool IsWindowCloaked(HWND hwnd) {
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

WindowInfo DescribeWindow(HWND hwnd) {
    WindowInfo w;
    w.hwnd = hwnd;
    GetWindowThreadProcessId(hwnd, &w.pid);
    wchar_t buf[512];
    int n = GetWindowTextW(hwnd, buf, (int)std::size(buf));
    w.title.assign(buf, n > 0 ? n : 0);
    n = GetClassNameW(hwnd, buf, (int)std::size(buf));
    w.className.assign(buf, n > 0 ? n : 0);
    w.exe = GetProcessExeName(w.pid);
    GetWindowRect(hwnd, &w.rect);
    return w;
}

std::vector<WindowInfo> EnumerateCandidateWindows() {
    std::vector<HWND> hwnds;
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        reinterpret_cast<std::vector<HWND>*>(lp)->push_back(h);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&hwnds));

    std::vector<WindowInfo> out;
    DWORD self = GetCurrentProcessId();
    for (HWND h : hwnds) {
        if (!IsWindowVisible(h) || IsWindowCloaked(h)) continue;
        if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == self) continue;
        RECT r;
        GetWindowRect(h, &r);
        if (r.right - r.left < 64 || r.bottom - r.top < 64) continue;
        WindowInfo w = DescribeWindow(h);
        if (w.title.empty() && GetWindow(h, GW_OWNER)) continue;
        out.push_back(std::move(w));
    }
    return out;
}

bool MatchesTarget(const TargetSpec& spec, const WindowInfo& w) {
    if (spec.Empty()) return false;
    if (spec.hwnd && spec.hwnd != w.hwnd) return false;
    if (spec.pid && spec.pid != w.pid) return false;
    if (!spec.process.empty() && !WildcardMatch(spec.process, w.exe)) return false;
    if (!spec.title.empty() && !WildcardMatch(spec.title, w.title)) return false;
    if (!spec.className.empty() && !WildcardMatch(spec.className, w.className)) return false;
    return true;
}

HWND FindTargetWindow(const TargetSpec& spec, WindowInfo* out) {
    if (spec.hwnd && IsWindow(spec.hwnd)) {
        // An explicit handle is trusted even if it's currently minimized.
        WindowInfo w = DescribeWindow(spec.hwnd);
        if (MatchesTarget(spec, w)) { if (out) *out = w; return spec.hwnd; }
        return nullptr;
    }
    const WindowInfo* best = nullptr;
    long long bestArea = -1;
    auto all = EnumerateCandidateWindows();
    for (auto& w : all) {
        if (!MatchesTarget(spec, w)) continue;
        long long area = (long long)(w.rect.right - w.rect.left) * (w.rect.bottom - w.rect.top);
        if (area > bestArea) { bestArea = area; best = &w; }
    }
    if (!best) return nullptr;
    if (out) *out = *best;
    return best->hwnd;
}

} // namespace lens
