#pragma once
#include <windows.h>
#include <functional>
#include <vector>
#include "UiRemover.h"

namespace lens {

// Full-size box drawing for Remove UI: a dimmed, clickable layer exactly over the game's client
// area, so boxes are drawn on the real UI at 1:1 instead of on the panel's small preview.
//   drag              add a box (snapped to the panel outline under it)
//   click a box       select it;  right-click: delete it
//   Enter / Esc       finish
class UiBoxEditor {
public:
    // box state for colouring: 0 = measuring, 1 = measured / manual, 2 = no panel found
    using StateFn = std::function<int(int)>;
    using SnapFn = std::function<void(UiBox&)>;

    ~UiBoxEditor();
    bool Open(HINSTANCE inst, const RECT& area, std::vector<UiBox>* boxes, SnapFn snap, StateFn state,
              bool takeFocus = true);
    void Close();
    bool IsOpen() const { return m_hwnd != nullptr; }
    void Refresh() { if (m_hwnd) Redraw(); } // box states changed (measurement finished)

    bool ConsumeChanged() { bool v = m_changed; m_changed = false; return v; }
    bool ConsumeFinished() { bool v = m_finished; m_finished = false; return v; }
    int Selected() const { return m_selected; }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Handle(UINT msg, WPARAM wp, LPARAM lp);
    void Redraw();
    int BoxAt(int x, int y) const;

    HWND m_hwnd = nullptr;
    RECT m_area{};
    int m_w = 0, m_h = 0;
    std::vector<UiBox>* m_boxes = nullptr;
    SnapFn m_snap;
    StateFn m_state;
    HDC m_dc = nullptr;
    HBITMAP m_bmp = nullptr, m_oldBmp = nullptr;
    uint32_t* m_bits = nullptr;
    HFONT m_font = nullptr;
    bool m_dragging = false;
    POINT m_dragStart{}, m_dragNow{};
    int m_selected = -1;
    bool m_changed = false, m_finished = false;
};

} // namespace lens
