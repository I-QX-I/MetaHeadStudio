#pragma once

#include <array>
#include <cstdint>
#include <d3d11.h>
#include <wrl/client.h>

namespace metahead {

inline constexpr DXGI_FORMAT kFaceDetailFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;

inline bool ensureFaceDetailTexture(ID3D11Device* device,
    Microsoft::WRL::ComPtr<ID3D11Texture2D>& texture,
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& view)
{
    if (texture && view) return true;
    if (!device) return false;
    // Exact binary16 values 0.25, 0.25, 0.25, 1.0. UNORM8 has no exact quarter.
    constexpr std::array<std::uint16_t, 4> pixel{0x3400, 0x3400, 0x3400, 0x3c00};
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = kFaceDetailFormat;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data{pixel.data(), sizeof(pixel), sizeof(pixel)};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> nextTexture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> nextView;
    if (FAILED(device->CreateTexture2D(&desc, &data, nextTexture.GetAddressOf())) ||
        FAILED(device->CreateShaderResourceView(nextTexture.Get(), nullptr, nextView.GetAddressOf()))) return false;
    texture.Swap(nextTexture);
    view.Swap(nextView);
    return true;
}

}  // namespace metahead
