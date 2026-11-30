#pragma once
#include "Config.h"
#include <windows.h>
#include <vector>

namespace lens {

struct TargetGeometry {
    RECT overlayRect{}; // screen coordinates (physical pixels) the overlay should cover
    RECT cropInFrame{}; // the same region, relative to the captured frame's top-left
};

// Where `hwnd`'s client area (or whole window) is, for the overlay and the settings panel.
bool GetWindowGeometry(HWND hwnd, bool includeTitleBar, TargetGeometry& out);

// Follows one window: position/size, minimize, focus, cloaking and destruction.
// Uses out-of-context WinEvent hooks: nothing is injected into the target process,
// which keeps this compatible with anti-cheat protected games.
class TargetTracker {
public:
    ~TargetTracker() { Detach(); }

    bool Attach(HWND hwnd);
    void Detach();

    HWND Hwnd() const { return m_hwnd; }
    DWORD Pid() const { return m_pid; }
    bool IsAlive() const { return m_hwnd && IsWindow(m_hwnd); }

    bool GetGeometry(bool includeTitleBar, TargetGeometry& out) const;
    // `alsoForeground`: a window of ours (the settings panel) that counts as the game being focused.
    bool ShouldShow(ShowWhen mode, HWND alsoForeground = nullptr) const;

    // True if a hook reported a change since the last call.
    bool ConsumeDirty() { bool d = m_dirty; m_dirty = false; return d; }

private:
    static void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject,
                                      LONG idChild, DWORD, DWORD);
    HWND m_hwnd = nullptr;
    DWORD m_pid = 0;
    std::vector<HWINEVENTHOOK> m_hooks;
    bool m_dirty = false;
};

} // namespace lens
