// Deterministic build-time HLSL -> DXBC compute shader compiler for MetaHead GPU Composer.
// Compiles every compute kernel in `hlsl_kernels.h` at build time (`D3DCOMPILE_OPTIMIZATION_LEVEL3`)
// into a timestamp-free, path-free C++ header (`agy_m2_precompiled_shaders.h`) so Skyrim startup
// and first MetaHead equip incur 0 ms of runtime FXC compilation.

#include "hlsl_kernels.h"

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

std::uint64_t ComputeFnv1a64(const char* text, std::size_t len) noexcept {
    std::uint64_t h = 14695981039346656037ull;
    for (std::size_t i = 0; i < len; ++i) {
        h ^= static_cast<unsigned char>(text[i]);
        h *= 1099511628211ull;
    }
    return h;
}

struct KernelSpec {
    const char* entry;
    const char* symbol;
    const char* source=agy_m2::kAgyM2ComputeHlsl;
};

constexpr std::array<KernelSpec, 8> kKernels = {{
    { "SniffBodyStatsCS",          "kDxbc_SniffBodyStatsCS"          },
    { "BuildBodyLowFreqCS",        "kDxbc_BuildBodyLowFreqCS"        },
    { "ComposeHeadMips0CS",        "kDxbc_ComposeHeadMips0CS"        },
    { "DownsampleMipCS",           "kDxbc_DownsampleMipCS"           },
    { "CompressBC7Mode6CS",        "kDxbc_CompressBC7Mode6CS"        },
    { "ComposeTorsoOverlayDemoCS", "kDxbc_ComposeTorsoOverlayDemoCS" },
    { "ComposeGroomFiberCS",       "kDxbc_ComposeGroomFiberCS"       },
    { "ComposeEyeIrisCS",          "kDxbc_ComposeEyeIrisCS"          },
}};

} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || !argv[1] || !argv[1][0]) {
        std::cerr << "Usage: agy_m2_shader_compiler <output_header_path>\n";
        return 2;
    }
    const std::string outPath = argv[1];
    const std::size_t hlslLen = std::strlen(agy_m2::kAgyM2ComputeHlsl);
    const std::uint64_t sourceHash = ComputeFnv1a64(agy_m2::kAgyM2ComputeHlsl, hlslLen);

    std::ostringstream oss;
    oss << "// Auto-generated deterministic DXBC compute shader cache. Do not edit by hand.\n"
        << "#pragma once\n\n"
        << "#include <cstddef>\n"
        << "#include <cstdint>\n"
        << "#include <cstring>\n\n"
        << "namespace agy_m2::precompiled {\n\n"
        << "inline constexpr std::uint64_t kHlslSourceFnv1a64 = 0x"
        << std::hex;
    oss.width(16);
    oss.fill('0');
    oss << sourceHash << std::dec << "ull;\n"
        << "inline constexpr std::size_t kHlslSourceLength = " << hlslLen << "u;\n\n";

    std::vector<std::size_t> blobSizes;
    blobSizes.reserve(kKernels.size());

    for (const auto& k : kKernels) {
        ComPtr<ID3DBlob> blob;
        ComPtr<ID3DBlob> errBlob;
        const HRESULT hr = D3DCompile(
            k.source,
            std::strlen(k.source),
            "AgyM2Kernels.hlsl",
            nullptr,
            nullptr,
            k.entry,
            "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3,
            0,
            &blob,
            &errBlob);
        if (FAILED(hr) || !blob || blob->GetBufferSize() == 0) {
            std::cerr << "D3DCompile failed for " << k.entry << " (hr=0x"
                      << std::hex << static_cast<unsigned long>(hr) << std::dec << ")\n";
            if (errBlob && errBlob->GetBufferPointer()) {
                std::cerr.write(static_cast<const char*>(errBlob->GetBufferPointer()),
                                static_cast<std::streamsize>(errBlob->GetBufferSize()));
                std::cerr << "\n";
            }
            return 1;
        }
        const auto* bytes = static_cast<const std::uint8_t*>(blob->GetBufferPointer());
        const std::size_t sz = blob->GetBufferSize();
        blobSizes.push_back(sz);

        oss << "inline constexpr std::uint8_t " << k.symbol << "[" << sz << "] = {\n";
        char hexBuf[8]{};
        for (std::size_t i = 0; i < sz; ++i) {
            if ((i % 16u) == 0u) oss << "    ";
            std::snprintf(hexBuf, sizeof(hexBuf), "0x%02X", static_cast<unsigned>(bytes[i]));
            oss << hexBuf;
            if (i + 1u < sz) oss << ',';
            if ((i % 16u) == 15u || i + 1u == sz) oss << '\n';
            else oss << ' ';
        }
        oss << "};\n\n";
    }

    oss << "inline bool FindComputeShaderBytecode(const char* entry, const void*& outData, std::size_t& outSize) noexcept {\n"
        << "    if (!entry) return false;\n";
    for (std::size_t i = 0; i < kKernels.size(); ++i) {
        oss << "    if (std::strcmp(entry, \"" << kKernels[i].entry << "\") == 0) {\n"
            << "        outData = " << kKernels[i].symbol << ";\n"
            << "        outSize = sizeof(" << kKernels[i].symbol << ");\n"
            << "        return true;\n"
            << "    }\n";
    }
    oss << "    return false;\n"
        << "}\n\n"
        << "} // namespace agy_m2::precompiled\n";

    const std::string content = oss.str();

    // Avoid rewriting unchanged output so incremental builds stay clean.
    {
        std::ifstream existing(outPath, std::ios::binary);
        if (existing) {
            std::string prev((std::istreambuf_iterator<char>(existing)), std::istreambuf_iterator<char>());
            if (prev == content) return 0;
        }
    }

    std::ofstream ofs(outPath, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        std::cerr << "Failed to open output header for writing: " << outPath << "\n";
        return 1;
    }
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!ofs.good()) {
        std::cerr << "Failed while writing output header: " << outPath << "\n";
        return 1;
    }
    return 0;
}
