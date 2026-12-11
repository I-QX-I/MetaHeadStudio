#pragma once
#include <d3d11.h>
#include <d3dcompiler.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "hlsl_kernels.h"
#include "../metahead-framework/advanced_skin_chart.h"
#if defined(__has_include)
#  if __has_include("agy_m2_precompiled_shaders.h")
#    include "agy_m2_precompiled_shaders.h"
#    define AGY_M2_HAS_PRECOMPILED_SHADERS 1
#  endif
#endif

namespace agy_m2 {

using Microsoft::WRL::ComPtr;

inline std::uint64_t ComputeHlslSourceFnv1a64(const char* text) noexcept {
    if (!text) return 0ull;
    std::uint64_t h = 14695981039346656037ull;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
        h ^= *p;
        h *= 1099511628211ull;
    }
    return h;
}

// Canonical COM identity comparison for D3D11 devices so ENB/ReShade/DXVK proxy
// wrappers and underlying unwrapped device pointers never trigger redundant shader rebuilds.
inline bool IsSameD3D11Device(ID3D11Device* a, ID3D11Device* b) noexcept {
    if (a == b) return a != nullptr;
    if (!a || !b) return false;
    ComPtr<IUnknown> ua, ub;
    if (SUCCEEDED(a->QueryInterface(IID_PPV_ARGS(&ua))) &&
        SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(&ub))) &&
        ua && ub)
    {
        return ua.Get() == ub.Get();
    }
    return false;
}

inline bool IsSRGBFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_BC1_UNORM_SRGB:
        case DXGI_FORMAT_BC2_UNORM_SRGB:
        case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        case DXGI_FORMAT_BC7_UNORM_SRGB:
            return true;
        default:
            return false;
    }
}

// Strict RAII guard touching ONLY Compute Shader (CS) slots on ImmediateContext.
// Zero touches to OM/RS/IA/VS/PS/GS graphics pipeline state!
struct CSStateGuard {
    ID3D11DeviceContext* ctx = nullptr;
    ComPtr<ID3D11ComputeShader> prevCS;
    ComPtr<ID3D11ClassInstance> prevInst[16];
    UINT numInst = 16;
    ComPtr<ID3D11ShaderResourceView> prevSrvs[36];
    ComPtr<ID3D11UnorderedAccessView> prevUavs[4];
    ComPtr<ID3D11SamplerState> prevSamps[2];
    ComPtr<ID3D11Buffer> prevCbs[3];

    explicit CSStateGuard(ID3D11DeviceContext* c) : ctx(c) {
        if (!ctx) return;
        ID3D11ClassInstance* rawInst[16]{};
        ctx->CSGetShader(&prevCS, rawInst, &numInst);
        for (UINT i = 0; i < numInst; ++i) prevInst[i].Attach(rawInst[i]);

        ID3D11ShaderResourceView* rawSrvs[36]{};
        ctx->CSGetShaderResources(0, 36, rawSrvs);
        for (UINT i = 0; i < 36; ++i) prevSrvs[i].Attach(rawSrvs[i]);

        ID3D11UnorderedAccessView* rawUavs[4]{};
        ctx->CSGetUnorderedAccessViews(0, 4, rawUavs);
        for (UINT i = 0; i < 4; ++i) prevUavs[i].Attach(rawUavs[i]);

        ID3D11SamplerState* rawSamps[2]{};
        ctx->CSGetSamplers(0, 2, rawSamps);
        for (UINT i = 0; i < 2; ++i) prevSamps[i].Attach(rawSamps[i]);

        ID3D11Buffer* rawCbs[3]{};
        ctx->CSGetConstantBuffers(0, 3, rawCbs);
        for (UINT i = 0; i < 3; ++i) prevCbs[i].Attach(rawCbs[i]);
    }

    ~CSStateGuard() {
        if (!ctx) return;
        ID3D11UnorderedAccessView* nullUavs[4]{};
        ctx->CSSetUnorderedAccessViews(0, 4, nullUavs, nullptr);
        ID3D11ShaderResourceView* nullSrvs[36]{};
        ctx->CSSetShaderResources(0, 36, nullSrvs);

        ID3D11ClassInstance* rawInst[16]{};
        for (UINT i = 0; i < numInst; ++i) rawInst[i] = prevInst[i].Get();
        ctx->CSSetShader(prevCS.Get(), rawInst, numInst);

        ID3D11ShaderResourceView* rawSrvs[36]{};
        for (UINT i = 0; i < 36; ++i) rawSrvs[i] = prevSrvs[i].Get();
        ctx->CSSetShaderResources(0, 36, rawSrvs);

        ID3D11UnorderedAccessView* rawUavs[4]{};
        for (UINT i = 0; i < 4; ++i) rawUavs[i] = prevUavs[i].Get();
        ctx->CSSetUnorderedAccessViews(0, 4, rawUavs, nullptr);

        ID3D11SamplerState* rawSamps[2]{};
        for (UINT i = 0; i < 2; ++i) rawSamps[i] = prevSamps[i].Get();
        ctx->CSSetSamplers(0, 2, rawSamps);

        ID3D11Buffer* rawCbs[3]{};
        for (UINT i = 0; i < 3; ++i) rawCbs[i] = prevCbs[i].Get();
        ctx->CSSetConstantBuffers(0, 3, rawCbs);
    }

    CSStateGuard(const CSStateGuard&) = delete;
    CSStateGuard& operator=(const CSStateGuard&) = delete;
};

#pragma pack(push, 1)
struct DdsPixelFormat {
    std::uint32_t size;
    std::uint32_t flags;
    std::uint32_t fourCC;
    std::uint32_t rgbBitCount;
    std::uint32_t rMask;
    std::uint32_t gMask;
    std::uint32_t bMask;
    std::uint32_t aMask;
};
struct DdsHeader {
    std::uint32_t size;
    std::uint32_t flags;
    std::uint32_t height;
    std::uint32_t width;
    std::uint32_t pitchOrLinearSize;
    std::uint32_t depth;
    std::uint32_t mipMapCount;
    std::uint32_t reserved1[11];
    DdsPixelFormat ddspf;
    std::uint32_t caps;
    std::uint32_t caps2;
    std::uint32_t caps3;
    std::uint32_t caps4;
    std::uint32_t reserved2;
};
struct DdsHeaderDX10 {
    std::uint32_t dxgiFormat;
    std::uint32_t resourceDimension;
    std::uint32_t miscFlag;
    std::uint32_t arraySize;
    std::uint32_t miscFlags2;
};
struct AgyQLutHeader {
    char          magic[8];        // "AGYQLUT1"
    std::uint32_t texSize;         // 2048
    std::uint32_t neckYStart;      // 1746
    std::uint32_t neckRows;        // 302
    std::uint32_t bodyRoiCount;    // 4096
    std::uint32_t faceRoiCount;    // 8192
    float         metaLMed;
    float         metaAMed;
    float         metaBMed;
    float         metaLIqr;
    float         metaSoftMed[3];
    std::uint32_t reserved[2];
};
static_assert(sizeof(AgyQLutHeader) == 64, "AgyQLutHeader must be 64 bytes");
#pragma pack(pop)

inline bool ValidNeckMaterialLookup(const AgyQLutHeader& h, std::size_t bytes) noexcept {
    if (std::memcmp(h.magic, "AGYQLUT1", 8) != 0 || h.texSize != 2048 ||
        !h.neckRows || h.neckRows > h.texSize || h.neckYStart != h.texSize - h.neckRows || !h.bodyRoiCount) return false;
    if (!std::isfinite(h.metaLMed) || !std::isfinite(h.metaAMed) || !std::isfinite(h.metaBMed) ||
        !std::isfinite(h.metaLIqr) || !std::all_of(std::begin(h.metaSoftMed), std::end(h.metaSoftMed),
            [](float v) { return std::isfinite(v); })) return false;
    const std::uint64_t size = h.texSize;
    return bytes == sizeof(AgyQLutHeader) + 8ull * (3 * size + h.bodyRoiCount) +
                    16ull * size * h.neckRows + 4ull * size * size;
}

inline bool ComputePitchForFormat(DXGI_FORMAT fmt, UINT w, UINT h, UINT& rowPitch, UINT& sliceBytes) noexcept {
    if (w == 0u || h == 0u || w > 16384u || h > 16384u) return false;
    auto finish = [&](std::uint64_t row64, std::uint64_t slice64) noexcept -> bool {
        if (row64 == 0ull || slice64 == 0ull ||
            row64 > 0xFFFFFFFFull || slice64 > 0xFFFFFFFFull) {
            return false;
        }
        rowPitch = static_cast<UINT>(row64);
        sliceBytes = static_cast<UINT>(slice64);
        return true;
    };
    const std::uint64_t bx = std::max<std::uint64_t>(1ull, (static_cast<std::uint64_t>(w) + 3ull) / 4ull);
    const std::uint64_t by = std::max<std::uint64_t>(1ull, (static_cast<std::uint64_t>(h) + 3ull) / 4ull);
    switch (fmt) {
        case DXGI_FORMAT_BC1_UNORM:
        case DXGI_FORMAT_BC1_UNORM_SRGB:
        case DXGI_FORMAT_BC4_UNORM:
        case DXGI_FORMAT_BC4_SNORM:
            return finish(bx * 8ull, bx * 8ull * by);
        case DXGI_FORMAT_BC2_UNORM:
        case DXGI_FORMAT_BC2_UNORM_SRGB:
        case DXGI_FORMAT_BC3_UNORM:
        case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_BC5_UNORM:
        case DXGI_FORMAT_BC5_SNORM:
        case DXGI_FORMAT_BC6H_UF16:
        case DXGI_FORMAT_BC6H_SF16:
        case DXGI_FORMAT_BC7_UNORM:
        case DXGI_FORMAT_BC7_UNORM_SRGB:
            return finish(bx * 16ull, bx * 16ull * by);
        case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_A8_UNORM:
            return finish(static_cast<std::uint64_t>(w), static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h));
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_SNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
            return finish(static_cast<std::uint64_t>(w) * 4ull, static_cast<std::uint64_t>(w) * 4ull * static_cast<std::uint64_t>(h));
        case DXGI_FORMAT_R16G16B16A16_UNORM:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            return finish(static_cast<std::uint64_t>(w) * 8ull, static_cast<std::uint64_t>(w) * 8ull * static_cast<std::uint64_t>(h));
        default:
            return false;
    }
}

inline bool CreateSrvFromDdsBytes(
    ID3D11Device* dev,
    const std::uint8_t* data,
    std::size_t size,
    ComPtr<ID3D11ShaderResourceView>& outSrv,
    std::string& err,
    DXGI_FORMAT forceSrvFormat = DXGI_FORMAT_UNKNOWN)
{
    if (!dev || !data || size < 4 + sizeof(DdsHeader)) { err = "dds_too_small"; return false; }
    if (std::memcmp(data, "DDS ", 4) != 0) { err = "bad_dds_magic"; return false; }

    DdsHeader hdr{};
    std::memcpy(&hdr, data + 4, sizeof(DdsHeader));
    if (hdr.size != 124u) { err = "bad_dds_header_size"; return false; }
    if (hdr.width == 0u || hdr.width > 16384u || hdr.height == 0u || hdr.height > 16384u) {
        err = "invalid_dds_dimensions";
        return false;
    }
    std::size_t offset = 4 + sizeof(DdsHeader);

    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    constexpr std::uint32_t kFourCC_DX10 = 0x30315844u;
    constexpr std::uint32_t kFourCC_DXT1 = 0x31545844u;
    constexpr std::uint32_t kFourCC_DXT3 = 0x33545844u;
    constexpr std::uint32_t kFourCC_DXT5 = 0x35545844u;
    constexpr std::uint32_t kFourCC_ATI1 = 0x31495441u;
    constexpr std::uint32_t kFourCC_ATI2 = 0x32495441u;
    constexpr std::uint32_t kFourCC_BC4U = 0x55344342u;
    constexpr std::uint32_t kFourCC_BC4S = 0x53344342u;
    constexpr std::uint32_t kFourCC_BC5U = 0x55354342u;
    constexpr std::uint32_t kFourCC_BC5S = 0x53354342u;

    bool expandBgr24 = false;
    if ((hdr.ddspf.flags & 0x4u) && hdr.ddspf.fourCC == kFourCC_DX10) {
        if (size - offset < sizeof(DdsHeaderDX10)) { err = "dds_dx10_truncated"; return false; }
        DdsHeaderDX10 dx10{};
        std::memcpy(&dx10, data + offset, sizeof(DdsHeaderDX10));
        offset += sizeof(DdsHeaderDX10);
        if (dx10.arraySize > 1u) { err = "unsupported_dds_array"; return false; }
        fmt = static_cast<DXGI_FORMAT>(dx10.dxgiFormat);
    } else if (hdr.ddspf.flags & 0x4u) {
        switch (hdr.ddspf.fourCC) {
            case kFourCC_DXT1: fmt = DXGI_FORMAT_BC1_UNORM; break;
            case kFourCC_DXT3: fmt = DXGI_FORMAT_BC2_UNORM; break;
            case kFourCC_DXT5: fmt = DXGI_FORMAT_BC3_UNORM; break;
            case kFourCC_ATI1:
            case kFourCC_BC4U: fmt = DXGI_FORMAT_BC4_UNORM; break;
            case kFourCC_BC4S: fmt = DXGI_FORMAT_BC4_SNORM; break;
            case kFourCC_ATI2:
            case kFourCC_BC5U: fmt = DXGI_FORMAT_BC5_UNORM; break;
            case kFourCC_BC5S: fmt = DXGI_FORMAT_BC5_SNORM; break;
            default: break;
        }
    } else if (hdr.ddspf.rgbBitCount == 32u) {
        if (hdr.ddspf.rMask == 0x000000ffu) {
            fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
        } else if (hdr.ddspf.aMask != 0u) {
            fmt = DXGI_FORMAT_B8G8R8A8_UNORM;
        } else {
            fmt = DXGI_FORMAT_B8G8R8X8_UNORM;
        }
    } else if (hdr.ddspf.rgbBitCount == 24u) {
        fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
        expandBgr24 = true;
    } else if (hdr.ddspf.rgbBitCount == 8u) {
        fmt = (hdr.ddspf.flags & 0x2u) ? DXGI_FORMAT_A8_UNORM : DXGI_FORMAT_R8_UNORM;
    }

    if (forceSrvFormat != DXGI_FORMAT_UNKNOWN) fmt = forceSrvFormat;
    if (fmt == DXGI_FORMAT_UNKNOWN) { err = "unsupported_dds_format"; return false; }

    UINT maxPossibleMips = 1u;
    for (UINT dim = std::max(hdr.width, hdr.height); dim > 1u; dim >>= 1u) {
        ++maxPossibleMips;
    }
    if (hdr.mipMapCount > 15u || hdr.mipMapCount > maxPossibleMips) {
        err = "invalid_dds_mip_count";
        return false;
    }
    const UINT mips = std::max(1u, hdr.mipMapCount);
    std::vector<D3D11_SUBRESOURCE_DATA> subData(mips);
    std::vector<std::vector<std::uint8_t>> expanded24Mips;
    if (expandBgr24) expanded24Mips.resize(mips);
    const bool rFirst24 = (hdr.ddspf.rMask == 0x000000ffu);
    UINT mw = hdr.width, mh = hdr.height;
    for (UINT m = 0; m < mips; ++m) {
        if (expandBgr24) {
            const std::size_t srcBytes = static_cast<std::size_t>(mw) * static_cast<std::size_t>(mh) * 3u;
            if (srcBytes > size - offset) { err = "dds_mip_truncated"; return false; }
            auto& rgba = expanded24Mips[m];
            rgba.resize(static_cast<std::size_t>(mw) * static_cast<std::size_t>(mh) * 4u);
            const std::uint8_t* sp = data + offset;
            const std::size_t pxCount = static_cast<std::size_t>(mw) * static_cast<std::size_t>(mh);
            for (std::size_t p = 0; p < pxCount; ++p) {
                rgba[p * 4u + 0u] = rFirst24 ? sp[p * 3u + 0u] : sp[p * 3u + 2u];
                rgba[p * 4u + 1u] = sp[p * 3u + 1u];
                rgba[p * 4u + 2u] = rFirst24 ? sp[p * 3u + 2u] : sp[p * 3u + 0u];
                rgba[p * 4u + 3u] = 255u;
            }
            subData[m].pSysMem = rgba.data();
            subData[m].SysMemPitch = mw * 4u;
            subData[m].SysMemSlicePitch = static_cast<UINT>(rgba.size());
            offset += srcBytes;
        } else {
            UINT rowP = 0, sliceB = 0;
            if (!ComputePitchForFormat(fmt, mw, mh, rowP, sliceB)) { err = "pitch_calc_failed"; return false; }
            if (static_cast<std::size_t>(sliceB) > size - offset) { err = "dds_mip_truncated"; return false; }
            subData[m].pSysMem = data + offset;
            subData[m].SysMemPitch = rowP;
            subData[m].SysMemSlicePitch = sliceB;
            offset += sliceB;
        }
        mw = std::max(1u, mw >> 1u);
        mh = std::max(1u, mh >> 1u);
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = hdr.width;
    td.Height = hdr.height;
    td.MipLevels = mips;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    ComPtr<ID3D11Texture2D> tex;
    if (FAILED(dev->CreateTexture2D(&td, subData.data(), &tex))) { err = "create_dds_tex_failed"; return false; }

    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = fmt;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MostDetailedMip = 0;
    sd.Texture2D.MipLevels = mips;
    if (FAILED(dev->CreateShaderResourceView(tex.Get(), &sd, &outSrv))) { err = "create_dds_srv_failed"; return false; }
    return true;
}

inline bool CreateWicFactorySafe(ComPtr<IWICImagingFactory>& outFactory) noexcept {
    HRESULT hr = ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&outFactory));
    if (hr == CO_E_NOTINITIALIZED) {
        (void)::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        hr = ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&outFactory));
    }
    return SUCCEEDED(hr) && outFactory != nullptr;
}

// Universal Custom Makeup Texture Loader: natively decodes `.dds` (BC1..BC7 / RGBA8) AND `.png` / `.tga` / `.bmp` / `.jpg`
// via Windows Imaging Component (WIC) with premultiplication-safe straight-RGBA mip chain generation!
inline bool CreateSrvFromImageOrDdsBytes(
    ID3D11Device* dev,
    const std::uint8_t* data,
    std::size_t size,
    ComPtr<ID3D11ShaderResourceView>& outSrv,
    std::string& err)
{
    if (!dev || !data || size < 8u) { err = "img_bytes_too_small"; return false; }
    if (std::memcmp(data, "DDS ", 4) == 0) {
        return CreateSrvFromDdsBytes(dev, data, size, outSrv, err);
    }

    ComPtr<IWICImagingFactory> wic;
    if (!CreateWicFactorySafe(wic)) { err = "wic_factory_failed"; return false; }

    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream))) { err = "wic_stream_failed"; return false; }
    if (size > 0x7FFFFFFFull || FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(data), static_cast<DWORD>(size)))) {
        err = "wic_stream_init_failed";
        return false;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder))) {
        err = "wic_decode_failed";
        return false;
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) { err = "wic_frame_failed"; return false; }

    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0u || h == 0u || w > 8192u || h > 8192u) {
        err = "wic_invalid_dimensions";
        return false;
    }

    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        err = "wic_rgba_convert_failed";
        return false;
    }

    std::vector<std::vector<std::uint8_t>> mipBuffers;
    mipBuffers.emplace_back(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
    if (FAILED(conv->CopyPixels(nullptr, w * 4u, static_cast<UINT>(mipBuffers[0].size()), mipBuffers[0].data()))) {
        err = "wic_copy_pixels_failed";
        return false;
    }

    // Build alpha-weighted straight-RGBA mip chain so thin custom eyeliner/glitter strokes never dark-fringe at distance!
    UINT cw = w, ch = h;
    while (cw > 1u || ch > 1u) {
        const UINT nw = std::max(1u, cw >> 1u);
        const UINT nh = std::max(1u, ch >> 1u);
        const auto& prev = mipBuffers.back();
        std::vector<std::uint8_t> next(static_cast<std::size_t>(nw) * static_cast<std::size_t>(nh) * 4u);
        for (UINT y = 0; y < nh; ++y) {
            for (UINT x = 0; x < nw; ++x) {
                float sumR = 0.0f, sumG = 0.0f, sumB = 0.0f, sumW = 0.0f, sumA = 0.0f;
                for (UINT dy = 0; dy < 2u; ++dy) {
                    const UINT sy = std::min(ch - 1u, y * 2u + dy);
                    for (UINT dx = 0; dx < 2u; ++dx) {
                        const UINT sx = std::min(cw - 1u, x * 2u + dx);
                        const std::uint8_t* p = prev.data() + (static_cast<std::size_t>(sy) * cw + sx) * 4u;
                        const float a = static_cast<float>(p[3]) / 255.0f;
                        const float wRgb = std::max(a, 1e-3f);
                        sumR += static_cast<float>(p[0]) * wRgb;
                        sumG += static_cast<float>(p[1]) * wRgb;
                        sumB += static_cast<float>(p[2]) * wRgb;
                        sumW += wRgb;
                        sumA += static_cast<float>(p[3]);
                    }
                }
                std::uint8_t* dst = next.data() + (static_cast<std::size_t>(y) * nw + x) * 4u;
                dst[0] = static_cast<std::uint8_t>(std::clamp(std::lround(sumR / sumW), 0l, 255l));
                dst[1] = static_cast<std::uint8_t>(std::clamp(std::lround(sumG / sumW), 0l, 255l));
                dst[2] = static_cast<std::uint8_t>(std::clamp(std::lround(sumB / sumW), 0l, 255l));
                dst[3] = static_cast<std::uint8_t>(std::clamp(std::lround(sumA * 0.25f), 0l, 255l));
            }
        }
        mipBuffers.push_back(std::move(next));
        cw = nw;
        ch = nh;
    }

    const UINT mips = static_cast<UINT>(mipBuffers.size());
    std::vector<D3D11_SUBRESOURCE_DATA> subData(mips);
    UINT mw = w, mh = h;
    for (UINT m = 0; m < mips; ++m) {
        subData[m].pSysMem = mipBuffers[m].data();
        subData[m].SysMemPitch = mw * 4u;
        subData[m].SysMemSlicePitch = static_cast<UINT>(mipBuffers[m].size());
        mw = std::max(1u, mw >> 1u);
        mh = std::max(1u, mh >> 1u);
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = mips;
    td.ArraySize = 1u;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1u;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    ComPtr<ID3D11Texture2D> tex;
    if (FAILED(dev->CreateTexture2D(&td, subData.data(), &tex))) { err = "wic_create_tex_failed"; return false; }

    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MostDetailedMip = 0u;
    sd.Texture2D.MipLevels = mips;
    if (FAILED(dev->CreateShaderResourceView(tex.Get(), &sd, &outSrv))) { err = "wic_create_srv_failed"; return false; }
    return true;
}

inline bool WriteRgba8PngFile(
    const std::filesystem::path& outPath,
    const std::uint8_t* rgba,
    UINT width,
    UINT height,
    std::string& err)
{
    if (!rgba || width == 0u || height == 0u) { err = "invalid_png_args"; return false; }
    std::error_code ec;
    std::filesystem::create_directories(outPath.parent_path(), ec);

    ComPtr<IWICImagingFactory> wic;
    if (!CreateWicFactorySafe(wic)) { err = "wic_factory_failed"; return false; }

    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromFilename(outPath.wstring().c_str(), GENERIC_WRITE))) {
        err = "wic_open_png_write_failed";
        return false;
    }

    ComPtr<IWICBitmapEncoder> enc;
    if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) ||
        FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
        err = "wic_png_encoder_failed";
        return false;
    }

    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(enc->CreateNewFrame(&frame, nullptr)) ||
        FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(width, height))) {
        err = "wic_png_frame_failed";
        return false;
    }

    WICPixelFormatGUID pixFmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&pixFmt))) { err = "wic_png_pixfmt_failed"; return false; }

    std::vector<std::uint8_t> bgra(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u);
    const std::size_t pxCount = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    for (std::size_t i = 0; i < pxCount; ++i) {
        bgra[i * 4u + 0u] = rgba[i * 4u + 2u];
        bgra[i * 4u + 1u] = rgba[i * 4u + 1u];
        bgra[i * 4u + 2u] = rgba[i * 4u + 0u];
        bgra[i * 4u + 3u] = rgba[i * 4u + 3u];
    }

    if (FAILED(frame->WritePixels(height, width * 4u, static_cast<UINT>(bgra.size()), bgra.data())) ||
        FAILED(frame->Commit()) ||
        FAILED(enc->Commit())) {
        err = "wic_png_commit_failed";
        return false;
    }
    return true;
}

struct CanonicalPackGPU {
    bool loaded = false;
    std::shared_ptr<const metahead::advanced::Chart> skinChart;
    bool triedSkinChart=false;
    metahead::advanced::ProjectionCoverage opticalCoverage{};
    AgyQLutHeader header{};
    ComPtr<ID3D11ShaderResourceView> canAlbedoSrv;
    ComPtr<ID3D11ShaderResourceView> browAtlasSrv;
    ComPtr<ID3D11ShaderResourceView> builtinDecalSrv;
    ComPtr<ID3D11ShaderResourceView> canMakeupSrv;
    ComPtr<ID3D11ShaderResourceView> canNormGlossSrv;
    ComPtr<ID3D11ShaderResourceView> canSoftSrv;
    ComPtr<ID3D11ShaderResourceView> vanillaUVMapSrv;
    ComPtr<ID3D11ShaderResourceView> makeupStylesAtlas1Srv;  // Optional v2.2 4-quadrant multi-style makeup atlas
    ComPtr<ID3D11ShaderResourceView> makeupContourAtlas2Srv; // Optional v2.2 nose/cheek/under-eye/highlight atlas
    ComPtr<ID3D11ShaderResourceView> chartGutterSrv;
    ComPtr<ID3D11ShaderResourceView> neckUVWWeightSrv;
    ComPtr<ID3D11ShaderResourceView> neckQuatSrv;
    ComPtr<ID3D11ShaderResourceView> topFaceUVSrv;
    ComPtr<ID3D11ShaderResourceView> topBodyUVSrv;
    ComPtr<ID3D11ShaderResourceView> botBodyUVSrv;
    ComPtr<ID3D11ShaderResourceView> bodyRoiUVSrv;

    void Reset() noexcept {
        loaded = false;
        skinChart.reset();
        triedSkinChart=false;
        header = {};
        canAlbedoSrv.Reset();
        browAtlasSrv.Reset();
        builtinDecalSrv.Reset();
        canMakeupSrv.Reset();
        canNormGlossSrv.Reset();
        canSoftSrv.Reset();
        vanillaUVMapSrv.Reset();
        makeupStylesAtlas1Srv.Reset();
        makeupContourAtlas2Srv.Reset();
        chartGutterSrv.Reset();
        neckUVWWeightSrv.Reset();
        neckQuatSrv.Reset();
        topFaceUVSrv.Reset();
        topBodyUVSrv.Reset();
        botBodyUVSrv.Reset();
        bodyRoiUVSrv.Reset();
    }

    template <typename ByteLoaderFn>
    bool LoadFromVirtualFiles(ID3D11Device* dev, ByteLoaderFn&& loadBytes, std::string& err, bool keepSkinChart=false) {
        loaded = false;
        skinChart.reset();
        triedSkinChart=keepSkinChart;
        std::vector<std::uint8_t> projection;
        auto loadDds = [&](const char* name, ComPtr<ID3D11ShaderResourceView>& srv) -> bool {
            std::vector<std::uint8_t> bytes;
            if (!loadBytes(name, bytes) || bytes.empty()) { err = std::string("missing_asset:") + name; return false; }
            if (!CreateSrvFromDdsBytes(dev, bytes.data(), bytes.size(), srv, err)) {
                err = std::string(name) + ":" + err;
                return false;
            }
            return true;
        };

        if (!loadDds("Canonical_Albedo_Browless.dds", canAlbedoSrv)) return false;
        auto loadOptionalLayer = [&](const char* name, ComPtr<ID3D11ShaderResourceView>& srv) {
            srv.Reset();
            std::vector<std::uint8_t> bytes;
            if (!loadBytes(name, bytes) || bytes.empty()) return true;
            if (CreateSrvFromDdsBytes(dev, bytes.data(), bytes.size(), srv, err)) return true;
            err = std::string(name) + ": " + err;
            return false;
        };
        if (!loadOptionalLayer("BrowAtlas_4Styles.dds", browAtlasSrv)) return false;
        if (!loadOptionalLayer("Builtin_Face_Decals.dds", builtinDecalSrv)) return false;
        if (!loadDds("Canonical_Makeup_Mask.dds", canMakeupSrv)) return false;
        if (!loadDds("Canonical_Normal_Gloss.dds", canNormGlossSrv)) return false;
        if (!loadDds("Canonical_Soft.dds", canSoftSrv)) return false;

        // Optional v2.2 multi-style & 3D contour/highlight atlases (zero breaking change for minimal third-party packs!)
        makeupStylesAtlas1Srv.Reset();
        makeupContourAtlas2Srv.Reset();
        {
            std::vector<std::uint8_t> optBytes;
            std::string optErr;
            if (loadBytes("Makeup_Styles_Atlas1.dds", optBytes) && !optBytes.empty()) {
                (void)CreateSrvFromDdsBytes(dev, optBytes.data(), optBytes.size(), makeupStylesAtlas1Srv, optErr);
            }
            optBytes.clear();
            if (loadBytes("Makeup_Contour_Atlas2.dds", optBytes) && !optBytes.empty()) {
                (void)CreateSrvFromDdsBytes(dev, optBytes.data(), optBytes.size(), makeupContourAtlas2Srv, optErr);
            }
        }

        std::vector<std::uint8_t> qlut;
        if (!loadBytes("Canonical_NeckBridge_QuatLUT.bin", qlut) || qlut.size() < sizeof(AgyQLutHeader)) {
            err = "missing_or_short_qlut";
            return false;
        }
        std::memcpy(&header, qlut.data(), sizeof(AgyQLutHeader));
        if (!ValidNeckMaterialLookup(header, qlut.size())) {
            err = "bad_qlut_header";
            return false;
        }

        if (!loadBytes("VanillaFaceUV_to_MetaUV.dds",projection)) { err="missing_asset:VanillaFaceUV_to_MetaUV.dds";return false; }
        using metahead::advanced::ProjectionCoverage;
        opticalCoverage=metahead::advanced::coverageMode(projection,header.neckYStart);
        if (opticalCoverage==ProjectionCoverage::compatible) {
            for (unsigned y=0;y<512;++y) for (unsigned x=0;x<512;++x) {
                const auto weight=metahead::advanced::compatibleCoverage(x,y,header.neckYStart);
                std::memcpy(projection.data()+148+8*(y*512+x)+6,&weight,2);
            }
            std::memcpy(projection.data()+32,"SKW1",4);
        }
        metahead::advanced::applyRegisteredNasalUV(projection);
        if (!CreateSrvFromDdsBytes(dev,projection.data(),projection.size(),vanillaUVMapSrv,err)) return false;
        std::size_t off = sizeof(AgyQLutHeader);
        auto makeStructBufSrv = [&](UINT elemCount, UINT elemStride, ComPtr<ID3D11ShaderResourceView>& outSrv) -> bool {
            const std::size_t nBytes = static_cast<std::size_t>(elemCount) * elemStride;
            if (off + nBytes > qlut.size()) { err = "qlut_structbuf_eof"; return false; }
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = static_cast<UINT>(nBytes);
            bd.Usage = D3D11_USAGE_IMMUTABLE;
            bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            bd.StructureByteStride = elemStride;
            D3D11_SUBRESOURCE_DATA sd{ qlut.data() + off, 0, 0 };
            off += nBytes;
            ComPtr<ID3D11Buffer> buf;
            if (FAILED(dev->CreateBuffer(&bd, &sd, &buf))) { err = "create_structbuf_failed"; return false; }
            D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
            vd.Format = DXGI_FORMAT_UNKNOWN;
            vd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            vd.Buffer.FirstElement = 0;
            vd.Buffer.NumElements = elemCount;
            if (FAILED(dev->CreateShaderResourceView(buf.Get(), &vd, &outSrv))) { err = "create_structsrv_failed"; return false; }
            return true;
        };

        if (!makeStructBufSrv(header.texSize, 8, topFaceUVSrv)) return false;
        if (!makeStructBufSrv(header.texSize, 8, topBodyUVSrv)) return false;
        if (!makeStructBufSrv(header.texSize, 8, botBodyUVSrv)) return false;
        if (!makeStructBufSrv(header.bodyRoiCount, 8, bodyRoiUVSrv)) return false;

        auto makeTex2DSrv = [&](UINT w, UINT h, DXGI_FORMAT fmt, UINT bpp, ComPtr<ID3D11ShaderResourceView>& outSrv) -> bool {
            const std::size_t nBytes = static_cast<std::size_t>(w) * h * bpp;
            if (off + nBytes > qlut.size()) { err = "qlut_tex_eof"; return false; }
            D3D11_TEXTURE2D_DESC td{};
            td.Width = w;
            td.Height = h;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = fmt;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd{ qlut.data() + off, w * bpp, static_cast<UINT>(nBytes) };
            off += nBytes;
            ComPtr<ID3D11Texture2D> tex;
            if (FAILED(dev->CreateTexture2D(&td, &sd, &tex))) { err = "create_qlut_tex_failed"; return false; }
            D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
            vd.Format = fmt;
            vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            vd.Texture2D.MostDetailedMip = 0;
            vd.Texture2D.MipLevels = 1;
            if (FAILED(dev->CreateShaderResourceView(tex.Get(), &vd, &outSrv))) { err = "create_qlut_srv_failed"; return false; }
            return true;
        };

        if (!makeTex2DSrv(header.texSize, header.neckRows, DXGI_FORMAT_R16G16B16A16_UNORM, 8, neckUVWWeightSrv)) return false;
        if (!makeTex2DSrv(header.texSize, header.neckRows, DXGI_FORMAT_R16G16B16A16_SNORM, 8, neckQuatSrv)) return false;
        if (!makeTex2DSrv(header.texSize, header.texSize, DXGI_FORMAT_R32_UINT, 4, chartGutterSrv)) return false;
        if (keepSkinChart) skinChart=metahead::advanced::makeChart(qlut,std::move(projection));

        loaded = true;
        return true;
    }
};

struct OverlayInput {
    ID3D11ShaderResourceView* srv = nullptr;
    float tintRGB[3] = {1.0f, 1.0f, 1.0f};
    float opacity = 0.0f;
    float emissiveGlow[3] = {0.0f, 0.0f, 0.0f};
    bool  isFaceGenRGBTint = false;
};

using ReceiverRimField = std::array<std::array<float,4>,64>;

struct ComposeParams {
    const ReceiverRimField* receiverRim = nullptr;
    bool matchBodyColour = true;  // Collar still meets the body when the authored face tone is selected.
    ID3D11ShaderResourceView* bodyDiffSrv = nullptr;
    ID3D11ShaderResourceView* bodyNormSrv = nullptr;
    ID3D11ShaderResourceView* bodySpecSrv = nullptr;
    ID3D11ShaderResourceView* bodySoftSrv = nullptr;
    ID3D11ShaderResourceView* nativeFaceGloss = nullptr;
    ID3D11ShaderResourceView* nativeFaceSoft = nullptr;
    bool nativeGlossInAlpha = false;
    std::array<float,4> nativeFaceUv{1,1,0,0};
    bool  bodyIsMSN = true;
    float actorTintRGB[3] = {1.0f, 1.0f, 1.0f};

    std::uint32_t browStyle = 0;         // 0..3
    float browTintRGB[3] = {1.0f, 1.0f, 1.0f};
    float browTintStrength = 0.0f;
    float browOpacity = 1.0f;
    float lipGlossBoost = 1.0f;

    std::uint32_t builtinDecalIdx = 0;   // 0..3
    float builtinDecalAlpha = 1.0f;
    float bodyTatFeather = 0.55f;
    float skinLightnessBias = 0.0f;

    std::uint32_t numBodyOverlays = 0;
    OverlayInput  bodyOverlays[4]{};
    std::uint32_t numFaceOverlays = 0;
    OverlayInput  faceOverlays[4]{};

    // v1.5.0 Decoupled Clean Bare Skin + 4-Layer Pore-Preserving GPU Fine Makeup
    // Defaults have `strength = 0.0f` ("纯净素颜") so legacy standalone tests remain 100% compatible!
    float lipTintRGB[3]      = {0.62f, 0.24f, 0.26f};
    float lipTintStrength    = 0.0f;
    float eyeshadowRGB[3]    = {0.38f, 0.23f, 0.21f};
    float eyeshadowStrength  = 0.0f;
    float eyelinerRGB[3]     = {0.10f, 0.08f, 0.08f};
    float eyelinerStrength   = 0.0f;
    float blushRGB[3]        = {0.78f, 0.42f, 0.42f};
    float blushStrength      = 0.0f;

    // Live body collar UV affine transform (`scaleU, scaleV, offsetU, offsetV`; `(1,1,0,0)` on CBBE/3BA/HIMBO/Vanilla, auto-adapts UNP/BHUNP!)
    float bodyUvScaleOffset[4] = {1.0f, 1.0f, 0.0f, 0.0f};
    // Optional 2048-column live collar UV override for multi-chart UV bodies (e.g. UBE 2.0 or custom split-UV bodies)
    const float (*customBotBodyUV)[2] = nullptr;
    const float (*customTopBodyUV)[2] = nullptr;
    std::uint32_t customCollarUvCount = 0u;

    // v2.2 Multi-Style Makeup (`0..3`), 3D Sculpted Contour/Highlight (`0.00..3.00`) & 4-Slot Custom Makeup Interface
    std::uint32_t lipStyle        = 0;
    std::uint32_t eyeshadowStyle  = 0;
    std::uint32_t eyelinerStyle   = 0;
    std::uint32_t blushStyle      = 0;

    float noseContourRGB[3]       = {0.36f, 0.27f, 0.24f};
    float noseContourStrength     = 0.0f;
    float faceContourRGB[3]       = {0.34f, 0.25f, 0.22f};
    float faceContourStrength     = 0.0f;
    float underEyeRGB[3]          = {0.42f, 0.26f, 0.25f};
    float underEyeStrength        = 0.0f;
    float highlightRGB[3]         = {1.00f, 0.95f, 0.90f};
    float highlightStrength       = 0.0f;
    float highlightGloss          = 0.75f;
    float lowerLinerWeight        = 1.0f;
    float eyeshadowShimmer        = 0.0f;

    struct CustomMakeupLayerInput {
        ID3D11ShaderResourceView* srv = nullptr;
        float tintRGB[3]       = {1.0f, 1.0f, 1.0f};
        float strength         = 0.0f; // 0.00 .. 3.00
        std::uint32_t blendMode = 0;   // 0=Pigment, 1=ShadowMultiply, 2=HighlightScreen
        float glossBoost       = 0.0f; // -1.0 .. +2.0
    };
    std::uint32_t numCustomLayers = 0;
    CustomMakeupLayerInput customLayers[4]{};
};

struct ComposedActorTexturesGPU {
    ComPtr<ID3D11Texture2D>          basecolorBC7Tex;    // 2048x2048 (12 mips, 5.33 MB) or 1024x1024 (11 mips, 1.33 MB)
    ComPtr<ID3D11ShaderResourceView> basecolorBC7Srv;
    ComPtr<ID3D11Texture2D>          normalGlossBC7Tex;  // 2048x2048 (12 mips, 5.33 MB) or 1024x1024 (11 mips, 1.33 MB)
    ComPtr<ID3D11ShaderResourceView> normalGlossBC7Srv;
    ComPtr<ID3D11Texture2D>          specularBC7Tex;     // 512x512 FaceGen slot 7, linear RGB reflectance (0.33 MB)
    ComPtr<ID3D11ShaderResourceView> specularBC7Srv;
    ComPtr<ID3D11Texture2D>          softBC7Tex;         // 1024x1024 (11 mips, 1.33 MB) or 512x512 (10 mips, 0.33 MB)
    ComPtr<ID3D11ShaderResourceView> softBC7Srv;
    ComPtr<ID3D11Texture2D>          tint4x4Tex;         // 4x4, 1 mip, R8G8B8A8_UNORM (64 bytes)
    ComPtr<ID3D11ShaderResourceView> tint4x4Srv;
    ComPtr<ID3D11Texture2D>          demoTorsoBC7Tex;    // Lazy 2048x2048, 12 mips, BC7_UNORM for Mode 3 torso tattoo
    ComPtr<ID3D11ShaderResourceView> demoTorsoBC7Srv;
    UINT                             baseDim = 2048u;
    UINT                             baseMips = 12u;
    UINT                             softDim = 1024u;
    UINT                             softMips = 11u;
    double                           lastGpuSubmitMs = 0.0;

    bool AllocateDemoTorsoIfNeeded(ID3D11Device* dev, std::string& err) {
        if (demoTorsoBC7Tex && demoTorsoBC7Srv) return true;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 2048;
        td.Height = 2048;
        td.MipLevels = 12;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_BC7_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &demoTorsoBC7Tex))) { err = "alloc_demo_torso_bc7_failed"; return false; }
        D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
        vd.Format = DXGI_FORMAT_BC7_UNORM;
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        vd.Texture2D.MostDetailedMip = 0;
        vd.Texture2D.MipLevels = 12;
        if (FAILED(dev->CreateShaderResourceView(demoTorsoBC7Tex.Get(), &vd, &demoTorsoBC7Srv))) { err = "alloc_demo_torso_srv_failed"; return false; }
        return true;
    }

    bool AllocateIfNeeded(ID3D11Device* dev, std::string& err, UINT requestedBaseDim = 2048u) {
        const UINT targetBase = (requestedBaseDim <= 1024u) ? 1024u : 2048u;
        const UINT targetBaseMips = (targetBase == 1024u) ? 11u : 12u;
        const UINT targetSoft = (targetBase == 1024u) ? 512u : 1024u;
        const UINT targetSoftMips = (targetBase == 1024u) ? 10u : 11u;
        if (basecolorBC7Tex && baseDim != targetBase) {
            basecolorBC7Srv.Reset(); basecolorBC7Tex.Reset();
            normalGlossBC7Srv.Reset(); normalGlossBC7Tex.Reset();
            softBC7Srv.Reset(); softBC7Tex.Reset();
        }
        auto allocBC7 = [&](UINT dim, UINT mips, ComPtr<ID3D11Texture2D>& tex, ComPtr<ID3D11ShaderResourceView>& srv) -> bool {
            if (tex && srv) return true;
            D3D11_TEXTURE2D_DESC td{};
            td.Width = dim;
            td.Height = dim;
            td.MipLevels = mips;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_BC7_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex))) { err = "alloc_actor_bc7_failed"; return false; }
            D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
            vd.Format = DXGI_FORMAT_BC7_UNORM;
            vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            vd.Texture2D.MostDetailedMip = 0;
            vd.Texture2D.MipLevels = mips;
            if (FAILED(dev->CreateShaderResourceView(tex.Get(), &vd, &srv))) { err = "alloc_actor_bc7_srv_failed"; return false; }
            return true;
        };
        if (!allocBC7(targetBase, targetBaseMips, basecolorBC7Tex, basecolorBC7Srv)) return false;
        if (!allocBC7(targetBase, targetBaseMips, normalGlossBC7Tex, normalGlossBC7Srv)) return false;
        if (!allocBC7(512, 10, specularBC7Tex, specularBC7Srv)) return false;
        if (!allocBC7(targetSoft, targetSoftMips, softBC7Tex, softBC7Srv)) return false;
        baseDim = targetBase;
        baseMips = targetBaseMips;
        softDim = targetSoft;
        softMips = targetSoftMips;

        if (!tint4x4Tex || !tint4x4Srv) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = 4;
            td.Height = 4;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &tint4x4Tex))) { err = "alloc_tint4x4_failed"; return false; }
            D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
            vd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            vd.Texture2D.MostDetailedMip = 0;
            vd.Texture2D.MipLevels = 1;
            if (FAILED(dev->CreateShaderResourceView(tint4x4Tex.Get(), &vd, &tint4x4Srv))) { err = "alloc_tint4x4_srv_failed"; return false; }
        }
        return true;
    }

    void UpdateTintOnly(ID3D11DeviceContext* ctx, const float tintRGB[3]) {
        if (!ctx || !tint4x4Tex) return;
        std::uint8_t px[4] = {
            static_cast<std::uint8_t>(std::clamp(std::lround(std::clamp(tintRGB[0], 0.0f, 1.0f) * 255.0f), 0l, 255l)),
            static_cast<std::uint8_t>(std::clamp(std::lround(std::clamp(tintRGB[1], 0.0f, 1.0f) * 255.0f), 0l, 255l)),
            static_cast<std::uint8_t>(std::clamp(std::lround(std::clamp(tintRGB[2], 0.0f, 1.0f) * 255.0f), 0l, 255l)),
            0u
        };
        std::uint8_t block[4 * 4 * 4];
        for (int i = 0; i < 16; ++i) std::memcpy(block + i * 4, px, 4);
        ctx->UpdateSubresource(tint4x4Tex.Get(), 0, nullptr, block, 16, 64);
    }
};

#pragma pack(push, 1)
struct ComposeCBData {
    std::uint32_t texSize;
    std::uint32_t neckYStart;
    std::uint32_t neckRows;
    std::uint32_t bodyRoiCount;

    float metaLMed;
    float metaAMed;
    float metaBMed;
    float metaLIqr;

    float metaSoftMed[3];
    std::uint32_t bodyFlags;

    float actorTintRGB[3];
    std::uint32_t browStyle;

    float browTintRGB[3];
    float browTintStrength;

    float browOpacity;
    float lipGlossBoost;
    std::uint32_t builtinDecalIdx;
    float builtinDecalAlpha;

    std::uint32_t numBodyOverlays;
    std::uint32_t numFaceOverlays;
    float bodyTatFeather;
    float skinLightnessBias;

    float bodyOvlTintAlpha[4][4];
    float faceOvlTintAlpha[4][4];
    float bodyOvlGlow[4][4]; // xyz = emissiveGlow, w = isFaceGenRGBTint (>0.5)
    float faceOvlGlow[4][4]; // xyz = emissiveGlow, w = isFaceGenRGBTint (>0.5)

    float lipTintRGB[3];
    float lipTintStrength;
    float eyeshadowRGB[3];
    float eyeshadowStrength;
    float eyelinerRGB[3];
    float eyelinerStrength;
    float blushRGB[3];
    float blushStrength;
    float bodyUvScaleOffset[4];

    std::uint32_t makeupStylePack[4];
    float noseContourRGB[3];
    float noseContourStrength;
    float faceContourRGB[3];
    float faceContourStrength;
    float underEyeRGB[3];
    float underEyeStrength;
    float highlightRGB[3];
    float highlightStrength;
    float highlightGloss;
    float eyeshadowShimmer;
    std::uint32_t numCustomLayers;
    float lowerLinerWeight;
    float customSlotTintStrength[4][4];
    float customSlotModeGloss[4][4];
    ReceiverRimField receiverRim;
    std::array<float,4> nativeFaceUv;
};
static_assert(sizeof(ComposeCBData) % 16 == 0, "ComposeCBData must be 16-byte aligned");

struct MipAndBC7CBData {
    std::uint32_t srcWidth;
    std::uint32_t srcHeight;
    std::uint32_t dstWidth;
    std::uint32_t dstHeight;
    std::uint32_t isNormalMap;
    std::uint32_t bc7BlocksX;
    std::uint32_t bc7BlocksY;
    float hairMaskLod;
};
static_assert(sizeof(MipAndBC7CBData) == 32, "MipAndBC7CBData must be 32 bytes");

struct GroomEyeCBData {
    std::uint32_t geWidth;
    std::uint32_t geHeight;
    std::uint32_t geFlags;
    float         geRootDarkening;

    float         geTargetSrgb[3];
    float         geSilverRatio;

    float         geStrandVar;
    float         geEyeBrightness;
    float         geScleraGuard;
    float         gePad0;
};
static_assert(sizeof(GroomEyeCBData) == 48, "GroomEyeCBData must be 48 bytes");
#pragma pack(pop)

// Lossless 8-bit sub-pixel strand alpha & live iris GPU multi-mip texture (`R8G8B8A8_UNORM`)
struct DynamicRgbaMipTextureGPU {
    UINT                             width = 0;
    UINT                             height = 0;
    UINT                             mips = 0;
    ComPtr<ID3D11Texture2D>          tex;
    ComPtr<ID3D11ShaderResourceView> srv;

    bool AllocateIfNeeded(ID3D11Device* dev, UINT dim, std::string& err) {
        if (!dev || dim == 0u || dim > 2048u) { err = "invalid_dyn_rgba_dim"; return false; }
        if (tex && srv && width == dim && height == dim) return true;
        tex.Reset();
        srv.Reset();

        UINT mc = 1u;
        for (UINT d = dim; d > 1u; d >>= 1u) ++mc;

        D3D11_TEXTURE2D_DESC td{};
        td.Width = dim;
        td.Height = dim;
        td.MipLevels = mc;
        td.ArraySize = 1u;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex))) { err = "alloc_dyn_rgba_tex_failed"; return false; }

        D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
        vd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        vd.Texture2D.MostDetailedMip = 0u;
        vd.Texture2D.MipLevels = mc;
        if (FAILED(dev->CreateShaderResourceView(tex.Get(), &vd, &srv))) { err = "alloc_dyn_rgba_srv_failed"; return false; }

        width = dim;
        height = dim;
        mips = mc;
        return true;
    }
};

// Each actor owns its game material and renderer wrapper. Only the final GPU pixels
// can be shared, and only for file-backed source views whose contents never change.
struct AssetAtlasGPU {
    enum class Pass { hair, softHair, scalp, eye, headHair, softHeadHair };
    DynamicRgbaMipTextureGPU image;
    ComPtr<ID3D11ShaderResourceView> diffuse, attributes;
    Pass pass{};
    std::array<float, 7> parameters{};
};
using AssetAtlasRef = std::shared_ptr<const AssetAtlasGPU>;

struct ScratchMipChain {
    ComPtr<ID3D11Texture2D>          tex[12];
    ComPtr<ID3D11ShaderResourceView> srv[12];
    ComPtr<ID3D11UnorderedAccessView> uav[12];

    bool Init(ID3D11Device* dev, std::string& err) {
        for (UINT m = 0; m < 12; ++m) {
            UINT dim = std::max(1u, 2048u >> m);
            D3D11_TEXTURE2D_DESC td{};
            td.Width = dim;
            td.Height = dim;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex[m]))) { err = "alloc_scratch_mip_failed"; return false; }
            if (FAILED(dev->CreateShaderResourceView(tex[m].Get(), nullptr, &srv[m]))) { err = "alloc_scratch_srv_failed"; return false; }
            if (FAILED(dev->CreateUnorderedAccessView(tex[m].Get(), nullptr, &uav[m]))) { err = "alloc_scratch_uav_failed"; return false; }
        }
        return true;
    }
    void Reset() {
        for (UINT m = 0; m < 12; ++m) { uav[m].Reset(); srv[m].Reset(); tex[m].Reset(); }
    }
};

class MetaHeadGpuComposerEngine {
    ComPtr<ID3D11Device>              device_;
    bool                              initialized_ = false;
    bool                              usedPrecompiledShaders_ = false;
    std::vector<std::weak_ptr<const AssetAtlasGPU>> assetAtlases_;

    template<class Compose>
    bool AcquireAssetAtlas(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* diffuse,
                           ID3D11ShaderResourceView* attributes, AssetAtlasGPU::Pass pass,
                           const std::array<float, 7>& parameters, AssetAtlasRef& owner,
                           std::string& err, Compose&& compose) {
        if (!ctx || !diffuse) { err = "invalid_asset_atlas"; return false; }
        ComPtr<ID3D11Device> device, sourceDevice;
        ctx->GetDevice(&device);
        diffuse->GetDevice(&sourceDevice);
        if (!IsSameD3D11Device(sourceDevice.Get(), device.Get())) { err = "atlas_device_mismatch"; return false; }
        if (attributes) {
            attributes->GetDevice(sourceDevice.ReleaseAndGetAddressOf());
            if (!IsSameD3D11Device(sourceDevice.Get(), device.Get())) { err = "atlas_device_mismatch"; return false; }
        }
        if (!EnsureInitialized(device.Get(), err)) return false;

        // Runtime callers hold the renderer lock while composing or exchanging a wrapper.
        std::erase_if(assetAtlases_, [](const auto& item) { return item.expired(); });
        for (const auto& item : assetAtlases_) {
            auto atlas = item.lock();
            if (atlas && atlas->diffuse.Get() == diffuse && atlas->attributes.Get() == attributes &&
                atlas->pass == pass && atlas->parameters == parameters) {
                owner = std::move(atlas);
                return true;
            }
        }
        auto atlas = std::make_shared<AssetAtlasGPU>();
        atlas->diffuse = diffuse;
        atlas->attributes = attributes;
        atlas->pass = pass;
        atlas->parameters = parameters;
        // A slider may update an actor-exclusive texture in place. Matching source and
        // pass guarantee the same dimensions. Shared pixels are always copy-on-write.
        if (owner && owner.use_count() == 1 && owner->diffuse.Get() == diffuse && owner->pass == pass)
            atlas->image = owner->image;
        if (!compose(atlas->image)) return false;
        assetAtlases_.push_back(atlas);
        owner = std::move(atlas);
        return true;
    }
    ComPtr<ID3D11ComputeShader>       csSniff_;
    ComPtr<ID3D11ComputeShader>       csLowFreq_;
    ComPtr<ID3D11ComputeShader>       csCompose_;
    ComPtr<ID3D11ComputeShader>       csDownsample_;
    ComPtr<ID3D11ComputeShader>       csBC7_;
    ComPtr<ID3D11ComputeShader>       csTorsoDemo_;
    ComPtr<ID3D11ComputeShader>       csGroom_;
    ComPtr<ID3D11ComputeShader>       csEye_;

    ComPtr<ID3D11SamplerState>        sampWrap_;
    ComPtr<ID3D11SamplerState>        sampClamp_;
    ComPtr<ID3D11Buffer>              cbCompose_;
    ComPtr<ID3D11Buffer>              cbMipBC7_;
    ComPtr<ID3D11Buffer>              cbGroomEye_;

    ComPtr<ID3D11Buffer>              statsBuf_;
    ComPtr<ID3D11ShaderResourceView>  statsSrv_;
    ComPtr<ID3D11UnorderedAccessView> statsUav_;

    ComPtr<ID3D11Texture2D>           bodyLowTex_;
    ComPtr<ID3D11ShaderResourceView>  bodyLowSrv_;
    ComPtr<ID3D11UnorderedAccessView> bodyLowUav_;

    ComPtr<ID3D11Texture2D>           bc7BlocksTex_;   // Lazy 4.00 MB 512x512 uint4 scratch UAV (reclaimed when idle!)
    ComPtr<ID3D11UnorderedAccessView> bc7BlocksUav_;

    ComPtr<ID3D11ShaderResourceView>  dummyBlackSrv_;  // Safe fallback SRV for unbound slots

    ScratchMipChain                   scratchBase_;    // Lazy 21.33 MB scratch (reclaimed when idle!)
    ScratchMipChain                   scratchNorm_;    // Lazy 21.33 MB scratch (reclaimed when idle!)
    ScratchMipChain                   scratchSoft_;    // Lazy 21.33 MB scratch (reclaimed when idle!)
    bool                              scratchAllocated_ = false;

    // Lazy 16 KB x 2 live collar UV structured buffers for multi-chart UV bodies (e.g. UBE 2.0)
    ComPtr<ID3D11Buffer>              liveBotBodyUvBuf_;
    ComPtr<ID3D11ShaderResourceView>  liveBotBodyUvSrv_;
    ComPtr<ID3D11Buffer>              liveTopBodyUvBuf_;
    ComPtr<ID3D11ShaderResourceView>  liveTopBodyUvSrv_;
    UINT                              liveCollarUvCapacity_ = 0u;

    bool EnsureScratchAllocated(ID3D11Device* dev, std::string& err) {
        if (scratchAllocated_ && bc7BlocksTex_ && bc7BlocksUav_ && scratchBase_.tex[0] && scratchNorm_.tex[0] && scratchSoft_.tex[0]) {
            return true;
        }
        if (!bc7BlocksTex_ || !bc7BlocksUav_) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = 512;
            td.Height = 512;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R32G32B32A32_UINT;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &bc7BlocksTex_)) ||
                FAILED(dev->CreateUnorderedAccessView(bc7BlocksTex_.Get(), nullptr, &bc7BlocksUav_))) {
                err = "create_bc7_scratch_failed";
                return false;
            }
        }
        if (!scratchBase_.tex[0] && !scratchBase_.Init(dev, err)) return false;
        if (!scratchNorm_.tex[0] && !scratchNorm_.Init(dev, err)) return false;
        if (!scratchSoft_.tex[0] && !scratchSoft_.Init(dev, err)) return false;
        scratchAllocated_ = true;
        return true;
    }

    bool EnsureCustomCollarUvBuffers(
        ID3D11Device* dev,
        ID3D11DeviceContext* ctx,
        const float (*botUV)[2],
        const float (*topUV)[2],
        UINT count,
        std::string& err)
    {
        if (!dev || !ctx || !botUV || !topUV || count == 0u || count > 4096u) {
            err = "invalid_custom_collar_uv";
            return false;
        }
        if (liveCollarUvCapacity_ != count || !liveBotBodyUvBuf_ || !liveBotBodyUvSrv_ || !liveTopBodyUvBuf_ || !liveTopBodyUvSrv_) {
            liveBotBodyUvBuf_.Reset(); liveBotBodyUvSrv_.Reset();
            liveTopBodyUvBuf_.Reset(); liveTopBodyUvSrv_.Reset();
            liveCollarUvCapacity_ = 0u;
            auto makeDynStructBuf = [&](ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11ShaderResourceView>& srv) -> bool {
                D3D11_BUFFER_DESC bd{};
                bd.ByteWidth = count * 8u;
                bd.Usage = D3D11_USAGE_DEFAULT;
                bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                bd.StructureByteStride = 8u;
                if (FAILED(dev->CreateBuffer(&bd, nullptr, &buf))) return false;
                D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
                vd.Format = DXGI_FORMAT_UNKNOWN;
                vd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
                vd.Buffer.FirstElement = 0;
                vd.Buffer.NumElements = count;
                return SUCCEEDED(dev->CreateShaderResourceView(buf.Get(), &vd, &srv));
            };
            if (!makeDynStructBuf(liveBotBodyUvBuf_, liveBotBodyUvSrv_) ||
                !makeDynStructBuf(liveTopBodyUvBuf_, liveTopBodyUvSrv_)) {
                err = "create_live_collar_uv_buf_failed";
                return false;
            }
            liveCollarUvCapacity_ = count;
        }
        ctx->UpdateSubresource(liveBotBodyUvBuf_.Get(), 0, nullptr, botUV, 0, 0);
        ctx->UpdateSubresource(liveTopBodyUvBuf_.Get(), 0, nullptr, topUV, 0, 0);
        return true;
    }

    static bool CompileCS(ID3D11Device* dev, const char* entry, ComPtr<ID3D11ComputeShader>& outCS, std::string& err, bool* outUsedPrecompiled = nullptr) {
        if (outUsedPrecompiled) *outUsedPrecompiled = false;
#if defined(AGY_M2_HAS_PRECOMPILED_SHADERS)
        static const std::uint64_t kLiveHlslHash = ComputeHlslSourceFnv1a64(kAgyM2ComputeHlsl);
        if (kLiveHlslHash == precompiled::kHlslSourceFnv1a64) {
            const void* dxbcPtr = nullptr;
            std::size_t dxbcSize = 0u;
            if (precompiled::FindComputeShaderBytecode(entry, dxbcPtr, dxbcSize) && dxbcPtr && dxbcSize > 0u) {
                if (SUCCEEDED(dev->CreateComputeShader(dxbcPtr, dxbcSize, nullptr, &outCS)) && outCS) {
                    if (outUsedPrecompiled) *outUsedPrecompiled = true;
                    return true;
                }
            }
        }
#endif
        ComPtr<ID3DBlob> blob, errBlob;
        HRESULT hr = D3DCompile(
            kAgyM2ComputeHlsl,
            std::strlen(kAgyM2ComputeHlsl),
            "AgyM2Kernels.hlsl",
            nullptr,
            nullptr,
            entry,
            "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3,
            0,
            &blob,
            &errBlob);
        if (FAILED(hr)) {
            std::string msg = errBlob ? std::string(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize()) : "unknown";
            err = std::string("compile_") + entry + "_failed: " + msg;
            return false;
        }
        if (FAILED(dev->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &outCS))) {
            err = std::string("create_") + entry + "_failed";
            return false;
        }
        return true;
    }

public:
    [[nodiscard]] bool UsedPrecompiledShaders() const noexcept { return usedPrecompiledShaders_; }
    [[nodiscard]] bool HasAllocatedScratch() const noexcept { return scratchAllocated_; }

    // Releases the ~68 MiB temporary compose scratch textures + BC7 block buffer while idle.
    // Zero visual impact: all per-actor BC7 outputs remain resident, and scratch re-allocates lazily on next compose.
    bool ReleaseIdleScratch() noexcept {
        const bool had = scratchAllocated_ || bc7BlocksTex_ || scratchBase_.tex[0] || scratchNorm_.tex[0] || scratchSoft_.tex[0];
        bc7BlocksUav_.Reset();
        bc7BlocksTex_.Reset();
        scratchBase_.Reset();
        scratchNorm_.Reset();
        scratchSoft_.Reset();
        liveBotBodyUvSrv_.Reset();
        liveBotBodyUvBuf_.Reset();
        liveTopBodyUvSrv_.Reset();
        liveTopBodyUvBuf_.Reset();
        liveCollarUvCapacity_ = 0u;
        scratchAllocated_ = false;
        return had;
    }

    bool EnsureInitialized(ID3D11Device* dev, std::string& err) {
        if (!dev) { err = "null_device"; return false; }
        if (initialized_ && IsSameD3D11Device(device_.Get(), dev)) return true;

        device_ = dev;
        initialized_ = false;
        usedPrecompiledShaders_ = false;
        assetAtlases_.clear();
        csSniff_.Reset(); csLowFreq_.Reset(); csCompose_.Reset(); csDownsample_.Reset(); csBC7_.Reset(); csTorsoDemo_.Reset();
        csGroom_.Reset(); csEye_.Reset();
        sampWrap_.Reset(); sampClamp_.Reset(); cbCompose_.Reset(); cbMipBC7_.Reset(); cbGroomEye_.Reset();
        statsBuf_.Reset(); statsSrv_.Reset(); statsUav_.Reset();
        bodyLowTex_.Reset(); bodyLowSrv_.Reset(); bodyLowUav_.Reset();
        dummyBlackSrv_.Reset();
        ReleaseIdleScratch();

        bool allPrecompiled = true;
        auto loadKernel = [&](const char* entry, ComPtr<ID3D11ComputeShader>& outCS) -> bool {
            bool usedCache = false;
            if (!CompileCS(dev, entry, outCS, err, &usedCache)) return false;
            allPrecompiled = allPrecompiled && usedCache;
            return true;
        };
        if (!loadKernel("SniffBodyStatsCS", csSniff_)) return false;
        if (!loadKernel("BuildBodyLowFreqCS", csLowFreq_)) return false;
        if (!loadKernel("ComposeHeadMips0CS", csCompose_)) return false;
        if (!loadKernel("DownsampleMipCS", csDownsample_)) return false;
        if (!loadKernel("CompressBC7Mode6CS", csBC7_)) return false;
        if (!loadKernel("ComposeTorsoOverlayDemoCS", csTorsoDemo_)) return false;
        if (!loadKernel("ComposeGroomFiberCS", csGroom_)) return false;
        if (!loadKernel("ComposeEyeIrisCS", csEye_)) return false;
        usedPrecompiledShaders_ = allPrecompiled;

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(dev->CreateSamplerState(&sd, &sampWrap_))) { err = "create_samp_wrap_failed"; return false; }

        sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        if (FAILED(dev->CreateSamplerState(&sd, &sampClamp_))) { err = "create_samp_clamp_failed"; return false; }

        auto makeCB = [&](UINT byteWidth, ComPtr<ID3D11Buffer>& cb) -> bool {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = byteWidth;
            bd.Usage = D3D11_USAGE_DEFAULT;
            bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            return SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &cb));
        };
        if (!makeCB(sizeof(ComposeCBData), cbCompose_) ||
            !makeCB(sizeof(MipAndBC7CBData), cbMipBC7_) ||
            !makeCB(sizeof(GroomEyeCBData), cbGroomEye_))
        {
            err = "create_cb_failed";
            return false;
        }

        // BodyStatsGPU structured buffer (80 bytes: body + canonical neck/gloss/subsurface medians)
        {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = 80;
            bd.Usage = D3D11_USAGE_DEFAULT;
            bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            bd.StructureByteStride = 80;
            if (FAILED(dev->CreateBuffer(&bd, nullptr, &statsBuf_))) { err = "create_stats_buf_failed"; return false; }
            D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
            vd.Format = DXGI_FORMAT_UNKNOWN;
            vd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            vd.Buffer.FirstElement = 0;
            vd.Buffer.NumElements = 1;
            if (FAILED(dev->CreateShaderResourceView(statsBuf_.Get(), &vd, &statsSrv_))) { err = "create_stats_srv_failed"; return false; }
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
            ud.Format = DXGI_FORMAT_UNKNOWN;
            ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            ud.Buffer.FirstElement = 0;
            ud.Buffer.NumElements = 1;
            if (FAILED(dev->CreateUnorderedAccessView(statsBuf_.Get(), &ud, &statsUav_))) { err = "create_stats_uav_failed"; return false; }
        }

        // 128x128 BodyLowFreqTex (R16G16B16A16_FLOAT)
        {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = 128;
            td.Height = 128;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &bodyLowTex_)) ||
                FAILED(dev->CreateShaderResourceView(bodyLowTex_.Get(), nullptr, &bodyLowSrv_)) ||
                FAILED(dev->CreateUnorderedAccessView(bodyLowTex_.Get(), nullptr, &bodyLowUav_))) {
                err = "create_body_low_failed";
                return false;
            }
        }

        // Dummy 4x4 black/neutral texture SRV for unused slots
        {
            std::uint32_t zeroPx[16]{};
            D3D11_TEXTURE2D_DESC td{};
            td.Width = 4;
            td.Height = 4;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sub{ zeroPx, 16, 64 };
            ComPtr<ID3D11Texture2D> dtex;
            if (FAILED(dev->CreateTexture2D(&td, &sub, &dtex)) ||
                FAILED(dev->CreateShaderResourceView(dtex.Get(), nullptr, &dummyBlackSrv_))) {
                err = "create_dummy_srv_failed";
                return false;
            }
        }

        // Scratch mip chains (~68 MiB) are allocated lazily on first compose and reclaimed when idle!
        initialized_ = true;
        return true;
    }

private:
    void GenerateMipsAndCompressBC7(
        ID3D11DeviceContext* ctx,
        ScratchMipChain& chain,
        UINT startMipIdx,
        UINT mipCount,
        bool isNormal,
        ID3D11Texture2D* dstBC7Tex,
        bool encodeGlossChannel = false)
    {
        ID3D11UnorderedAccessView* nullUav[1] = { nullptr };
        ID3D11ShaderResourceView*  nullSrv[1] = { nullptr };

        // Step A: Downsample full mip chain in ScratchMipChain (0 -> 1 -> ... -> 11)
        ctx->CSSetShader(csDownsample_.Get(), nullptr, 0);
        // Slot 7 reads the alpha pyramid just built for the normal map.
        for (UINT m = 0; !encodeGlossChannel && m + 1 < 12; ++m) {
            UINT sw = std::max(1u, 2048u >> m);
            UINT dw = std::max(1u, 2048u >> (m + 1));
            MipAndBC7CBData mcb{ sw, sw, dw, dw, isNormal ? 1u : 0u, 0u, 0u, 0u };
            ctx->UpdateSubresource(cbMipBC7_.Get(), 0, nullptr, &mcb, 0, 0);

            ID3D11ShaderResourceView* inS = chain.srv[m].Get();
            ID3D11UnorderedAccessView* outU = chain.uav[m + 1].Get();
            ctx->CSSetShaderResources(0, 1, &inS);
            ctx->CSSetUnorderedAccessViews(0, 1, &outU, nullptr);
            UINT gx = std::max(1u, (dw + 7u) / 8u);
            ctx->Dispatch(gx, gx, 1);

            ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
            ctx->CSSetShaderResources(0, 1, nullSrv);
        }

        // Step B: Hardware BC7 Mode-6 block compression + zero-copy GPU CopySubresourceRegion!
        ctx->CSSetShader(csBC7_.Get(), nullptr, 0);
        for (UINT dstMip = 0; dstMip < mipCount; ++dstMip) {
            UINT srcMip = startMipIdx + dstMip;
            UINT mw = std::max(1u, 2048u >> srcMip);
            UINT bx = std::max(1u, (mw + 3u) / 4u);

            MipAndBC7CBData bcb{ mw, mw, mw, mw, encodeGlossChannel ? 3u : (isNormal ? 1u : 0u), bx, bx, 0u };
            ctx->UpdateSubresource(cbMipBC7_.Get(), 0, nullptr, &bcb, 0, 0);

            ID3D11ShaderResourceView* inS = chain.srv[srcMip].Get();
            ID3D11UnorderedAccessView* outB = bc7BlocksUav_.Get();
            ctx->CSSetShaderResources(0, 1, &inS);
            ctx->CSSetUnorderedAccessViews(0, 1, &outB, nullptr);

            UINT gx = std::max(1u, (bx + 7u) / 8u);
            ctx->Dispatch(gx, gx, 1);

            ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
            ctx->CSSetShaderResources(0, 1, nullSrv);

            D3D11_BOX srcBox{ 0u, 0u, 0u, bx, bx, 1u };
            ctx->CopySubresourceRegion(dstBC7Tex, dstMip, 0, 0, 0, bc7BlocksTex_.Get(), 0, &srcBox);
        }
    }

public:
    // Executes strictly on the main render thread under BSGraphics::Renderer::Lock()!
    bool ComposeActorOnGPU(
        ID3D11DeviceContext* ctx,
        const CanonicalPackGPU& pack,
        const ComposeParams& params,
        ComposedActorTexturesGPU& outActor,
        std::string& err)
    {
        if (!ctx || !pack.loaded || !params.bodyDiffSrv || !params.bodyNormSrv) {
            err = "invalid_compose_args";
            return false;
        }
        ComPtr<ID3D11Device> dev;
        ctx->GetDevice(&dev);
        if (!EnsureInitialized(dev.Get(), err)) return false;
        if (!EnsureScratchAllocated(dev.Get(), err)) return false;
        if (!outActor.AllocateIfNeeded(dev.Get(), err, outActor.baseDim)) return false;

        const bool useCustomCollarUv =
            params.customBotBodyUV != nullptr &&
            params.customTopBodyUV != nullptr &&
            params.customCollarUvCount == pack.header.texSize;
        if (useCustomCollarUv) {
            if (!EnsureCustomCollarUvBuffers(
                    dev.Get(), ctx, params.customBotBodyUV, params.customTopBodyUV,
                    params.customCollarUvCount, err))
            {
                return false;
            }
        }

        const auto t0 = std::chrono::high_resolution_clock::now();

        // Inspect SRV formats to auto-handle any _SRGB vs _UNORM DDS seamlessly
        auto checkSrvSrgb = [](ID3D11ShaderResourceView* s) -> bool {
            if (!s) return false;
            D3D11_SHADER_RESOURCE_VIEW_DESC d{};
            s->GetDesc(&d);
            return IsSRGBFormat(d.Format);
        };

        std::uint32_t bFlags = 0u;
        if (params.bodyIsMSN)                           bFlags |= 2u;
        if (params.bodySpecSrv != nullptr)              bFlags |= 4u;
        if (params.bodySoftSrv != nullptr)              bFlags |= 8u;
        if (pack.makeupStylesAtlas1Srv != nullptr)      bFlags |= 16u;
        if (pack.makeupContourAtlas2Srv != nullptr)     bFlags |= 32u;

        if (!params.matchBodyColour) bFlags |= 64u;
        if (pack.opticalCoverage!=metahead::advanced::ProjectionCoverage::unspecified) bFlags |= 8192u;
        if (pack.opticalCoverage==metahead::advanced::ProjectionCoverage::compatible) bFlags |= 16384u;
        // The authoring tool baked a two-dimensional skin continuation on the neck chart.
        if (pack.header.reserved[0] == 0x3144324eu) bFlags |= 128u;  // "N2D1"
        if (useCustomCollarUv)                      bFlags |= 256u;  // Live multi-chart body collar UV table!

        ComposeCBData cb{};
        cb.texSize = pack.header.texSize;
        cb.neckYStart = pack.header.neckYStart;
        cb.neckRows = pack.header.neckRows;
        cb.bodyRoiCount = pack.header.bodyRoiCount;
        cb.metaLMed = pack.header.metaLMed;
        cb.metaAMed = pack.header.metaAMed;
        cb.metaBMed = pack.header.metaBMed;
        cb.metaLIqr = pack.header.metaLIqr;
        cb.metaSoftMed[0] = pack.header.metaSoftMed[0];
        cb.metaSoftMed[1] = pack.header.metaSoftMed[1];
        cb.metaSoftMed[2] = pack.header.metaSoftMed[2];
        if (params.receiverRim && params.bodyIsMSN) {
            cb.receiverRim = *params.receiverRim;
            bFlags |= 512u;
        }
        if (params.nativeFaceGloss) bFlags |= 1024u;
        if (params.nativeFaceSoft) bFlags |= 2048u;
        if (params.nativeGlossInAlpha) bFlags |= 4096u;
        cb.nativeFaceUv=params.nativeFaceUv;
        cb.bodyFlags = bFlags;
        cb.actorTintRGB[0] = params.actorTintRGB[0];
        cb.actorTintRGB[1] = params.actorTintRGB[1];
        cb.actorTintRGB[2] = params.actorTintRGB[2];
        cb.browStyle = std::min(params.browStyle, 3u);
        cb.browTintRGB[0] = params.browTintRGB[0];
        cb.browTintRGB[1] = params.browTintRGB[1];
        cb.browTintRGB[2] = params.browTintRGB[2];
        cb.browTintStrength = params.browTintStrength;
        cb.browOpacity = params.browOpacity;
        cb.lipGlossBoost = params.lipGlossBoost;
        cb.builtinDecalIdx = std::min(params.builtinDecalIdx, 3u);
        cb.builtinDecalAlpha = params.builtinDecalAlpha;
        cb.numBodyOverlays = std::min(params.numBodyOverlays, 4u);
        cb.numFaceOverlays = std::min(params.numFaceOverlays, 4u);
        cb.bodyTatFeather = params.bodyTatFeather;
        cb.skinLightnessBias = params.skinLightnessBias;

        for (std::uint32_t i = 0; i < 4u; ++i) {
            if (i < cb.numBodyOverlays && params.bodyOverlays[i].srv && params.bodyOverlays[i].opacity > 0.0f) {
                float sign = checkSrvSrgb(params.bodyOverlays[i].srv) ? -1.0f : 1.0f;
                cb.bodyOvlTintAlpha[i][0] = params.bodyOverlays[i].tintRGB[0];
                cb.bodyOvlTintAlpha[i][1] = params.bodyOverlays[i].tintRGB[1];
                cb.bodyOvlTintAlpha[i][2] = params.bodyOverlays[i].tintRGB[2];
                cb.bodyOvlTintAlpha[i][3] = params.bodyOverlays[i].opacity * sign;
                cb.bodyOvlGlow[i][0] = params.bodyOverlays[i].emissiveGlow[0];
                cb.bodyOvlGlow[i][1] = params.bodyOverlays[i].emissiveGlow[1];
                cb.bodyOvlGlow[i][2] = params.bodyOverlays[i].emissiveGlow[2];
                cb.bodyOvlGlow[i][3] = params.bodyOverlays[i].isFaceGenRGBTint ? 1.0f : 0.0f;
            }
            if (i < cb.numFaceOverlays && params.faceOverlays[i].srv && params.faceOverlays[i].opacity > 0.0f) {
                float sign = checkSrvSrgb(params.faceOverlays[i].srv) ? -1.0f : 1.0f;
                cb.faceOvlTintAlpha[i][0] = params.faceOverlays[i].tintRGB[0];
                cb.faceOvlTintAlpha[i][1] = params.faceOverlays[i].tintRGB[1];
                cb.faceOvlTintAlpha[i][2] = params.faceOverlays[i].tintRGB[2];
                cb.faceOvlTintAlpha[i][3] = params.faceOverlays[i].opacity * sign;
                cb.faceOvlGlow[i][0] = params.faceOverlays[i].emissiveGlow[0];
                cb.faceOvlGlow[i][1] = params.faceOverlays[i].emissiveGlow[1];
                cb.faceOvlGlow[i][2] = params.faceOverlays[i].emissiveGlow[2];
                cb.faceOvlGlow[i][3] = params.faceOverlays[i].isFaceGenRGBTint ? 1.0f : 0.0f;
            }
        }

        cb.lipTintRGB[0]     = params.lipTintRGB[0];
        cb.lipTintRGB[1]     = params.lipTintRGB[1];
        cb.lipTintRGB[2]     = params.lipTintRGB[2];
        cb.lipTintStrength   = params.lipTintStrength;
        cb.eyeshadowRGB[0]   = params.eyeshadowRGB[0];
        cb.eyeshadowRGB[1]   = params.eyeshadowRGB[1];
        cb.eyeshadowRGB[2]   = params.eyeshadowRGB[2];
        cb.eyeshadowStrength = params.eyeshadowStrength;
        cb.eyelinerRGB[0]    = params.eyelinerRGB[0];
        cb.eyelinerRGB[1]    = params.eyelinerRGB[1];
        cb.eyelinerRGB[2]    = params.eyelinerRGB[2];
        cb.eyelinerStrength  = params.eyelinerStrength;
        cb.blushRGB[0]       = params.blushRGB[0];
        cb.blushRGB[1]       = params.blushRGB[1];
        cb.blushRGB[2]       = params.blushRGB[2];
        cb.blushStrength     = params.blushStrength;
        for (int k = 0; k < 4; ++k) {
            cb.bodyUvScaleOffset[k] = params.bodyUvScaleOffset[k];
        }

        cb.makeupStylePack[0]  = std::min(params.lipStyle, 3u);
        cb.makeupStylePack[1]  = std::min(params.eyeshadowStyle, 3u);
        cb.makeupStylePack[2]  = std::min(params.eyelinerStyle, 3u);
        cb.makeupStylePack[3]  = std::min(params.blushStyle, 3u);
        cb.noseContourRGB[0]   = params.noseContourRGB[0];
        cb.noseContourRGB[1]   = params.noseContourRGB[1];
        cb.noseContourRGB[2]   = params.noseContourRGB[2];
        cb.noseContourStrength = std::clamp(params.noseContourStrength, 0.0f, 3.0f);
        cb.faceContourRGB[0]   = params.faceContourRGB[0];
        cb.faceContourRGB[1]   = params.faceContourRGB[1];
        cb.faceContourRGB[2]   = params.faceContourRGB[2];
        cb.faceContourStrength = std::clamp(params.faceContourStrength, 0.0f, 3.0f);
        cb.underEyeRGB[0]      = params.underEyeRGB[0];
        cb.underEyeRGB[1]      = params.underEyeRGB[1];
        cb.underEyeRGB[2]      = params.underEyeRGB[2];
        cb.underEyeStrength    = std::clamp(params.underEyeStrength, 0.0f, 3.0f);
        cb.highlightRGB[0]     = params.highlightRGB[0];
        cb.highlightRGB[1]     = params.highlightRGB[1];
        cb.highlightRGB[2]     = params.highlightRGB[2];
        cb.highlightStrength   = std::clamp(params.highlightStrength, 0.0f, 3.0f);
        cb.highlightGloss      = std::clamp(params.highlightGloss, 0.0f, 2.5f);
        cb.eyeshadowShimmer    = std::clamp(params.eyeshadowShimmer, 0.0f, 2.5f);
        cb.numCustomLayers     = std::min(params.numCustomLayers, 4u);
        cb.lowerLinerWeight    = std::clamp(params.lowerLinerWeight, 0.0f, 1.0f);

        for (std::uint32_t i = 0; i < 4u; ++i) {
            const auto& cl = params.customLayers[i];
            if (i < cb.numCustomLayers && cl.srv && cl.strength > 1e-4f) {
                const float sign = checkSrvSrgb(cl.srv) ? -1.0f : 1.0f;
                cb.customSlotTintStrength[i][0] = cl.tintRGB[0];
                cb.customSlotTintStrength[i][1] = cl.tintRGB[1];
                cb.customSlotTintStrength[i][2] = cl.tintRGB[2];
                cb.customSlotTintStrength[i][3] = std::clamp(cl.strength, 0.0f, 3.0f) * sign;
                cb.customSlotModeGloss[i][0]    = static_cast<float>(std::min(cl.blendMode, 3u));
                cb.customSlotModeGloss[i][1]    = std::clamp(cl.glossBoost, -1.0f, 2.5f);
                cb.customSlotModeGloss[i][2]    = 1.0f;
                cb.customSlotModeGloss[i][3]    = 0.0f;
            }
        }

        {
            CSStateGuard csGuard(ctx);

            ID3D11UnorderedAccessView* nullUavs[4]{};
            ctx->CSSetUnorderedAccessViews(0, 4, nullUavs, nullptr);

            ctx->UpdateSubresource(cbCompose_.Get(), 0, nullptr, &cb, 0, 0);
            ID3D11Buffer* cbs[2] = { cbCompose_.Get(), cbMipBC7_.Get() };
            ctx->CSSetConstantBuffers(0, 2, cbs);

            ID3D11SamplerState* samps[2] = { sampWrap_.Get(), sampClamp_.Get() };
            ctx->CSSetSamplers(0, 2, samps);

            auto safeSrv = [&](ID3D11ShaderResourceView* s) -> ID3D11ShaderResourceView* {
                return s ? s : dummyBlackSrv_.Get();
            };

            // Pass 1: SniffBodyStatsCS (1 group, zero CPU readback!)
            {
                ID3D11ShaderResourceView* srvs1[6] = {
                    safeSrv(params.bodyDiffSrv),      // t0
                    safeSrv(params.bodyNormSrv),      // t1
                    safeSrv(params.bodySpecSrv),      // t2
                    safeSrv(params.bodySoftSrv),      // t3
                    pack.bodyRoiUVSrv.Get(),          // t4
                    pack.canAlbedoSrv.Get()           // t5
                };
                ID3D11ShaderResourceView* canMaps[2] = {
                    pack.canNormGlossSrv.Get(),       // t9
                    pack.canSoftSrv.Get()             // t10
                };
                ID3D11ShaderResourceView* collarUvs[3] = {
                    pack.topFaceUVSrv.Get(),                                                    // t17
                    useCustomCollarUv ? liveTopBodyUvSrv_.Get() : pack.topBodyUVSrv.Get(),      // t18
                    useCustomCollarUv ? liveBotBodyUvSrv_.Get() : pack.botBodyUVSrv.Get()       // t19
                };
                ID3D11UnorderedAccessView* uav1 = statsUav_.Get();
                ctx->CSSetShader(csSniff_.Get(), nullptr, 0);
                ctx->CSSetShaderResources(0, 6, srvs1);
                ctx->CSSetShaderResources(9, 2, canMaps);
                ctx->CSSetShaderResources(17, 3, collarUvs);
                ctx->CSSetUnorderedAccessViews(0, 1, &uav1, nullptr);
                ctx->Dispatch(1, 1, 1);
                ctx->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
            }

            // Pass 2: BuildBodyLowFreqCS (128x128 = 16x16 groups)
            {
                ID3D11UnorderedAccessView* uav2 = bodyLowUav_.Get();
                ctx->CSSetShader(csLowFreq_.Get(), nullptr, 0);
                ctx->CSSetUnorderedAccessViews(0, 1, &uav2, nullptr);
                ctx->Dispatch(16, 16, 1);
                ctx->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
            }

            // Pass 3: ComposeHeadMips0CS (2048x2048 = 256x256 groups)
            {
                ID3D11ShaderResourceView* srvs3[36] = {
                    safeSrv(params.bodyDiffSrv),                    // t0
                    safeSrv(params.bodyNormSrv),                    // t1
                    safeSrv(params.bodySpecSrv),                    // t2
                    safeSrv(params.bodySoftSrv),                    // t3
                    pack.bodyRoiUVSrv.Get(),                        // t4
                    pack.canAlbedoSrv.Get(),                        // t5
                    pack.browAtlasSrv.Get(),                        // t6
                    pack.builtinDecalSrv.Get(),                     // t7
                    pack.canMakeupSrv.Get(),                        // t8
                    pack.canNormGlossSrv.Get(),                     // t9
                    pack.canSoftSrv.Get(),                          // t10
                    pack.vanillaUVMapSrv.Get(),                     // t11
                    pack.chartGutterSrv.Get(),                      // t12
                    pack.neckUVWWeightSrv.Get(),                    // t13
                    pack.neckQuatSrv.Get(),                         // t14
                    bodyLowSrv_.Get(),                              // t15
                    statsSrv_.Get(),                                // t16
                    pack.topFaceUVSrv.Get(),                                                    // t17
                    useCustomCollarUv ? liveTopBodyUvSrv_.Get() : pack.topBodyUVSrv.Get(),      // t18
                    useCustomCollarUv ? liveBotBodyUvSrv_.Get() : pack.botBodyUVSrv.Get(),      // t19
                    safeSrv(params.bodyOverlays[0].srv),            // t20
                    safeSrv(params.bodyOverlays[1].srv),            // t21
                    safeSrv(params.bodyOverlays[2].srv),            // t22
                    safeSrv(params.bodyOverlays[3].srv),            // t23
                    safeSrv(params.faceOverlays[0].srv),            // t24
                    safeSrv(params.faceOverlays[1].srv),            // t25
                    safeSrv(params.faceOverlays[2].srv),            // t26
                    safeSrv(params.faceOverlays[3].srv),            // t27
                    safeSrv(pack.makeupStylesAtlas1Srv.Get()),      // t28
                    safeSrv(pack.makeupContourAtlas2Srv.Get()),     // t29
                    safeSrv(params.customLayers[0].srv),            // t30
                    safeSrv(params.customLayers[1].srv),            // t31
                    safeSrv(params.customLayers[2].srv),            // t32
                    safeSrv(params.customLayers[3].srv),            // t33
                    params.nativeFaceGloss, params.nativeFaceSoft   // t34, t35; sampled only when available
                };
                ID3D11UnorderedAccessView* uavs3[3] = {
                    scratchBase_.uav[0].Get(),
                    scratchNorm_.uav[0].Get(),
                    scratchSoft_.uav[0].Get()
                };
                ctx->CSSetShader(csCompose_.Get(), nullptr, 0);
                ctx->CSSetShaderResources(0, 36, srvs3);
                ctx->CSSetUnorderedAccessViews(0, 3, uavs3, nullptr);
                ctx->Dispatch(256, 256, 1);
                ctx->CSSetUnorderedAccessViews(0, 3, nullUavs, nullptr);
                ID3D11ShaderResourceView* clearInputs[36]{};
                ctx->CSSetShaderResources(0, 36, clearInputs);
            }

            // Pass 4 & 5: Mip Pyramid + Hardware BC7 Mode-6 Compression + CopySubresourceRegion!
            const UINT baseStartMip = (outActor.baseDim == 1024u) ? 1u : 0u;
            const UINT softStartMip = (outActor.softDim == 512u) ? 2u : 1u;
            GenerateMipsAndCompressBC7(ctx, scratchBase_, baseStartMip, outActor.baseMips, false, outActor.basecolorBC7Tex.Get());
            GenerateMipsAndCompressBC7(ctx, scratchNorm_, baseStartMip, outActor.baseMips, true,  outActor.normalGlossBC7Tex.Get());
            GenerateMipsAndCompressBC7(ctx, scratchNorm_, 2u, 10u, true, outActor.specularBC7Tex.Get(), true);
            GenerateMipsAndCompressBC7(ctx, scratchSoft_, softStartMip, outActor.softMips, false, outActor.softBC7Tex.Get());

            // Update 4x4 Tint texture
            outActor.UpdateTintOnly(ctx, params.actorTintRGB);
        }

        const auto t1 = std::chrono::high_resolution_clock::now();
        outActor.lastGpuSubmitMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        return true;
    }

    // Synthesizes a 2048x2048 12-mip BC7_UNORM torso diffuse texture with tint-invariant BodyOvlTex0
    // so Mode 3 showcases genuine 3BA chest/clavicle <-> MetaHead neck cross-seam tattoo continuity!
    bool ComposeDemoTorsoOnGPU(
        ID3D11DeviceContext* ctx,
        ID3D11ShaderResourceView* bodyDiffSrv,
        const float actorTintRGB[3],
        const OverlayInput& ovl0,
        ComposedActorTexturesGPU& outActor,
        std::string& err)
    {
        if (!ctx || !bodyDiffSrv || !ovl0.srv || ovl0.opacity <= 0.0f) {
            err = "invalid_torso_demo_args";
            return false;
        }
        ComPtr<ID3D11Device> dev;
        ctx->GetDevice(&dev);
        if (!EnsureInitialized(dev.Get(), err)) return false;
        if (!EnsureScratchAllocated(dev.Get(), err)) return false;
        if (!outActor.AllocateDemoTorsoIfNeeded(dev.Get(), err)) return false;

        auto checkSrvSrgb = [](ID3D11ShaderResourceView* s) -> bool {
            if (!s) return false;
            D3D11_SHADER_RESOURCE_VIEW_DESC d{};
            s->GetDesc(&d);
            return IsSRGBFormat(d.Format);
        };

        ComposeCBData cb{};
        cb.texSize = 2048u;
        cb.bodyFlags = 0u;
        cb.actorTintRGB[0] = actorTintRGB[0];
        cb.actorTintRGB[1] = actorTintRGB[1];
        cb.actorTintRGB[2] = actorTintRGB[2];
        cb.numBodyOverlays = 1u;
        float sign = checkSrvSrgb(ovl0.srv) ? -1.0f : 1.0f;
        cb.bodyOvlTintAlpha[0][0] = ovl0.tintRGB[0];
        cb.bodyOvlTintAlpha[0][1] = ovl0.tintRGB[1];
        cb.bodyOvlTintAlpha[0][2] = ovl0.tintRGB[2];
        cb.bodyOvlTintAlpha[0][3] = ovl0.opacity * sign;
        cb.bodyOvlGlow[0][0] = ovl0.emissiveGlow[0];
        cb.bodyOvlGlow[0][1] = ovl0.emissiveGlow[1];
        cb.bodyOvlGlow[0][2] = ovl0.emissiveGlow[2];
        cb.bodyOvlGlow[0][3] = ovl0.isFaceGenRGBTint ? 1.0f : 0.0f;

        {
            CSStateGuard csGuard(ctx);
            ID3D11UnorderedAccessView* nullUavs[4]{};
            ctx->CSSetUnorderedAccessViews(0, 4, nullUavs, nullptr);

            ctx->UpdateSubresource(cbCompose_.Get(), 0, nullptr, &cb, 0, 0);
            ID3D11Buffer* cbs[2] = { cbCompose_.Get(), cbMipBC7_.Get() };
            ctx->CSSetConstantBuffers(0, 2, cbs);
            ID3D11SamplerState* samps[2] = { sampWrap_.Get(), sampClamp_.Get() };
            ctx->CSSetSamplers(0, 2, samps);

            ID3D11ShaderResourceView* s0 = bodyDiffSrv;
            ID3D11ShaderResourceView* s20 = ovl0.srv;
            ID3D11UnorderedAccessView* u0 = scratchBase_.uav[0].Get();
            ctx->CSSetShader(csTorsoDemo_.Get(), nullptr, 0);
            ctx->CSSetShaderResources(0, 1, &s0);
            ctx->CSSetShaderResources(20, 1, &s20);
            ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
            ctx->Dispatch(256, 256, 1);

            ctx->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
            ID3D11ShaderResourceView* clr = nullptr;
            ctx->CSSetShaderResources(0, 1, &clr);
            ctx->CSSetShaderResources(20, 1, &clr);

            GenerateMipsAndCompressBC7(ctx, scratchBase_, 0u, 12u, false, outActor.demoTorsoBC7Tex.Get());
        }
        return true;
    }

    bool AcquireGroomAtlas(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* diffuse,
                           ID3D11ShaderResourceView* attributes, const float tint[3],
                           float rootDarkening, float variation, float silverRatio, AssetAtlasRef& owner,
                           std::string& err, bool softAlpha, float alphaScale, bool isScalpCap = false, bool headHair = false) {
        if (!tint) { err = "missing_groom_tint"; return false; }
        const auto pass = isScalpCap ? AssetAtlasGPU::Pass::scalp
            : headHair ? (softAlpha ? AssetAtlasGPU::Pass::softHeadHair : AssetAtlasGPU::Pass::headHair)
                       : (softAlpha ? AssetAtlasGPU::Pass::softHair : AssetAtlasGPU::Pass::hair);
        return AcquireAssetAtlas(ctx, diffuse, attributes, pass,
            {tint[0], tint[1], tint[2], rootDarkening, variation, silverRatio, alphaScale}, owner, err,
            [&](auto& image) { return ComposeGroomOnGPU(ctx, diffuse, attributes, tint, rootDarkening,
                                                        variation, silverRatio, image, err, softAlpha, alphaScale, isScalpCap, headHair); });
    }

    bool AcquireEyeAtlas(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* diffuse,
                         float iris, float guard, AssetAtlasRef& owner, std::string& err, float sclera,
                         bool customEyeColor = false, const float customEyeSrgb[3] = nullptr) {
        const float customFlag = (customEyeColor && customEyeSrgb) ? 1.0f : 0.0f;
        const float cr = (customFlag > 0.5f) ? std::clamp(customEyeSrgb[0], 0.02f, 0.98f) : 0.0f;
        const float cg = (customFlag > 0.5f) ? std::clamp(customEyeSrgb[1], 0.02f, 0.98f) : 0.0f;
        const float cb = (customFlag > 0.5f) ? std::clamp(customEyeSrgb[2], 0.02f, 0.98f) : 0.0f;
        const float rgb[3] = { cr, cg, cb };
        return AcquireAssetAtlas(ctx, diffuse, nullptr, AssetAtlasGPU::Pass::eye,
            {iris, guard, sclera, customFlag, cr, cg, cb}, owner, err,
            [&](auto& image) { return ComposeEyeOnGPU(ctx, diffuse, iris, guard, image, err, sclera,
                                                      customFlag > 0.5f, customFlag > 0.5f ? rgb : nullptr); });
    }

    // Runtime GPU UE5 groom pigment synthesis.
    bool ComposeGroomOnGPU(
        ID3D11DeviceContext* ctx,
        ID3D11ShaderResourceView* groomDiffSrv,
        ID3D11ShaderResourceView* groomAttrSrv,
        const float targetTintSrgb[3],
        float rootDarkening,
        float strandVariation,
        float silverRatio,
        DynamicRgbaMipTextureGPU& outGroomTex,
        std::string& err,
        bool isSoftAlphaGroom = false,
        float alphaScale = 1.0f,
        bool isScalpCap = false,
        bool headHair = false)
    {
        if (!ctx || !groomDiffSrv) { err = "invalid_groom_args"; return false; }
        ComPtr<ID3D11Device> dev;
        ctx->GetDevice(&dev);
        if (!EnsureInitialized(dev.Get(), err)) return false;
        if (!EnsureScratchAllocated(dev.Get(), err)) return false;

        ComPtr<ID3D11Resource> res;
        groomDiffSrv->GetResource(&res);
        ComPtr<ID3D11Texture2D> srcT2D;
        if (!res || FAILED(res.As(&srcT2D)) || !srcT2D) { err = "groom_srv_not_tex2d"; return false; }
        D3D11_TEXTURE2D_DESC sd{};
        srcT2D->GetDesc(&sd);
        UINT dim = (sd.Width >= 2048u && sd.Height >= 2048u) ? 2048u : 1024u;
        UINT startMip = (dim == 2048u) ? 0u : 1u;
        if (!outGroomTex.AllocateIfNeeded(dev.Get(), dim, err)) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
        groomDiffSrv->GetDesc(&vd);
        std::uint32_t flags = IsSRGBFormat(vd.Format) ? 1u : 0u;
        if (groomAttrSrv != nullptr) flags |= 2u;
        if (isSoftAlphaGroom || isScalpCap) flags |= 4u;
        if (isScalpCap) flags |= 8u;
        else if (headHair) flags |= 16u;

        GroomEyeCBData cb{};
        cb.geWidth = dim;
        cb.geHeight = dim;
        cb.geFlags = flags;
        cb.geRootDarkening = std::clamp(rootDarkening, 0.0f, 2.0f);
        cb.geTargetSrgb[0] = std::clamp(targetTintSrgb[0], 0.02f, 0.99f);
        cb.geTargetSrgb[1] = std::clamp(targetTintSrgb[1], 0.02f, 0.99f);
        cb.geTargetSrgb[2] = std::clamp(targetTintSrgb[2], 0.02f, 0.99f);
        cb.geSilverRatio = std::clamp(silverRatio, 0.0f, 1.0f);
        cb.geStrandVar = std::clamp(strandVariation, 0.0f, 1.0f);
        cb.geEyeBrightness = std::clamp(alphaScale, 0.05f, 3.50f);

        {
            CSStateGuard csGuard(ctx);
            ID3D11UnorderedAccessView* nullUav[1] = { nullptr };
            ID3D11ShaderResourceView*  nullSrvs[2] = { nullptr, nullptr };

            ctx->UpdateSubresource(cbGroomEye_.Get(), 0, nullptr, &cb, 0, 0);
            ID3D11Buffer* cbs[3] = { cbCompose_.Get(), cbMipBC7_.Get(), cbGroomEye_.Get() };
            ctx->CSSetConstantBuffers(0, 3, cbs);
            ID3D11SamplerState* samps[2] = { sampWrap_.Get(), sampClamp_.Get() };
            ctx->CSSetSamplers(0, 2, samps);

            ID3D11ShaderResourceView* srvs[2] = { groomDiffSrv, groomAttrSrv ? groomAttrSrv : dummyBlackSrv_.Get() };
            ID3D11UnorderedAccessView* u0 = scratchBase_.uav[startMip].Get();
            ctx->CSSetShader(csGroom_.Get(), nullptr, 0);
            ctx->CSSetShaderResources(0, 2, srvs);
            ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
            UINT g0 = std::max(1u, (dim + 7u) / 8u);
            ctx->Dispatch(g0, g0, 1);
            ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
            ctx->CSSetShaderResources(0, 2, nullSrvs);

            const bool useHairMask=headHair && !isSoftAlphaGroom && !isScalpCap;
            const std::uint32_t mipMode = useHairMask ? 4u : ((isSoftAlphaGroom || isScalpCap) ? 3u : 2u);
            UINT sourceSize=0, sourceMips=0;
            if (useHairMask && vd.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D && vd.Texture2D.MostDetailedMip<sd.MipLevels) {
                const auto top=vd.Texture2D.MostDetailedMip;
                sourceSize=std::max(sd.Width,sd.Height)>>top;
                sourceMips=std::min(vd.Texture2D.MipLevels,sd.MipLevels-top);
                ctx->CSSetShaderResources(1,2,srvs);
            }
            ctx->CSSetShader(csDownsample_.Get(), nullptr, 0);
            for (UINT m = startMip; m + 1u < 12u; ++m) {
                UINT sw = std::max(1u, 2048u >> m);
                UINT dw = std::max(1u, 2048u >> (m + 1u));
                const float lod=sourceSize ? std::log2(static_cast<float>(sourceSize)/dw) : -1.f;
                const float maskLod=sourceMips>1 && lod>=0 && lod<=static_cast<float>(sourceMips-1) ? lod : -1.f;
                MipAndBC7CBData mcb{ sw, sw, dw, dw, mipMode, 0u, 0u, maskLod };
                ctx->UpdateSubresource(cbMipBC7_.Get(), 0, nullptr, &mcb, 0, 0);
                ID3D11ShaderResourceView* inS = scratchBase_.srv[m].Get();
                ID3D11UnorderedAccessView* outU = scratchBase_.uav[m + 1u].Get();
                ctx->CSSetShaderResources(0, 1, &inS);
                ctx->CSSetUnorderedAccessViews(0, 1, &outU, nullptr);
                UINT gx = std::max(1u, (dw + 7u) / 8u);
                ctx->Dispatch(gx, gx, 1);
                ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
                ctx->CSSetShaderResources(0, 1, nullSrvs);
            }

            if (useHairMask) ctx->CSSetShaderResources(1,2,nullSrvs);

            for (UINT dstMip = 0u; dstMip < outGroomTex.mips; ++dstMip) {
                UINT srcMip = startMip + dstMip;
                UINT mw = std::max(1u, 2048u >> srcMip);
                D3D11_BOX box{ 0u, 0u, 0u, mw, mw, 1u };
                ctx->CopySubresourceRegion(outGroomTex.tex.Get(), dstMip, 0, 0, 0, scratchBase_.tex[srcMip].Get(), 0, &box);
            }
        }
        return true;
    }

    // Real-time GPU Limbal-Preserving Iris Color & Exposure + Clear Limpid Ivory Sclera Composer
    bool ComposeEyeOnGPU(
        ID3D11DeviceContext* ctx,
        ID3D11ShaderResourceView* eyeDiffSrv,
        float eyeBrightness,
        float scleraGuard,
        DynamicRgbaMipTextureGPU& outEyeTex,
        std::string& err,
        float scleraBrightness = 1.0f,
        bool customEyeColor = false,
        const float customEyeSrgb[3] = nullptr)
    {
        if (!ctx || !eyeDiffSrv) { err = "invalid_eye_args"; return false; }
        ComPtr<ID3D11Device> dev;
        ctx->GetDevice(&dev);
        if (!EnsureInitialized(dev.Get(), err)) return false;
        if (!EnsureScratchAllocated(dev.Get(), err)) return false;

        UINT dim = 1024u;
        UINT startMip = 1u;
        if (!outEyeTex.AllocateIfNeeded(dev.Get(), dim, err)) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
        eyeDiffSrv->GetDesc(&vd);
        GroomEyeCBData cb{};
        cb.geWidth = dim;
        cb.geHeight = dim;
        cb.geFlags = IsSRGBFormat(vd.Format) ? 1u : 0u;
        if (customEyeColor && customEyeSrgb) {
            cb.geFlags |= 2u;
            cb.geTargetSrgb[0] = std::clamp(customEyeSrgb[0], 0.02f, 0.98f);
            cb.geTargetSrgb[1] = std::clamp(customEyeSrgb[1], 0.02f, 0.98f);
            cb.geTargetSrgb[2] = std::clamp(customEyeSrgb[2], 0.02f, 0.98f);
        }
        cb.geEyeBrightness = std::clamp(eyeBrightness, 0.45f, 2.20f);
        cb.geScleraGuard = std::clamp(scleraGuard, 0.28f, 1.50f);
        cb.gePad0 = std::clamp(scleraBrightness, 0.55f, 1.45f);

        {
            CSStateGuard csGuard(ctx);
            ID3D11UnorderedAccessView* nullUav[1] = { nullptr };
            ID3D11ShaderResourceView*  nullSrv[1] = { nullptr };

            ctx->UpdateSubresource(cbGroomEye_.Get(), 0, nullptr, &cb, 0, 0);
            ID3D11Buffer* cbs[3] = { cbCompose_.Get(), cbMipBC7_.Get(), cbGroomEye_.Get() };
            ctx->CSSetConstantBuffers(0, 3, cbs);
            ID3D11SamplerState* samps[2] = { sampWrap_.Get(), sampClamp_.Get() };
            ctx->CSSetSamplers(0, 2, samps);

            ID3D11ShaderResourceView* s0 = eyeDiffSrv;
            ID3D11UnorderedAccessView* u0 = scratchBase_.uav[startMip].Get();
            ctx->CSSetShader(csEye_.Get(), nullptr, 0);
            ctx->CSSetShaderResources(0, 1, &s0);
            ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
            UINT g0 = std::max(1u, (dim + 7u) / 8u);
            ctx->Dispatch(g0, g0, 1);
            ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
            ctx->CSSetShaderResources(0, 1, nullSrv);

            ctx->CSSetShader(csDownsample_.Get(), nullptr, 0);
            for (UINT m = startMip; m + 1u < 12u; ++m) {
                UINT sw = std::max(1u, 2048u >> m);
                UINT dw = std::max(1u, 2048u >> (m + 1u));
                MipAndBC7CBData mcb{ sw, sw, dw, dw, 0u, 0u, 0u, 0u };
                ctx->UpdateSubresource(cbMipBC7_.Get(), 0, nullptr, &mcb, 0, 0);
                ID3D11ShaderResourceView* inS = scratchBase_.srv[m].Get();
                ID3D11UnorderedAccessView* outU = scratchBase_.uav[m + 1u].Get();
                ctx->CSSetShaderResources(0, 1, &inS);
                ctx->CSSetUnorderedAccessViews(0, 1, &outU, nullptr);
                UINT gx = std::max(1u, (dw + 7u) / 8u);
                ctx->Dispatch(gx, gx, 1);
                ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
                ctx->CSSetShaderResources(0, 1, nullSrv);
            }

            for (UINT dstMip = 0u; dstMip < outEyeTex.mips; ++dstMip) {
                UINT srcMip = startMip + dstMip;
                UINT mw = std::max(1u, 2048u >> srcMip);
                D3D11_BOX box{ 0u, 0u, 0u, mw, mw, 1u };
                ctx->CopySubresourceRegion(outEyeTex.tex.Get(), dstMip, 0, 0, 0, scratchBase_.tex[srcMip].Get(), 0, &box);
            }
        }
        return true;
    }
};

} // namespace agy_m2
