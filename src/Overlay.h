#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

namespace lens {

using Microsoft::WRL::ComPtr;

// A borderless, click-through, never-activated window that sits exactly over the
// target's client area and shows the shaded image through a flip-model swap chain.
class Overlay {
public:
    ~Overlay();

    bool Create(HINSTANCE inst, ID3D11Device* device, bool excludeFromCapture, int opacityPercent);
    void Destroy();
    void SetOpacity(int percent);

    // Moves/resizes the window and swap chain. Returns true if the size changed.
    bool SetBounds(const RECT& screenRect);

    // topmost: sit above everything (foreground mode). Otherwise sit directly above `target`.
    void Show(HWND target, bool topmost);
    void Hide();
    bool Visible() const { return m_visible; }

    ID3D11RenderTargetView* BackBuffer() const { return m_rtv.Get(); }
    ComPtr<ID3D11Texture2D> BackBufferTexture() const {
        ComPtr<ID3D11Texture2D> t;
        if (m_swap) m_swap->GetBuffer(0, IID_PPV_ARGS(&t));
        return t;
    }
    UINT Width() const { return m_width; }
    UINT Height() const { return m_height; }
    HWND Hwnd() const { return m_hwnd; }

    // vsync = wait for the next refresh. Otherwise the newest frame replaces any not yet shown, so
    // Windows always composes the latest one (no added queue, and no tearing: DWM still composes).
    void Present(bool vsync);

private:
    bool CreateRtv();

    HWND m_hwnd = nullptr;
    ComPtr<ID3D11Device> m_device;
    ComPtr<IDXGISwapChain1> m_swap;
    ComPtr<ID3D11RenderTargetView> m_rtv;
    UINT m_width = 0, m_height = 0;
    RECT m_rect{};
    bool m_visible = false;
};

} // namespace lens
