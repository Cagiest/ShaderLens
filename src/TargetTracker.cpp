#include "TargetTracker.h"
#include "WindowFinder.h"
#include <dwmapi.h>

namespace lens {

// WinEvent callbacks have no user pointer, so each hook is looked up here. Out-of-context hooks
// are delivered on the thread that set them (through its message loop), and each window's tracker
// lives on that window's render thread, so every thread keeps its own list and needs no lock.
static thread_local std::vector<std::pair<HWINEVENTHOOK, TargetTracker*>> g_hooks;

bool TargetTracker::Attach(HWND hwnd) {
    Detach();
    if (!IsWindow(hwnd)) return false;
    m_hwnd = hwnd;
    GetWindowThreadProcessId(hwnd, &m_pid);

    const DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    auto hook = [&](DWORD from, DWORD to, DWORD pid) {
        if (HWINEVENTHOOK h = SetWinEventHook(from, to, nullptr, WinEventProc, pid, 0, flags)) {
            m_hooks.push_back(h);
            g_hooks.emplace_back(h, this);
        }
    };
    hook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, m_pid);
    hook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE, m_pid); // destroy, show, hide
    hook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, m_pid);
    hook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MINIMIZEEND, m_pid); // move/size + minimize
    hook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, 0);          // any app gaining focus
    m_dirty = true;
    return true;
}

void TargetTracker::Detach() {
    for (auto h : m_hooks) UnhookWinEvent(h);
    m_hooks.clear();
    std::erase_if(g_hooks, [this](auto& e) { return e.second == this; });
    m_hwnd = nullptr;
    m_pid = 0;
}

void CALLBACK TargetTracker::WinEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject,
                                          LONG idChild, DWORD, DWORD) {
    TargetTracker* t = nullptr;
    for (auto& [h, owner] : g_hooks)
        if (h == hook) { t = owner; break; }
    if (!t || !t->m_hwnd) return;
    if (event == EVENT_SYSTEM_FOREGROUND) { t->m_dirty = true; return; }
    if (hwnd != t->m_hwnd) return;
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;
    t->m_dirty = true;
}

bool TargetTracker::GetGeometry(bool includeTitleBar, TargetGeometry& out) const {
    return IsAlive() && GetWindowGeometry(m_hwnd, includeTitleBar, out);
}

bool GetWindowGeometry(HWND hwnd, bool includeTitleBar, TargetGeometry& out) {
    if (!IsWindow(hwnd)) return false;

    // The captured frame covers the visible window bounds (no invisible resize borders).
    RECT frame{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))))
        GetWindowRect(hwnd, &frame);

    RECT area = frame;
    if (!includeTitleBar) {
        RECT client{};
        POINT tl{0, 0};
        if (!GetClientRect(hwnd, &client) || !ClientToScreen(hwnd, &tl)) return false;
        RECT c{tl.x, tl.y, tl.x + client.right, tl.y + client.bottom};
        if (!IntersectRect(&area, &c, &frame)) return false;
    }
    if (area.right - area.left <= 0 || area.bottom - area.top <= 0) return false;

    out.overlayRect = area;
    out.cropInFrame = {area.left - frame.left, area.top - frame.top,
                       area.right - frame.left, area.bottom - frame.top};
    return true;
}

bool TargetTracker::ShouldShow(ShowWhen mode, HWND alsoForeground) const {
    if (!IsAlive() || IsIconic(m_hwnd) || !IsWindowVisible(m_hwnd) || IsWindowCloaked(m_hwnd)) return false;
    RECT c{};
    if (!GetClientRect(m_hwnd, &c) || c.right <= 0 || c.bottom <= 0) return false;
    switch (mode) {
    case ShowWhen::Foreground: {
        HWND fg = GetForegroundWindow();
        return fg == m_hwnd || (alsoForeground && fg == alsoForeground);
    }
    case ShowWhen::Visible:
    case ShowWhen::Always: return true;
    }
    return false;
}

} // namespace lens
