// ONNX Runtime is delay-loaded, so its C++ API must not touch the DLL during static initialization.
#define ORT_API_MANUAL_INIT
#include "NeuralFill.h"
#include "Log.h"
#include "UiRemover.h"
#include "Util.h"
#include <dml_provider_factory.h>
#include <onnxruntime_cxx_api.h>
#include <dxgi1_2.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <stdexcept>

namespace fs = std::filesystem;

namespace lens {

namespace {

constexpr int kTile = 384;    // largest tile side; MI-GAN works at 512 internally
constexpr int kOverlap = 32;
constexpr int kMargin = 24;   // context pixels around each UI box

// DirectML numbers adapters in DXGI enumeration order; find the one ShaderLens renders on.
int AdapterIndex(LUID luid) {
    ComPtr<IDXGIFactory1> f;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return 0;
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i, a.Reset()) {
        DXGI_ADAPTER_DESC1 d;
        a->GetDesc1(&d);
        if (d.AdapterLuid.LowPart == luid.LowPart && d.AdapterLuid.HighPart == luid.HighPart) return (int)i;
    }
    return 0;
}

// Positive half floats order like their bit patterns; 0x3666 is 0.4, the "solid UI" threshold.
inline bool SolidHalf(uint16_t bits) { return bits < 0x8000 && bits > 0x3666; }

std::vector<int> TileStarts(int len) {
    std::vector<int> s;
    if (len <= kTile) {
        s.push_back(0);
        return s;
    }
    for (int p = 0;; p += kTile - kOverlap) {
        if (p + kTile >= len) {
            s.push_back(len - kTile);
            break;
        }
        s.push_back(p);
    }
    return s;
}

} // namespace

NeuralFill::~NeuralFill() { Stop(); }

void NeuralFill::Start(ID3D11Device* device) {
    m_device = device;
    ComPtr<IDXGIDevice> dd;
    ComPtr<IDXGIAdapter> ad;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dd))) && SUCCEEDED(dd->GetAdapter(&ad))) {
        DXGI_ADAPTER_DESC desc{};
        ad->GetDesc(&desc);
        m_luid = desc.AdapterLuid;
        m_adapterName = desc.Description;
    }
    m_dir = ExeDir();
    m_model = m_dir / L"models" / L"migan_pipeline_v2.onnx";
    std::error_code ec;
    if (!fs::exists(m_dir / L"onnxruntime.dll", ec) || !fs::exists(m_dir / L"DirectML.dll", ec) || !fs::exists(m_model, ec)) {
        m_error = "AI files (onnxruntime.dll, DirectML.dll, models\\migan_pipeline_v2.onnx) not found next to ShaderLens";
        m_state = State::Failed;
        Log(L"AI fill unavailable: %s", FromUtf8(m_error).c_str());
        return;
    }
    m_state = State::Loading;
    m_thread = std::thread([this] { Worker(); });
}

void NeuralFill::Stop() {
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_stop = true;
    }
    m_cv.notify_all();
    if (m_thread.joinable()) m_thread.join();
}

void NeuralFill::Worker() {
    std::unique_ptr<Ort::Env> env;
    std::unique_ptr<Ort::Session> session;
    try {
        // Our own copies, by full path: Windows ships older onnxruntime.dll / DirectML.dll in System32.
        if (!LoadLibraryW((m_dir / L"DirectML.dll").c_str())) throw std::runtime_error("could not load DirectML.dll");
        if (!LoadLibraryW((m_dir / L"onnxruntime.dll").c_str())) throw std::runtime_error("could not load onnxruntime.dll");
        Ort::InitApi();
        env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "ShaderLens");
        Ort::SessionOptions so;
        so.DisableMemPattern(); // required by the DirectML provider
        so.SetExecutionMode(ORT_SEQUENTIAL);
        so.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        Ort::ThrowOnError(OrtSessionOptionsAppendExecutionProvider_DML(so, AdapterIndex(m_luid)));
        session = std::make_unique<Ort::Session>(*env, m_model.c_str(), so);
    } catch (const std::exception& e) {
        m_error = e.what();
        m_state = State::Failed;
        Log(L"AI fill unavailable: %s", FromUtf8(m_error).c_str());
        return;
    }
    m_state = State::Ready;
    Log(L"AI fill ready: MI-GAN on %s (DirectML)", m_adapterName.c_str());

    Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const char* inNames[] = {"image", "mask"};
    const char* outNames[] = {"result"};

    for (;;) {
        std::vector<Tile> job;
        {
            std::unique_lock<std::mutex> lk(m_mutex);
            m_cv.wait(lk, [&] { return m_stop || m_jobReady; });
            if (m_stop) break;
            job.swap(m_job);
            m_jobReady = false;
        }
        auto t0 = std::chrono::steady_clock::now();
        try {
            for (Tile& t : job) {
                int64_t ish[4] = {1, 3, t.h, t.w};
                int64_t msh[4] = {1, 1, t.h, t.w};
                std::vector<Ort::Value> in;
                in.push_back(Ort::Value::CreateTensor<uint8_t>(mem, t.image.data(), t.image.size(), ish, 4));
                in.push_back(Ort::Value::CreateTensor<uint8_t>(mem, t.mask.data(), t.mask.size(), msh, 4));
                auto out = session->Run(Ort::RunOptions{nullptr}, inNames, in.data(), 2, outNames, 1);
                auto shape = out[0].GetTensorTypeAndShapeInfo().GetShape();
                if (shape.size() != 4 || shape[1] != 3 || shape[2] != t.h || shape[3] != t.w)
                    throw std::runtime_error("unexpected MI-GAN output shape");
                const uint8_t* r = out[0].GetTensorData<uint8_t>();
                size_t plane = (size_t)t.w * t.h;
                // Debug: SHADERLENS_AI_DUMP=<folder> writes the first tile's input/mask/output.
                static bool dumped = false;
                wchar_t dumpDir[MAX_PATH];
                if (!dumped && GetEnvironmentVariableW(L"SHADERLENS_AI_DUMP", dumpDir, MAX_PATH)) {
                    dumped = true;
                    auto write = [&](const wchar_t* name, const uint8_t* data, size_t n) {
                        wchar_t path[MAX_PATH];
                        swprintf_s(path, L"%s\\%s_%dx%d.raw", dumpDir, name, t.w, t.h);
                        FILE* f = nullptr;
                        if (_wfopen_s(&f, path, L"wb") == 0 && f) { fwrite(data, 1, n, f); fclose(f); }
                    };
                    write(L"in_planar_rgb", t.image.data(), t.image.size());
                    write(L"mask", t.mask.data(), t.mask.size());
                    write(L"out_planar_rgb", r, plane * 3);
                }
                t.rgba.resize(plane * 4);
                for (size_t p = 0; p < plane; ++p) {
                    t.rgba[p * 4 + 0] = r[p];
                    t.rgba[p * 4 + 1] = r[plane + p];
                    t.rgba[p * 4 + 2] = r[2 * plane + p];
                    t.rgba[p * 4 + 3] = t.mask[p] ? 255 : 128; // real pixel / invented by the AI
                }
                std::vector<uint8_t>().swap(t.image);
                std::vector<uint8_t>().swap(t.mask);
            }
        } catch (const std::exception& e) {
            m_error = e.what();
            m_state = State::Failed;
            Log(L"AI fill stopped: %s", FromUtf8(m_error).c_str());
            std::lock_guard<std::mutex> lk(m_mutex);
            m_results.clear();
            m_resultsReady = true;
            break;
        }
        m_lastMs = (float)std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        static int logged = 0;
        if (logged < 3) {
            ++logged;
            Log(L"AI fill: %zu tile%s in %.1f ms", job.size(), job.size() == 1 ? L"" : L"s", (double)m_lastMs.load());
        }
        std::lock_guard<std::mutex> lk(m_mutex);
        m_results.swap(job);
        m_resultsReady = true;
    }
    session.reset();
    env.reset();
}

bool NeuralFill::EnsureOutput(UINT w, UINT h) {
    if (m_out && m_outW == w && m_outH == h) return true;
    m_out.Reset();
    m_outSrv.Reset();
    m_outRtv.Reset();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_out))) return false;
    m_device->CreateShaderResourceView(m_out.Get(), nullptr, &m_outSrv);
    m_device->CreateRenderTargetView(m_out.Get(), nullptr, &m_outRtv);
    m_outW = w;
    m_outH = h;
    m_boxSig.clear(); // regions are in pixels: rebuild them
    ComPtr<ID3D11DeviceContext> ctx;
    m_device->GetImmediateContext(&ctx);
    ClearOutput(ctx.Get());
    return true;
}

void NeuralFill::ClearOutput(ID3D11DeviceContext* ctx) {
    const float zero[4] = {};
    if (m_outRtv) ctx->ClearRenderTargetView(m_outRtv.Get(), zero);
    m_haveOutput = false;
}

void NeuralFill::BuildTiles(const Region& r, const uint8_t* color, UINT colorPitch, const uint8_t* mask, UINT maskPitch,
                            std::vector<Tile>& out) {
    int rw = (int)(r.box.right - r.box.left), rh = (int)(r.box.bottom - r.box.top);
    for (int ty : TileStarts(rh))
        for (int tx : TileStarts(rw)) {
            int tw = std::min(kTile, rw), th = std::min(kTile, rh);
            int solid = 0;
            for (int y = 0; y < th; ++y) {
                const uint16_t* m = reinterpret_cast<const uint16_t*>(mask + (size_t)(ty + y) * maskPitch) + tx;
                for (int x = 0; x < tw; ++x) solid += SolidHalf(m[x]);
            }
            if (!solid) continue; // nothing to inpaint here

            Tile t;
            t.gen = m_gen;
            t.x = (int)r.box.left + tx;
            t.y = (int)r.box.top + ty;
            t.w = tw;
            t.h = th;
            size_t plane = (size_t)tw * th;
            t.image.resize(plane * 3);
            t.mask.resize(plane);
            for (int y = 0; y < th; ++y) {
                const uint8_t* c = color + (size_t)(ty + y) * colorPitch + (size_t)tx * 4;
                const uint16_t* m = reinterpret_cast<const uint16_t*>(mask + (size_t)(ty + y) * maskPitch) + tx;
                for (int x = 0; x < tw; ++x) {
                    size_t p = (size_t)y * tw + x;
                    t.image[p] = c[x * 4 + 0];
                    t.image[plane + p] = c[x * 4 + 1];
                    t.image[2 * plane + p] = c[x * 4 + 2];
                    t.mask[p] = SolidHalf(m[x]) ? 0 : 255; // MI-GAN: 255 = keep, 0 = fill
                }
            }
            out.push_back(std::move(t));
        }
}

void NeuralFill::Update(ID3D11DeviceContext* ctx, UiRemover& ui, unsigned long long seq) {
    if (m_state != State::Ready || !enabled || !ui.Active() || !ui.ColorTex() || !ui.MaskTex()) return;
    UINT w = ui.Width(), h = ui.Height();
    if (!w || !h || !EnsureOutput(w, h)) return;

    // Box layout changed: new readback regions, forget old results.
    std::vector<float> sig;
    for (const UiBox& b : ui.Settings().boxes) sig.insert(sig.end(), {b.x, b.y, b.w, b.h, b.keepText ? 1.0f : 0.0f});
    if (sig != m_boxSig) {
        m_boxSig = sig;
        ++m_gen;
        m_regions.clear();
        m_readbackPending = false;
        ClearOutput(ctx);
        D3D11_TEXTURE2D_DESC sd{};
        sd.MipLevels = 1;
        sd.ArraySize = 1;
        sd.SampleDesc.Count = 1;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (const UiBox& b : ui.Settings().boxes) {
            if (b.keepText) continue; // its text stays: nothing to invent
            int x0 = std::max(0, (int)std::floor(b.x * w) - kMargin), y0 = std::max(0, (int)std::floor(b.y * h) - kMargin);
            int x1 = std::min((int)w, (int)std::ceil((b.x + b.w) * w) + kMargin);
            int y1 = std::min((int)h, (int)std::ceil((b.y + b.h) * h) + kMargin);
            if (x1 - x0 < 8 || y1 - y0 < 8) continue;
            Region r;
            r.box = {(UINT)x0, (UINT)y0, 0, (UINT)x1, (UINT)y1, 1};
            sd.Width = x1 - x0;
            sd.Height = y1 - y0;
            sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            if (FAILED(m_device->CreateTexture2D(&sd, nullptr, &r.color))) continue;
            sd.Format = DXGI_FORMAT_R16_FLOAT;
            if (FAILED(m_device->CreateTexture2D(&sd, nullptr, &r.mask))) continue;
            m_regions.push_back(std::move(r));
        }
    }

    // 1. Finished results -> output texture.
    std::vector<Tile> results;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_resultsReady) {
            results.swap(m_results);
            m_resultsReady = false;
            m_busy = false;
        }
    }
    for (const Tile& t : results) {
        if (t.gen != m_gen || t.rgba.empty()) continue;
        D3D11_BOX b{(UINT)t.x, (UINT)t.y, 0, (UINT)(t.x + t.w), (UINT)(t.y + t.h), 1};
        ctx->UpdateSubresource(m_out.Get(), 0, &b, t.rgba.data(), (UINT)t.w * 4, 0);
        m_haveOutput = true;
    }

    // 2. Read the boxes back (one frame later) and hand them to the worker.
    bool newFrame = seq != m_lastSeq;
    m_lastSeq = seq;
    if (m_readbackPending) {
        std::vector<Tile> tiles;
        for (Region& r : m_regions) {
            D3D11_MAPPED_SUBRESOURCE mc, mm;
            if (FAILED(ctx->Map(r.color.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mc))) return; // retry next frame
            if (FAILED(ctx->Map(r.mask.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mm))) {
                ctx->Unmap(r.color.Get(), 0);
                return;
            }
            // Skip regions whose content hasn't changed since the last inpaint (a still camera).
            UINT rw = r.box.right - r.box.left, rh = r.box.bottom - r.box.top;
            double sum = 0;
            for (UINT y = 0; y < rh; y += 3) {
                const uint8_t* c = static_cast<const uint8_t*>(mc.pData) + (size_t)y * mc.RowPitch;
                const uint16_t* m = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(mm.pData) + (size_t)y * mm.RowPitch);
                for (UINT x = 0; x < rw; x += 3) sum += c[x * 4] + c[x * 4 + 1] * 3 + c[x * 4 + 2] + (SolidHalf(m[x]) ? 97 : 0);
            }
            double perSample = sum / std::max(1.0, (double)((rw + 2) / 3) * ((rh + 2) / 3));
            bool unchanged = r.lastSum >= 0 && std::fabs(perSample - r.lastSum) < 0.25 && m_haveOutput;
            if (!unchanged) {
                size_t before = tiles.size();
                BuildTiles(r, static_cast<const uint8_t*>(mc.pData), mc.RowPitch, static_cast<const uint8_t*>(mm.pData),
                           mm.RowPitch, tiles);
                if (tiles.size() > before || r.lastSum < 0) r.lastSum = perSample;
            }
            ctx->Unmap(r.mask.Get(), 0);
            ctx->Unmap(r.color.Get(), 0);
        }
        m_readbackPending = false;
        if (!tiles.empty()) {
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                m_job = std::move(tiles);
                m_jobReady = true;
                m_busy = true;
            }
            m_cv.notify_one();
        }
    } else if (!m_busy && newFrame && !m_regions.empty()) {
        for (Region& r : m_regions) {
            ctx->CopySubresourceRegion(r.color.Get(), 0, 0, 0, 0, ui.ColorTex(), 0, &r.box);
            ctx->CopySubresourceRegion(r.mask.Get(), 0, 0, 0, 0, ui.MaskTex(), 0, &r.box);
        }
        m_readbackPending = true;
    }
}

std::string NeuralFill::Status() const {
    switch (m_state.load()) {
    case State::Off: return "AI fill off";
    case State::Loading: return "Loading the AI model...";
    case State::Failed: return "AI fill unavailable: " + m_error;
    case State::Ready: break;
    }
    if (!enabled) return "AI fill off (using the simple fill)";
    char buf[200];
    float ms = m_lastMs;
    if (ms > 0)
        snprintf(buf, sizeof buf, "AI fill (MI-GAN) on %s: %.0f ms per update", ToUtf8(m_adapterName).c_str(), ms);
    else
        snprintf(buf, sizeof buf, "AI fill (MI-GAN) ready on %s", ToUtf8(m_adapterName).c_str());
    return buf;
}

} // namespace lens
