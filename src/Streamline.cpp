#include "Streamline.h"
#include "Log.h"
#include "Util.h"
#include <sl_security.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace lens {

static void SlLog(sl::LogType type, const char* msg) {
    if (type == sl::LogType::eInfo) return; // keep the log readable; warnings and errors only
    std::wstring m = FromUtf8(msg ? msg : "");
    while (!m.empty() && (m.back() == L'\n' || m.back() == L'\r')) m.pop_back();
    Log(L"[streamline] %s", m.c_str());
}

bool Streamline::Fail(const std::wstring& why) {
    m_status = why;
    Log(L"DLSS unavailable: %s", why.c_str());
    return false;
}

bool Streamline::Init(const fs::path& dir, ID3D11Device* device) {
    fs::path interposer = dir / L"sl.interposer.dll";
    std::error_code ec;
    if (!fs::exists(interposer, ec)) return Fail(L"NVIDIA Streamline files not found next to ShaderLens");

    // Only load NVIDIA's own, untampered module.
    if (!sl::security::verifyEmbeddedSignature(interposer.c_str()))
        return Fail(L"sl.interposer.dll is not signed by NVIDIA; refusing to load it");

    m_module = LoadLibraryW(interposer.c_str());
    if (!m_module) return Fail(L"could not load sl.interposer.dll");

    auto get = [&](const char* name) { return GetProcAddress(m_module, name); };
    auto init = reinterpret_cast<PFun_slInit*>(get("slInit"));
    auto setDevice = reinterpret_cast<PFun_slSetD3DDevice*>(get("slSetD3DDevice"));
    auto isSupported = reinterpret_cast<PFun_slIsFeatureSupported*>(get("slIsFeatureSupported"));
    auto upgrade = reinterpret_cast<PFun_slUpgradeInterface*>(get("slUpgradeInterface"));
    auto getFeatureFunction = reinterpret_cast<PFun_slGetFeatureFunction*>(get("slGetFeatureFunction"));
    m_shutdown = reinterpret_cast<PFun_slShutdown*>(get("slShutdown"));
    setTagForFrame = reinterpret_cast<PFun_slSetTagForFrame*>(get("slSetTagForFrame"));
    setConstants = reinterpret_cast<PFun_slSetConstants*>(get("slSetConstants"));
    evaluateFeature = reinterpret_cast<PFun_slEvaluateFeature*>(get("slEvaluateFeature"));
    getNewFrameToken = reinterpret_cast<PFun_slGetNewFrameToken*>(get("slGetNewFrameToken"));
    freeResources = reinterpret_cast<PFun_slFreeResources*>(get("slFreeResources"));
    if (!init || !setDevice || !isSupported || !upgrade || !getFeatureFunction || !m_shutdown || !setTagForFrame ||
        !setConstants || !evaluateFeature || !getNewFrameToken || !freeResources)
        return Fail(L"sl.interposer.dll is missing expected functions (wrong version?)");

    std::wstring pluginDir = dir.wstring();
    const wchar_t* paths[] = {pluginDir.c_str()};
    sl::Feature features[] = {sl::kFeatureDLSS};
    sl::Preferences pref{};
    pref.showConsole = false;
    pref.logLevel = sl::LogLevel::eDefault;
    pref.pathsToPlugins = paths;
    pref.numPathsToPlugins = 1;
    pref.pathToLogsAndData = nullptr; // messages go to ShaderLens.log via the callback
    pref.logMessageCallback = SlLog;
    // Manual hooking: Streamline doesn't intercept DirectX globally. No over-the-air downloads.
    // Frame-based tagging: we tag DLSS inputs per frame with slSetTagForFrame.
    pref.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseManualHooking |
                 sl::PreferenceFlags::eUseFrameBasedResourceTagging;
    pref.featuresToLoad = features;
    pref.numFeaturesToLoad = 1;
    pref.engine = sl::EngineType::eCustom;
    pref.engineVersion = "1.0";
    pref.projectId = "5d0c3a8e-7f21-4b9a-a6c4-2e9f1b7d3c50"; // ShaderLens
    pref.renderAPI = sl::RenderAPI::eD3D11;

    sl::Result r = init(pref, sl::kSDKVersion);
    if (r != sl::Result::eOk) return Fail(L"Streamline failed to start (code " + std::to_wstring((int)r) + L")");
    m_initialized = true;

    if ((r = setDevice(device)) != sl::Result::eOk)
        return Fail(L"Streamline rejected the D3D11 device (code " + std::to_wstring((int)r) + L")");

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    DXGI_ADAPTER_DESC desc{};
    device->QueryInterface(IID_PPV_ARGS(&dxgiDevice));
    dxgiDevice->GetAdapter(&adapter);
    adapter->GetDesc(&desc);
    adapter->GetParent(IID_PPV_ARGS(&factory));
    sl::AdapterInfo info{};
    info.deviceLUID = reinterpret_cast<uint8_t*>(&desc.AdapterLuid);
    info.deviceLUIDSizeInBytes = sizeof(LUID);
    if ((r = isSupported(sl::kFeatureDLSS, info)) != sl::Result::eOk) {
        const wchar_t* why = r == sl::Result::eErrorDriverOutOfDate ? L"the NVIDIA driver is too old"
                           : r == sl::Result::eErrorNoSupportedAdapterFound ? L"this GPU doesn't support DLSS (needs GeForce RTX)"
                           : r == sl::Result::eErrorOSOutOfDate ? L"Windows is too old"
                           : L"DLSS is not supported on this system";
        return Fail(std::wstring(why) + L" (code " + std::to_wstring((int)r) + L")");
    }

    void* fn = nullptr;
    if (getFeatureFunction(sl::kFeatureDLSS, "slDLSSSetOptions", fn) != sl::Result::eOk || !fn)
        return Fail(L"DLSS plugin did not load (sl.dlss.dll / nvngx_dlss.dll missing?)");
    dlssSetOptions = reinterpret_cast<PFun_slDLSSSetOptions*>(fn);

    // The overlay swap chain is created through this proxy so Streamline sees each present.
    IDXGIFactory2* proxy = factory.Get();
    proxy->AddRef();
    if ((r = upgrade(reinterpret_cast<void**>(&proxy))) != sl::Result::eOk) {
        proxy->Release();
        return Fail(L"Streamline could not wrap the DXGI factory (code " + std::to_wstring((int)r) + L")");
    }
    m_proxyFactory = proxy;

    m_dlssReady = true;
    m_status = std::wstring(L"ready on ") + desc.Description;
    Log(L"DLSS %s", m_status.c_str());
    return true;
}

void Streamline::Shutdown() {
    if (m_initialized && m_shutdown) m_shutdown();
    m_initialized = false;
    m_dlssReady = false;
    m_proxyFactory = nullptr; // owned by Streamline; released with it
    // The module stays loaded until exit: unloading it under live D3D objects is not safe.
}

} // namespace lens
