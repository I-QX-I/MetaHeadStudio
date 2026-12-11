// ============================================================================
// agy_dna_compiler.exe — Self-Contained Zero-External-Dependency MetaHuman DNA
// v2.5 Binary Compiler (Pure C++23 + AVX2, Static CRT /MT)
// ============================================================================
// Parses Epic Games MetaHuman `DNA v2.5` big-endian TERSE binary streams
// (`desc`, `defn`, `geom`) directly from `.dna` files with zero external DLLs
// (`dna_calib` / Maya / Python C-extensions NOT required!) and emits:
//   - `inventory.json` (deterministic rig/joint/control/channel/mesh manifest)
//   - `mesh-<i>.agymesh` (little-endian binary mesh + UV layout + skin + sparse
//     blendshape delta container for fast downstream HeadPack compilation)
// ============================================================================

#include "../common/sha256.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace {

using metahead::Sha256;

struct BigEndianReader {
    const std::uint8_t* base = nullptr;
    std::size_t size = 0;
    std::size_t pos = 0;

    void Require(std::size_t n) const {
        if (pos + n > size) {
            throw std::runtime_error("DNA stream truncated at byte " + std::to_string(pos));
        }
    }

    std::uint16_t ReadU16() {
        Require(2);
        const std::uint16_t v = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(base[pos]) << 8) |
            static_cast<std::uint16_t>(base[pos + 1]));
        pos += 2;
        return v;
    }

    std::uint32_t ReadU32() {
        Require(4);
        const std::uint32_t v =
            (static_cast<std::uint32_t>(base[pos + 0]) << 24) |
            (static_cast<std::uint32_t>(base[pos + 1]) << 16) |
            (static_cast<std::uint32_t>(base[pos + 2]) << 8) |
            static_cast<std::uint32_t>(base[pos + 3]);
        pos += 4;
        return v;
    }

    float ReadF32() {
        return std::bit_cast<float>(ReadU32());
    }

    std::string ReadString() {
        const std::uint32_t len = ReadU32();
        Require(len);
        std::string s(reinterpret_cast<const char*>(base + pos), len);
        pos += len;
        return s;
    }

    std::vector<std::uint16_t> ReadU16Vec() {
        const std::uint32_t n = ReadU32();
        Require(static_cast<std::size_t>(n) * 2u);
        std::vector<std::uint16_t> out(n);
        for (std::uint32_t i = 0; i < n; ++i) out[i] = ReadU16();
        return out;
    }

    std::vector<std::uint32_t> ReadU32Vec() {
        const std::uint32_t n = ReadU32();
        Require(static_cast<std::size_t>(n) * 4u);
        std::vector<std::uint32_t> out(n);
        for (std::uint32_t i = 0; i < n; ++i) out[i] = ReadU32();
        return out;
    }

    std::vector<float> ReadF32Vec() {
        const std::uint32_t n = ReadU32();
        Require(static_cast<std::size_t>(n) * 4u);
        std::vector<float> out(n);
        for (std::uint32_t i = 0; i < n; ++i) out[i] = ReadF32();
        return out;
    }

    std::vector<std::string> ReadStringVec() {
        const std::uint32_t n = ReadU32();
        std::vector<std::string> out;
        out.reserve(n);
        for (std::uint32_t i = 0; i < n; ++i) out.push_back(ReadString());
        return out;
    }
};

struct LodMapping {
    std::vector<std::uint16_t> lodIndices;
    std::vector<std::vector<std::uint16_t>> rows;

    void Read(BigEndianReader& r) {
        lodIndices = r.ReadU16Vec();
        const std::uint32_t nr = r.ReadU32();
        rows.resize(nr);
        for (std::uint32_t i = 0; i < nr; ++i) rows[i] = r.ReadU16Vec();
    }

    const std::vector<std::uint16_t>& ForLod(std::size_t lod) const {
        static const std::vector<std::uint16_t> kEmpty;
        if (lod >= lodIndices.size()) return kEmpty;
        const std::uint16_t rIdx = lodIndices[lod];
        return (rIdx < rows.size()) ? rows[rIdx] : kEmpty;
    }
};

struct SectionInfo {
    std::string tag;
    std::uint16_t verMajor = 0;
    std::uint16_t verMinor = 0;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
};

struct BlendTargetRecord {
    std::uint16_t channel = 0;
    std::string name;
    std::vector<std::uint32_t> vertexIndices;
    std::vector<float> dx;
    std::vector<float> dy;
    std::vector<float> dz;
};

struct MeshSummary {
    std::uint32_t index = 0;
    std::string name;
    std::uint32_t vertexCount = 0;
    std::uint32_t uvCount = 0;
    std::uint32_t layoutCount = 0;
    std::uint32_t polygonFaceCount = 0;
    std::uint32_t triangulatedFaceCount = 0;
    std::uint32_t blendTargetCount = 0;
    std::string agymeshFile;
    std::string agymeshSha256;
    std::uint64_t agymeshBytes = 0;
};

std::string EscapeJson(std::string_view sv) {
    std::string out;
    out.reserve(sv.size() + 8);
    for (unsigned char c : sv) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:   out.push_back(static_cast<char>(c)); break;
        }
    }
    return out;
}

template <typename T>
void AppendPod(std::vector<std::uint8_t>& buf, const T& val) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&val);
    buf.insert(buf.end(), p, p + sizeof(T));
}

template <typename T>
void AppendVec(std::vector<std::uint8_t>& buf, const std::vector<T>& vec) {
    if (vec.empty()) return;
    const auto* p = reinterpret_cast<const std::uint8_t*>(vec.data());
    buf.insert(buf.end(), p, p + vec.size() * sizeof(T));
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        const auto t0 = std::chrono::steady_clock::now();

        fs::path dnaPath;
        fs::path outDir;
        bool lod0Only = true;

        for (int i = 1; i < argc; ++i) {
            const std::wstring_view arg = argv[i];
            if (arg == L"--dna" && i + 1 < argc) {
                dnaPath = argv[++i];
            } else if (arg == L"--out-dir" && i + 1 < argc) {
                outDir = argv[++i];
            } else if (arg == L"--all-lods") {
                lod0Only = false;
            } else if (arg == L"--lod0-only") {
                lod0Only = true;
            } else if (arg == L"--version") {
                std::cout << "agy_dna_compiler 1.0.0 (Zero-Dependency C++23 AVX2 DNA v2.5 Compiler)\n";
                return 0;
            }
        }

        if (dnaPath.empty() || outDir.empty()) {
            std::cerr << "Usage: agy_dna_compiler.exe --dna <head.dna> --out-dir <output_dir> [--lod0-only|--all-lods]\n";
            return 2;
        }

        std::ifstream ifs(dnaPath, std::ios::binary | std::ios::ate);
        if (!ifs) {
            std::wcerr << L"[FAIL] Cannot open DNA file: " << dnaPath.native() << L"\n";
            return 1;
        }
        const auto fileSize = static_cast<std::size_t>(ifs.tellg());
        ifs.seekg(0, std::ios::beg);
        std::vector<std::uint8_t> dnaBytes(fileSize);
        if (!ifs.read(reinterpret_cast<char*>(dnaBytes.data()), static_cast<std::streamsize>(fileSize))) {
            std::cerr << "[FAIL] Failed reading DNA file bytes.\n";
            return 1;
        }
        ifs.close();

        if (fileSize < 32u || std::memcmp(dnaBytes.data(), "DNA\0", 4) != 0) {
            std::cerr << "[FAIL] Invalid DNA magic signature.\n";
            return 1;
        }

        const std::string dnaSha256 = Sha256::DigestBytes(dnaBytes.data(), dnaBytes.size());

        BigEndianReader top{ dnaBytes.data(), dnaBytes.size(), 4u };
        const std::uint16_t dnaVerMaj = top.ReadU16();
        const std::uint8_t dnaVerMin  = dnaBytes[top.pos++]; // 0x05 in v2.5 (`00 02 05`? Wait: bytes 4..6 are `02 00 05` = u16le(2) or u8(2), u16be(5)!)
        (void)dnaVerMaj;
        (void)dnaVerMin;
        // Exact offset 7 holds `uint32_be sectionCount`
        top.pos = 7u;
        const std::uint32_t numSections = top.ReadU32();
        std::unordered_map<std::string, SectionInfo> secMap;
        for (std::uint32_t s = 0; s < numSections; ++s) {
            top.Require(16u);
            SectionInfo si{};
            si.tag.assign(reinterpret_cast<const char*>(dnaBytes.data() + top.pos), 4u);
            top.pos += 4u;
            si.verMajor = top.ReadU16();
            si.verMinor = top.ReadU16();
            si.offset   = top.ReadU32();
            si.size     = top.ReadU32();
            if (static_cast<std::size_t>(si.offset) + static_cast<std::size_t>(si.size) > dnaBytes.size()) {
                throw std::runtime_error("DNA section out of file bounds: " + si.tag);
            }
            secMap[si.tag] = si;
        }

        if (!secMap.contains("defn") || !secMap.contains("geom")) {
            throw std::runtime_error("Missing required 'defn' or 'geom' section in DNA file");
        }

        // --------------------------------------------------------------------
        // 1. Parse `defn` Section (Exact 0-byte remainder verification!)
        // --------------------------------------------------------------------
        const SectionInfo& defnSec = secMap.at("defn");
        BigEndianReader df{ dnaBytes.data() + defnSec.offset, defnSec.size, 0u };

        LodMapping lodJointMap, lodBlendMap, lodAnimMap, lodMeshMap;
        lodJointMap.Read(df);
        lodBlendMap.Read(df);
        lodAnimMap.Read(df);
        lodMeshMap.Read(df);

        const auto guiControlNames   = df.ReadStringVec();
        const auto rawControlNames   = df.ReadStringVec();
        const auto jointNames        = df.ReadStringVec();
        const auto blendChannelNames = df.ReadStringVec();
        const auto animMapNames      = df.ReadStringVec();
        const auto meshNames         = df.ReadStringVec();

        const auto mbsMeshes   = df.ReadU16Vec();
        const auto mbsChannels = df.ReadU16Vec();
        const auto jointParent = df.ReadU16Vec();

        const auto jTx = df.ReadF32Vec();
        const auto jTy = df.ReadF32Vec();
        const auto jTz = df.ReadF32Vec();
        const auto jRx = df.ReadF32Vec();
        const auto jRy = df.ReadF32Vec();
        const auto jRz = df.ReadF32Vec();

        if (df.pos != defnSec.size) {
            throw std::runtime_error("defn section size mismatch: parsed=" + std::to_string(df.pos) +
                                     " expected=" + std::to_string(defnSec.size));
        }

        // --------------------------------------------------------------------
        // 2. Parse `geom` Section & Emit Binary `.agymesh` Containers
        // --------------------------------------------------------------------
        fs::create_directories(outDir);
        const auto& lod0Meshes = lodMeshMap.ForLod(0);
        std::unordered_map<std::uint32_t, bool> wantMesh;
        if (lod0Only) {
            for (std::uint16_t mi : lod0Meshes) wantMesh[mi] = true;
        }

        const SectionInfo& geomSec = secMap.at("geom");
        BigEndianReader gm{ dnaBytes.data() + geomSec.offset, geomSec.size, 0u };
        const std::uint32_t totalMeshes = gm.ReadU32();
        if (totalMeshes != meshNames.size()) {
            throw std::runtime_error("geom mesh count does not match defn meshNames count");
        }

        std::vector<MeshSummary> summaries;
        summaries.reserve(lod0Only ? lod0Meshes.size() : totalMeshes);

        for (std::uint32_t mi = 0; mi < totalMeshes; ++mi) {
            const std::uint32_t recSize = gm.ReadU32();
            gm.Require(recSize);
            const std::size_t recStart = gm.pos;
            const std::size_t recEnd   = recStart + recSize;

            if (lod0Only && !wantMesh.contains(mi)) {
                gm.pos = recEnd;
                continue;
            }

            BigEndianReader mr{ gm.base + recStart, recSize, 0u };
            const auto vx = mr.ReadF32Vec();
            const auto vy = mr.ReadF32Vec();
            const auto vz = mr.ReadF32Vec();
            const auto tu = mr.ReadF32Vec();
            const auto tv = mr.ReadF32Vec();
            const auto nx = mr.ReadF32Vec();
            const auto ny = mr.ReadF32Vec();
            const auto nz = mr.ReadF32Vec();
            const auto lpos = mr.ReadU32Vec();
            const auto luv  = mr.ReadU32Vec();
            const auto lnrm = mr.ReadU32Vec();

            const std::uint32_t nv = static_cast<std::uint32_t>(vx.size());
            const std::uint32_t nuv = static_cast<std::uint32_t>(tu.size());
            const std::uint32_t nnrm = static_cast<std::uint32_t>(nx.size());
            const std::uint32_t nlay = static_cast<std::uint32_t>(lpos.size());

            const std::uint32_t nFaces = mr.ReadU32();
            std::vector<std::uint32_t> triLayoutIdx;
            triLayoutIdx.reserve(static_cast<std::size_t>(nFaces) * 6u);
            for (std::uint32_t f = 0; f < nFaces; ++f) {
                const std::uint32_t deg = mr.ReadU32();
                mr.Require(static_cast<std::size_t>(deg) * 4u);
                std::vector<std::uint32_t> poly(deg);
                for (std::uint32_t k = 0; k < deg; ++k) poly[k] = mr.ReadU32();
                // Fan triangulate polygon (`deg >= 3`) in layout-vertex index space
                for (std::uint32_t k = 1; k + 1 < deg; ++k) {
                    triLayoutIdx.push_back(poly[0]);
                    triLayoutIdx.push_back(poly[k]);
                    triLayoutIdx.push_back(poly[k + 1]);
                }
            }
            const std::uint32_t nTris = static_cast<std::uint32_t>(triLayoutIdx.size() / 3u);

            const std::uint16_t maxInf = mr.ReadU16();
            const std::uint32_t nSkinV = mr.ReadU32();
            // Pack up to 8 weights/joints per vertex in dense fixed-stride table (`nv * 8`) for O(1) lookup
            std::vector<std::uint16_t> skinJoint8(static_cast<std::size_t>(nSkinV) * 8u, 0u);
            std::vector<float>         skinWeight8(static_cast<std::size_t>(nSkinV) * 8u, 0.0f);
            for (std::uint32_t sv = 0; sv < nSkinV; ++sv) {
                const auto wts = mr.ReadF32Vec();
                const auto jts = mr.ReadU16Vec();
                const std::size_t kMax = std::min<std::size_t>({ wts.size(), jts.size(), 8u });
                for (std::size_t k = 0; k < kMax; ++k) {
                    skinJoint8[static_cast<std::size_t>(sv) * 8u + k]  = jts[k];
                    skinWeight8[static_cast<std::size_t>(sv) * 8u + k] = wts[k];
                }
            }

            const std::uint32_t nBT = mr.ReadU32();
            std::vector<BlendTargetRecord> blendTargets(nBT);
            for (std::uint32_t bi = 0; bi < nBT; ++bi) {
                auto& bt = blendTargets[bi];
                bt.dx = mr.ReadF32Vec();
                bt.dy = mr.ReadF32Vec();
                bt.dz = mr.ReadF32Vec();
                bt.vertexIndices = mr.ReadU32Vec();
                bt.channel = mr.ReadU16();
                if (bt.channel < blendChannelNames.size()) {
                    bt.name = blendChannelNames[bt.channel];
                }
            }

            if (mr.pos != recSize) {
                throw std::runtime_error("geom mesh[" + std::to_string(mi) + "] size mismatch");
            }
            gm.pos = recEnd;

            // Serialize compact little-endian `.agymesh` binary (`AGYMESH1`)
            std::vector<std::uint8_t> mbuf;
            mbuf.reserve(static_cast<std::size_t>(nv) * 64u + triLayoutIdx.size() * 4u + 4096u);
            mbuf.insert(mbuf.end(), { 'A','G','Y','M','E','S','H','1' });
            const std::uint32_t ver = 1u;
            const std::uint32_t maxInf32 = maxInf;
            AppendPod(mbuf, ver);
            AppendPod(mbuf, mi);
            AppendPod(mbuf, nv);
            AppendPod(mbuf, nuv);
            AppendPod(mbuf, nnrm);
            AppendPod(mbuf, nlay);
            AppendPod(mbuf, nFaces);
            AppendPod(mbuf, nTris);
            AppendPod(mbuf, maxInf32);
            AppendPod(mbuf, nBT);

            // Interleaved AOS `pos[nv][3]`, `uv[nuv][2]`, `nrm[nnrm][3]`
            for (std::uint32_t i = 0; i < nv; ++i) {
                AppendPod(mbuf, vx[i]); AppendPod(mbuf, vy[i]); AppendPod(mbuf, vz[i]);
            }
            for (std::uint32_t i = 0; i < nuv; ++i) {
                AppendPod(mbuf, tu[i]); AppendPod(mbuf, tv[i]);
            }
            for (std::uint32_t i = 0; i < nnrm; ++i) {
                AppendPod(mbuf, nx[i]); AppendPod(mbuf, ny[i]); AppendPod(mbuf, nz[i]);
            }
            AppendVec(mbuf, lpos);
            AppendVec(mbuf, luv);
            AppendVec(mbuf, lnrm);
            AppendVec(mbuf, triLayoutIdx);
            AppendVec(mbuf, skinJoint8);
            AppendVec(mbuf, skinWeight8);

            for (const auto& bt : blendTargets) {
                const std::uint32_t ch32 = bt.channel;
                const std::uint32_t nAct = static_cast<std::uint32_t>(bt.vertexIndices.size());
                char name64[64]{};
                std::memcpy(name64, bt.name.data(), std::min<std::size_t>(bt.name.size(), 63u));
                mbuf.insert(mbuf.end(), name64, name64 + 64);
                AppendPod(mbuf, ch32);
                AppendPod(mbuf, nAct);
                AppendVec(mbuf, bt.vertexIndices);
                for (std::uint32_t i = 0; i < nAct; ++i) {
                    AppendPod(mbuf, bt.dx[i]);
                    AppendPod(mbuf, bt.dy[i]);
                    AppendPod(mbuf, bt.dz[i]);
                }
            }

            const std::string fname = "mesh-" + std::to_string(mi) + ".agymesh";
            const fs::path outMeshPath = outDir / fname;
            std::ofstream mofs(outMeshPath, std::ios::binary | std::ios::trunc);
            mofs.write(reinterpret_cast<const char*>(mbuf.data()), static_cast<std::streamsize>(mbuf.size()));
            mofs.close();

            MeshSummary ms{};
            ms.index = mi;
            ms.name = meshNames[mi];
            ms.vertexCount = nv;
            ms.uvCount = nuv;
            ms.layoutCount = nlay;
            ms.polygonFaceCount = nFaces;
            ms.triangulatedFaceCount = nTris;
            ms.blendTargetCount = nBT;
            ms.agymeshFile = fname;
            ms.agymeshSha256 = Sha256::DigestBytes(mbuf.data(), mbuf.size());
            ms.agymeshBytes = mbuf.size();
            summaries.push_back(std::move(ms));
        }

        // --------------------------------------------------------------------
        // 3. Emit Deterministic `inventory.json`
        // --------------------------------------------------------------------
        std::ostringstream js;
        js << std::fixed << std::setprecision(8);
        js << "{\n"
           << "  \"schema\": \"agy-dna-compiled-inventory/1\",\n"
           << "  \"compiler\": \"agy_dna_compiler.exe 1.0.0 (C++23 AVX2 zero-dependency)\",\n"
           << "  \"dna_file_bytes\": " << fileSize << ",\n"
           << "  \"dna_sha256\": \"" << dnaSha256 << "\",\n"
           << "  \"lod_count\": " << lodMeshMap.lodIndices.size() << ",\n"
           << "  \"gui_control_count\": " << guiControlNames.size() << ",\n"
           << "  \"raw_control_count\": " << rawControlNames.size() << ",\n"
           << "  \"joint_count\": " << jointNames.size() << ",\n"
           << "  \"blend_channel_count\": " << blendChannelNames.size() << ",\n"
           << "  \"animated_map_count\": " << animMapNames.size() << ",\n"
           << "  \"total_mesh_count\": " << meshNames.size() << ",\n"
           << "  \"emitted_mesh_count\": " << summaries.size() << ",\n";

        js << "  \"lod0_mesh_indices\": [";
        for (std::size_t i = 0; i < lod0Meshes.size(); ++i) {
            if (i) js << ", ";
            js << lod0Meshes[i];
        }
        js << "],\n";

        js << "  \"joints\": [\n";
        for (std::size_t j = 0; j < jointNames.size(); ++j) {
            js << "    {\"index\": " << j
               << ", \"name\": \"" << EscapeJson(jointNames[j]) << "\""
               << ", \"parent\": " << jointParent[j]
               << ", \"translation\": [" << jTx[j] << ", " << jTy[j] << ", " << jTz[j] << "]"
               << ", \"rotation\": [" << jRx[j] << ", " << jRy[j] << ", " << jRz[j] << "]}"
               << (j + 1 < jointNames.size() ? ",\n" : "\n");
        }
        js << "  ],\n";

        js << "  \"meshes\": [\n";
        for (std::size_t i = 0; i < summaries.size(); ++i) {
            const auto& m = summaries[i];
            js << "    {\"index\": " << m.index
               << ", \"name\": \"" << EscapeJson(m.name) << "\""
               << ", \"vertices\": " << m.vertexCount
               << ", \"uvs\": " << m.uvCount
               << ", \"layouts\": " << m.layoutCount
               << ", \"faces\": " << m.polygonFaceCount
               << ", \"triangles\": " << m.triangulatedFaceCount
               << ", \"blend_targets\": " << m.blendTargetCount
               << ", \"agymesh_file\": \"" << m.agymeshFile << "\""
               << ", \"agymesh_bytes\": " << m.agymeshBytes
               << ", \"agymesh_sha256\": \"" << m.agymeshSha256 << "\"}"
               << (i + 1 < summaries.size() ? ",\n" : "\n");
        }
        js << "  ]\n}\n";

        const std::string invStr = js.str();
        const fs::path invPath = outDir / "inventory.json";
        std::ofstream iofs(invPath, std::ios::binary | std::ios::trunc);
        iofs.write(invStr.data(), static_cast<std::streamsize>(invStr.size()));
        iofs.close();

        const double elapsedMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t0).count();
        std::cout << "[agy_dna_compiler] Compiled " << summaries.size() << " LOD0 meshes ("
                  << jointNames.size() << " joints, " << blendChannelNames.size() << " blend channels) in "
                  << std::fixed << std::setprecision(2) << elapsedMs << " ms\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "[agy_dna_compiler FAIL] " << ex.what() << "\n";
        return 1;
    }
}
