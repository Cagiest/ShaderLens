#include "Panel.h"
#include "Log.h"
#include "Screenshot.h"
#include "Util.h"
#include <dwmapi.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <algorithm>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace lens {

static Panel* g_panel = nullptr;

Panel::~Panel() {
    if (m_imgui) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }
    m_rtv.Reset();
    m_swap.Reset();
    if (m_hwnd) DestroyWindow(m_hwnd);
}

int Panel::HitTest(POINT p) const {
    RECT c;
    GetClientRect(m_hwnd, &c);
    LONG grip = (LONG)(5 * m_scale); // narrow: the scrollbar sits along the right edge
    int hit = 0;
    if (p.x < grip) hit |= kLeft;
    if (p.x >= c.right - grip) hit |= kRight;
    if (p.y < grip / 2) hit |= kTop; // thin, so the title bar stays easy to grab
    if (p.y >= c.bottom - grip) hit |= kBottom;
    // A bigger grab area in the bottom-right corner, where the grip is drawn.
    if (p.x >= c.right - 2 * grip && p.y >= c.bottom - 2 * grip) hit = kRight | kBottom;
    if (hit) return hit;
    LONG title = (LONG)((17.0f + 8.0f) * m_scale); // font + frame padding: ImGui's title bar
    if (p.y < title && p.x < c.right - (LONG)(title * 1.5f)) return kMove; // not over the ×
    return 0;
}

RECT Panel::Fit(RECT r) const {
    LONG aw = m_area.right - m_area.left, ah = m_area.bottom - m_area.top;
    LONG w = std::min(r.right - r.left, aw), h = std::min(r.bottom - r.top, ah);
    LONG x = std::clamp(r.left, m_area.left, m_area.right - w);
    LONG y = std::clamp(r.top, m_area.top, m_area.bottom - h);
    return {x, y, x + w, y + h};
}

RECT Panel::Wanted() const {
    LONG x = m_area.left + m_offset.x, y = m_area.top + m_offset.y;
    return {x, y, x + m_want.cx, y + m_want.cy};
}

void Panel::Place(const RECT& r) {
    RECT cur{};
    GetWindowRect(m_hwnd, &cur);
    if (m_shown && EqualRect(&cur, &r)) return;
    SetWindowPos(m_hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | (m_shown ? 0 : SWP_SHOWWINDOW));
    m_shown = true;
}

void Panel::DragTo(POINT cur) {
    LONG dx = cur.x - m_dragFrom.x, dy = cur.y - m_dragFrom.y;
    RECT r = m_dragRect;
    if (m_drag == kMove) {
        OffsetRect(&r, dx, dy);
        r = Fit(r);
    } else {
        LONG minW = std::min<LONG>((LONG)(300 * m_scale), m_area.right - m_area.left);
        LONG minH = std::min<LONG>((LONG)(200 * m_scale), m_area.bottom - m_area.top);
        if (m_drag & kLeft) r.left = std::clamp<LONG>(r.left + dx, m_area.left, r.right - minW);
        if (m_drag & kRight) r.right = std::clamp<LONG>(r.right + dx, r.left + minW, m_area.right);
        if (m_drag & kTop) r.top = std::clamp<LONG>(r.top + dy, m_area.top, r.bottom - minH);
        if (m_drag & kBottom) r.bottom = std::clamp<LONG>(r.bottom + dy, r.top + minH, m_area.bottom);
    }
    m_offset = {r.left - m_area.left, r.top - m_area.top};
    m_want = {r.right - r.left, r.bottom - r.top};
    Place(r); // the swap chain catches up on the next frame
}

LRESULT CALLBACK Panel::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Panel* p = g_panel;
    if (p && p->m_hwnd == hwnd) {
        switch (msg) {
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                int hit = p->m_drag ? p->m_drag : p->HitTest(pt);
                LPCWSTR cursor = nullptr;
                if ((hit & (kLeft | kRight)) && (hit & (kTop | kBottom)))
                    cursor = ((hit & kLeft) != 0) == ((hit & kTop) != 0) ? IDC_SIZENWSE : IDC_SIZENESW;
                else if (hit & (kLeft | kRight)) cursor = IDC_SIZEWE;
                else if (hit & (kTop | kBottom)) cursor = IDC_SIZENS;
                if (cursor) {
                    SetCursor(LoadCursorW(nullptr, cursor));
                    return TRUE;
                }
            }
            break;
        case WM_LBUTTONDOWN: {
            POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
            if (int hit = p->HitTest(pt)) {
                p->m_drag = hit;
                p->m_dragFrom = pt;
                ClientToScreen(hwnd, &p->m_dragFrom);
                GetWindowRect(hwnd, &p->m_dragRect);
                SetCapture(hwnd);
                return 0;
            }
            break;
        }
        case WM_MOUSEMOVE:
            if (p->m_drag) {
                POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)}; // relative to where the window is now
                ClientToScreen(hwnd, &pt);
                p->DragTo(pt);
                return 0;
            }
            break;
        case WM_LBUTTONUP:
            if (p->m_drag) {
                p->m_drag = 0;
                ReleaseCapture();
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            p->m_drag = 0;
            break;
        }
    }
    if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return 1;
    switch (msg) {
    // Note: losing focus (WA_INACTIVE) deliberately does NOT close the panel — it stays open when
    // you click back into the game, until you close it on purpose (the X, Esc, or the panel hotkey).
    case WM_CLOSE:
        if (g_panel) g_panel->m_closeRequested = true;
        return 0;
    case WM_ERASEBKGND:
        return 1;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool Panel::EnsureCreated(HINSTANCE inst, ID3D11Device* device, ID3D11DeviceContext* ctx) {
    if (m_imgui) return true;
    g_panel = this;
    m_device = device;
    m_ctx = ctx;

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"ShaderLensPanel";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    m_hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName, L"ShaderLens Settings",
                             WS_POPUP, 0, 0, 400, 600, nullptr, nullptr, inst, nullptr);
    if (!m_hwnd) return false;

    // Windows 11: rounded corners and a dark border to match the panel.
    DWORD corner = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(m_hwnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &corner, sizeof(corner));
    BOOL dark = TRUE;
    DwmSetWindowAttribute(m_hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    device->QueryInterface(IID_PPV_ARGS(&dxgiDevice));
    dxgiDevice->GetAdapter(&adapter);
    adapter->GetParent(IID_PPV_ARGS(&factory));
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = 400;
    sd.Height = 600;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (FAILED(factory->CreateSwapChainForHwnd(device, m_hwnd, &sd, nullptr, nullptr, &m_swap))) return false;
    factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER);
    m_width = 400;
    m_height = 600;
    ComPtr<ID3D11Texture2D> back;
    m_swap->GetBuffer(0, IID_PPV_ARGS(&back));
    device->CreateRenderTargetView(back.Get(), nullptr, &m_rtv);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // layout is fixed; nothing to persist
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    // Segoe UI reads far better than the built-in pixel font. 1.92+ rasterises glyphs on
    // demand, so any script in a window title just works.
    wchar_t winDir[MAX_PATH];
    GetWindowsDirectoryW(winDir, MAX_PATH);
    std::filesystem::path font = std::filesystem::path(winDir) / L"Fonts" / L"segoeui.ttf";
    std::error_code ec;
    if (!std::filesystem::exists(font, ec) || !io.Fonts->AddFontFromFileTTF(ToUtf8(font.wstring()).c_str(), 17.0f))
        io.Fonts->AddFontDefault();

    ImGui_ImplWin32_Init(m_hwnd);
    ImGui_ImplDX11_Init(device, ctx);
    m_imgui = true;
    return true;
}

void Panel::ApplyStyle(float scale) {
    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();
    ImGui::StyleColorsDark(&s);
    s.FontSizeBase = 17.0f;
    s.WindowRounding = 0;
    s.WindowBorderSize = 0;
    s.WindowPadding = ImVec2(14, 12);
    s.FramePadding = ImVec2(8, 4);
    s.ItemSpacing = ImVec2(8, 7);
    s.FrameRounding = 5;
    s.GrabRounding = 5;
    s.PopupRounding = 6;
    s.ScrollbarRounding = 6;
    s.GrabMinSize = 12;
    s.SeparatorTextBorderSize = 1;

    const ImVec4 accent(0.40f, 0.62f, 1.00f, 1.00f);
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.09f, 0.10f, 0.12f, 1.00f);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = ImVec4(0.12f, 0.14f, 0.18f, 1.00f);
    c[ImGuiCol_FrameBg] = ImVec4(0.16f, 0.18f, 0.22f, 1.00f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.21f, 0.24f, 0.30f, 1.00f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.24f, 0.28f, 0.36f, 1.00f);
    c[ImGuiCol_SliderGrab] = accent;
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.60f, 0.76f, 1.00f, 1.00f);
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_Button] = ImVec4(0.20f, 0.30f, 0.48f, 1.00f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.26f, 0.40f, 0.64f, 1.00f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.30f, 0.48f, 0.78f, 1.00f);
    c[ImGuiCol_Header] = ImVec4(0.17f, 0.20f, 0.26f, 1.00f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.22f, 0.27f, 0.36f, 1.00f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.26f, 0.33f, 0.46f, 1.00f);
    c[ImGuiCol_Separator] = ImVec4(0.25f, 0.28f, 0.34f, 1.00f);

    s.ScaleAllSizes(scale);
    s.FontScaleDpi = scale;
    m_scale = scale;
}

void Panel::Resize(UINT w, UINT h) {
    if (w == m_width && h == m_height) return;
    m_rtv.Reset();
    m_ctx->OMSetRenderTargets(0, nullptr, nullptr);
    m_ctx->Flush();
    m_swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
    ComPtr<ID3D11Texture2D> back;
    m_swap->GetBuffer(0, IID_PPV_ARGS(&back));
    m_device->CreateRenderTargetView(back.Get(), nullptr, &m_rtv);
    m_width = w;
    m_height = h;
}

void Panel::Open(HINSTANCE inst, ID3D11Device* device, ID3D11DeviceContext* ctx, const RECT& area, HWND dpiSource,
                 bool takeFocus) {
    if (!EnsureCreated(inst, device, ctx)) { Log(L"Settings panel could not be created"); return; }

    float scale = ImGui_ImplWin32_GetDpiScaleForHwnd(dpiSource ? dpiSource : m_hwnd);
    if (scale <= 0) scale = 1;
    if (scale != m_scale) ApplyStyle(scale);

    // The first time, dock to the left edge of the game, inset a little. After that it comes back
    // wherever it was dragged to, always kept inside the game.
    m_area = area;
    if (!m_placed) {
        LONG margin = (LONG)(16 * scale);
        LONG areaW = area.right - area.left, areaH = area.bottom - area.top;
        m_want = {std::min<LONG>((LONG)(460 * scale), std::max<LONG>(areaW - 2 * margin, areaW / 2)),
                  std::min<LONG>((LONG)(860 * scale), std::max<LONG>(areaH - 2 * margin, areaH / 2))};
        m_offset = {std::min(margin, areaW - m_want.cx), std::min(margin, areaH - m_want.cy)};
        m_placed = true;
    }
    RECT r = Fit(Wanted());
    Resize((UINT)(r.right - r.left), (UINT)(r.bottom - r.top));
    SetWindowPos(m_hwnd, HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_SHOWWINDOW | (takeFocus ? 0 : SWP_NOACTIVATE));
    m_shown = true;
    m_open = true;
    m_closeRequested = false;
    m_lastFrame = 0;
    if (!takeFocus) { Log(L"Settings panel opened without focus (test)"); return; }
    SetForegroundWindow(m_hwnd);
    if (GetForegroundWindow() != m_hwnd) {
        // Windows only hands focus to the app that received the last input. When the game
        // swallowed the hotkey (we caught it by polling), that's the game, so briefly share
        // its input state to be allowed to take focus. Nothing is injected into the game.
        HWND fg = GetForegroundWindow();
        DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
        DWORD me = GetCurrentThreadId();
        if (fgThread && fgThread != me && AttachThreadInput(me, fgThread, TRUE)) {
            SetForegroundWindow(m_hwnd);
            BringWindowToTop(m_hwnd);
            AttachThreadInput(me, fgThread, FALSE);
        }
    }
    SetFocus(m_hwnd);
    Log(L"Settings panel opened (%s)", GetForegroundWindow() == m_hwnd ? L"has focus" : L"could not take focus");
    m_open = true;
    m_closeRequested = false;
    m_lastFrame = 0;
}

void Panel::Close() {
    if (!m_open) return;
    m_open = false;
    m_shown = false;
    if (m_drag) ReleaseCapture();
    ShowWindow(m_hwnd, SW_HIDE);
    m_closeRequested = false;
}

void Panel::Follow(const RECT* area) {
    if (!m_open) return;
    if (!area) {
        if (m_shown) {
            if (m_drag) ReleaseCapture();
            ShowWindow(m_hwnd, SW_HIDE);
            m_shown = false;
        }
        return;
    }
    if (m_drag && EqualRect(&m_area, area)) return; // the drag is placing it
    m_area = *area;
    Place(Fit(Wanted()));
}

// True if `a` is above `b` in the z-order.
static bool IsAbove(HWND a, HWND b) {
    for (HWND h = GetWindow(b, GW_HWNDPREV); h; h = GetWindow(h, GW_HWNDPREV))
        if (h == a) return true;
    return false;
}

void Panel::KeepAbove(HWND base, bool topmost) {
    if (!m_open || !m_shown || !base) return;
    const UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    bool isTopmost = (GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (topmost) {
        if (!isTopmost || !IsAbove(m_hwnd, base)) SetWindowPos(m_hwnd, HWND_TOPMOST, 0, 0, 0, 0, flags);
        return;
    }
    // An ordinary window just above the game: other apps you switch to cover it, like the game.
    if (isTopmost) SetWindowPos(m_hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, flags);
    if (IsAbove(m_hwnd, base)) return;
    HWND above = GetWindow(base, GW_HWNDPREV);
    if (above && (GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST)) above = nullptr;
    SetWindowPos(m_hwnd, above ? above : HWND_TOP, 0, 0, 0, 0, flags);
}

static void DrawImGuiFrame(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv, const std::function<void()>& draw) {
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    draw();
    // Resize grip in the bottom-right corner (the window handles the drag itself).
    ImVec2 size = ImGui::GetIO().DisplaySize;
    float g = ImGui::GetFontSize() * 0.8f;
    ImGui::GetForegroundDrawList()->AddTriangleFilled(ImVec2(size.x, size.y - g), ImVec2(size.x, size.y),
                                                      ImVec2(size.x - g, size.y),
                                                      ImGui::GetColorU32(ImGuiCol_ResizeGrip));
    ImGui::Render();
    const float clear[4] = {0.09f, 0.10f, 0.12f, 1.0f};
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->ClearRenderTargetView(rtv, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

void Panel::Frame(const std::function<void()>& draw) {
    if (!m_open || !m_shown || !m_imgui) return;
    ULONGLONG now = GetTickCount64();
    if (now - m_lastFrame < 15) return;
    m_lastFrame = now;
    RECT c{};
    GetClientRect(m_hwnd, &c);
    if (c.right > 0 && c.bottom > 0) Resize((UINT)c.right, (UINT)c.bottom); // after a drag-resize
    DrawImGuiFrame(m_ctx.Get(), m_rtv.Get(), draw);
    // Not Present(1): waiting for vblank here would stall the overlay, which shares this thread.
    m_swap->Present(0, 0);
}

bool Panel::Snapshot(HINSTANCE inst, ID3D11Device* device, ID3D11DeviceContext* ctx, HWND dpiSource,
                     const std::function<void()>& draw, const std::wstring& path) {
    if (!EnsureCreated(inst, device, ctx)) return false;
    float scale = ImGui_ImplWin32_GetDpiScaleForHwnd(dpiSource ? dpiSource : m_hwnd);
    if (scale <= 0) scale = 1;
    if (scale != m_scale) ApplyStyle(scale);
    UINT w = (UINT)(460 * scale), h = (UINT)(860 * scale);
    SetWindowPos(m_hwnd, nullptr, 0, 0, (int)w, (int)h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE); // stays hidden
    Resize(w, h);
    // A few frames so ImGui finishes layout (tables, auto-sized columns) before we grab it.
    for (int i = 0; i < 4; ++i) DrawImGuiFrame(m_ctx.Get(), m_rtv.Get(), draw);
    ComPtr<ID3D11Texture2D> back;
    m_swap->GetBuffer(0, IID_PPV_ARGS(&back));
    return SaveTexturePng(device, ctx, back.Get(), path);
}

} // namespace lens
