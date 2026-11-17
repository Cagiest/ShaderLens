#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <filesystem>
#include <string>
#include <sl.h>
#include <sl_dlss.h>

namespace lens {

// NVIDIA Streamline, loaded at runtime from <exe>\streamline (so ShaderLens still runs on PCs without
// it). Uses Streamline's "manual hooking" mode: nothing in DirectX is intercepted except the overlay's
// own swap chain, which is created through Streamline's DXGI factory so it can track presented frames.
//
// Only public, documented Streamline SDK 2.14 APIs are used.
class Streamline {
public:
    // Must run before the overlay swap chain exists. Verifies NVIDIA's signature on sl.interposer.dll.
    bool Init(const std::filesystem::path& dir, ID3D11Device* device);
    void Shutdown();

    bool DlssReady() const { return m_dlssReady; }
    const std::wstring& Status() const { return m_status; }

    // The factory the overlay must create its swap chain with (Streamline's proxy when active).
    IDXGIFactory2* SwapChainFactory() const { return m_proxyFactory; }

    // Function table (filled by Init).
    PFun_slSetTagForFrame* setTagForFrame = nullptr;
    PFun_slSetConstants* setConstants = nullptr;
    PFun_slEvaluateFeature* evaluateFeature = nullptr;
    PFun_slGetNewFrameToken* getNewFrameToken = nullptr;
    PFun_slFreeResources* freeResources = nullptr;
    PFun_slDLSSSetOptions* dlssSetOptions = nullptr;

private:
    bool Fail(const std::wstring& why);

    HMODULE m_module = nullptr;
    PFun_slShutdown* m_shutdown = nullptr;
    IDXGIFactory2* m_proxyFactory = nullptr;
    bool m_initialized = false;
    bool m_dlssReady = false;
    std::wstring m_status = L"not started";
};

} // namespace lens
