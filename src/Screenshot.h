#pragma once
#include <d3d11.h>
#include <string>

namespace lens {

// Saves a BGRA8 texture (e.g. the overlay back buffer, before Present) as a PNG.
bool SaveTexturePng(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, const std::wstring& path);

} // namespace lens
