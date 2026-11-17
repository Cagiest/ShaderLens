#pragma once
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace lens {

using Microsoft::WRL::ComPtr;
class UiRemover;

// AI fill for the solid parts of UI (text, outlines, icons) that Remove UI can't un-blend.
//
// Runs MI-GAN (Picsart AI Research, MIT) through ONNX Runtime + DirectML on a background thread.
// Each update reads back only the UI boxes (recovered image + solid-UI mask), cuts them into tiles
// of at most 384x384 that actually contain solid UI, inpaints those, and uploads the results into
// a frame-sized texture that Remove UI's composite blends in where the result is still fresh.
// Everything here is optional: if the DLLs or the model are missing, Remove UI keeps its
// non-AI fill.
class NeuralFill {
public:
    ~NeuralFill();

    // Starts loading ONNX Runtime, DirectML and the model on the worker thread (non-blocking).
    void Start(ID3D11Device* device);
    void Stop();

    // Per rendered frame, after UiRemover::Process: applies finished results and queues the next
    // inference when the worker is free.
    void Update(ID3D11DeviceContext* ctx, UiRemover& ui, unsigned long long seq);

    // Frame-sized RGBA8 (a = 255 where a result exists), or null.
    ID3D11ShaderResourceView* Output() const { return enabled && m_haveOutput ? m_outSrv.Get() : nullptr; }

    bool enabled = true;
    bool Ready() const { return m_state == State::Ready; }
    std::string Status() const;

private:
    enum class State { Off, Loading, Ready, Failed };
    struct Tile {
        int gen = 0;                          // box layout the tile belongs to
        int x = 0, y = 0, w = 0, h = 0;        // frame pixels
        std::vector<uint8_t> image;           // 3 x h x w (planar RGB) on the way in
        std::vector<uint8_t> mask;            // h x w, 255 = keep, 0 = fill
        std::vector<uint8_t> rgba;            // h x w x 4 on the way out
    };
    struct Region {
        D3D11_BOX box{};
        ComPtr<ID3D11Texture2D> color, mask;  // staging copies
        double lastSum = -1;                  // cheap fingerprint of the last inpainted content
    };

    void Worker();
    bool EnsureOutput(UINT w, UINT h);
    void ClearOutput(ID3D11DeviceContext* ctx);
    void BuildTiles(const Region& r, const uint8_t* color, UINT colorPitch, const uint8_t* mask, UINT maskPitch,
                    std::vector<Tile>& out);

    ComPtr<ID3D11Device> m_device;
    LUID m_luid{};
    std::wstring m_adapterName;
    std::filesystem::path m_dir, m_model;

    std::thread m_thread;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_stop = false;
    std::atomic<State> m_state{State::Off};
    std::string m_error;
    std::vector<Tile> m_job;       // handed to the worker
    bool m_jobReady = false;
    std::vector<Tile> m_results;   // handed back
    bool m_resultsReady = false;
    std::atomic<float> m_lastMs{0};
    bool m_busy = false;           // a job is with the worker

    std::vector<Region> m_regions;
    bool m_readbackPending = false;
    std::vector<float> m_boxSig;   // box rectangles of the regions, to notice edits
    int m_gen = 0;
    ComPtr<ID3D11Texture2D> m_out;
    ComPtr<ID3D11ShaderResourceView> m_outSrv;
    ComPtr<ID3D11RenderTargetView> m_outRtv;
    UINT m_outW = 0, m_outH = 0;
    bool m_haveOutput = false;
    unsigned long long m_lastSeq = ~0ull;
};

} // namespace lens
