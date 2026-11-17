#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <string>
#include <xess/xess_d3d12.h>

namespace lens {

using Microsoft::WRL::ComPtr;

// Runs Intel XeSS Super Resolution from ShaderLens's Direct3D 11 pipeline.
//
// XeSS's native D3D11 entry point is Intel-Arc-only, so to run on an RTX or Radeon GPU we drive the
// cross-vendor D3D12 backend instead: a private D3D12 device is created on the same adapter as the
// app's D3D11 device, a handful of textures are shared between the two APIs through NT handles, and
// a shared fence orders the work. ShaderLens draws the XeSS inputs (colour, motion vectors, depth)
// with D3D11 into the shared input textures; XeSS consumes them on the D3D12 side and writes the
// result into a shared output texture that D3D11 then samples.
//
// Everything here is driven from the app's single immediate context, so the fence simply serialises
// "D3D11 guide draws -> D3D12 XeSS -> D3D11 sampling" each frame.
class XessBridge {
public:
    bool Init(ID3D11Device* device); // sets Status() and returns false on any failure
    void Shutdown();

    bool Available() const { return m_ready; }
    const std::wstring& Status() const { return m_status; }
    const std::wstring& Error() const { return m_error; }

    // (Re)create the XeSS context and shared textures for this output size + quality setting
    // (xess_quality_settings_t). Returns the input resolution XeSS wants in inW/inH (== output for
    // the AA setting, smaller for the upscaling settings). A no-op when nothing changed.
    bool Configure(UINT outW, UINT outH, int quality, UINT& inW, UINT& inH);

    // D3D11 render targets for the inputs, at input resolution, to draw the guides into.
    ID3D11RenderTargetView* ColorRTV() const { return m_color.rtv.Get(); }
    ID3D11ShaderResourceView* ColorSRV() const { return m_color.srv.Get(); } // read back to build the pyramid
    ID3D11RenderTargetView* MvRTV() const { return m_mv.rtv.Get(); }

    // Run XeSS on whatever is currently in the input textures; returns the output SRV (output res),
    // or nullptr on failure. `reset` clears XeSS's temporal history for this frame.
    ID3D11ShaderResourceView* Execute(bool reset);

    UINT InputW() const { return m_inW; }
    UINT InputH() const { return m_inH; }
    UINT OutputW() const { return m_outW; }
    UINT OutputH() const { return m_outH; }

private:
    struct Shared {
        ComPtr<ID3D12Resource> res12;      // the real resource, owned by the D3D12 device
        ComPtr<ID3D11Texture2D> tex;       // the same memory, opened on the D3D11 device
        ComPtr<ID3D11RenderTargetView> rtv;
        ComPtr<ID3D11ShaderResourceView> srv;
    };

    bool Fail(const std::wstring& why);
    bool CreateShared(Shared& s, UINT w, UINT h, DXGI_FORMAT fmt, bool uav);
    void DestroyTextures();
    void WaitForGpu();

    // D3D11 side (the app's device, queried up to the 11.4 interfaces we need for shared fences).
    ComPtr<ID3D11Device5> m_dev11;
    ComPtr<ID3D11DeviceContext4> m_ctx11; // the immediate context

    // D3D12 side (private to XeSS).
    ComPtr<ID3D12Device> m_dev12;
    ComPtr<ID3D12CommandQueue> m_queue;
    ComPtr<ID3D12CommandAllocator> m_alloc;
    ComPtr<ID3D12GraphicsCommandList> m_list;

    // One fence, shared: D3D11 signals it, D3D12 waits, then D3D12 signals and D3D11 waits.
    ComPtr<ID3D12Fence> m_fence12;
    ComPtr<ID3D11Fence> m_fence11;
    UINT64 m_fenceVal = 0;
    HANDLE m_idleEvent = nullptr; // for the CPU wait in Execute / WaitForGpu

    xess_context_handle_t m_xess = nullptr;
    Shared m_color, m_mv, m_depth, m_output;
    // Shared resources can't be UAVs, but XeSS must write its output as a UAV, so it writes this
    // D3D12-private UAV texture and we copy it into the shared m_output that D3D11 reads.
    ComPtr<ID3D12Resource> m_outputUav;
    UINT m_outW = 0, m_outH = 0, m_inW = 0, m_inH = 0;
    int m_quality = 0;
    bool m_ready = false;       // D3D12 + fence set up; XeSS believed supported here
    bool m_execFailed = false;  // a run failed; stop trying
    std::wstring m_status = L"not started";
    std::wstring m_error;
};

} // namespace lens
