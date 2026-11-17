#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <functional>
#include <string>

namespace lens {

using Microsoft::WRL::ComPtr;

// The in-game settings window: a small, normal (clickable, focusable) topmost window with
// its own swap chain, drawn with Dear ImGui. It is separate from the click-through overlay
// so only the panel's own rectangle ever catches the mouse.
class Panel {
public:
    ~Panel();

    // Shows the panel inside `area` (screen coords, usually the game's client area) and
    // takes focus so the game releases a locked mouse cursor. It reopens where it was last left.
    void Open(HINSTANCE inst, ID3D11Device* device, ID3D11DeviceContext* ctx, const RECT& area, HWND dpiSource,
              bool takeFocus = true);
    void Close();

    // Keeps the open panel inside `area` (the game, which may have moved or resized), or hides
    // it while `area` is null (game minimised or hidden). The panel stays open either way.
    void Follow(const RECT* area);
    // Z-order: topmost, or just above `base` (the game, or the overlay drawn over it).
    void KeepAbove(HWND base, bool topmost);

    bool IsOpen() const { return m_open; }
    bool IsShown() const { return m_open && m_shown; }
    HWND Hwnd() const { return m_hwnd; }

    // True once if the user pressed the panel's close (X) button.
    bool ConsumeCloseRequest() { bool v = m_closeRequested; m_closeRequested = false; return v; }

    // Runs one ImGui frame: `draw` issues the widgets. Rate-limited to ~60 fps.
    void Frame(const std::function<void()>& draw);

    // Renders the panel without ever showing the window or taking focus, and saves it as a PNG.
    // Used for docs and automated checks.
    bool Snapshot(HINSTANCE inst, ID3D11Device* device, ID3D11DeviceContext* ctx, HWND dpiSource,
                  const std::function<void()>& draw, const std::wstring& path);

private:
    bool EnsureCreated(HINSTANCE inst, ID3D11Device* device, ID3D11DeviceContext* ctx);
    void ApplyStyle(float scale);
    void Resize(UINT w, UINT h);
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    // Moving (title bar) and resizing (edges), done by hand rather than with the system's
    // modal move loop, so the overlay keeps drawing and the panel can't leave the game.
    enum : int { kLeft = 1, kRight = 2, kTop = 4, kBottom = 8, kMove = 16 };
    int HitTest(POINT client) const;
    void DragTo(POINT cursor);
    RECT Fit(RECT r) const; // r shrunk and shifted to lie inside m_area
    RECT Wanted() const;    // where the user put it, relative to the current area
    void Place(const RECT& r);

    HWND m_hwnd = nullptr;
    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_ctx;
    ComPtr<IDXGISwapChain1> m_swap;
    ComPtr<ID3D11RenderTargetView> m_rtv;
    UINT m_width = 0, m_height = 0;
    float m_scale = 0;
    bool m_open = false;
    bool m_shown = false;
    bool m_closeRequested = false;
    RECT m_area{};          // where the panel must stay (the game's client area)
    bool m_placed = false;  // false until the first Open picks a default spot
    POINT m_offset{};       // user's chosen position, relative to m_area's top-left
    SIZE m_want{};          // user's chosen size
    int m_drag = 0;         // kLeft.. bits while dragging
    POINT m_dragFrom{};
    RECT m_dragRect{};
    bool m_imgui = false;
    ULONGLONG m_lastFrame = 0;
};

} // namespace lens
