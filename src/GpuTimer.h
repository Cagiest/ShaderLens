#pragma once
#include <d3d11.h>
#include <wrl/client.h>

namespace lens {

// Measures GPU time of a block of work with timestamp queries, without stalling:
// results are read a few frames later from a small ring of query sets.
class GpuTimer {
public:
    void Begin(ID3D11Device* device, ID3D11DeviceContext* ctx) {
        Collect(ctx);
        Slot& s = m_slots[m_index];
        if (s.pending) { m_active = false; return; } // GPU is far behind; skip this frame
        if (!s.disjoint) {
            D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
            device->CreateQuery(&d, &s.disjoint);
            d.Query = D3D11_QUERY_TIMESTAMP;
            device->CreateQuery(&d, &s.start);
            device->CreateQuery(&d, &s.end);
        }
        ctx->Begin(s.disjoint.Get());
        ctx->End(s.start.Get());
        m_active = true;
    }

    void End(ID3D11DeviceContext* ctx) {
        if (!m_active) return;
        Slot& s = m_slots[m_index];
        ctx->End(s.end.Get());
        ctx->End(s.disjoint.Get());
        s.pending = true;
        m_index = (m_index + 1) % kSlots;
        m_active = false;
    }

    float Milliseconds() const { return m_ms; }

private:
    static constexpr int kSlots = 4;
    struct Slot {
        Microsoft::WRL::ComPtr<ID3D11Query> disjoint, start, end;
        bool pending = false;
    };

    void Collect(ID3D11DeviceContext* ctx) {
        for (auto& s : m_slots) {
            if (!s.pending) continue;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
            UINT64 t0, t1;
            if (ctx->GetData(s.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            if (ctx->GetData(s.start.Get(), &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            if (ctx->GetData(s.end.Get(), &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            s.pending = false;
            if (dj.Disjoint || !dj.Frequency || t1 < t0) continue;
            float ms = (float)((double)(t1 - t0) * 1000.0 / (double)dj.Frequency);
            m_ms = m_ms == 0 ? ms : m_ms * 0.9f + ms * 0.1f; // smooth for display
        }
    }

    Slot m_slots[kSlots];
    int m_index = 0;
    bool m_active = false;
    float m_ms = 0;
};

} // namespace lens
