#include "Overlay.h"
#include "Log.h"
#include <algorithm>

namespace lens {

static LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

Overlay::~Overlay() { Destroy(); }

void Overlay::Destroy() {
    m_rtv.Reset();
    m_swap.Reset();
    if (m_hwnd) DestroyWindow(m_hwnd);
    m_hwnd = nullptr;
    m_visible = false;
}

bool Overlay::Create(HINSTANCE inst, ID3D11Device* device, bool excludeFromCapture, int opacityPercent,
                     IDXGIFactory2* swapChainFactory) {
    m_device = device;

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = OverlayProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"ShaderLensOverlay";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);

    // LAYERED + TRANSPARENT = mouse/keyboard go straight through to the game.
    // NOREDIRECTIONBITMAP = no GDI surface; DWM composes our swap chain directly.
    DWORD ex = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP;
    m_hwnd = CreateWindowExW(ex, wc.lpszClassName, L"ShaderLens Overlay", WS_POPUP,
                             0, 0, 64, 64, nullptr, nullptr, inst, nullptr);
    if (!m_hwnd) { Log(L"CreateWindowEx failed: %lu", GetLastError()); return false; }
    SetOpacity(opacityPercent);

    if (excludeFromCapture && !SetWindowDisplayAffinity(m_hwnd, WDA_EXCLUDEFROMCAPTURE))
        Log(L"WDA_EXCLUDEFROMCAPTURE not available (needs Windows 10 2004+)");

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    device->QueryInterface(IID_PPV_ARGS(&dxgiDevice));
    dxgiDevice->GetAdapter(&adapter);
    adapter->GetParent(IID_PPV_ARGS(&factory));

    ComPtr<IDXGIFactory5> factory5;
    if (SUCCEEDED(factory.As(&factory5))) {
        BOOL allow = FALSE;
        if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow))))
            m_tearing = allow != FALSE;
    }

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = 64;
    sd.Height = 64;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    sd.Flags = m_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    IDXGIFactory2* swapFactory = swapChainFactory ? swapChainFactory : factory.Get();
    HRESULT hr = swapFactory->CreateSwapChainForHwnd(device, m_hwnd, &sd, nullptr, nullptr, &m_swap);
    if (FAILED(hr)) { Log(L"CreateSwapChainForHwnd failed: 0x%08X", (unsigned)hr); return false; }
    factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    m_width = m_height = 64;
    return CreateRtv();
}

void Overlay::SetOpacity(int percent) {
    // 255 keeps DirectFlip eligible; anything lower blends with the game underneath.
    BYTE alpha = (BYTE)(percent >= 100 ? 255 : (percent * 255) / 100);
    SetLayeredWindowAttributes(m_hwnd, 0, alpha, LWA_ALPHA);
}

bool Overlay::CreateRtv() {
    ComPtr<ID3D11Texture2D> back;
    if (FAILED(m_swap->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
    return SUCCEEDED(m_device->CreateRenderTargetView(back.Get(), nullptr, &m_rtv));
}

bool Overlay::SetBounds(const RECT& r) {
    UINT w = (UINT)std::max<LONG>(1, r.right - r.left);
    UINT h = (UINT)std::max<LONG>(1, r.bottom - r.top);
    bool resized = w != m_width || h != m_height;
    if (resized) {
        m_rtv.Reset();
        ComPtr<ID3D11DeviceContext> ctx;
        m_device->GetImmediateContext(&ctx);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->Flush();
        HRESULT hr = m_swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN,
                                           m_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
        if (FAILED(hr)) Log(L"ResizeBuffers failed: 0x%08X", (unsigned)hr);
        m_width = w;
        m_height = h;
        CreateRtv();
    }
    if (!EqualRect(&r, &m_rect)) {
        m_rect = r;
        SetWindowPos(m_hwnd, nullptr, r.left, r.top, (int)w, (int)h,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
    return resized;
}

void Overlay::Show(HWND target, bool topmost) {
    HWND after = HWND_TOPMOST;
    if (!topmost) {
        // Insert just above the target: place ourselves after whatever is above it.
        HWND above = GetWindow(target, GW_HWNDPREV);
        if (above == m_hwnd) above = GetWindow(m_hwnd, GW_HWNDPREV);
        after = above ? above : HWND_TOP;
        if (GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST)
            SetWindowPos(m_hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    SetWindowPos(m_hwnd, after, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
    m_visible = true;
}

void Overlay::Hide() {
    if (m_visible) ShowWindow(m_hwnd, SW_HIDE);
    m_visible = false;
}

void Overlay::Present(bool vsync) {
    HRESULT hr = vsync ? m_swap->Present(1, 0)
                       : m_swap->Present(0, m_tearing ? DXGI_PRESENT_ALLOW_TEARING : 0);
    if (FAILED(hr) && hr != DXGI_STATUS_OCCLUDED) Log(L"Present failed: 0x%08X", (unsigned)hr);
}

} // namespace lens
