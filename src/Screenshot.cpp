#include "Screenshot.h"
#include "Log.h"
#include <wincodec.h>
#include <wrl/client.h>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace lens {

bool SaveTexturePng(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, const std::wstring& path) {
    D3D11_TEXTURE2D_DESC d;
    tex->GetDesc(&d);
    if (d.Format != DXGI_FORMAT_B8G8R8A8_UNORM) { Log(L"Screenshot: unsupported format %d", d.Format); return false; }

    D3D11_TEXTURE2D_DESC sd = d;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&sd, nullptr, &staging))) return false;
    ctx->CopyResource(staging.Get(), tex);

    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    std::vector<BYTE> pixels((size_t)d.Width * d.Height * 4);
    for (UINT y = 0; y < d.Height; ++y) {
        memcpy(&pixels[(size_t)y * d.Width * 4], (BYTE*)m.pData + (size_t)y * m.RowPitch, (size_t)d.Width * 4);
        for (UINT x = 0; x < d.Width; ++x) pixels[((size_t)y * d.Width + x) * 4 + 3] = 255;
    }
    ctx->Unmap(staging.Get(), 0);

    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (SUCCEEDED(hr)) hr = wic->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (SUCCEEDED(hr)) hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(&frame, nullptr);
    if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
    if (SUCCEEDED(hr)) hr = frame->SetSize(d.Width, d.Height);
    if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&fmt);
    if (SUCCEEDED(hr)) hr = frame->WritePixels(d.Height, d.Width * 4, (UINT)pixels.size(), pixels.data());
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = encoder->Commit();
    if (FAILED(hr)) { Log(L"Screenshot failed: 0x%08X", (unsigned)hr); return false; }
    Log(L"Saved screenshot %s", path.c_str());
    return true;
}

} // namespace lens
