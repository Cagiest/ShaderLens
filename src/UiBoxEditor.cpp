#include "UiBoxEditor.h"
#include "Log.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>

namespace lens {

namespace {

constexpr uint8_t kDimAlpha = 70;   // outside boxes: dims the game so it's clear you're editing
constexpr uint8_t kBoxAlpha = 8;    // inside boxes: nearly clear, but still clickable (alpha 0 isn't)

// Premultiplied BGRA.
inline uint32_t Px(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return (uint32_t)a << 24 | (uint32_t)(r * a / 255) << 16 | (uint32_t)(g * a / 255) << 8 | (uint32_t)(b * a / 255);
}

void TakeFocus(HWND hwnd) {
    SetForegroundWindow(hwnd);
    if (GetForegroundWindow() == hwnd) return;
    // Same trick as the settings panel: briefly share the game's input state so Windows lets us
    // take focus (and the game releases a locked mouse). Nothing is sent to the game.
    HWND fg = GetForegroundWindow();
    DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0, me = GetCurrentThreadId();
    if (fgThread && fgThread != me && AttachThreadInput(me, fgThread, TRUE)) {
        SetForegroundWindow(hwnd);
        BringWindowToTop(hwnd);
        AttachThreadInput(me, fgThread, FALSE);
    }
}

} // namespace

UiBoxEditor::~UiBoxEditor() { Close(); }

bool UiBoxEditor::Open(HINSTANCE inst, const RECT& area, std::vector<UiBox>* boxes, SnapFn snap, StateFn state,
                       bool takeFocus) {
    Close();
    m_area = area;
    m_w = area.right - area.left;
    m_h = area.bottom - area.top;
    if (m_w < 16 || m_h < 16 || !boxes) return false;
    m_boxes = boxes;
    m_snap = std::move(snap);
    m_state = std::move(state);
    m_selected = -1;
    m_dragging = false;

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = WndProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        wc.lpszClassName = L"ShaderLensBoxEditor";
        RegisterClassExW(&wc);
        registered = true;
    }
    m_hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW, L"ShaderLensBoxEditor",
                             L"ShaderLens: draw Remove UI boxes", WS_POPUP, area.left, area.top, m_w, m_h, nullptr,
                             nullptr, inst, this);
    if (!m_hwnd) return false;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = m_w;
    bi.bmiHeader.biHeight = -m_h; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    HDC screen = GetDC(nullptr);
    m_dc = CreateCompatibleDC(screen);
    ReleaseDC(nullptr, screen);
    m_bmp = CreateDIBSection(m_dc, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&m_bits), nullptr, 0);
    if (!m_bmp) {
        Close();
        return false;
    }
    m_oldBmp = (HBITMAP)SelectObject(m_dc, m_bmp);
    int fontPx = std::clamp(m_h / 52, 14, 30);
    m_font = CreateFontW(-fontPx, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                         L"Segoe UI");

    Redraw();
    ShowWindow(m_hwnd, takeFocus ? SW_SHOW : SW_SHOWNOACTIVATE);
    if (takeFocus) {
        TakeFocus(m_hwnd);
        SetFocus(m_hwnd);
    }
    Log(L"Remove UI: box editor opened (%dx%d)", m_w, m_h);
    return true;
}

void UiBoxEditor::Close() {
    if (m_hwnd) {
        if (GetCapture() == m_hwnd) ReleaseCapture();
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
    if (m_dc) {
        if (m_oldBmp) SelectObject(m_dc, m_oldBmp);
        DeleteDC(m_dc);
        m_dc = nullptr;
    }
    if (m_bmp) DeleteObject(m_bmp);
    if (m_font) DeleteObject(m_font);
    m_bmp = m_oldBmp = nullptr;
    m_font = nullptr;
    m_bits = nullptr;
}

int UiBoxEditor::BoxAt(int x, int y) const {
    int found = -1;
    for (int i = 0; i < (int)m_boxes->size(); ++i) {
        const UiBox& b = (*m_boxes)[i];
        if (x >= b.x * m_w && x <= (b.x + b.w) * m_w && y >= b.y * m_h && y <= (b.y + b.h) * m_h) found = i;
    }
    return found;
}

void UiBoxEditor::Redraw() {
    if (!m_bits) return;
    const uint32_t dim = Px(0, 0, 0, kDimAlpha), clear = Px(0, 0, 0, kBoxAlpha);
    std::fill(m_bits, m_bits + (size_t)m_w * m_h, dim);

    auto fillRect = [&](int x0, int y0, int x1, int y1, uint32_t c) {
        x0 = std::clamp(x0, 0, m_w); x1 = std::clamp(x1, 0, m_w);
        y0 = std::clamp(y0, 0, m_h); y1 = std::clamp(y1, 0, m_h);
        for (int y = y0; y < y1; ++y) std::fill(m_bits + (size_t)y * m_w + x0, m_bits + (size_t)y * m_w + x1, c);
    };
    // Outlines are drawn just inside the box, so an edge on the window's border stays visible.
    auto frame = [&](int x0, int y0, int x1, int y1, uint32_t c, int t) {
        fillRect(x0, y0, x1, y0 + t, c);
        fillRect(x0, y1 - t, x1, y1, c);
        fillRect(x0, y0, x0 + t, y1, c);
        fillRect(x1 - t, y0, x1, y1, c);
    };

    for (int i = 0; i < (int)m_boxes->size(); ++i) {
        const UiBox& b = (*m_boxes)[i];
        int x0 = (int)std::lround(b.x * m_w), y0 = (int)std::lround(b.y * m_h);
        int x1 = (int)std::lround((b.x + b.w) * m_w), y1 = (int)std::lround((b.y + b.h) * m_h);
        fillRect(x0, y0, x1, y1, clear);
        int st = m_state ? m_state(i) : 0;
        uint32_t c = i == m_selected ? Px(102, 158, 255, 255)
                     : st == 1        ? Px(90, 220, 120, 255)
                     : st == 2        ? Px(255, 90, 90, 255)
                                      : Px(255, 200, 80, 255);
        frame(x0, y0, x1, y1, c, i == m_selected ? 3 : 2);
    }
    if (m_dragging) {
        int x0 = std::min(m_dragStart.x, m_dragNow.x), x1 = std::max(m_dragStart.x, m_dragNow.x);
        int y0 = std::min(m_dragStart.y, m_dragNow.y), y1 = std::max(m_dragStart.y, m_dragNow.y);
        fillRect(x0, y0, x1, y1, clear);
        frame(x0, y0, x1, y1, Px(255, 255, 255, 255), 2);
    }

    // Instruction strip, centred near the top. GDI text leaves alpha at 0, so the strip's alpha
    // is set afterwards.
    const wchar_t* help = L"Drag around a see-through panel (it snaps to the outline)   \x2022   click a box to select, "
                          L"right-click to delete   \x2022   Enter or Esc when done";
    HFONT old = (HFONT)SelectObject(m_dc, m_font);
    RECT tr{0, 0, 0, 0};
    DrawTextW(m_dc, help, -1, &tr, DT_CALCRECT | DT_SINGLELINE);
    int pad = 10, tw = tr.right + 2 * pad, th = tr.bottom + 2 * pad;
    int lx = std::max(0, (m_w - tw) / 2), ly = std::min(m_h - th, std::max(8, m_h / 9));
    fillRect(lx, ly, lx + tw, ly + th, Px(24, 26, 32, 255));
    SetBkMode(m_dc, TRANSPARENT);
    SetTextColor(m_dc, RGB(235, 238, 245));
    RECT lr{lx + pad, ly + pad, lx + tw - pad, ly + th - pad};
    DrawTextW(m_dc, help, -1, &lr, DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(m_dc, old);
    for (int y = std::max(0, ly); y < std::min(m_h, ly + th); ++y)
        for (int x = std::max(0, lx); x < std::min(m_w, lx + tw); ++x) m_bits[(size_t)y * m_w + x] |= 0xFF000000u;

    POINT src{0, 0}, dst{m_area.left, m_area.top};
    SIZE size{m_w, m_h};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    GdiFlush();
    UpdateLayeredWindow(m_hwnd, nullptr, &dst, &size, m_dc, &src, 0, &bf, ULW_ALPHA);
}

LRESULT CALLBACK UiBoxEditor::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE)
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
    auto* self = reinterpret_cast<UiBoxEditor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self && self->m_hwnd == hwnd) return self->Handle(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT UiBoxEditor::Handle(UINT msg, WPARAM wp, LPARAM lp) {
    int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
    switch (msg) {
    case WM_LBUTTONDOWN:
        SetCapture(m_hwnd);
        m_dragging = true;
        m_dragStart = m_dragNow = {x, y};
        Redraw();
        return 0;
    case WM_MOUSEMOVE:
        if (m_dragging) {
            m_dragNow = {std::clamp(x, 0, m_w), std::clamp(y, 0, m_h)};
            Redraw();
        }
        return 0;
    case WM_LBUTTONUP:
        if (m_dragging) {
            ReleaseCapture();
            m_dragging = false;
            int x0 = std::min(m_dragStart.x, m_dragNow.x), x1 = std::max(m_dragStart.x, m_dragNow.x);
            int y0 = std::min(m_dragStart.y, m_dragNow.y), y1 = std::max(m_dragStart.y, m_dragNow.y);
            bool isClick = x1 - x0 < 8 && y1 - y0 < 8;
            // Dragging within a few pixels of the window's edge means "to the edge".
            const int edge = 6;
            if (x0 <= edge) x0 = 0;
            if (y0 <= edge) y0 = 0;
            if (x1 >= m_w - edge) x1 = m_w;
            if (y1 >= m_h - edge) y1 = m_h;
            if (isClick) {
                m_selected = BoxAt(x, y); // a click: select
            } else if ((int)m_boxes->size() < UiRemover::kMaxBoxes) {
                UiBox b;
                b.x = (float)x0 / m_w;
                b.y = (float)y0 / m_h;
                b.w = (float)(x1 - x0) / m_w;
                b.h = (float)(y1 - y0) / m_h;
                if (m_snap) m_snap(b);
                m_boxes->push_back(b);
                m_selected = (int)m_boxes->size() - 1;
                m_changed = true;
            } else {
                MessageBeep(MB_ICONWARNING); // at most 8 boxes
            }
            Redraw();
        }
        return 0;
    case WM_RBUTTONUP: {
        int i = BoxAt(x, y);
        if (i >= 0) {
            m_boxes->erase(m_boxes->begin() + i);
            m_selected = -1;
            m_changed = true;
            Redraw();
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE || wp == VK_RETURN) m_finished = true;
        if (wp == VK_DELETE && m_selected >= 0 && m_selected < (int)m_boxes->size()) {
            m_boxes->erase(m_boxes->begin() + m_selected);
            m_selected = -1;
            m_changed = true;
            Redraw();
        }
        return 0;
    case WM_CLOSE:
        m_finished = true;
        return 0;
    case WM_CAPTURECHANGED:
        if (m_dragging && (HWND)lp != m_hwnd) {
            m_dragging = false;
            Redraw();
        }
        return 0;
    }
    return DefWindowProcW(m_hwnd, msg, wp, lp);
}

} // namespace lens
