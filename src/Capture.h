#pragma once
#include <windows.h>
#include <d3d11.h>
#include <atomic>
#include <functional>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

namespace lens {

// Windows.Graphics.Capture of a single window. The OS gives us that window's own
// composed surface, so windows on top of it (including our overlay) never leak in.
class WindowCapture {
public:
    ~WindowCapture() { Stop(); }

    bool Start(ID3D11Device* device, HWND target, bool captureCursor);
    void Stop();
    bool Running() const { return m_session != nullptr; }

    // Signalled (auto-reset) whenever the OS delivers a new frame.
    HANDLE FrameEvent() const { return m_frameEvent; }

    // Drains the pool and hands the newest frame's texture to `use`. Returns false if
    // no new frame was waiting.
    bool ConsumeLatest(const std::function<void(ID3D11Texture2D*, SIZE contentSize)>& use);

    // For the log: QueryPerformanceCounter time the newest frame arrived, and how many frames were
    // replaced by a newer one before we got to them (each is a frame the overlay never showed).
    long long LastArrivalQpc() const { return m_arrivedQpc.load(std::memory_order_relaxed); }
    unsigned TakeReplacedCount() { unsigned n = m_replaced; m_replaced = 0; return n; }

private:
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice m_rtDevice{nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureItem m_item{nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool m_pool{nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession m_session{nullptr};
    winrt::event_token m_frameToken{};
    winrt::Windows::Graphics::SizeInt32 m_poolSize{};
    HANDLE m_frameEvent = nullptr;
    std::atomic<long long> m_arrivedQpc{0};
    unsigned m_replaced = 0;
};

} // namespace lens
