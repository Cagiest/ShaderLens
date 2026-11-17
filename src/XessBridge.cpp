#include "XessBridge.h"
#include "Log.h"
#include "Util.h"
#include <xess/xess.h>
#include <filesystem>

namespace fs = std::filesystem;

namespace lens {

namespace {

D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
}

std::wstring Hex(HRESULT hr) {
    wchar_t b[16];
    swprintf(b, 16, L"%08X", (unsigned)hr);
    return b;
}

void XessLog(const char* msg, xess_logging_level_t level) {
    if (level < XESS_LOGGING_LEVEL_WARNING) return; // keep the log readable
    std::wstring m = FromUtf8(msg ? msg : "");
    while (!m.empty() && (m.back() == L'\n' || m.back() == L'\r')) m.pop_back();
    Log(L"[xess] %s", m.c_str());
}

const char* XessResultName(xess_result_t r) {
    switch (r) {
    case XESS_RESULT_SUCCESS: return "success";
    case XESS_RESULT_ERROR_UNSUPPORTED_DEVICE: return "unsupported device (needs an SM 6.4 GPU)";
    case XESS_RESULT_ERROR_UNSUPPORTED_DRIVER: return "unsupported / outdated driver";
    case XESS_RESULT_ERROR_UNINITIALIZED: return "uninitialized";
    case XESS_RESULT_ERROR_INVALID_ARGUMENT: return "invalid argument";
    case XESS_RESULT_ERROR_DEVICE_OUT_OF_MEMORY: return "out of GPU memory";
    case XESS_RESULT_ERROR_DEVICE: return "device error";
    case XESS_RESULT_ERROR_NOT_IMPLEMENTED: return "not implemented";
    case XESS_RESULT_ERROR_INVALID_CONTEXT: return "invalid context";
    case XESS_RESULT_ERROR_OPERATION_IN_PROGRESS: return "operation in progress";
    case XESS_RESULT_ERROR_UNSUPPORTED: return "unsupported in this configuration";
    case XESS_RESULT_ERROR_CANT_LOAD_LIBRARY: return "cannot load libxess.dll";
    case XESS_RESULT_ERROR_WRONG_CALL_ORDER: return "wrong call order";
    default: return "unknown error";
    }
}

} // namespace

bool XessBridge::Fail(const std::wstring& why) {
    m_error = why;
    m_status = L"XeSS unavailable: " + why;
    Log(L"%s", m_status.c_str());
    return false;
}

bool XessBridge::Init(ID3D11Device* device) {
    // libxess.dll is delay-loaded, so ShaderLens starts without it (the single-file build ships
    // without it). Load our copy by full path first; the delay-load stubs then bind to it. No xess*
    // function may be called unless this succeeded.
    if (!GetModuleHandleW(L"libxess.dll")) {
        std::error_code ec;
        fs::path dll = ExeDir() / L"libxess.dll";
        if (!fs::exists(dll, ec)) return Fail(L"libxess.dll is not next to ShaderLens.exe");
        if (!LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH))
            return Fail(L"libxess.dll could not be loaded (error " + std::to_wstring(GetLastError()) + L")");
    }

    xess_version_t ver{};
    xessGetVersion(&ver);
    Log(L"XeSS SDK %u.%u.%u", ver.major, ver.minor, ver.patch);

    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&m_dev11))))
        return Fail(L"this build of Windows is missing the Direct3D 11.4 interfaces needed for shared fences");
    ComPtr<ID3D11DeviceContext> ctx;
    device->GetImmediateContext(&ctx);
    if (FAILED(ctx.As(&m_ctx11)))
        return Fail(L"could not get an ID3D11DeviceContext4");

    // Create a private D3D12 device on the same adapter as the app's D3D11 device.
    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgiDev))) || FAILED(dxgiDev->GetAdapter(&adapter)))
        return Fail(L"could not find the DXGI adapter for the D3D11 device");
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_dev12))))
        return Fail(L"D3D12CreateDevice failed (XeSS needs a Direct3D 12 capable GPU)");

    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(m_dev12->CreateCommandQueue(&qd, IID_PPV_ARGS(&m_queue))) ||
        FAILED(m_dev12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_alloc))) ||
        FAILED(m_dev12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_alloc.Get(), nullptr,
                                          IID_PPV_ARGS(&m_list))))
        return Fail(L"could not create the D3D12 command queue/list");
    m_list->Close();

    // One fence, created on D3D12 as shared and opened on D3D11.
    if (FAILED(m_dev12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&m_fence12))))
        return Fail(L"could not create the shared fence");
    HANDLE fh = nullptr;
    if (FAILED(m_dev12->CreateSharedHandle(m_fence12.Get(), nullptr, GENERIC_ALL, nullptr, &fh)) || !fh)
        return Fail(L"could not share the fence");
    HRESULT hr = m_dev11->OpenSharedFence(fh, IID_PPV_ARGS(&m_fence11));
    CloseHandle(fh);
    if (FAILED(hr))
        return Fail(L"could not open the shared fence on the D3D11 device");

    m_idleEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!m_idleEvent)
        return Fail(L"could not create a wait event");

    m_ready = true;
    m_status = L"ready (D3D12 bridge)";
    Log(L"XeSS D3D12 bridge ready");
    return true;
}

void XessBridge::WaitForGpu() {
    if (!m_queue || !m_fence12) return;
    UINT64 v = ++m_fenceVal;
    if (FAILED(m_queue->Signal(m_fence12.Get(), v))) return;
    if (m_fence12->GetCompletedValue() < v) {
        m_fence12->SetEventOnCompletion(v, m_idleEvent);
        WaitForSingleObject(m_idleEvent, 2000);
    }
}

bool XessBridge::CreateShared(Shared& s, UINT w, UINT h, DXGI_FORMAT fmt, bool uav) {
    s = {};
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = fmt;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rd.Flags = uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    HRESULT hr = m_dev12->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_SHARED, &rd,
                                                  D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&s.res12));
    if (FAILED(hr))
        return Fail(L"CreateCommittedResource failed (0x" + Hex(hr) + L")");

    HANDLE h12 = nullptr;
    hr = m_dev12->CreateSharedHandle(s.res12.Get(), nullptr, GENERIC_ALL, nullptr, &h12);
    if (FAILED(hr) || !h12)
        return Fail(L"CreateSharedHandle failed (0x" + Hex(hr) + L")");
    hr = m_dev11->OpenSharedResource1(h12, IID_PPV_ARGS(&s.tex));
    CloseHandle(h12);
    if (FAILED(hr))
        return Fail(L"OpenSharedResource1 failed (0x" + Hex(hr) + L") for " + std::to_wstring(w) + L"x" +
                    std::to_wstring(h) + L" fmt " + std::to_wstring((int)fmt));

    m_dev11->CreateShaderResourceView(s.tex.Get(), nullptr, &s.srv);
    if (!uav)
        m_dev11->CreateRenderTargetView(s.tex.Get(), nullptr, &s.rtv);
    Log(L"[xess] shared tex ok: %ux%u fmt %d uav=%d", w, h, (int)fmt, uav ? 1 : 0);
    return true;
}

void XessBridge::DestroyTextures() {
    m_color = m_mv = m_depth = m_output = {};
    m_outputUav.Reset();
}

bool XessBridge::Configure(UINT outW, UINT outH, int quality, UINT& inW, UINT& inH) {
    if (!m_ready || m_execFailed) return false;
    if (m_xess && m_outW == outW && m_outH == outH && m_quality == quality) {
        inW = m_inW;
        inH = m_inH;
        return true;
    }

    WaitForGpu(); // nothing may be reading the old context / textures while we tear them down
    if (m_xess) {
        xessDestroyContext(m_xess);
        m_xess = nullptr;
    }
    DestroyTextures();

    xess_result_t r = xessD3D12CreateContext(m_dev12.Get(), &m_xess);
    if (r != XESS_RESULT_SUCCESS)
        return Fail(L"xessD3D12CreateContext: " + FromUtf8(XessResultName(r)));
    xessSetLoggingCallback(m_xess, XESS_LOGGING_LEVEL_WARNING, XessLog);
    if (xessIsOptimalDriver(m_xess) == XESS_RESULT_WARNING_OLD_DRIVER)
        Log(L"[xess] graphics driver is older than XeSS prefers; quality or performance may be reduced");

    xess_2d_t out{outW, outH};
    xess_d3d12_init_params_t p{};
    p.outputResolution = out;
    p.qualitySetting = static_cast<xess_quality_settings_t>(quality);
    // Low-resolution motion vectors (so depth is required, which we supply as a flat plane) and an
    // SDR, non-tonemapped input, which is what a captured desktop/game frame is.
    p.initFlags = XESS_INIT_FLAG_LDR_INPUT_COLOR;
    r = xessD3D12Init(m_xess, &p);
    if (r != XESS_RESULT_SUCCESS)
        return Fail(L"xessD3D12Init: " + FromUtf8(XessResultName(r)));

    xess_2d_t in{};
    r = xessGetInputResolution(m_xess, &out, p.qualitySetting, &in);
    if (r != XESS_RESULT_SUCCESS || in.x == 0 || in.y == 0)
        return Fail(L"xessGetInputResolution: " + FromUtf8(XessResultName(r)));

    // Cross-API (D3D11<->D3D12) shared textures only support a subset of DXGI formats; single- and
    // dual-channel float formats (R16G16_FLOAT, R32_FLOAT) are not in it, so motion vectors and the
    // depth stand-in use the shareable RGBA16F format. XeSS reads velocity.xy and depth.x anyway.
    bool a = CreateShared(m_color, in.x, in.y, DXGI_FORMAT_R8G8B8A8_UNORM, false);
    bool b = CreateShared(m_mv, in.x, in.y, DXGI_FORMAT_R16G16B16A16_FLOAT, false);
    bool c = CreateShared(m_depth, in.x, in.y, DXGI_FORMAT_R16G16B16A16_FLOAT, false);
    bool d = CreateShared(m_output, outW, outH, DXGI_FORMAT_R8G8B8A8_UNORM, false);
    if (!(a && b && c && d))
        return false;

    // XeSS's output must be a UAV, which a shared texture can't be, so XeSS writes this private
    // D3D12 texture and Execute copies it into the shared m_output.
    D3D12_HEAP_PROPERTIES hpUav{};
    hpUav.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rdUav{};
    rdUav.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rdUav.Width = outW;
    rdUav.Height = outH;
    rdUav.DepthOrArraySize = 1;
    rdUav.MipLevels = 1;
    rdUav.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rdUav.SampleDesc.Count = 1;
    rdUav.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rdUav.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    HRESULT hr = m_dev12->CreateCommittedResource(&hpUav, D3D12_HEAP_FLAG_NONE, &rdUav, D3D12_RESOURCE_STATE_COMMON,
                                                  nullptr, IID_PPV_ARGS(&m_outputUav));
    if (FAILED(hr))
        return Fail(L"could not create the XeSS output texture (0x" + Hex(hr) + L")");

    // No real depth exists in a captured frame: a flat plane, so XeSS leans on the motion vectors.
    const float half[4] = {0.5f, 0.5f, 0.5f, 0.5f};
    m_ctx11->ClearRenderTargetView(m_depth.rtv.Get(), half);

    m_outW = outW;
    m_outH = outH;
    m_quality = quality;
    m_inW = in.x;
    m_inH = in.y;
    inW = in.x;
    inH = in.y;
    m_status = L"running (D3D12 bridge)";
    return true;
}

ID3D11ShaderResourceView* XessBridge::Execute(bool reset) {
    if (!m_ready || m_execFailed || !m_xess) return nullptr;

    // Order: the guide draws were just recorded on the immediate context. Signal the shared fence
    // after them, have the D3D12 queue wait for it, run XeSS, then block the CPU until XeSS is done
    // so the output texture is safe for D3D11 to sample this same frame.
    UINT64 v1 = ++m_fenceVal;
    m_ctx11->Signal(m_fence11.Get(), v1);
    m_ctx11->Flush(); // make sure the guide draws + signal reach the GPU, or the D3D12 wait deadlocks
    m_queue->Wait(m_fence12.Get(), v1);

    m_alloc->Reset();
    m_list->Reset(m_alloc.Get(), nullptr);

    // Inputs (shared, written by D3D11) -> readable by XeSS; private UAV output -> writable.
    D3D12_RESOURCE_BARRIER pre[4] = {
        Transition(m_color.res12.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        Transition(m_mv.res12.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        Transition(m_depth.res12.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        Transition(m_outputUav.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
    };
    m_list->ResourceBarrier(4, pre);

    xess_d3d12_execute_params_t ep{};
    ep.pColorTexture = m_color.res12.Get();
    ep.pVelocityTexture = m_mv.res12.Get();
    ep.pDepthTexture = m_depth.res12.Get();
    ep.pOutputTexture = m_outputUav.Get();
    ep.jitterOffsetX = 0.0f; // our input isn't jittered (it's a finished frame)
    ep.jitterOffsetY = 0.0f;
    ep.exposureScale = 1.0f;
    ep.resetHistory = reset ? 1u : 0u;
    ep.inputWidth = m_inW;
    ep.inputHeight = m_inH;
    xess_result_t r = xessD3D12Execute(m_xess, m_list.Get(), &ep);

    if (r != XESS_RESULT_SUCCESS) {
        m_list->Close(); // nothing submitted; resources stay in COMMON
        m_execFailed = true;
        Fail(L"xessD3D12Execute: " + FromUtf8(XessResultName(r)));
        return nullptr;
    }

    // Copy the private output into the shared texture, then return everything to COMMON for D3D11.
    D3D12_RESOURCE_BARRIER toCopy[2] = {
        Transition(m_outputUav.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE),
        Transition(m_output.res12.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST),
    };
    m_list->ResourceBarrier(2, toCopy);
    m_list->CopyResource(m_output.res12.Get(), m_outputUav.Get());
    D3D12_RESOURCE_BARRIER post[5] = {
        Transition(m_color.res12.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
        Transition(m_mv.res12.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
        Transition(m_depth.res12.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
        Transition(m_outputUav.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON),
        Transition(m_output.res12.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON),
    };
    m_list->ResourceBarrier(5, post);
    m_list->Close();

    ID3D12CommandList* lists[] = {m_list.Get()};
    m_queue->ExecuteCommandLists(1, lists);

    UINT64 v2 = ++m_fenceVal;
    m_queue->Signal(m_fence12.Get(), v2);
    if (m_fence12->GetCompletedValue() < v2) {
        m_fence12->SetEventOnCompletion(v2, m_idleEvent);
        WaitForSingleObject(m_idleEvent, 2000);
    }
    return m_output.srv.Get();
}

void XessBridge::Shutdown() {
    if (m_ready)
        WaitForGpu();
    if (m_xess) {
        xessDestroyContext(m_xess);
        m_xess = nullptr;
    }
    DestroyTextures();
    if (m_idleEvent) {
        CloseHandle(m_idleEvent);
        m_idleEvent = nullptr;
    }
    m_ready = false;
}

} // namespace lens
