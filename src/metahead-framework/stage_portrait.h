#pragma once
#include "framework_state.h"

namespace metahead_fw {
using Microsoft::WRL::ComPtr;
inline bool DecodeStagePixelToSrgbRgb(
    DXGI_FORMAT fmt,
    const std::uint8_t* rowPtr,
    int x,
    float& outR,
    float& outG,
    float& outB) noexcept
{
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: {
            const std::uint8_t* p = rowPtr + x * 4;
            outR = p[0] / 255.0f;
            outG = p[1] / 255.0f;
            outB = p[2] / 255.0f;
            return true;
        }
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: {
            const std::uint8_t* p = rowPtr + x * 4;
            outR = p[2] / 255.0f;
            outG = p[1] / 255.0f;
            outB = p[0] / 255.0f;
            return true;
        }
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: {
            std::uint32_t v = 0;
            std::memcpy(&v, rowPtr + x * 4, 4);
            outR = static_cast<float>((v >>  0u) & 0x3FFu) / 1023.0f;
            outG = static_cast<float>((v >> 10u) & 0x3FFu) / 1023.0f;
            outB = static_cast<float>((v >> 20u) & 0x3FFu) / 1023.0f;
            return true;
        }
        case DXGI_FORMAT_R11G11B10_FLOAT: {
            std::uint32_t v = 0;
            std::memcpy(&v, rowPtr + x * 4, 4);
            auto ufToLin = [](std::uint32_t rawBits, int mantBits) noexcept -> float {
                const std::uint32_t exp = (rawBits >> mantBits) & 0x1Fu;
                const std::uint32_t mant = rawBits & ((1u << mantBits) - 1u);
                if (exp == 0u) return (mant == 0u) ? 0.0f : std::ldexp(static_cast<float>(mant) / static_cast<float>(1u << mantBits), -14);
                if (exp == 31u) return 1.0f;
                return std::ldexp(1.0f + static_cast<float>(mant) / static_cast<float>(1u << mantBits), static_cast<int>(exp) - 15);
            };
            auto tm = [](float c) noexcept -> float {
                if (!std::isfinite(c) || c < 0.0f) c = 0.0f;
                c = c / (1.0f + c);
                return std::clamp(std::pow(c, 1.0f / 2.2f), 0.0f, 1.0f);
            };
            outR = tm(ufToLin((v >>  0u) & 0x7FFu, 6));
            outG = tm(ufToLin((v >> 11u) & 0x7FFu, 6));
            outB = tm(ufToLin((v >> 22u) & 0x3FFu, 5));
            return true;
        }
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: {
            std::uint16_t h[4]{};
            std::memcpy(h, rowPtr + x * 8, 8);
            auto tonemapSrgb = [](std::uint16_t hb) noexcept -> float {
                float c = HalfBitsToFloat16(hb);
                if (!std::isfinite(c) || c < 0.0f) c = 0.0f;
                c = c / (1.0f + c);
                return std::clamp(std::pow(c, 1.0f / 2.2f), 0.0f, 1.0f);
            };
            outR = tonemapSrgb(h[0]);
            outG = tonemapSrgb(h[1]);
            outB = tonemapSrgb(h[2]);
            return true;
        }
        default:
            return false;
    }
}

struct StagePortrait {
    unsigned dimension{};
    std::vector<std::uint8_t> pixels;
};

inline bool ReadStagePortrait(
    ID3D11Device* dev,
    ID3D11DeviceContext* ctx,
    ID3D11Texture2D* srcTex,
    float stageCenter, StagePortrait& result)
{
    if (!dev || !ctx || !srcTex) return false;
    D3D11_TEXTURE2D_DESC td{};
    srcTex->GetDesc(&td);
    if (td.Width < 64u || td.Height < 64u || td.SampleDesc.Count != 1u) return false;

    const int minDim = static_cast<int>(std::min(td.Width, td.Height));
    const int side = std::clamp(static_cast<int>(std::lround(minDim * 0.56f)), 64, minDim);
    const float centerX = std::clamp(stageCenter, 0.15f, 0.65f);
    const int x0 = std::clamp(static_cast<int>(std::lround(td.Width  * centerX)) - side / 2, 0, static_cast<int>(td.Width)  - side);
    const int y0 = std::clamp(static_cast<int>(std::lround(td.Height * 0.44f)) - side / 2, 0, static_cast<int>(td.Height) - side);

    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = static_cast<UINT>(side);
    sd.Height = static_cast<UINT>(side);
    sd.MipLevels = 1u;
    sd.ArraySize = 1u;
    sd.Format = td.Format;
    sd.SampleDesc.Count = 1u;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    ComPtr<ID3D11Texture2D> stageTex;
    if (FAILED(dev->CreateTexture2D(&sd, nullptr, &stageTex)) || !stageTex) return false;

    const D3D11_BOX srcBox{
        static_cast<UINT>(x0),
        static_cast<UINT>(y0),
        0u,
        static_cast<UINT>(x0 + side),
        static_cast<UINT>(y0 + side),
        1u
    };
    ctx->CopySubresourceRegion(stageTex.Get(), 0, 0, 0, 0, srcTex, 0, &srcBox);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(stageTex.Get(), 0, D3D11_MAP_READ, 0, &mapped)) || !mapped.pData) return false;

    const int kOutDim = std::min(768,side);
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(kOutDim) * kOutDim * 4u, 255u);
    const auto* baseBytes = static_cast<const std::uint8_t*>(mapped.pData);
    bool decodedOk = true;
    double centerLumaSum = 0.0;
    float  centerMaxLuma = 0.0f;
    int    centerCnt = 0;

    for (int oy = 0; oy < kOutDim && decodedOk; ++oy) {
        const int sy0 = (oy * side) / kOutDim;
        const int sy1 = std::max(sy0 + 1, ((oy + 1) * side) / kOutDim);
        for (int ox = 0; ox < kOutDim; ++ox) {
            const int sx0 = (ox * side) / kOutDim;
            const int sx1 = std::max(sx0 + 1, ((ox + 1) * side) / kOutDim);
            float sumR = 0.0f, sumG = 0.0f, sumB = 0.0f;
            int cnt = 0;
            for (int sy = sy0; sy < sy1 && sy < side; ++sy) {
                const std::uint8_t* rowPtr = baseBytes + static_cast<std::size_t>(sy) * mapped.RowPitch;
                for (int sx = sx0; sx < sx1 && sx < side; ++sx) {
                    float pr = 0.0f, pg = 0.0f, pb = 0.0f;
                    if (!DecodeStagePixelToSrgbRgb(td.Format, rowPtr, sx, pr, pg, pb)) {
                        decodedOk = false;
                        break;
                    }
                    sumR += pr; sumG += pg; sumB += pb;
                    ++cnt;
                }
                if (!decodedOk) break;
            }
            if (!decodedOk || cnt == 0) break;
            const float inv = 1.0f / static_cast<float>(cnt);
            const float mr = std::clamp(sumR * inv, 0.0f, 1.0f);
            const float mg = std::clamp(sumG * inv, 0.0f, 1.0f);
            const float mb = std::clamp(sumB * inv, 0.0f, 1.0f);
            if (oy >= kOutDim/5 && oy < kOutDim*4/5 && ox >= kOutDim/5 && ox < kOutDim*4/5) {
                const float lum = 0.2126f * mr + 0.7152f * mg + 0.0722f * mb;
                centerLumaSum += lum;
                centerMaxLuma = std::max(centerMaxLuma, lum);
                ++centerCnt;
            }
            const std::size_t dstIdx = (static_cast<std::size_t>(oy) * kOutDim + ox) * 4u;
            pixels[dstIdx + 0] = static_cast<std::uint8_t>(std::lround(mr * 255.0f));
            pixels[dstIdx + 1] = static_cast<std::uint8_t>(std::lround(mg * 255.0f));
            pixels[dstIdx + 2] = static_cast<std::uint8_t>(std::lround(mb * 255.0f));
            pixels[dstIdx + 3] = 255u;
        }
    }
    ctx->Unmap(stageTex.Get(), 0);
    if (!decodedOk) return false;
    {
        const double meanCenterLuma = (centerCnt > 0) ? (centerLumaSum / static_cast<double>(centerCnt)) : 0.0;
        // Reject transparent-black `(0,0,0,0)` UI overlay textures (e.g. Community Shaders / OpenShaders `uiTexture`)!
        if (meanCenterLuma < 0.008 && centerMaxLuma < 0.025f) {
            return false;
        }
    }

    result.dimension=static_cast<unsigned>(kOutDim);
    result.pixels=std::move(pixels);
    return true;
}
}
