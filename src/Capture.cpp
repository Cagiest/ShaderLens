#include "Capture.h"
#include "Log.h"
#include <dxgi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <chrono>

using namespace winrt;
using namespace winrt::Windows::Graphics;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;

namespace lens {

bool WindowCapture::Start(ID3D11Device* device, HWND target, bool captureCursor) {
    Stop();
    try {
        if (!GraphicsCaptureSession::IsSupported()) {
            Log(L"Windows.Graphics.Capture is not supported on this system");
            return false;
        }

        com_ptr<IDXGIDevice> dxgi;
        check_hresult(device->QueryInterface(IID_PPV_ARGS(dxgi.put())));
        com_ptr<::IInspectable> inspectable;
        check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(), inspectable.put()));
        m_rtDevice = inspectable.as<Direct3D11::IDirect3DDevice>();

        auto interop = get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        check_hresult(interop->CreateForWindow(target, guid_of<GraphicsCaptureItem>(), put_abi(m_item)));

        m_poolSize = m_item.Size();
        m_pool = Direct3D11CaptureFramePool::CreateFreeThreaded(
            m_rtDevice, DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, m_poolSize);

        m_frameEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HANDLE ev = m_frameEvent;
        std::atomic<long long>* arrived = &m_arrivedQpc;
        m_frameToken = m_pool.FrameArrived([ev, arrived](auto&&, auto&&) {
            LARGE_INTEGER q;
            QueryPerformanceCounter(&q);
            arrived->store(q.QuadPart, std::memory_order_relaxed);
            SetEvent(ev);
        });

        m_session = m_pool.CreateCaptureSession(m_item);
        try { m_session.IsCursorCaptureEnabled(captureCursor); } catch (...) {}
        try { m_session.IsBorderRequired(false); } catch (...) {} // Windows 11: no yellow border

        // By default the capture API throttles to roughly 60 updates/s, which caps a 144/165 Hz
        // game at 60 under the overlay. Windows 11 24H2+ lets us ask for every composed frame.
        long long intervalUs = -1;
        try {
            m_session.MinUpdateInterval(std::chrono::milliseconds(1));
            intervalUs = m_session.MinUpdateInterval().count() / 10;
        } catch (...) {
            Log(L"Capture: MinUpdateInterval not supported (needs Windows 11 24H2); limited to ~60 fps");
        }
        m_session.StartCapture();

        Log(L"Capture started (%dx%d, min update interval %lld us)", m_poolSize.Width, m_poolSize.Height, intervalUs);
        return true;
    } catch (const hresult_error& e) {
        Log(L"Capture failed: 0x%08X %s", (unsigned)e.code(), e.message().c_str());
        Stop();
        return false;
    }
}

void WindowCapture::Stop() {
    try {
        if (m_pool && m_frameToken) m_pool.FrameArrived(m_frameToken);
        if (m_session) m_session.Close();
        if (m_pool) m_pool.Close();
    } catch (...) {}
    m_frameToken = {};
    m_session = nullptr;
    m_pool = nullptr;
    m_item = nullptr;
    m_rtDevice = nullptr;
    if (m_frameEvent) { CloseHandle(m_frameEvent); m_frameEvent = nullptr; }
}

bool WindowCapture::ConsumeLatest(const std::function<void(ID3D11Texture2D*, SIZE)>& use) {
    if (!m_pool) return false;
    try {
        Direct3D11CaptureFrame frame{nullptr};
        while (auto next = m_pool.TryGetNextFrame()) {
            if (frame) {
                frame.Close();
                ++m_replaced;
            }
            frame = next;
        }
        if (!frame) return false;

        SizeInt32 size = frame.ContentSize();
        auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        com_ptr<ID3D11Texture2D> tex;
        check_hresult(access->GetInterface(IID_PPV_ARGS(tex.put())));
        use(tex.get(), SIZE{size.Width, size.Height});
        frame.Close();

        // Window was resized: rebuild the pool so future frames match.
        if (size.Width > 0 && size.Height > 0 &&
            (size.Width != m_poolSize.Width || size.Height != m_poolSize.Height)) {
            m_poolSize = size;
            m_pool.Recreate(m_rtDevice, DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, m_poolSize);
        }
        return true;
    } catch (const hresult_error& e) {
        Log(L"Capture frame error: 0x%08X", (unsigned)e.code());
        return false;
    }
}

} // namespace lens
