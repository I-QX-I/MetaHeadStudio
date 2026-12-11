#pragma once
// ============================================================================
// AGY-M3 Core Geometry, Universal Seam, 24-Ch 9-Part Sculpt, Bone-Space Neck
// Tilt Damper & Compound Expression Anti-Clip Engine (Pure C++23 / AVX2)
// Shared between offline test suite (`agy_m3_geometry_test.exe`) and runtime
// SKSE plugin (`MetaHeadGeometryEngine.dll`).
// ============================================================================

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <string>
#include <span>
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace agy_m3 {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    constexpr Vec3 operator+(const Vec3& o) const noexcept { return { x + o.x, y + o.y, z + o.z }; }
    constexpr Vec3 operator-(const Vec3& o) const noexcept { return { x - o.x, y - o.y, z - o.z }; }
    constexpr Vec3 operator*(float s) const noexcept { return { x * s, y * s, z * s }; }
    constexpr Vec3& operator+=(const Vec3& o) noexcept { x += o.x; y += o.y; z += o.z; return *this; }
};

inline float Dot(const Vec3& a, const Vec3& b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 Cross(const Vec3& a, const Vec3& b) noexcept {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

inline float Length(const Vec3& v) noexcept {
    return std::sqrt(Dot(v, v));
}

struct Mat3 {
    float m[3][3] = {
        { 1.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f }
    };

    static constexpr Mat3 Identity() noexcept { return Mat3{}; }

    Vec3 Mul(const Vec3& v) const noexcept {
        return {
            m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
            m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
            m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z
        };
    }

    Mat3 Transpose() const noexcept {
        Mat3 r{};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                r.m[i][j] = m[j][i];
        return r;
    }

    Mat3 operator*(const Mat3& b) const noexcept {
        Mat3 r{};
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                r.m[i][j] = m[i][0] * b.m[0][j] + m[i][1] * b.m[1][j] + m[i][2] * b.m[2][j];
            }
        }
        return r;
    }
};

struct Mat4 {
    float m[4][4] = {
        { 1.0f, 0.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f, 0.0f },
        { 0.0f, 0.0f, 0.0f, 1.0f }
    };

    static constexpr Mat4 Identity() noexcept { return Mat4{}; }

    Vec3 TransformPoint(const Vec3& p) const noexcept {
        return {
            m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z + m[0][3],
            m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z + m[1][3],
            m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z + m[2][3]
        };
    }

    Mat3 Upper3x3() const noexcept {
        Mat3 r{};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                r.m[i][j] = m[i][j];
        return r;
    }

    Mat4 operator*(const Mat4& b) const noexcept {
        Mat4 r{};
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                r.m[i][j] = m[i][0] * b.m[0][j] + m[i][1] * b.m[1][j] +
                            m[i][2] * b.m[2][j] + m[i][3] * b.m[3][j];
            }
        }
        return r;
    }
};

inline Vec3 TransformDir(const Mat4& M, const Vec3& v) noexcept {
    return {
        M.m[0][0] * v.x + M.m[0][1] * v.y + M.m[0][2] * v.z,
        M.m[1][0] * v.x + M.m[1][1] * v.y + M.m[1][2] * v.z,
        M.m[2][0] * v.x + M.m[2][1] * v.y + M.m[2][2] * v.z
    };
}

// IEEE 802.3 CRC32 (matches Python zlib.crc32)
inline std::uint32_t Crc32Bytes(const std::uint8_t* data, std::size_t len) noexcept {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int k = 0; k < 8; ++k) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

#pragma pack(push, 1)
struct SculptFileHeader {
    char          magic[8];
    std::uint32_t version;
    std::uint32_t numParts;
    std::uint32_t numChannels;
    std::uint32_t numPresets;
    std::uint32_t numFree;
    std::uint32_t numCollar;
    std::uint32_t neckCrc32;
    float         anticlipRatios[7];
};
static_assert(sizeof(SculptFileHeader) == 64);

struct SparseDeltaEntry {
    std::uint16_t v;
    std::int16_t  qx;
    std::int16_t  qy;
    std::int16_t  qz;
};
static_assert(sizeof(SparseDeltaEntry) == 8);
#pragma pack(pop)

struct SparseDeltaBlock {
    float                         scale = 0.0f;
    std::vector<SparseDeltaEntry> entries;
};

struct PartDefinition {
    std::string       name;
    std::vector<Vec3> restPos;
};

struct SculptPreset {
    std::string            name;
    std::array<float, 24>  weights{};
};

inline constexpr std::array<const char*, 24> kStandardSculptChannels = {
#define MH_SCULPT_CHANNEL(name) #name,
#include "../../include/MetaHeadStudio/SculptChannels.inc"
#undef MH_SCULPT_CHANNEL
};

inline constexpr std::size_t kMaxHeadParts      = 32u;
inline constexpr std::size_t kMaxNeckFree       = 1000u;
inline constexpr std::size_t kMaxNeckFreePadded = 1008u; // multiple of 8 for AVX2 FMA

#include "lower_neck_surface.inl"
#include "ear_aperture.inl"

struct CanonicalGeometryPack {
    LowerNeckSurface lowerNeck;
    EarAperture earAperture;
    bool                          loaded = false;
    SculptFileHeader              header{};
    std::size_t                   numFree = 946u;
    std::size_t                   freeStride = 960u;
    std::vector<float>            neckG;         // numFree * 52 float32 (row-major)
    std::vector<float>            skullFollow;   // unit skull translation with both collar constraints fixed
    std::vector<float>            neckGColMajor; // 52 * freeStride float32 (32-byte padded SoA columns for ~10 us AVX2 FMA!)

    std::array<Vec3, 26>          collarHeadRest{};
    std::array<float, 26>         collarAngles{};
    std::array<Vec3, 26>          ring1HeadRest{};
    std::array<Vec3, 26>          bodyInwardRest{};
    Mat4                          headBindSpine2{};
    Mat4                          headBindSpine2Inv{};
    std::array<Mat4, 3>           restBones{}; // 0=Spine2, 1=Neck, 2=Head

    std::vector<std::int16_t>     renderVertexClass; // nvHead (22,676 legacy or 22,643 V2)
    std::vector<std::uint16_t>    scalpToHeadRender; // 2,310

    std::vector<PartDefinition>   parts;        // Includes optional modular hair, brows and beard.
    std::vector<std::string>      channelNames; // 24 channels
    std::vector<SculptPreset>     presets;      // 5 presets

    // [channel][part]
    std::vector<std::vector<SparseDeltaBlock>> blocks;

    bool LoadFromMemory(
        const std::uint8_t* neckBytes,
        std::size_t neckLen,
        const std::uint8_t* sculptBytes,
        std::size_t sculptLen,
        std::string& outErr)
    {
        loaded = false;
        lowerNeck={};
        earAperture={};
        if (!sculptBytes || sculptLen < sizeof(SculptFileHeader)) {
            outErr = "SculptBasis.bin too small for header";
            return false;
        }

        std::memcpy(&header, sculptBytes, sizeof(SculptFileHeader));
        const bool isV3 = (std::memcmp(header.magic, "AGYSC003", 8) == 0 && header.version == 3u);
        const bool isV4 = (std::memcmp(header.magic, "AGYSC004", 8) == 0 && header.version == 4u);
        if (!isV3 && !isV4) {
            outErr = "Unsupported SculptBasis.bin magic or version";
            return false;
        }
        if (header.numParts == 0u || header.numParts > kMaxHeadParts ||
            header.numPresets > 64u ||
            header.numChannels != 24u || header.numCollar != 26u ||
            (isV3 && header.numFree != 946u) ||
            (isV4 && (header.numFree < 64u || header.numFree > kMaxNeckFree)))
        {
            outErr = "Unexpected dimensions in SculptBasis.bin";
            return false;
        }
        numFree = static_cast<std::size_t>(header.numFree);
        freeStride = isV3 ? 960u : ((numFree + 7u) & ~std::size_t{7u});
        if (!neckBytes || neckLen != numFree * 52u * sizeof(float)) {
            outErr = "Invalid NeckBasis_G.bin byte size";
            return false;
        }
        auto allFinite = [](const float* p, std::size_t count) noexcept {
            for (std::size_t i = 0; i < count; ++i) {
                if (!std::isfinite(p[i])) return false;
            }
            return true;
        };
        if (!allFinite(header.anticlipRatios, 7u)) {
            outErr = "Non-finite anticlipRatios in SculptBasis.bin";
            return false;
        }

        const std::uint32_t actualCrc = Crc32Bytes(neckBytes, neckLen);
        if (actualCrc != header.neckCrc32) {
            outErr = "NeckBasis_G.bin CRC32 mismatch against SculptBasis.bin";
            return false;
        }

        neckG.resize(numFree * 52u);
        std::memcpy(neckG.data(), neckBytes, neckLen);
        if (!allFinite(neckG.data(), neckG.size())) {
            outErr = "Non-finite float in NeckBasis_G.bin";
            return false;
        }

        // Pre-transpose into 52 x freeStride SoA columns so runtime solve vectorizes via 8-wide AVX2 FMA (~10 us)!
        neckGColMajor.assign(52u * freeStride, 0.0f);
        skullFollow.resize(numFree);
        for (std::size_t r = 0; r < numFree; ++r) {
            float collarFollow = 0.f;
            for (std::size_t c = 0; c < 52u; ++c) {
                neckGColMajor[c * freeStride + r] = neckG[r * 52u + c];
                collarFollow += neckG[r * 52u + c];
            }
            skullFollow[r] = std::clamp(1.f-collarFollow, 0.f, 1.f);
        }

        std::size_t cur = sizeof(SculptFileHeader);
        auto readRaw = [&](void* dst, std::size_t n) -> bool {
            if (cur > sculptLen || n > sculptLen - cur) return false;
            if (n > 0) std::memcpy(dst, sculptBytes + cur, n);
            cur += n;
            return true;
        };

        auto readMat4 = [&](Mat4& dst) -> bool {
            return readRaw(&dst.m[0][0], 16u * sizeof(float)) && allFinite(&dst.m[0][0], 16u);
        };

        if (!readRaw(collarHeadRest.data(), 26u * sizeof(Vec3)) ||
            !readRaw(collarAngles.data(), 26u * sizeof(float)) ||
            !readRaw(ring1HeadRest.data(), 26u * sizeof(Vec3)) ||
            !readRaw(bodyInwardRest.data(), 26u * sizeof(Vec3)) ||
            !allFinite(&collarHeadRest[0].x, 26u * 3u) ||
            !allFinite(collarAngles.data(), 26u) ||
            !allFinite(&ring1HeadRest[0].x, 26u * 3u) ||
            !allFinite(&bodyInwardRest[0].x, 26u * 3u) ||
            !readMat4(headBindSpine2) ||
            !readMat4(headBindSpine2Inv) ||
            !readMat4(restBones[0]) ||
            !readMat4(restBones[1]) ||
            !readMat4(restBones[2]))
        {
            outErr = "Invalid or truncated neck lookup section in SculptBasis.bin";
            return false;
        }

        std::uint32_t nvHeadClass = 0, nvScalpMap = 0;
        if (!readRaw(&nvHeadClass, 4) || !readRaw(&nvScalpMap, 4) ||
            (isV3 && nvHeadClass != 22676u) ||
            (isV4 && (nvHeadClass < 1000u || nvHeadClass > 65535u)) ||
            nvScalpMap != 2310u)
        {
            outErr = "Invalid head/scalp lookup counts in SculptBasis.bin";
            return false;
        }
        renderVertexClass.resize(nvHeadClass);
        scalpToHeadRender.resize(nvScalpMap);
        if (!readRaw(renderVertexClass.data(), nvHeadClass * sizeof(std::int16_t)) ||
            !readRaw(scalpToHeadRender.data(), nvScalpMap * sizeof(std::uint16_t)))
        {
            outErr = "Truncated vertex class / scalp map arrays";
            return false;
        }

        for (const auto index : scalpToHeadRender) {
            if (index >= nvHeadClass) { outErr = "Scalp lookup points outside the face"; return false; }
        }
        const auto freeLim = static_cast<std::int16_t>(numFree);
        for (const auto index : renderVertexClass) {
            if (!(index == -1 || (index >= 0 && index < freeLim) || (index >= 1000 && index < 1026))) {
                outErr = "Invalid face-to-neck vertex class"; return false;
            }
        }

        parts.clear();
        parts.resize(header.numParts);
        for (std::uint32_t p = 0; p < header.numParts; ++p) {
            char nameBuf[32]{};
            std::uint32_t nv = 0;
            if (!readRaw(nameBuf, 32) || !readRaw(&nv, 4) || nv == 0 || nv > 65535u) {
                outErr = "Invalid part descriptor in SculptBasis.bin";
                return false;
            }
            nameBuf[31] = '\0';
            parts[p].name = nameBuf;
            parts[p].restPos.resize(nv);
            if (!readRaw(parts[p].restPos.data(), static_cast<std::size_t>(nv) * sizeof(Vec3)) ||
                !allFinite(&parts[p].restPos[0].x, static_cast<std::size_t>(nv) * 3u))
            {
                outErr = "Invalid or truncated rest positions in SculptBasis.bin";
                return false;
            }
            for (const Vec3& v : parts[p].restPos) {
                if (std::abs(v.x) > 1.0e4f || std::abs(v.y) > 1.0e4f || std::abs(v.z) > 1.0e4f) {
                    outErr = "Out-of-range rest vertex coordinate in SculptBasis.bin";
                    return false;
                }
            }
        }
        if (parts[0].restPos.size() != nvHeadClass) {
            outErr = "SculptBasis.bin face part vertex count does not match renderVertexClass";
            return false;
        }

        channelNames.clear();
        channelNames.resize(header.numChannels);
        for (std::uint32_t c = 0; c < header.numChannels; ++c) {
            char cBuf[32]{};
            if (!readRaw(cBuf, 32)) {
                outErr = "Truncated channel names";
                return false;
            }
            cBuf[31] = '\0';
            if (std::strcmp(cBuf, kStandardSculptChannels[c]) != 0) {
                outErr = std::string("Sculpt channel #") + std::to_string(c) + " must be " + kStandardSculptChannels[c];
                return false;
            }
            channelNames[c] = cBuf;
        }

        presets.clear();
        presets.resize(header.numPresets);
        for (std::uint32_t pr = 0; pr < header.numPresets; ++pr) {
            char pBuf[64]{};
            if (!readRaw(pBuf, 64) ||
                !readRaw(presets[pr].weights.data(), 24u * sizeof(float)) ||
                !allFinite(presets[pr].weights.data(), 24u))
            {
                outErr = "Invalid or truncated preset table";
                return false;
            }
            pBuf[63] = '\0';
            presets[pr].name = pBuf;
        }

        blocks.assign(header.numChannels, std::vector<SparseDeltaBlock>(header.numParts));
        for (std::uint32_t c = 0; c < header.numChannels; ++c) {
            for (std::uint32_t p = 0; p < header.numParts; ++p) {
                float sc = 0.0f;
                std::uint32_t cnt = 0;
                const std::size_t partVerts = parts[p].restPos.size();
                if (!readRaw(&sc, 4) || !readRaw(&cnt, 4) || !std::isfinite(sc) || std::abs(sc) > 1.0f || cnt > partVerts) {
                    outErr = "Invalid sparse block header";
                    return false;
                }
                blocks[c][p].scale = sc;
                blocks[c][p].entries.resize(cnt);
                if (cnt > 0 && !readRaw(blocks[c][p].entries.data(), static_cast<std::size_t>(cnt) * sizeof(SparseDeltaEntry))) {
                    outErr = "Truncated sparse delta entries";
                    return false;
                }
                for (const SparseDeltaEntry& e : blocks[c][p].entries) {
                    if (e.v >= partVerts) {
                        outErr = "Out-of-range sparse vertex index in SculptBasis.bin";
                        return false;
                    }
                }
            }
        }

        if (cur != sculptLen) {
            outErr = "Trailing unread bytes in SculptBasis.bin";
            return false;
        }

        loaded = true;
        return true;
    }
};

// Cached collar cycle & first-interior ring adjacency for O(26) steady-state polling!
struct CachedCollarTopology {
    bool                                    valid = false;
    std::uint32_t                           vertexCount = 0;
    std::vector<std::uint16_t>              cycleVertices;   // Ordered CCW starting from back-center (-Y)
    std::vector<std::vector<std::uint16_t>> interiorNeighbors;
};

namespace detail {

inline bool ExtractCollarTopologyPass(
    const Vec3* posHeadSpace,
    std::uint32_t vertexCount,
    const std::uint16_t* globalTriIndices,
    std::size_t numTriangles,
    const std::uint16_t* representativeMap,
    CachedCollarTopology& outTopo)
{
    outTopo = {};
    if (!posHeadSpace || vertexCount < 12 || !globalTriIndices || numTriangles < 12) return false;

    auto mapV = [&](std::uint16_t v) noexcept -> std::uint16_t {
        return representativeMap ? representativeMap[v] : v;
    };

    // Count undirected non-degenerate edges
    std::unordered_map<std::uint64_t, std::uint32_t> edgeCounts;
    edgeCounts.reserve(numTriangles * 2);

    auto addEdge = [&](std::uint16_t a, std::uint16_t b) {
        const std::uint64_t lo = (a < b) ? a : b;
        const std::uint64_t hi = (a < b) ? b : a;
        edgeCounts[(lo << 32) | hi] += 1u;
    };

    for (std::size_t t = 0; t < numTriangles; ++t) {
        const std::uint16_t raw0 = globalTriIndices[t * 3 + 0];
        const std::uint16_t raw1 = globalTriIndices[t * 3 + 1];
        const std::uint16_t raw2 = globalTriIndices[t * 3 + 2];
        if (raw0 >= vertexCount || raw1 >= vertexCount || raw2 >= vertexCount) continue;
        const std::uint16_t i0 = mapV(raw0);
        const std::uint16_t i1 = mapV(raw1);
        const std::uint16_t i2 = mapV(raw2);
        if (i0 == i1 || i1 == i2 || i0 == i2) continue;
        addEdge(i0, i1);
        addEdge(i1, i2);
        addEdge(i2, i0);
    }

    std::unordered_map<std::uint16_t, std::vector<std::uint16_t>> openAdj;
    for (const auto& [key, cnt] : edgeCounts) {
        if (cnt == 1u) {
            const auto a = static_cast<std::uint16_t>(key >> 32);
            const auto b = static_cast<std::uint16_t>(key & 0xFFFFFFFFu);
            openAdj[a].push_back(b);
            openAdj[b].push_back(a);
        }
    }

    std::unordered_set<std::uint16_t> visited;
    float bestScore = 1e30f;
    std::vector<std::uint16_t> bestComp;

    for (const auto& [startV, _] : openAdj) {
        if (visited.contains(startV)) continue;
        std::vector<std::uint16_t> comp;
        std::vector<std::uint16_t> stack = { startV };
        visited.insert(startV);
        bool allDeg2 = true;
        while (!stack.empty()) {
            const std::uint16_t cur = stack.back();
            stack.pop_back();
            comp.push_back(cur);
            const auto& nbs = openAdj[cur];
            if (nbs.size() != 2u) allDeg2 = false;
            for (std::uint16_t nb : nbs) {
                if (!visited.contains(nb)) {
                    visited.insert(nb);
                    stack.push_back(nb);
                }
            }
        }
        if (allDeg2 && comp.size() >= 12u && comp.size() <= 512u) {
            double zSum = 0.0, cx = 0.0, cy = 0.0;
            for (std::uint16_t v : comp) {
                zSum += posHeadSpace[v].z;
                cx += posHeadSpace[v].x;
                cy += posHeadSpace[v].y;
            }
            const double invN = 1.0 / static_cast<double>(comp.size());
            const float zMean = static_cast<float>(zSum * invN);
            cx *= invN;
            cy *= invN;
            double rSum = 0.0;
            for (std::uint16_t v : comp) {
                const double dx = posHeadSpace[v].x - cx;
                const double dy = posHeadSpace[v].y - cy;
                rSum += std::sqrt(dx * dx + dy * dy);
            }
            const float rMean = static_cast<float>(rSum * invN);
            // Spine-centered Skyrim neck collar window in Head bind space: rejects shoulder/sleeve armholes (`|cx| > 2.4`)
            // and high hood/gorget rims (`zMean > 118.5`) while preferring exact 26-vertex collars near Z ~ 113.3!
            if (std::abs(static_cast<float>(cx)) <= 2.4f &&
                static_cast<float>(cy) >= -6.8f && static_cast<float>(cy) <= 3.8f &&
                zMean >= 106.5f && zMean <= 118.5f &&
                rMean >= 2.4f && rMean <= 7.8f)
            {
                const float sizePenalty = (comp.size() == 26u) ? 0.0f : 3.5f;
                const float score = sizePenalty + std::abs(zMean - 113.3f);
                if (score < bestScore) {
                    bestScore = score;
                    bestComp = std::move(comp);
                }
            }
        }
    }

    if (bestComp.empty()) return false;

    // Anchor at back-center nape (min Y, tie-break min |X|) and traverse CCW
    std::uint16_t anchor = bestComp[0];
    for (std::uint16_t v : bestComp) {
        if (posHeadSpace[v].y < posHeadSpace[anchor].y - 1e-6f ||
            (std::abs(posHeadSpace[v].y - posHeadSpace[anchor].y) <= 1e-6f &&
             std::abs(posHeadSpace[v].x) < std::abs(posHeadSpace[anchor].x)))
        {
            anchor = v;
        }
    }

    std::vector<std::uint16_t> cycle;
    cycle.reserve(bestComp.size());
    cycle.push_back(anchor);
    int prev = -1;
    std::uint16_t cur = anchor;
    for (std::size_t step = 0; step + 1 < bestComp.size(); ++step) {
        std::vector<std::uint16_t> cands;
        for (std::uint16_t nb : openAdj[cur]) {
            if (static_cast<int>(nb) != prev) cands.push_back(nb);
        }
        if (cands.empty()) return false;
        if (prev == -1 && cands.size() > 1) {
            std::sort(cands.begin(), cands.end(), [&](std::uint16_t a, std::uint16_t b) {
                return (posHeadSpace[a].x - posHeadSpace[cur].x) > (posHeadSpace[b].x - posHeadSpace[cur].x);
            });
        }
        const std::uint16_t nxt = cands[0];
        cycle.push_back(nxt);
        prev = static_cast<int>(cur);
        cur = nxt;
    }

    double cx = 0.0, cy = 0.0;
    for (std::uint16_t v : cycle) { cx += posHeadSpace[v].x; cy += posHeadSpace[v].y; }
    cx /= static_cast<double>(cycle.size());
    cy /= static_cast<double>(cycle.size());

    double signedArea = 0.0;
    for (std::size_t i = 0; i < cycle.size(); ++i) {
        const auto& p0 = posHeadSpace[cycle[i]];
        const auto& p1 = posHeadSpace[cycle[(i + 1) % cycle.size()]];
        signedArea += (p0.x - cx) * (p1.y - cy) - (p0.y - cy) * (p1.x - cx);
    }
    if (signedArea < 0.0) {
        std::reverse(cycle.begin() + 1, cycle.end());
    }

    // Collect first-interior neighbors for C1 tangent slope vector (respecting UV-seam welding when active)
    std::unordered_set<std::uint16_t> ringSet(cycle.begin(), cycle.end());
    std::unordered_map<std::uint16_t, std::size_t> ringIdx;
    for (std::size_t i = 0; i < cycle.size(); ++i) ringIdx[cycle[i]] = i;

    std::vector<std::unordered_set<std::uint16_t>> nbSets(cycle.size());
    for (std::size_t t = 0; t < numTriangles; ++t) {
        const std::uint16_t rawTri[3] = {
            globalTriIndices[t * 3 + 0],
            globalTriIndices[t * 3 + 1],
            globalTriIndices[t * 3 + 2]
        };
        if (rawTri[0] >= vertexCount || rawTri[1] >= vertexCount || rawTri[2] >= vertexCount) continue;
        const std::uint16_t tri[3] = { mapV(rawTri[0]), mapV(rawTri[1]), mapV(rawTri[2]) };
        if (tri[0] == tri[1] || tri[1] == tri[2] || tri[0] == tri[2]) continue;
        for (int a = 0; a < 3; ++a) {
            auto it = ringIdx.find(tri[a]);
            if (it != ringIdx.end()) {
                for (int b = 0; b < 3; ++b) {
                    if (!ringSet.contains(tri[b])) nbSets[it->second].insert(rawTri[b]);
                }
            }
        }
    }

    outTopo.valid = true;
    outTopo.vertexCount = vertexCount;
    outTopo.cycleVertices = std::move(cycle);
    outTopo.interiorNeighbors.resize(outTopo.cycleVertices.size());
    for (std::size_t i = 0; i < outTopo.cycleVertices.size(); ++i) {
        outTopo.interiorNeighbors[i].assign(nbSets[i].begin(), nbSets[i].end());
        std::sort(outTopo.interiorNeighbors[i].begin(), outTopo.interiorNeighbors[i].end());
    }
    return true;
}

} // namespace detail

// Universal Topology-Agnostic Collar Loop Extractor (matches Python `extract_ordered_collar_cycle` 1:1).
// Always counts open geometric boundaries in 3D-welded space (`0.002u` quantization) when a mesh
// contains UV-seam duplicate vertices, so UV chart seams never masquerade as 3D collar openings
// (unlocking UBE 2.0 and arbitrary tangent-space multi-chart bodies while staying bit-identical
// on Vanilla, CBBE/3BA, BHUNP, HIMBO, and TNG).
inline bool ExtractCollarTopology(
    const Vec3* posHeadSpace,
    std::uint32_t vertexCount,
    const std::uint16_t* globalTriIndices,
    std::size_t numTriangles,
    CachedCollarTopology& outTopo)
{
    outTopo = {};
    if (!posHeadSpace || vertexCount < 12u || vertexCount > 65535u || !globalTriIndices || numTriangles < 12u) {
        return false;
    }
    // Pack quantized 3D position (`0.002u` grid = 500 ticks/unit) into a 64-bit hash key
    // so UV-seam split vertices with identical 3D positions merge before counting open edges.
    std::unordered_map<std::uint64_t, std::uint16_t> posToRep;
    posToRep.reserve(vertexCount);
    std::vector<std::uint16_t> rep(vertexCount);
    bool anySplit = false;
    for (std::uint32_t i = 0; i < vertexCount; ++i) {
        const auto& p = posHeadSpace[i];
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
            std::abs(p.x) > 500000.0f || std::abs(p.y) > 500000.0f || std::abs(p.z) > 500000.0f)
        {
            rep[i] = static_cast<std::uint16_t>(i);
            continue;
        }
        const auto qx = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::lround(p.x * 500.0)) + 1048576ll) & 0x1FFFFFull;
        const auto qy = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::lround(p.y * 500.0)) + 1048576ll) & 0x1FFFFFull;
        const auto qz = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::lround(p.z * 500.0)) + 1048576ll) & 0x1FFFFFull;
        const std::uint64_t key = (qx << 42) | (qy << 21) | qz;
        auto [it, inserted] = posToRep.try_emplace(key, static_cast<std::uint16_t>(i));
        rep[i] = it->second;
        if (!inserted) anySplit = true;
    }
    return detail::ExtractCollarTopologyPass(
        posHeadSpace, vertexCount, globalTriIndices, numTriangles,
        anySplit ? rep.data() : nullptr, outTopo);
}

// Closed-polyline normalized azimuths (exact match to Python `polyline_normalized_azimuths_xy`)
inline std::vector<double> PolylineNormalizedAzimuthsXY(const std::vector<Vec3>& ringPos) {
    const std::size_t n = ringPos.size();
    std::vector<double> segLen(n, 0.0);
    double perim = 0.0;
    double cx = 0.0, cy = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const Vec3& p0 = ringPos[i];
        const Vec3& p1 = ringPos[(i + 1) % n];
        const double dx = static_cast<double>(p1.x) - static_cast<double>(p0.x);
        const double dy = static_cast<double>(p1.y) - static_cast<double>(p0.y);
        const double L = std::max(std::sqrt(dx * dx + dy * dy), 1e-12);
        segLen[i] = L;
        perim += L;
        cx += L * 0.5 * (static_cast<double>(p0.x) + static_cast<double>(p1.x));
        cy += L * 0.5 * (static_cast<double>(p0.y) + static_cast<double>(p1.y));
    }
    cx /= perim;
    cy /= perim;

    double varX = 0.0, varY = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const Vec3& p0 = ringPos[i];
        const Vec3& p1 = ringPos[(i + 1) % n];
        const double x0 = static_cast<double>(p0.x) - cx;
        const double x1 = static_cast<double>(p1.x) - cx;
        const double y0 = static_cast<double>(p0.y) - cy;
        const double y1 = static_cast<double>(p1.y) - cy;
        varX += segLen[i] * (x0 * x0 + x0 * x1 + x1 * x1) / 3.0;
        varY += segLen[i] * (y0 * y0 + y0 * y1 + y1 * y1) / 3.0;
    }
    const double sx = std::max(std::sqrt(varX / perim), 1e-6);
    const double sy = std::max(std::sqrt(varY / perim), 1e-6);

    std::vector<double> ang(n);
    for (std::size_t i = 0; i < n; ++i) {
        ang[i] = std::atan2((static_cast<double>(ringPos[i].y) - cy) / sy,
                            (static_cast<double>(ringPos[i].x) - cx) / sx);
    }
    return ang;
}

// A subdivided edge does not add a new anatomical corner. Preserve the whole
// perimeter only when every omitted station actually lies on its retained edge.
inline bool FindSubdividedCollarCorners(const std::vector<Vec3>& ring, std::array<std::size_t,26>& corners)
{
    if (ring.size() <= corners.size() || ring.size() > 96) return false;
    constexpr float toleranceSquared = 1.e-8f;  // 0.0001 Skyrim model units
    auto onSegment = [&](Vec3 a, Vec3 p, Vec3 b) {
        const Vec3 edge = b - a;
        const float lengthSquared = Dot(edge,edge);
        if (!(lengthSquared > toleranceSquared)) return false;
        const float t = Dot(p-a,edge) / lengthSquared;
        const Vec3 error = (p-a) - edge*t;
        return t >= 0.f && t <= 1.f && Dot(error,error) <= toleranceSquared;
    };
    const auto n = ring.size();
    std::size_t count = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (onSegment(ring[(i+n-1)%n], ring[i], ring[(i+1)%n])) continue;
        if (count == corners.size()) return false;
        corners[count++] = i;
    }
    if (count != corners.size()) return false;
    for (std::size_t k = 0; k < count; ++k) {
        const auto a = corners[k], b = corners[(k+1)%count];
        for (auto i = (a+1)%n; i != b; i = (i+1)%n) {
            if (!onSegment(ring[a],ring[i],ring[b])) return false;
        }
    }
    return true;
}

inline void MatchOrResampleCollar26(
    const std::vector<Vec3>& liveRingPos,
    const std::vector<Vec3>& liveInward,
    const std::array<Vec3, 26>& canonCollar26,
    const std::array<float, 26>& canonAngles26,
    std::array<Vec3, 26>& outTargetCollar,
    std::array<Vec3, 26>& outTargetInward,
    bool& outExactBijection)
{
    const std::size_t n = liveRingPos.size();
    std::array<std::size_t,26> stations{};
    for (std::size_t i=0; i<stations.size(); ++i) stations[i]=i;
    if (n == 26u || FindSubdividedCollarCorners(liveRingPos,stations)) {
        double bestMse = 1e30;
        bool bestRev = false;
        std::size_t bestShift = 0;
        for (bool rev : { false, true }) {
            for (std::size_t sh = 0; sh < 26u; ++sh) {
                double errSq = 0.0;
                for (std::size_t k = 0; k < 26u; ++k) {
                    const std::size_t pySeqIdx = (k + 26u - sh) % 26u;
                    const std::size_t idx = stations[rev ? (25u - pySeqIdx) : pySeqIdx];
                    const Vec3 d = liveRingPos[idx] - canonCollar26[k];
                    errSq += static_cast<double>(Dot(d, d));
                }
                if (errSq < bestMse) {
                    bestMse = errSq;
                    bestRev = rev;
                    bestShift = sh;
                }
            }
        }
        for (std::size_t k = 0; k < 26u; ++k) {
            const std::size_t pySeqIdx = (k + 26u - bestShift) % 26u;
            const std::size_t idx = stations[bestRev ? (25u - pySeqIdx) : pySeqIdx];
            outTargetCollar[k] = liveRingPos[idx];
            outTargetInward[k] = liveInward[idx];
        }
        outExactBijection = n == 26u;
        return;
    }

    // Universal N != 26 normalized azimuthal piecewise-linear resampler
    outExactBijection = false;
    const std::vector<double> ang = PolylineNormalizedAzimuthsXY(liveRingPos);
    std::vector<std::size_t> order(n);
    for (std::size_t i = 0; i < n; ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return ang[a] < ang[b]; });

    const double twoPi = 2.0 * std::numbers::pi;
    std::vector<double> angExt(3 * n);
    std::vector<Vec3> posExt(3 * n);
    std::vector<Vec3> inwExt(3 * n);
    for (std::size_t i = 0; i < n; ++i) {
        const double a = ang[order[i]];
        const Vec3 p = liveRingPos[order[i]];
        const Vec3 w = liveInward[order[i]];
        angExt[i]         = a - twoPi; posExt[i]         = p; inwExt[i]         = w;
        angExt[n + i]     = a;         posExt[n + i]     = p; inwExt[n + i]     = w;
        angExt[2 * n + i] = a + twoPi; posExt[2 * n + i] = p; inwExt[2 * n + i] = w;
    }

    for (std::size_t k = 0; k < 26u; ++k) {
        const double q = static_cast<double>(canonAngles26[k]);
        auto it = std::upper_bound(angExt.begin(), angExt.end(), q);
        std::size_t hi = static_cast<std::size_t>(std::distance(angExt.begin(), it));
        if (hi == 0) hi = 1;
        if (hi >= angExt.size()) hi = angExt.size() - 1;
        const std::size_t lo = hi - 1;
        const double denom = std::max(angExt[hi] - angExt[lo], 1e-12);
        const float t = static_cast<float>(std::clamp((q - angExt[lo]) / denom, 0.0, 1.0));
        outTargetCollar[k] = posExt[lo] * (1.0f - t) + posExt[hi] * t;
        outTargetInward[k] = inwExt[lo] * (1.0f - t) + inwExt[hi] * t;
    }
}

// ~10 us SoA AVX2 FMA numFree x 52 Mixed Membrane-Bending Shell + SO(3) Tangent-Transport neck weld evaluator
inline void SolveNeckFreeDisplacements(
    const CanonicalGeometryPack& pack,
    const std::array<Vec3, 26>& targetCollar,
    const std::array<Vec3, 26>& targetInward,
    std::array<Vec3, 26>& outDeltaCollar,
    std::array<Vec3, kMaxNeckFree>& outDeltaFree) noexcept
{
    float rhsX[52];
    float rhsY[52];
    float rhsZ[52];

    float perimRest = 0.0f;
    float perimLive = 0.0f;
    for (std::size_t k = 0; k < 26u; ++k) {
        const std::size_t kn = (k + 1u) % 26u;
        perimRest += Length(pack.collarHeadRest[kn] - pack.collarHeadRest[k]);
        perimLive += Length(targetCollar[kn] - targetCollar[k]);
    }
    const float sCollar = std::clamp(perimLive / std::max(perimRest, 1e-5f), 0.80f, 1.25f);

    for (std::size_t k = 0; k < 26u; ++k) {
        const Vec3 dc = targetCollar[k] - pack.collarHeadRest[k];
        outDeltaCollar[k] = dc;

        const Vec3 uRest = pack.ring1HeadRest[k] - pack.collarHeadRest[k];
        // An interior neighbour can lie to either side of the rim station
        // depending on the triangulation. Only its cross-rim slope describes
        // how this surface continues into the neck.
        const auto acrossRim = [k](const auto& ring, Vec3 inward) {
            const Vec3 chord = ring[(k+1)%26] - ring[(k+25)%26];
            const float squared = Dot(chord,chord);
            return squared > 1e-10f ? inward - chord * (Dot(inward,chord)/squared) : Vec3{};
        };
        const Vec3 restInward = acrossRim(pack.collarHeadRest,pack.bodyInwardRest[k]);
        const Vec3 liveInward = acrossRim(targetCollar,targetInward[k]);
        const float nr = Length(restInward);
        const float nl = Length(liveInward);
        Vec3 tanDelta{};
        if (nr > 1e-5f && nl > 1e-5f) {
            const Vec3 tRest = restInward * (-1.0f / nr);
            const Vec3 tLive = liveInward * (-1.0f / nl);
            const Vec3 v = Cross(tRest, tLive);
            const float c = Dot(tRest, tLive);
            Vec3 uRot = uRest;
            if (c > -0.9995f) {
                const Vec3 kv = Cross(v, uRest);
                const Vec3 kkv = Cross(v, kv);
                uRot = uRest + kv + kkv * (1.0f / (1.0f + c));
            }
            tanDelta = (uRot * sCollar - uRest) * 0.82f;
        }
        const Vec3 dr1 = dc + tanDelta;
        rhsX[k] = dc.x;       rhsY[k] = dc.y;       rhsZ[k] = dc.z;
        rhsX[26 + k] = dr1.x; rhsY[26 + k] = dr1.y; rhsZ[26 + k] = dr1.z;
    }

    const std::size_t nFree = std::min(pack.numFree, kMaxNeckFree);
    const std::size_t stride = std::min(pack.freeStride, kMaxNeckFreePadded);
    alignas(32) float accX[kMaxNeckFreePadded]{};
    alignas(32) float accY[kMaxNeckFreePadded]{};
    alignas(32) float accZ[kMaxNeckFreePadded]{};

    const float* __restrict Gcol = pack.neckGColMajor.data();
    for (std::size_t j = 0; j < 52u; ++j) {
        const float rx = rhsX[j];
        const float ry = rhsY[j];
        const float rz = rhsZ[j];
        const float* __restrict col = Gcol + j * stride;
        for (std::size_t i = 0; i < stride; ++i) {
            accX[i] += col[i] * rx;
            accY[i] += col[i] * ry;
            accZ[i] += col[i] * rz;
        }
    }

    for (std::size_t i = 0; i < nFree; ++i) {
        outDeltaFree[i] = { accX[i], accY[i], accZ[i] };
    }
}

// Renderer indices already refer to the shape. The CPU triList of a skin
// partition can instead index that partition's vertexMap.
inline bool AppendSkinPartitionIndices(std::vector<std::uint16_t>& out,const std::uint16_t* indices,
                                       std::size_t count,std::size_t vertices,const std::uint16_t* map,std::size_t mapSize) {
    if (!indices || count%3) return false;
    const auto start=out.size();
    for (std::size_t i=0;i<count;++i) {
        auto v=indices[i];
        if (map) {
            if (v>=mapSize) {out.resize(start);return false;}
            v=map[v];
        }
        if (v>=vertices) {out.resize(start);return false;}
        out.push_back(v);
    }
    return true;
}

// A welded collar station can stay fixed while FaceGen rebuilds the entire
// skull. Watch the most displaced vertex in each independently fitted region.
inline std::array<std::size_t,3> ChooseProportionRefreshProbes(
    const std::vector<Vec3>& rest,const std::vector<Vec3>& applied,const std::vector<std::int16_t>& classes) {
    const std::size_t n=rest.size();
    std::array<std::size_t,3> probes{n,n,n};
    if (applied.size()!=n || classes.size()!=n) return probes;
    std::array<float,3> largest{};
    for (std::size_t i=0;i<n;++i) {
        const auto group=classes[i]<0 ? 0u : classes[i]<1000 ? 1u : 2u;
        const Vec3 delta=applied[i]-rest[i];
        const float distance=Dot(delta,delta);
        if (distance>largest[group]) {largest[group]=distance;probes[group]=i;}
    }
    return probes;
}

template<class NeutralAt>
bool ProportionRefreshRequired(const std::array<std::size_t,3>& probes,std::size_t vertexCount,
                              const std::vector<Vec3>& applied,NeutralAt neutralAt) {
    if (applied.size()!=vertexCount) return true;
    for (const auto i:probes) if (i<vertexCount) {
        const Vec3 delta=neutralAt(i)-applied[i];
        if (Dot(delta,delta)>1e-6f) return true;
    }
    return false;
}

inline Vec3 RetargetNeutralVertex(Vec3 draw,Vec3 neutral,Vec3 target) noexcept {
    return draw+(target-neutral);
}

struct NeckHairSupport {
    float shift = 0.0f;
    float floor = 0.0f;
    float cx = 0.0f, cy = 0.0f;

    void Apply(Vec3& point) const noexcept {
        if (shift >= -1e-5f) return;
        const float height = point.z-shift-floor;
        const float u = std::clamp(height / std::max(1.0f, -2.0f*shift), 0.0f, 1.0f);
        const float lift = -shift * (1.0f - u*u*(3.0f - 2.0f*u));
        // Let the lower lock spread around the upper shoulders instead of
        // pushing it vertically through the ear as the head comes down.
        const float dx = point.x-cx, dy = point.y-cy;
        const float v = std::clamp(height/std::max(1.0f,-4.0f*shift), 0.0f, 1.0f);
        const float outward = -shift*(1.0f-v*v*(3.0f-2.0f*v))/std::max(.1f,std::sqrt(dx*dx+dy*dy));
        point.x += dx*outward;
        point.y += dy*outward;
        point.z += lift;
    }
};

inline NeckHairSupport MakeNeckHairSupport(const CanonicalGeometryPack& pack,
    const std::array<Vec3, 26>& collar, float lengthWeight) noexcept
{
    NeckHairSupport result;
    if (lengthWeight >= 0.0f || pack.blocks.size() <= 1 || pack.blocks[1].empty()) return result;
    const auto& field = pack.blocks[1][0];
    for (const auto& entry : field.entries) {
        // Legacy neck fields move only shell vertices. Protected cranial vertices
        // measure the actual rigid translation on a head that supports length.
        if (entry.v < pack.renderVertexClass.size() && pack.renderVertexClass[entry.v] < 0 && entry.qz > 0) {
            result.shift = field.scale * entry.qz * lengthWeight;
            break;
        }
    }
    result.floor = std::max_element(collar.begin(), collar.end(), [](const Vec3& a,const Vec3& b) {
        return a.z < b.z;
    })->z + 1.6f;
    for (const auto& point : collar) {
        result.cx += point.x/26.f;
        result.cy += point.y/26.f;
    }
    return result;
}

// Evaluates all 9..16 HeadParts (`65,842` vertices on 11-part DiaoChan) combining live NeckBasis_G weld + 24-channel SculptBasis!
inline void ApplyNeckInclination(const CanonicalGeometryPack& pack, const std::array<Vec3,26>& collar,
                                 float degrees, std::vector<std::vector<Vec3>>& parts) {
    if (degrees == 0.f || !std::isfinite(degrees) || parts.empty()) return;
    float baseZ = 0.f;
    for (const auto& p : collar) baseZ += p.z / 26.f;
    const float height = std::max(0.f, pack.restBones[2].m[2][3] - baseZ);
    const float travel = height * std::tan(std::clamp(degrees,-10.f,10.f) * std::numbers::pi_v<float> / 180.f);
    auto shift = [&](std::size_t faceVertex) {
        const auto group = pack.renderVertexClass[faceVertex];
        if (group < 0) return travel;
        return static_cast<std::size_t>(group) < pack.skullFollow.size() ? travel * pack.skullFollow[group] : 0.f;
    };
    for (std::size_t i=0; i<parts[0].size(); ++i) parts[0][i].y += shift(i);
    for (std::size_t p=1; p<parts.size(); ++p) {
        auto& points = parts[p];
        for (std::size_t i=0; i<points.size(); ++i)
            points[i].y += p==8 && i<pack.scalpToHeadRender.size() ? shift(pack.scalpToHeadRender[i]) : travel;
    }
}

inline void EvaluateMultiPartGeometry(
    const CanonicalGeometryPack& pack,
    const std::array<Vec3, 26>* optTargetCollar,
    const std::array<Vec3, 26>* optTargetInward,
    const std::array<float, 24>& sculptWeights,
    std::vector<std::vector<Vec3>>& outPartVertices, float neckInclinationDeg = 0.f, float earApertureDeg = 0.f)
{
    outPartVertices.resize(pack.parts.size());
    for (std::size_t p = 0; p < pack.parts.size(); ++p) {
        outPartVertices[p] = pack.parts[p].restPos;
    }

    // 1. Apply live NeckBasis_G C0+C1 collar weld to Face (part 0) and propagate to Scalp (part 8)
    if (optTargetCollar && optTargetInward && !outPartVertices.empty()) {
        std::array<Vec3, 26> deltaCollar{};
        std::array<Vec3, kMaxNeckFree> deltaFree{};
        SolveNeckFreeDisplacements(pack, *optTargetCollar, *optTargetInward, deltaCollar, deltaFree);

        auto& headV = outPartVertices[0];
        const auto& vClass = pack.renderVertexClass;
        const auto freeLim = static_cast<std::int16_t>(pack.numFree);
        for (std::size_t r = 0; r < headV.size() && r < vClass.size(); ++r) {
            const std::int16_t cls = vClass[r];
            if (cls >= 0 && cls < freeLim) {
                headV[r] += deltaFree[static_cast<std::size_t>(cls)];
            } else if (cls >= 1000 && cls < 1026) {
                headV[r] += deltaCollar[static_cast<std::size_t>(cls - 1000)];
            }
        }

        // Propagate nape/neck displacement bit-identically onto DCF129_Scalp (part 8)
        if (outPartVertices.size() > 8) {
            auto& scalpV = outPartVertices[8];
            const auto& headRest = pack.parts[0].restPos;
            for (std::size_t s = 0; s < pack.scalpToHeadRender.size() && s < scalpV.size(); ++s) {
                const std::uint16_t hr = pack.scalpToHeadRender[s];
                scalpV[s] += (headV[hr] - headRest[hr]);
            }
        }
    }

    // 2. Accumulate active 24-channel sparse quantized SculptBasis deltas across all parts (9..16)
    for (std::size_t c = 0; c < 24u && c < pack.blocks.size(); ++c) {
        const float w = sculptWeights[c];
        if (std::abs(w) <= 1e-6f) continue;
        for (std::size_t p = 0; p < pack.parts.size() && p < pack.blocks[c].size(); ++p) {
            const auto& blk = pack.blocks[c][p];
            if (blk.entries.empty()) continue;
            const float ws = w * blk.scale;
            auto& dst = outPartVertices[p];
            for (const auto& e : blk.entries) {
                dst[e.v].x += ws * static_cast<float>(e.qx);
                dst[e.v].y += ws * static_cast<float>(e.qy);
                dst[e.v].z += ws * static_cast<float>(e.qz);
            }
        }
    }
    if (optTargetCollar && optTargetInward) pack.lowerNeck.apply(outPartVertices);
    pack.earAperture.apply(earApertureDeg, outPartVertices);
    ApplyNeckInclination(pack, optTargetCollar ? *optTargetCollar : pack.collarHeadRest, neckInclinationDeg, outPartVertices);
}

inline void EvaluateNinePartGeometry(
    const CanonicalGeometryPack& pack,
    const std::array<Vec3, 26>* optTargetCollar,
    const std::array<Vec3, 26>* optTargetInward,
    const std::array<float, 24>& sculptWeights,
    std::vector<std::vector<Vec3>>& outPartVertices)
{
    EvaluateMultiPartGeometry(pack, optTargetCollar, optTargetInward, sculptWeights, outPartVertices);
}

// ============================================================================
// Bilaterally Symmetric Human Cervical Spine Biomechanics (`~0.002 ms`)
// - Exact left/right odd symmetry `|f(-x) + f(x)| < 1e-6` (zero one-sided bias!)
// - Compass-heading invariant (`0..360 deg` world yaw) world-horizon vestibular poise
// - Physiological C3-C7 Neck (`45% yaw / 42% pitch / 50% roll`) + C0-C2 Head sharing
// - Automatic upright gate (`w_up -> 0` when sleeping, lying down, or ragdolled)
// ============================================================================
inline Vec3 LogSO3(const Mat3& R) noexcept {
    const float tr = R.m[0][0] + R.m[1][1] + R.m[2][2];
    const float cosTheta = std::clamp((tr - 1.0f) * 0.5f, -1.0f, 1.0f);
    const float theta = std::acos(cosTheta);
    const Vec3 v = {
        R.m[2][1] - R.m[1][2],
        R.m[0][2] - R.m[2][0],
        R.m[1][0] - R.m[0][1]
    };
    if (theta < 1e-5f) {
        return v * 0.5f;
    }
    const float sinTheta = std::sin(theta);
    if (std::abs(sinTheta) < 1e-5f) {
        return v * 0.5f;
    }
    return v * (theta / (2.0f * sinTheta));
}

inline Mat3 ExpSO3(const Vec3& w) noexcept {
    const float theta = Length(w);
    if (theta < 1e-6f) {
        Mat3 R = Mat3::Identity();
        R.m[0][1] = -w.z; R.m[0][2] =  w.y;
        R.m[1][0] =  w.z; R.m[1][2] = -w.x;
        R.m[2][0] = -w.y; R.m[2][1] =  w.x;
        return R;
    }
    const float invT = 1.0f / theta;
    const float ux = w.x * invT, uy = w.y * invT, uz = w.z * invT;
    const float s = std::sin(theta);
    const float c = std::cos(theta);
    const float oc = 1.0f - c;

    Mat3 R{};
    R.m[0][0] = c + ux * ux * oc;      R.m[0][1] = ux * uy * oc - uz * s; R.m[0][2] = ux * uz * oc + uy * s;
    R.m[1][0] = uy * ux * oc + uz * s; R.m[1][1] = c + uy * uy * oc;      R.m[1][2] = uy * uz * oc - ux * s;
    R.m[2][0] = uz * ux * oc - uy * s; R.m[2][1] = uz * uy * oc + ux * s; R.m[2][2] = c + uz * uz * oc;
    return R;
}

inline Mat3 RotZMat3(float rad) noexcept {
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    Mat3 R = Mat3::Identity();
    R.m[0][0] =  c; R.m[0][1] = -s;
    R.m[1][0] =  s; R.m[1][1] =  c;
    return R;
}

inline float SmoothstepC2Scalar(float t) noexcept {
    const float x = std::clamp(t, 0.0f, 1.0f);
    return x * x * x * (x * (x * 6.0f - 15.0f) + 10.0f);
}

inline float SymmetricSoftEnvelope(float val, float linearLimit, float softSpan) noexcept {
    const float av = std::abs(val);
    if (av <= linearLimit || softSpan <= 1e-6f) return val;
    const float sgn = (val >= 0.0f) ? 1.0f : -1.0f;
    return sgn * (linearLimit + softSpan * std::tanh((av - linearLimit) / softSpan));
}

struct CervicalBiomechanicsResult {
    bool  modified = false;
    float uprightWeight = 0.0f;
    float inputHorizonRollDeg = 0.0f;
    float outputHorizonRollDeg = 0.0f;
    float inputHeadYawDeg = 0.0f;
    float outputHeadYawDeg = 0.0f;
    float neckSharedYawDeg = 0.0f;
    Mat3  newNeckWorldRot{};
    Mat3  newHeadWorldRot{};
    Vec3  newHeadWorldPos{};
};

inline CervicalBiomechanicsResult SolveNaturalCervicalBiomechanics(
    const CanonicalGeometryPack& pack,
    const Mat3& spn2WorldRot,
    const Mat3& neckWorldRot,
    const Vec3& neckWorldPos,
    const Mat3& headWorldRot,
    const Vec3& headWorldPos,
    float poiseStrength = 1.0f) noexcept
{
    CervicalBiomechanicsResult res{};
    res.newNeckWorldRot = neckWorldRot;
    res.newHeadWorldRot = headWorldRot;
    res.newHeadWorldPos = headWorldPos;

    const float strength = std::clamp(poiseStrength, 0.0f, 1.0f);
    if (strength <= 1e-4f) {
        return res;
    }

    const Mat3 R0_rest = pack.restBones[0].Upper3x3();
    const Mat3 R1_rest = pack.restBones[1].Upper3x3();
    const Mat3 R2_rest = pack.restBones[2].Upper3x3();

    // Pure character-to-world pose operators (`I_3` at bind rest; `R_z(compass)` under world yaw!)
    const Mat3 Q0 = spn2WorldRot * R0_rest.Transpose();
    const Mat3 Q1 = neckWorldRot * R1_rest.Transpose();
    const Mat3 Q2 = headWorldRot * R2_rest.Transpose();

    // 1. Compass-invariant upright gate (`Q0 * +Z` world-Z component): releases cleanly when lying down/sleeping
    const float torsoUpZ = Q0.m[2][2];
    const float wUp = SmoothstepC2Scalar((torsoUpZ - 0.68f) / (0.90f - 0.68f)) * strength;
    res.uprightWeight = wUp;
    if (wUp <= 1e-4f) {
        return res;
    }

    // 2. Build compass-aligned world horizon frame `Q_horiz = [r_h | f_h | u_h]`
    float fhx = Q0.m[0][1];
    float fhy = Q0.m[1][1];
    const float fhLen = std::sqrt(fhx * fhx + fhy * fhy);
    if (fhLen < 1e-4f) {
        return res;
    }
    fhx /= fhLen;
    fhy /= fhLen;

    Mat3 Qhoriz{};
    // Column 0 (`r_h = f_h x u_h` = `(fhy, -fhx, 0)`), Column 1 (`f_h`), Column 2 (`u_h = (0,0,1)`)
    Qhoriz.m[0][0] =  fhy; Qhoriz.m[0][1] = fhx; Qhoriz.m[0][2] = 0.0f;
    Qhoriz.m[1][0] = -fhx; Qhoriz.m[1][1] = fhy; Qhoriz.m[1][2] = 0.0f;
    Qhoriz.m[2][0] = 0.0f; Qhoriz.m[2][1] = 0.0f; Qhoriz.m[2][2] = 1.0f;

    // 3. Yaw-factored head orientation relative to compass-aligned world horizon (`zero yaw/pitch->roll crosstalk!`)
    const Mat3 Dhoriz = Qhoriz.Transpose() * Q2;
    const float yawRad = std::atan2(-Dhoriz.m[0][1], Dhoriz.m[1][1]);
    const Mat3 Rtilt = RotZMat3(-yawRad) * Dhoriz;
    const Vec3 vTilt = LogSO3(Rtilt); // .x = pure sagittal pitch, .y = pure coronal horizon roll!

    constexpr float kRadToDeg = 180.0f / std::numbers::pi_v<float>;
    constexpr float kDegToRad = std::numbers::pi_v<float> / 180.0f;
    constexpr float kMaxPoiseRollRad = 4.2f * kDegToRad;
    constexpr float kPoiseGain = 0.35f;

    const float rollIn = vTilt.y;
    const float pitchIn = vTilt.x;
    res.inputHorizonRollDeg = rollIn * kRadToDeg;
    res.inputHeadYawDeg = yawRad * kRadToDeg;

    // Odd-symmetric vestibular horizon roll poise ONLY (`f(-x) == -f(+x)`):
    // Pass `yawRad` and `pitchIn` through 100% untouched (`0.000 deg` interference with left/right turns even on bladed male stances!).
    const float poisedRoll  = kMaxPoiseRollRad * std::tanh((kPoiseGain * rollIn) / kMaxPoiseRollRad);
    const float rollTarget  = (1.0f - wUp) * rollIn + wUp * poisedRoll;
    const float yawTarget   = yawRad;
    const float pitchTarget = pitchIn;
    const float twistTarget = vTilt.z;

    res.outputHorizonRollDeg = rollTarget * kRadToDeg;
    res.outputHeadYawDeg = yawTarget * kRadToDeg;

    const Mat3 Q2Target = Qhoriz * RotZMat3(yawTarget) * ExpSO3({ pitchTarget, rollTarget, twistTarget });

    // 4. Preserve the animation's natural `Neck` bone posture & `Head` pivot translation (`0.000 mm` turtle-neck drift!),
    //    applying gentle horizon roll poise strictly on `newHeadWorldRot`!
    const Vec3 wTotal = LogSO3(Q0.Transpose() * Q2Target);
    res.neckSharedYawDeg = 0.45f * wTotal.z * kRadToDeg;

    const Mat3 newNeckRot = neckWorldRot;
    const Mat3 newHeadRot = Q2Target * R2_rest;

    const float headDiff = Length(LogSO3(newHeadRot.Transpose() * headWorldRot));
    if (headDiff < 1e-5f) {
        return res;
    }

    res.modified = true;
    res.newNeckWorldRot = newNeckRot;
    res.newHeadWorldRot = newHeadRot;
    res.newHeadWorldPos = headWorldPos;
    return res;
}

// Gentle Sagittal Pitch Buckling Guard (`< 0.002 ms`):
// Smoothly damps only extreme sagittal forward/backward pitch buckling (`wNeckRaw.x - 0.44 * wTotal.x > 14 deg`),
// while leaving `y` (roll) and `z` (left/right yaw) 100% untouched so male/female neck turns never hit a wall or jump!
struct CervicalMotionStabilizerResult {
    bool  modified = false;
    float uprightWeight = 0.0f;
    float inputZKinkDeg = 0.0f;
    float outputZKinkDeg = 0.0f;
    Mat3  newNeckWorldRot{};
    Vec3  newHeadWorldPos{};
};

inline CervicalMotionStabilizerResult StabilizeCervicalColumnInMotion(
    const CanonicalGeometryPack& pack,
    const Mat3& spn2WorldRot,
    const Mat3& neckWorldRot,
    const Vec3& neckWorldPos,
    const Mat3& headWorldRot,
    const Vec3& headWorldPos) noexcept
{
    CervicalMotionStabilizerResult res{};
    res.newNeckWorldRot = neckWorldRot;
    res.newHeadWorldPos = headWorldPos;

    const Mat3 R0_rest = pack.restBones[0].Upper3x3();
    const Mat3 R1_rest = pack.restBones[1].Upper3x3();
    const Mat3 R2_rest = pack.restBones[2].Upper3x3();

    const Mat3 Q0 = spn2WorldRot * R0_rest.Transpose();
    const Mat3 Q1 = neckWorldRot * R1_rest.Transpose();
    const Mat3 Q2 = headWorldRot * R2_rest.Transpose();

    const float torsoUpZ = Q0.m[2][2];
    const float wUp = SmoothstepC2Scalar((torsoUpZ - 0.65f) / (0.88f - 0.65f));
    res.uprightWeight = wUp;
    if (wUp <= 1e-4f) {
        return res;
    }

    constexpr float kRadToDeg = 180.0f / std::numbers::pi_v<float>;
    constexpr float kDegToRad = std::numbers::pi_v<float> / 180.0f;

    const Vec3 wTotal   = LogSO3(Q0.Transpose() * Q2);
    const Vec3 wNeckRaw = LogSO3(Q0.Transpose() * Q1);
    const float pitchBio = 0.44f * wTotal.x;
    const float pitchKink = wNeckRaw.x - pitchBio;
    const float kinkMag = std::abs(pitchKink);
    res.inputZKinkDeg   = kinkMag * kRadToDeg;
    res.outputZKinkDeg  = res.inputZKinkDeg;

    // Exact 0.000 identity across normal animations (`<= 14.0 deg` sagittal pitch kink); zero touch on yaw or roll!
    constexpr float kLinearLimitRad = 14.0f * kDegToRad;
    constexpr float kSoftSpanRad    = 8.0f * kDegToRad;
    if (kinkMag <= kLinearLimitRad + 1e-5f) {
        return res;
    }

    const float cappedKink = SymmetricSoftEnvelope(pitchKink, kLinearLimitRad, kSoftSpanRad);
    const float blendedKink = (1.0f - wUp) * pitchKink + wUp * cappedKink;
    res.outputZKinkDeg = std::abs(blendedKink) * kRadToDeg;
    if (std::abs(blendedKink - pitchKink) <= 1e-5f) {
        return res;
    }

    const Vec3 wNeckTarget = { pitchBio + blendedKink, wNeckRaw.y, wNeckRaw.z };
    const Mat3 Q1Target = Q0 * ExpSO3(wNeckTarget);
    const Mat3 newNeckRot = Q1Target * R1_rest;
    const Mat3 neckCorrWorld = newNeckRot * neckWorldRot.Transpose();

    res.modified = true;
    res.newNeckWorldRot = newNeckRot;
    res.newHeadWorldPos = neckWorldPos + neckCorrWorld.Mul(headWorldPos - neckWorldPos);
    return res;
}

// Revisiting a FaceGen node can leave both rotations at the already-applied pose.
// Multiplying an approximate orthonormal matrix by its transpose in that case
// needlessly rewrites every child on each pass and accumulates rounding error.
inline bool PoseRotationChanged(const Mat3& current, const Mat3& desired) noexcept {
    for (unsigned row = 0; row < 3; ++row)
        for (unsigned col = 0; col < 3; ++col)
            if (std::abs(current.m[row][col] - desired.m[row][col]) > 1e-6f) return true;
    return false;
}

// Capture the animation before the Studio look target can feed yaw back into the next frame.
struct StudioTurnBasis {
    bool active = false;
    Mat3 neck{}, head{};

    void Sample(bool turning, Mat3& neckLocal, Mat3& headLocal) noexcept {
        if (turning && !active) {
            neck = neckLocal;
            head = headLocal;
        } else if (turning) {
            neckLocal = neck;
            headLocal = head;
        }
        active = turning;
    }
};

// Drag offsets are relative to the animation pose at the start of the turn. Both head
// types use the same neck share and the same actor-relative pitch axis.
inline CervicalBiomechanicsResult StudioTurnFromAnimation(const Mat3& neckRest, const Mat3& headRest,
    const Vec3& neckPos, const Vec3& headPos, float yaw, float pitch, float heading) noexcept
{
    constexpr float rad = 0.017453292519943295f;
    const float y = SymmetricSoftEnvelope(yaw, 68.f*rad, 16.f*rad);
    const float p = SymmetricSoftEnvelope(pitch, 28.f*rad, 12.f*rad);
    const Vec3 right{std::cos(heading), -std::sin(heading), 0.f};
    const Mat3 neckDelta = RotZMat3(.45f*y) * ExpSO3(right*(.42f*p));
    CervicalBiomechanicsResult result{};
    result.newNeckWorldRot = neckDelta * neckRest;
    result.newHeadWorldRot = RotZMat3(y) * ExpSO3(right*p) * headRest;
    result.newHeadWorldPos = neckPos + neckDelta.Mul(headPos-neckPos);
    result.modified = true;
    result.neckSharedYawDeg = .45f*y/rad;
    result.outputHeadYawDeg = y/rad;
    return result;
}

inline CervicalBiomechanicsResult SolveStudioHeadPose(
    const CanonicalGeometryPack& pack,
    const Mat3& spn2WorldRot,
    const Mat3& neckWorldRot,
    const Vec3& neckWorldPos,
    const Mat3& headWorldRot,
    const Vec3& headWorldPos,
    float studioYawRad,
    float studioPitchRad,
    float actorBaseHeadingRad = std::numeric_limits<float>::quiet_NaN()) noexcept
{
    CervicalBiomechanicsResult res{};
    res.newNeckWorldRot = neckWorldRot;
    res.newHeadWorldRot = headWorldRot;
    res.newHeadWorldPos = headWorldPos;

    const Mat3 R0_rest = pack.restBones[0].Upper3x3();
    const Mat3 R1_rest = pack.restBones[1].Upper3x3();
    const Mat3 R2_rest = pack.restBones[2].Upper3x3();

    const Mat3 Q0 = spn2WorldRot * R0_rest.Transpose();
    const Mat3 Q2 = headWorldRot * R2_rest.Transpose();
    // Allow counter-leaning & seated poses (`Q0.z >= 0.20` OR upright head `Q2.z >= 0.35`); release only when horizontal/ragdolled
    if (std::max(Q0.m[2][2], Q2.m[2][2]) < 0.20f) {
        return res;
    }

    float fhx = 0.0f;
    float fhy = 1.0f;
    if (std::isfinite(actorBaseHeadingRad)) {
        fhx = std::sin(actorBaseHeadingRad);
        fhy = std::cos(actorBaseHeadingRad);
    } else {
        fhx = Q0.m[0][1];
        fhy = Q0.m[1][1];
        float fhLen = std::sqrt(fhx * fhx + fhy * fhy);
        if (fhLen < 1e-3f) {
            fhx = Q2.m[0][1];
            fhy = Q2.m[1][1];
            fhLen = std::sqrt(fhx * fhx + fhy * fhy);
        }
        if (fhLen < 1e-4f) {
            return res;
        }
        fhx /= fhLen;
        fhy /= fhLen;
    }

    Mat3 Qhoriz{};
    Qhoriz.m[0][0] =  fhy; Qhoriz.m[0][1] = fhx; Qhoriz.m[0][2] = 0.0f;
    Qhoriz.m[1][0] = -fhx; Qhoriz.m[1][1] = fhy; Qhoriz.m[1][2] = 0.0f;
    Qhoriz.m[2][0] = 0.0f; Qhoriz.m[2][1] = 0.0f; Qhoriz.m[2][2] = 1.0f;

    constexpr float kDegToRad = std::numbers::pi_v<float> / 180.0f;
    constexpr float kRadToDeg = 180.0f / std::numbers::pi_v<float>;
    const float safeYaw   = SymmetricSoftEnvelope(studioYawRad,   68.0f * kDegToRad, 16.0f * kDegToRad);
    const float safePitch = SymmetricSoftEnvelope(studioPitchRad, 28.0f * kDegToRad, 12.0f * kDegToRad);

    const Mat3 Q2Target = Qhoriz * RotZMat3(safeYaw) * ExpSO3({ safePitch, 0.0f, 0.0f });
    const Vec3 wTotal = LogSO3(Q0.Transpose() * Q2Target);
    const Vec3 wNeckBio = { 0.42f * wTotal.x, 0.50f * wTotal.y, 0.45f * wTotal.z };
    const Mat3 Q1Target = Q0 * ExpSO3(wNeckBio);

    const Mat3 newNeckRot = Q1Target * R1_rest;
    const Mat3 newHeadRot = Q2Target * R2_rest;

    res.modified = true;
    res.uprightWeight = 1.0f;
    res.outputHeadYawDeg = safeYaw * kRadToDeg;
    res.neckSharedYawDeg = wNeckBio.z * kRadToDeg;
    res.newNeckWorldRot = newNeckRot;
    res.newHeadWorldRot = newHeadRot;

    const Mat3 neckCorrWorld = newNeckRot * neckWorldRot.Transpose();
    res.newHeadWorldPos = neckWorldPos + neckCorrWorld.Mul(headWorldPos - neckWorldPos);
    return res;
}

struct NeckDamperResult {
    bool  modified = false;
    float inputLateralRollDeg = 0.0f;
    float outputLateralRollDeg = 0.0f;
    Mat3  newNeckWorldRot{};
    Mat3  newHeadWorldRot{};
    Vec3  newHeadWorldPos{};
};

inline NeckDamperResult DampNeckLateralRoll(
    const CanonicalGeometryPack& pack,
    const Mat3& spn2WorldRot,
    const Mat3& neckWorldRot,
    const Vec3& neckWorldPos,
    const Mat3& headWorldRot,
    const Vec3& headWorldPos) noexcept
{
    const auto bio = SolveNaturalCervicalBiomechanics(
        pack, spn2WorldRot, neckWorldRot, neckWorldPos, headWorldRot, headWorldPos, 1.0f
    );
    NeckDamperResult res{};
    res.modified = bio.modified;
    res.inputLateralRollDeg = bio.inputHorizonRollDeg;
    res.outputLateralRollDeg = bio.outputHorizonRollDeg;
    res.newNeckWorldRot = bio.newNeckWorldRot;
    res.newHeadWorldRot = bio.newHeadWorldRot;
    res.newHeadWorldPos = bio.newHeadWorldPos;
    return res;
}

// ============================================================================
// Compound Expression Anti-Clip Soft-Clamp (`< 0.001 ms`)
// Operates on `BSFaceGenAnimationData`'s `expression3` (17), `modifier3` (17), `phoneme3` (16).
// Prevents upper/lower eyelid pass-through during Happy + Squint + Blink and jaw over-drop!
// ============================================================================
inline bool SoftClampCompoundExpressions(
    const CanonicalGeometryPack& pack,
    const float* expr17,
    std::uint32_t exprCount,
    float* mod17,
    std::uint32_t modCount,
    float* phon16,
    std::uint32_t phonCount) noexcept
{
    bool changed = false;

    const float rSquint = pack.header.anticlipRatios[0];
    const float rMHappy = pack.header.anticlipRatios[1];
    const float rDHappy = pack.header.anticlipRatios[2];
    const float rMDisg  = pack.header.anticlipRatios[3];

    const float dialHappy = (expr17 && exprCount > 2u)  ? std::clamp(expr17[2], 0.0f, 1.0f)  : 0.0f;
    const float dialDisg  = (expr17 && exprCount > 6u)  ? std::clamp(expr17[6], 0.0f, 1.0f)  : 0.0f;
    const float moodHappy = (expr17 && exprCount > 10u) ? std::clamp(expr17[10], 0.0f, 1.0f) : 0.0f;
    const float moodDisg  = (expr17 && exprCount > 14u) ? std::clamp(expr17[14], 0.0f, 1.0f) : 0.0f;

    if (mod17 && modCount > 13u) {
        const float exprClosure = rMHappy * moodHappy + rDHappy * dialHappy + rMDisg * std::max(moodDisg, dialDisg);
        // Left eye (BlinkLeft = 0, SquintLeft = 12) & Right eye (BlinkRight = 1, SquintRight = 13)
        for (int side = 0; side < 2; ++side) {
            const std::uint32_t idxBlink  = (side == 0) ? 0u : 1u;
            const std::uint32_t idxSquint = (side == 0) ? 12u : 13u;
            float sq = std::clamp(mod17[idxSquint], 0.0f, 1.0f);
            float bl = std::clamp(mod17[idxBlink], 0.0f, 1.0f);

            // If Squint + Happy alone exceeds 92% closure, gently soft-cap Squint first
            const float sqBudget = std::max(0.05f, 0.92f - exprClosure) / std::max(rSquint, 0.1f);
            if (sq > sqBudget) {
                sq = sqBudget;
                if (std::abs(sq - mod17[idxSquint]) > 1e-4f) {
                    mod17[idxSquint] = sq;
                    changed = true;
                }
            }

            // Repeated scene traversals can observe the same held keyframe. A
            // saturated blink must stay closed on every pass until the input changes.
            const float blinkBudget = std::clamp(1.0f - exprClosure - rSquint * sq, 0.0f, 1.0f);
            if (bl > blinkBudget + 1e-4f) {
                mod17[idxBlink] = blinkBudget;
                changed = true;
            }
        }

        // Closed-Eyelid All-Direction Gaze Guard (`LookDown=8, LookLeft=9, LookRight=10, LookUp=11`):
        // Prevents active head-tracking gaze morphs from shifting the closed eyelid slit sideways/vertically
        // relative to the spherical eyeball while blinking or resting with closed eyes (`maxBl <= 0.25` -> 0.0000 change!).
        const float maxBl = std::max(std::clamp(mod17[0], 0.0f, 1.0f), std::clamp(mod17[1], 0.0f, 1.0f));
        if (maxBl > 0.25f) {
            const float damp = 1.0f - 0.92f * SmoothstepC2Scalar((maxBl - 0.25f) / 0.60f);
            for (std::uint32_t gi : { 8u, 9u, 10u, 11u }) {
                const float gv = std::clamp(mod17[gi], 0.0f, 1.0f);
                if (gv > 1e-4f) {
                    const float dampedG = std::min(gv, damp);
                    if (std::abs(dampedG - mod17[gi]) > 1e-4f) {
                        mod17[gi] = dampedG;
                        changed = true;
                    }
                }
            }
        }
    }

    // Upper-eyelid over-retraction guard under compound Surprise + BrowUp (`DialogueSurprise=4, MoodSurprise=12, BrowUpL/R=6,7`)
    if (mod17 && modCount > 7u && expr17 && exprCount > 12u) {
        const float surp = 0.65f * std::clamp(expr17[4], 0.0f, 1.0f) + 0.55f * std::clamp(expr17[12], 0.0f, 1.0f);
        if (surp > 0.35f) {
            const float browCap = 1.0f - 0.78f * (surp - 0.35f);
            for (std::uint32_t bi : { 6u, 7u }) {
                const float bv = std::clamp(mod17[bi], 0.0f, 1.0f);
                if (bv > browCap) {
                    mod17[bi] = browCap;
                    changed = true;
                }
            }
        }
    }

    // Full B/M/P calls for the pack's own lip seal. A normal crossfade (e.g.
    // 0.7 BMP + 0.3 vowel) already fits; only contradictory overdrive is limited.
    if (phon16 && phonCount > 2u) {
        const float seal = std::clamp(phon16[2], 0.0f, 1.0f);
        if (seal > 0.0f) {
            const float available = 1.0f - seal;
            for (std::uint32_t i = 0; i < std::min(phonCount, 16u); ++i) {
                if (i != 2u && phon16[i] > available + 1e-5f) {
                    phon16[i] = available;
                    changed = true;
                }
            }
        }
    }

    // Continuous, idempotent projection. The shout channel is read-only here.
    // Scale only the two writable speech weights into the remaining jaw budget.
    if (phon16 && phonCount > 1u) {
        const float shout = (expr17 && exprCount > 16u) ? std::clamp(expr17[16], 0.0f, 1.0f) : 0.0f;
        const float aah = std::clamp(phon16[0], 0.0f, 1.0f);
        const float bigAah = std::clamp(phon16[1], 0.0f, 1.0f);
        const float speechOpening = 0.65f * aah + bigAah;
        const float budget = 1.18f - 0.45f * shout;
        if (speechOpening > budget + 1e-5f) {
            const float scale = budget / speechOpening;
            phon16[0] = aah * scale;
            phon16[1] = bigAah * scale;
            changed = true;
        }
    }

    return changed;
}

// ============================================================================
// Cross-Gender Havok Bone-Translation Rig-Mismatch Stabilizer (`< 0.0005 ms`)
// Eliminates 1-frame `-1.55` unit (`-2.2 cm`) neck length snaps when OAR/DAR
// plays a Female-skeleton `.hkx` clip (`0.9474x` un-retargeted `Neck`/`Head`
// `local.translate` tracks, e.g. flower-basket carry idle) on a Male NPC (or
// vice versa), while preserving 100% of Havok `local.rotate` gesture motion
// and touching ZERO bytes (`modified = false`) on matching-rig animations!
// ============================================================================
struct CervicalTranslationGuardState {
    bool initialized = false;
    Vec3 refNeckLocalT{};
    Vec3 refHeadLocalT{};
};

struct CervicalTranslationGuardResult {
    bool modified = false;
    Vec3 outNeckLocalT{};
    Vec3 outHeadLocalT{};
    Vec3 outNeckWorldPos{};
    Vec3 outHeadWorldPos{};
};

inline CervicalTranslationGuardResult StabilizeCervicalBoneTranslationsAgainstRigMismatch(
    CervicalTranslationGuardState& ioState,
    const Vec3& spn2WorldPos,
    const Mat3& spn2WorldRot,
    float spn2WorldScale,
    const Vec3& liveNeckLocalT,
    const Mat3& neckWorldRot,
    float neckWorldScale,
    const Vec3& liveHeadLocalT,
    const Vec3* optClavLocalT = nullptr) noexcept
{
    CervicalTranslationGuardResult res{};
    res.outNeckLocalT = liveNeckLocalT;
    res.outHeadLocalT = liveHeadLocalT;

    const float neckLen = Length(liveNeckLocalT);
    const float headLen = Length(liveHeadLocalT);
    if (!std::isfinite(neckLen) || !std::isfinite(headLen) ||
        neckLen < 8.0f || neckLen > 40.0f || headLen < 2.5f || headLen > 20.0f)
    {
        return res;
    }

    // Both XPMSSE & Vanilla Male (`neck.z=22.0394, l_clav.z=19.4543`) and
    // Vanilla Female (`neck.z=20.8800, l_clav.z=18.4310`) share the exact
    // skeleton-invariant Z-axis ratio `neck.z / l_clav.z = 1.13288f` (unlike
    // 3D vector norm, which varies when XPMSSE / carry animations offset `l_clav.x/y`).
    constexpr float kCanonicalNeckZToClavZRatio = 1.13288f;
    bool haveClavRef = false;
    float clavRatio = 1.0f;
    if (optClavLocalT != nullptr) {
        const float clavZ = optClavLocalT->z;
        const float neckZ = liveNeckLocalT.z;
        if (std::isfinite(clavZ) && clavZ >= 12.0f && clavZ <= 28.0f &&
            std::isfinite(neckZ) && neckZ >= 8.0f && neckZ <= 40.0f)
        {
            haveClavRef = true;
            clavRatio = neckZ / (clavZ * kCanonicalNeckZToClavZRatio);
        }
    }

    if (haveClavRef) {
        if (clavRatio >= 0.9980f && clavRatio <= 1.0020f) {
            // Exact native un-squashed skeleton frame (and NOT a mid-blend frame): lock onto native rest!
            if (!ioState.initialized) {
                ioState.refNeckLocalT = liveNeckLocalT;
                ioState.refHeadLocalT = liveHeadLocalT;
                ioState.initialized = true;
            } else {
                const float dn = Length(liveNeckLocalT - ioState.refNeckLocalT);
                const float dh = Length(liveHeadLocalT - ioState.refHeadLocalT);
                if (dn >= 4.5f || dh >= 2.2f) {
                    ioState.refNeckLocalT = liveNeckLocalT;
                    ioState.refHeadLocalT = liveHeadLocalT;
                }
            }
        } else if (!ioState.initialized &&
                   ((clavRatio >= 0.915f && clavRatio < 0.9980f) || (clavRatio > 1.0020f && clavRatio <= 1.085f)))
        {
            // Actor spawned already mid-playing a cross-gender `.hkx` clip: recover native rest length immediately!
            const float invRatio = 1.0f / clavRatio;
            ioState.refNeckLocalT = liveNeckLocalT * invRatio;
            ioState.refHeadLocalT = liveHeadLocalT * invRatio;
            ioState.initialized = true;
        } else if (!ioState.initialized) {
            ioState.refNeckLocalT = liveNeckLocalT;
            ioState.refHeadLocalT = liveHeadLocalT;
            ioState.initialized = true;
        }
    } else if (!ioState.initialized) {
        ioState.refNeckLocalT = liveNeckLocalT;
        ioState.refHeadLocalT = liveHeadLocalT;
        ioState.initialized = true;
    }

    const float dNeck = Length(liveNeckLocalT - ioState.refNeckLocalT);
    const float dHead = Length(liveHeadLocalT - ioState.refHeadLocalT);
    if ((dNeck > 0.005f && dNeck < 4.5f) || (dHead > 0.005f && dHead < 2.2f)) {
        res.outNeckLocalT = ioState.refNeckLocalT;
        res.outHeadLocalT = ioState.refHeadLocalT;
        res.outNeckWorldPos = spn2WorldPos + spn2WorldRot.Mul(res.outNeckLocalT) * spn2WorldScale;
        res.outHeadWorldPos = res.outNeckWorldPos + neckWorldRot.Mul(res.outHeadLocalT) * neckWorldScale;
        res.modified = true;
    }

    return res;
}

// ============================================================================
// Universal Zero-Seam Clothed Sub-Collar Clearance Tuck
// Prevents lower/mid cervical skin from poking through Spine2/Clavicle-weighted
// outfit collars (e.g. V-neck tunics / MinerClothes) during large head pitch & yaw,
// while preserving `0.000000` seam drift at the 26-vertex body collar boundary
// and `0.000000` deformation on the jawline, chin, and face!
// ============================================================================
inline void ApplyClothedSubCollarClearanceTuck(
    std::vector<Vec3>& ioVerts,
    const std::array<Vec3, 26>& collar26,
    float tuckStrength,
    const std::vector<std::int16_t>& vertexClass) noexcept
{
    if (ioVerts.size() != vertexClass.size() || tuckStrength <= 1e-4f) {
        return;
    }
    const float clampedStrength = std::clamp(tuckStrength, 0.0f, 2.5f);

    float cx = 0.0f, cy = 0.0f;
    for (const auto& c : collar26) {
        cx += c.x;
        cy += c.y;
    }
    cx /= 26.0f;
    cy /= 26.0f;

    constexpr float kBandHeight = 5.60f;
    constexpr float kBaseTuckUnits = 0.52f;
    constexpr float kPi = 3.14159265358979323846f;

    auto smooth01 = [](float e0, float e1, float x) noexcept -> float {
        const float t = std::clamp((x - e0) / std::max(e1 - e0, 1e-6f), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };

    for (std::size_t index = 0; index < ioVerts.size(); ++index) {
        // On a short neck a protected chin vertex can enter the coat's height
        // band. Only the authored cervical shell can be tucked inside clothing.
        if (vertexClass[index] < 0 || vertexClass[index] >= 1000) continue;
        auto& v = ioVerts[index];
        // Quick Z reject (all collars sit between Z=106 and Z=118 in canonical space)
        if (v.z < 106.0f || v.z > 118.2f) {
            continue;
        }
        float bestD2_0 = 1e30f, bestD2_1 = 1e30f;
        int idx0 = 0, idx1 = 0;
        for (int k = 0; k < 26; ++k) {
            const float dx = v.x - collar26[k].x;
            const float dy = v.y - collar26[k].y;
            const float dz = v.z - collar26[k].z;
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 < bestD2_0) {
                bestD2_1 = bestD2_0; idx1 = idx0;
                bestD2_0 = d2;       idx0 = k;
            } else if (d2 < bestD2_1) {
                bestD2_1 = d2;       idx1 = k;
            }
        }
        // Strictly preserve `0.000000` seam on the 26-vertex body collar boundary!
        if (bestD2_0 < 1e-6f) {
            continue;
        }
        const float w0 = 1.0f / std::max(bestD2_0, 0.02f);
        const float w1 = 1.0f / std::max(bestD2_1, 0.02f);
        const float localCollarZ = (w0 * collar26[idx0].z + w1 * collar26[idx1].z) / (w0 + w1);
        const float zAbove = v.z - localCollarZ;
        if (zAbove <= 0.01f || zAbove >= kBandHeight) {
            continue;
        }

        const float rx = v.x - cx;
        const float ry = v.y - cy;
        const float rLen = std::sqrt(rx * rx + ry * ry);
        if (rLen < 0.35f) {
            continue;
        }

        // Protect submental chin underside (`ry > 4.8` forward of neck axis and `zAbove > 3.4`)
        const float chinGuard = 1.0f - smooth01(4.6f, 5.8f, ry) * smooth01(3.2f, 4.4f, zAbove);
        if (chinGuard <= 1e-4f) {
            continue;
        }

        const float dMin = std::sqrt(bestD2_0);
        const float seamRamp = smooth01(0.02f, 0.42f, dMin);
        const float u = zAbove / kBandHeight;
        const float bell = std::pow(std::sin(kPi * u), 0.85f);
        const float maxSafeTuck = std::min(kBaseTuckUnits * clampedStrength, 0.32f * rLen);
        const float tuck = maxSafeTuck * seamRamp * bell * chinGuard;
        v.x -= (rx / rLen) * tuck;
        v.y -= (ry / rLen) * tuck;
    }
}

// ============================================================================
// Subtle Real-Time Eyelid-Follows-Gaze (`< 0.001 ms`)
// Adds natural upper-eyelid micro-tracking when an actor glances downward
// (`LookDown = modifier[8]`), staying strictly below blink closure & guarded by
// SoftClampCompoundExpressions so eyelids never clip eyeballs!
// ============================================================================
inline bool ApplyEyelidFollowsGaze(float* mod17, std::uint32_t modCount) noexcept
{
    if (!mod17 || modCount <= 11u) return false;
    const float lookDown = std::clamp(mod17[8], 0.0f, 1.0f);
    if (lookDown <= 0.04f) return false;
    const float targetFollow = 0.26f * SmoothstepC2Scalar((lookDown - 0.04f) / 0.86f);
    bool changed = false;
    for (std::uint32_t side = 0u; side < 2u; ++side) {
        const float cur = std::clamp(mod17[side], 0.0f, 1.0f);
        // Only lift baseline blink gently when eyes are open (`cur < 0.42f`); never disturb active blinks or sleep!
        if (cur < targetFollow && cur < 0.42f) {
            const float next = std::min(0.42f, targetFollow);
            if (next - cur > 1e-4f) {
                mod17[side] = next;
                changed = true;
            }
        }
    }
    return changed;
}

// ============================================================================
// Idempotent Gameplay Expression Responsiveness (`< 0.002 ms`)
// Enhances Skyrim's subtle single-channel gameplay expression weights (`0.25..0.60`,
// e.g. Dialogue*/Mood*/Combat*) on MetaHead actors so facial expressions read clearly
// at gameplay camera distance while staying strictly <= 1.0 (Skyrim `ApplyMorph`
// skips weights > 1.0f!), zero-feedback across repeated downward passes, non-destructive
// to OStim/MfgFix modifiers, and cleanly zeroed on neutral return.
// ============================================================================
struct GameplayExpressionResponsivenessState {
    std::array<float, 17> lastNativeExpr{};
    std::array<float, 17> lastWrittenExpr{};
    std::array<float, 17> lastNativeMod{};
    std::array<float, 17> lastWrittenMod{};
    std::array<float, 17> lastCoupledModDelta{};
    bool                  active = false;

    void Reset() noexcept {
        lastNativeExpr.fill(0.0f);
        lastWrittenExpr.fill(0.0f);
        lastNativeMod.fill(0.0f);
        lastWrittenMod.fill(0.0f);
        lastCoupledModDelta.fill(0.0f);
        active = false;
    }
};

struct GameplayExpressionEnhanceResult {
    bool exprChanged = false;
    bool modChanged  = false;
};

inline GameplayExpressionEnhanceResult EnhanceGameplayExpressionVisibility(
    GameplayExpressionResponsivenessState& state,
    float* expr17, std::uint32_t exprCount,
    float* mod17,  std::uint32_t modCount) noexcept
{
    GameplayExpressionEnhanceResult res{};
    if (!expr17 || exprCount == 0u) {
        state.Reset();
        return res;
    }
    const std::uint32_t nExp = std::min<std::uint32_t>(exprCount, 17u);
    bool anyNativeExpr = false;

    for (std::uint32_t i = 0u; i < nExp; ++i) {
        const float raw = expr17[i];
        const float cur = std::isfinite(raw) ? std::clamp(raw, 0.0f, 1.0f) : 0.0f;
        if (i == 7u) {
            // Index 7 is MoodNeutral — never amplify neutral!
            state.lastNativeExpr[7] = 0.0f;
            state.lastWrittenExpr[7] = 0.0f;
            if (raw != cur) { expr17[7] = cur; res.exprChanged = true; }
            continue;
        }
        float nativeW = cur;
        if (state.active && std::abs(cur - state.lastWrittenExpr[i]) <= 1e-4f) {
            nativeW = state.lastNativeExpr[i];
        } else {
            state.lastNativeExpr[i] = nativeW;
        }

        float targetW = nativeW;
        if (nativeW > 0.015f) {
            anyNativeExpr = true;
            if (i == 16u) {
                // CombatShout already opens the jaw strongly; apply a light concave boost only.
                targetW = std::clamp(std::pow(nativeW, 0.88f) * 1.08f, 0.0f, 1.0f);
            } else {
                // Single-channel Dialogue*/Mood*/CombatAnger morphs on MetaHuman rigs sit at ~0.45-0.70x
                // of EFA amplitude; boost mid-range weights cleanly while capping strictly at 1.0f.
                targetW = std::clamp(std::pow(nativeW, 0.78f) * 1.18f, 0.0f, 1.0f);
            }
        }
        if (!std::isfinite(raw) || std::abs(raw - targetW) > 1e-5f) {
            expr17[i] = targetW;
            res.exprChanged = true;
        }
        state.lastWrittenExpr[i] = targetW;
    }
    for (std::uint32_t i = nExp; i < 17u; ++i) {
        state.lastNativeExpr[i] = 0.0f;
        state.lastWrittenExpr[i] = 0.0f;
    }

    // Subtle anatomical brow / cheek-squint micro-coupling driven strictly from native expression weights
    std::array<float, 17> desiredMod{};
    if (anyNativeExpr) {
        const auto nat = [&](std::uint32_t idx) noexcept -> float {
            return (idx < nExp) ? state.lastNativeExpr[idx] : 0.0f;
        };
        const float wAnger   = std::max({ nat(0u), nat(8u), nat(15u) });
        const float wFear    = std::max(nat(1u), nat(9u));
        const float wHappy   = std::max(nat(2u), nat(10u));
        const float wSad     = std::max(nat(3u), nat(11u));
        const float wSurp    = std::max(nat(4u), nat(12u));
        const float wPuzz    = std::max(nat(5u), nat(13u));
        const float wDisgust = std::max(nat(6u), nat(14u));

        // BrowDownL/R (2,3), BrowInL/R (4,5), BrowUpL/R (6,7), SquintL/R (12,13)
        desiredMod[2]  = std::clamp(0.26f * wAnger + 0.16f * wPuzz + 0.20f * wDisgust, 0.0f, 0.34f);
        desiredMod[3]  = std::clamp(0.26f * wAnger + 0.20f * wDisgust,                 0.0f, 0.34f);
        desiredMod[4]  = std::clamp(0.28f * wSad   + 0.22f * wFear + 0.14f * wPuzz,    0.0f, 0.34f);
        desiredMod[5]  = std::clamp(0.28f * wSad   + 0.22f * wFear,                    0.0f, 0.34f);
        desiredMod[6]  = std::clamp(0.30f * wSurp  + 0.24f * wFear,                    0.0f, 0.34f);
        desiredMod[7]  = std::clamp(0.30f * wSurp  + 0.24f * wFear + 0.22f * wPuzz,    0.0f, 0.34f);
        desiredMod[12] = std::clamp(0.24f * wHappy + 0.14f * wAnger + 0.20f * wDisgust, 0.0f, 0.32f);
        desiredMod[13] = std::clamp(0.24f * wHappy + 0.14f * wAnger + 0.20f * wDisgust, 0.0f, 0.32f);
    }

    bool anyCoupledDelta = false;
    if (mod17 && modCount > 0u) {
        const std::uint32_t nMod = std::min<std::uint32_t>(modCount, 17u);
        for (std::uint32_t m : { 2u, 3u, 4u, 5u, 6u, 7u, 12u, 13u }) {
            if (m >= nMod) {
                state.lastCoupledModDelta[m] = 0.0f;
                continue;
            }
            const float curRaw = std::isfinite(mod17[m]) ? std::clamp(mod17[m], 0.0f, 1.0f) : 0.0f;
            const float prevDelta = state.lastCoupledModDelta[m];
            const float baseMod = (state.active && prevDelta > 1e-5f && std::abs(curRaw - state.lastWrittenMod[m]) <= 1e-4f)
                ? state.lastNativeMod[m]
                : curRaw;
            const float targetMod = std::max(baseMod, desiredMod[m]);
            const float newDelta = std::max(0.0f, targetMod - baseMod);
            if (!std::isfinite(mod17[m]) || std::abs(mod17[m] - targetMod) > 1e-5f) {
                mod17[m] = targetMod;
                res.modChanged = true;
            }
            state.lastNativeMod[m] = baseMod;
            state.lastWrittenMod[m] = targetMod;
            state.lastCoupledModDelta[m] = newDelta;
            if (newDelta > 1e-5f) anyCoupledDelta = true;
        }
    } else {
        state.lastCoupledModDelta.fill(0.0f);
    }

    state.active = anyNativeExpr || anyCoupledDelta;
    return res;
}

// ============================================================================
// Real-Time Pose-Space Neck Muscle Dynamics (`NeckMusclePSD.bin` / `AGYPSD01`)
//   Channels (6): 0=yaw_left (right SCM), 1=yaw_right (left SCM),
//                 2=pitch_up, 3=pitch_down, 4=roll_left, 5=roll_right
//   Also recomputes smooth area-weighted vertex normals & orthogonal Creation Engine
//   tangent frames (N, T_u, B_v) across deformed neck triangles (`< 0.03 ms`/actor)!
// ============================================================================
struct NeckMusclePsdHeader {
    char          magic[8];        // "AGYPSD01"
    std::uint32_t version;         // 1
    std::uint32_t numHeadVerts;    // e.g. 22643
    std::uint32_t numNeckVerts;    // e.g. 1011
    std::uint32_t numActiveVerts;  // e.g. 871
    std::uint32_t numNeckTris;     // e.g. 1854
    std::uint32_t numChannels;     // 6
    std::uint32_t flags;           // 0
    float         channelScale[6];
    std::uint32_t reserved;
};
static_assert(sizeof(NeckMusclePsdHeader) == 64);

struct NeckMusclePsdPack {
    bool                       loaded = false;
    NeckMusclePsdHeader        header{};
    std::vector<std::uint16_t> neckVertIndices;   // [numNeckVerts] -> global Face vertex index
    std::vector<std::uint16_t> neckVertWeldPair;  // [numNeckVerts] -> local partner index or 0xFFFF
    std::vector<std::uint16_t> neckTrisLocal;     // [numNeckTris * 3] -> local [0..numNeckVerts-1]
    std::vector<float>         neckBaseUV;        // [numNeckVerts * 2] -> (u, v)
    std::vector<std::uint8_t>  neckFreeMask;      // [numNeckVerts] -> 1=movable free neck, 0=locked border/collar
    std::vector<Vec3>          channelDeltas[6];  // dequantized [numNeckVerts] per channel for fast FMA!

    bool LoadForGeometry(const std::uint8_t* bytes, std::size_t len, const CanonicalGeometryPack& geometry, std::string& error) {
        if (geometry.parts.empty()) {
            loaded = false; error = "Missing face geometry for muscle field"; return false;
        }
        if (!LoadFromMemory(bytes, len, geometry.parts.front().restPos.size(), error)) return false;
        const auto& rest = geometry.parts.front().restPos;
        Vec3 center{};
        for (const auto& p : geometry.collarHeadRest) center += p * (1.f / 26);
        float radius = 0.f;
        for (const auto& p : geometry.collarHeadRest) radius += std::hypot(p.x-center.x,p.y-center.y) / 26;
        if (!(radius > 1.e-4f) || geometry.renderVertexClass.size() != rest.size()) {
            loaded = false; error = "Missing muscle reference surface"; return false;
        }
        for (std::size_t i=0; i<neckVertIndices.size(); ++i) {
            const auto vertex = neckVertIndices[i];
            const auto region = geometry.renderVertexClass[vertex];
            if (!neckFreeMask[i]) continue;
            if (region < 0 || static_cast<std::size_t>(region) >= geometry.numFree) {
                loaded = false; error = "Movable muscle vertex outside free neck"; return false;
            }
            const Vec3 p = rest[vertex] - center;
            const float length = std::hypot(p.x,p.y);
            if (length < 1.e-4f) continue;
            const Vec3 radial{p.x/length,p.y/length,0.f};
            // Keep small authored relief, tangential motion and vertical tendon pull.
            // Compress only the excess radial excursion of a turn, once per loaded pack.
            const float onset = radius * .012f;
            const float span = radius * .014f;
            for (int channel : {0, 1}) {
                auto& delta = channelDeltas[channel][i];
                const float r = Dot(delta, radial);
                const float excess = std::abs(r) - onset;
                if (excess <= 0.f) continue;
                const float eased = onset + span * excess / (span + excess);
                delta += radial * (std::copysign(eased,r)-r);
            }
        }
        return true;
    }

    bool LoadFromMemory(const std::uint8_t* bytes, std::size_t len, std::size_t expectedFaceVerts, std::string& outErr) {
        loaded = false;
        if (!bytes || len < sizeof(NeckMusclePsdHeader)) {
            outErr = "NeckMusclePSD.bin too small";
            return false;
        }
        std::memcpy(&header, bytes, sizeof(NeckMusclePsdHeader));
        if (std::memcmp(header.magic, "AGYPSD01", 8) != 0 || header.version != 1u ||
            header.numChannels != 6u || header.numNeckVerts == 0u || header.numNeckTris == 0u ||
            header.numHeadVerts != expectedFaceVerts || expectedFaceVerts > 65535 || header.numNeckVerts > expectedFaceVerts ||
            header.numNeckVerts > 65535 || header.numActiveVerts > header.numNeckVerts)
        {
            outErr = "Incompatible NeckMusclePSD.bin header or face vertex count";
            return false;
        }
        for (int c = 0; c < 6; ++c) {
            if (!std::isfinite(header.channelScale[c]) || header.channelScale[c] < 0.0f || header.channelScale[c] > 1.0f) {
                outErr = "Invalid channelScale in NeckMusclePSD.bin";
                return false;
            }
        }
        const std::size_t nV = header.numNeckVerts;
        const std::size_t nT = header.numNeckTris;
        const std::size_t expectedBytes = 64ull + nV * 4ull + nT * 6ull + nV * 8ull + nV + 6ull * nV * 6ull;
        if (len != expectedBytes) {
            outErr = "Unexpected NeckMusclePSD.bin byte length";
            return false;
        }
        std::size_t off = 64u;
        neckVertIndices.resize(nV);
        std::memcpy(neckVertIndices.data(), bytes + off, nV * 2u); off += nV * 2u;
        neckVertWeldPair.resize(nV);
        std::memcpy(neckVertWeldPair.data(), bytes + off, nV * 2u); off += nV * 2u;
        neckTrisLocal.resize(nT * 3u);
        std::memcpy(neckTrisLocal.data(), bytes + off, nT * 6u); off += nT * 6u;
        neckBaseUV.resize(nV * 2u);
        std::memcpy(neckBaseUV.data(), bytes + off, nV * 8u); off += nV * 8u;
        for (float uv : neckBaseUV) {
            if (!std::isfinite(uv)) { outErr = "Non-finite UV in NeckMusclePSD.bin"; return false; }
        }
        neckFreeMask.resize(nV);
        std::memcpy(neckFreeMask.data(), bytes + off, nV); off += nV;

        std::vector<bool> seen(expectedFaceVerts);
        std::size_t active = 0;
        for (std::size_t i = 0; i < nV; ++i) {
            if (neckFreeMask[i] > 1) { outErr = "Invalid PSD free mask"; return false; }
            active += neckFreeMask[i];
            if (neckVertIndices[i] >= expectedFaceVerts) { outErr = "PSD vertex index OOB"; return false; }
            if (seen[neckVertIndices[i]]) { outErr = "Duplicate PSD vertex"; return false; }
            seen[neckVertIndices[i]] = true;
            if (neckVertWeldPair[i] != 0xFFFFu && neckVertWeldPair[i] >= nV) { outErr = "PSD weld pair OOB"; return false; }
        }
        if (active != header.numActiveVerts) { outErr = "PSD active vertex count mismatch"; return false; }
        for (std::size_t i = 0; i < nT * 3u; ++i) {
            if (neckTrisLocal[i] >= nV) { outErr = "PSD triangle index OOB"; return false; }
        }
        for (int c = 0; c < 6; ++c) {
            channelDeltas[c].resize(nV);
            const float sc = header.channelScale[c];
            // Read via memcpy rather than an unaligned int16_t* cast (off can be odd when nV is odd).
            for (std::size_t i = 0; i < nV; ++i) {
                std::int16_t q[3]{};
                std::memcpy(q, bytes + off + i * 6u, sizeof(q));
                channelDeltas[c][i] = {
                    static_cast<float>(q[0]) * sc,
                    static_cast<float>(q[1]) * sc,
                    static_cast<float>(q[2]) * sc
                };
            }
            off += nV * 6u;
        }
        loaded = true;
        return true;
    }
};

struct NeckMusclePoseWeights {
    std::array<float, 6> w{}; // 0:yawL, 1:yawR, 2:pitchU, 3:pitchD, 4:rollL, 5:rollR
    float                yawDeg = 0.0f;
    float                pitchDeg = 0.0f;
    float                rollDeg = 0.0f;
};

inline float NeckMuscleGain(float strength) noexcept {
    const float value = std::clamp(strength, 0.f, 2.f);
    const float boost = std::max(0.f, value - 1.f);
    return value + 2.f * boost * boost;
}

inline NeckMusclePoseWeights EvaluateNeckMusclePoseWeights(
    const CanonicalGeometryPack& pack,
    const Mat3& spn2WorldRot,
    const Mat3& headWorldRot,
    float strength) noexcept
{
    NeckMusclePoseWeights out{};
    const float clampedStrength = NeckMuscleGain(strength);
    if (clampedStrength <= 1e-4f) return out;

    const Mat3 R0_rest = pack.restBones[0].Upper3x3();
    const Mat3 R2_rest = pack.restBones[2].Upper3x3();
    const Mat3 Q0 = spn2WorldRot * R0_rest.Transpose();
    const Mat3 Q2 = headWorldRot * R2_rest.Transpose();
    const Vec3 wRel = LogSO3(Q0.Transpose() * Q2);

    constexpr float kRadToDeg = 180.0f / std::numbers::pi_v<float>;
    // +Z = head turns LEFT (right SCM contracts), +X = chin UP, -Y = head tilts LEFT
    const float yawDeg   = wRel.z * kRadToDeg;
    const float pitchDeg = wRel.x * kRadToDeg;
    const float rollDeg  = -wRel.y * kRadToDeg;
    out.yawDeg = yawDeg;
    out.pitchDeg = pitchDeg;
    out.rollDeg = rollDeg;

    auto activate = [&](float deg, float deadDeg, float fullDeg, float maxCap) noexcept -> float {
        if (deg <= deadDeg) return 0.0f;
        const float u = (deg - deadDeg) / std::max(fullDeg - deadDeg, 1.0f);
        // Strictly C^2 zero-slope onset at u=0 (eliminates pow(s,0.72) infinite slope)
        // while keeping responsive physiological SCM engagement across 15..25 deg turns.
        const float c2 = SmoothstepC2Scalar(std::clamp(u, 0.0f, 1.0f));
        const float s = 1.0f - (1.0f - c2) * (1.0f - c2);
        const float extra = (u > 1.0f) ? std::min(maxCap - 1.0f, 0.35f * (u - 1.0f)) : 0.0f;
        return std::min(maxCap, s + extra) * clampedStrength;
    };

    out.w[0] = activate( yawDeg,   2.0f, 36.0f, 1.30f); // yaw_left  -> right SCM
    out.w[1] = activate(-yawDeg,   2.0f, 36.0f, 1.30f); // yaw_right -> left SCM
    out.w[2] = activate( pitchDeg, 2.0f, 28.0f, 1.25f); // pitch_up
    out.w[3] = activate(-pitchDeg, 2.0f, 28.0f, 1.25f); // pitch_down
    out.w[4] = activate( rollDeg,  2.0f, 22.0f, 1.20f); // roll_left
    out.w[5] = activate(-rollDeg,  2.0f, 22.0f, 1.20f); // roll_right
    return out;
}

struct PackedNeckVertexBasis {
    std::uint8_t nrmAndTuY[4]; // [N.x, N.y, N.z, T_u.y]
    std::uint8_t bitAndTuZ[4]; // [B_v.x, B_v.y, B_v.z, T_u.z]
    float        tuX;          // stored in BSDynamicTriShape::dynamicData[v].w
};

struct NeckNormalDeltaQuat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
};

inline NeckNormalDeltaQuat ShortestArcNeckDeltaQuat(const Vec3& nRest, const Vec3& nPosed) noexcept {
    const float d = std::clamp(Dot(nRest, nPosed), -1.0f, 1.0f);
    if (d >= 1.0f - 1e-6f || d <= -1.0f + 1e-5f) {
        return NeckNormalDeltaQuat{};
    }
    const Vec3 c = Cross(nRest, nPosed);
    const float qw = 1.0f + d;
    const float lenSq = c.x * c.x + c.y * c.y + c.z * c.z + qw * qw;
    if (lenSq <= 1e-12f) {
        return NeckNormalDeltaQuat{};
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    return NeckNormalDeltaQuat{ c.x * invLen, c.y * invLen, c.z * invLen, qw * invLen };
}

inline Vec3 RotateVecByNeckDeltaQuat(const NeckNormalDeltaQuat& q, const Vec3& v) noexcept {
    const Vec3 qv{ q.x, q.y, q.z };
    const Vec3 t = Cross(qv, v) * 2.0f;
    return v + t * q.w + Cross(qv, t);
}

// Applies the incremental PSD deformation rotation directly to the NIF's authored
// (4-ring body-collar welded) tangent basis. At w=0 (q == Identity), this copies
// the authored basis bit-for-bit identically (`0.000 deg` jump on collar rings!).
inline void ApplyNeckBasisDeltaRotation(
    const PackedNeckVertexBasis& rest,
    const NeckNormalDeltaQuat& q,
    PackedNeckVertexBasis& out) noexcept
{
    if (q.w >= 1.0f - 1e-7f) {
        out = rest;
        return;
    }
    auto unpackU8 = [](std::uint8_t b) noexcept -> float {
        return (static_cast<float>(b) / 255.0f) * 2.0f - 1.0f;
    };
    auto packU8 = [](float v) noexcept -> std::uint8_t {
        const float s = std::clamp(v * 0.5f + 0.5f, 0.0f, 1.0f);
        return static_cast<std::uint8_t>(std::lround(s * 255.0f));
    };
    auto safeNorm = [](const Vec3& v, const Vec3& fallback) noexcept -> Vec3 {
        const float len = Length(v);
        return (len > 1e-7f) ? (v * (1.0f / len)) : fallback;
    };

    const Vec3 origN = safeNorm(
        Vec3{ unpackU8(rest.nrmAndTuY[0]), unpackU8(rest.nrmAndTuY[1]), unpackU8(rest.nrmAndTuY[2]) },
        Vec3{ 0.0f, 1.0f, 0.0f });
    const Vec3 origTu = safeNorm(
        Vec3{ rest.tuX, unpackU8(rest.nrmAndTuY[3]), unpackU8(rest.bitAndTuZ[3]) },
        Vec3{ 1.0f, 0.0f, 0.0f });
    const Vec3 origBv = safeNorm(
        Vec3{ unpackU8(rest.bitAndTuZ[0]), unpackU8(rest.bitAndTuZ[1]), unpackU8(rest.bitAndTuZ[2]) },
        Vec3{ 0.0f, 0.0f, 1.0f });
    const float hand = (Dot(Cross(origTu, origBv), origN) < 0.0f) ? -1.0f : 1.0f;

    const Vec3 N = safeNorm(RotateVecByNeckDeltaQuat(q, origN), origN);
    const Vec3 rTu = RotateVecByNeckDeltaQuat(q, origTu);
    const Vec3 Tu = safeNorm(rTu - N * Dot(N, rTu), safeNorm(Cross(Vec3{ 0.0f, 0.0f, 1.0f }, N), Vec3{ 1.0f, 0.0f, 0.0f }));
    const Vec3 rBv = RotateVecByNeckDeltaQuat(q, origBv);
    const Vec3 bvRaw = rBv - N * Dot(N, rBv) - Tu * Dot(Tu, rBv);
    const Vec3 Bv = safeNorm(bvRaw, Cross(N, Tu) * hand);

    out.nrmAndTuY[0] = packU8(N.x);
    out.nrmAndTuY[1] = packU8(N.y);
    out.nrmAndTuY[2] = packU8(N.z);
    out.nrmAndTuY[3] = packU8(Tu.y);
    out.bitAndTuZ[0] = packU8(Bv.x);
    out.bitAndTuZ[1] = packU8(Bv.y);
    out.bitAndTuZ[2] = packU8(Bv.z);
    out.bitAndTuZ[3] = packU8(Tu.z);
    out.tuX = Tu.x;
}

// Computes exact PSD muscle displacements AND per-vertex incremental minimal SO(3)
// normal-delta quaternions (`nRest -> nPosed`) so authored 4-ring collar normals and
// `Canonical_NeckBridge_QuatLUT.bin` tangent frames are preserved with `0.000 deg` pop!
inline void EvaluateNeckMuscleDeltasAndDeltaQuats(
    const NeckMusclePsdPack& psd,
    const std::array<float, 6>& weights,
    const Vec3* neckNeutralPos,
    std::vector<Vec3>& outDeltas,
    std::vector<NeckNormalDeltaQuat>& outDeltaQuats)
{
    const std::size_t nV = psd.header.numNeckVerts;
    const std::size_t nT = psd.header.numNeckTris;
    outDeltas.assign(nV, Vec3{});
    outDeltaQuats.assign(nV, NeckNormalDeltaQuat{});

    bool anyWeight = false;
    for (int c = 0; c < 6; ++c) {
        const float wc = weights[c];
        if (std::abs(wc) <= 1e-5f) continue;
        anyWeight = true;
        const Vec3* ch = psd.channelDeltas[c].data();
        for (std::size_t i = 0; i < nV; ++i) {
            outDeltas[i] += ch[i] * wc;
        }
    }
    if (!anyWeight) return;

    thread_local std::vector<Vec3> defPos;
    thread_local std::vector<Vec3> accRestN;
    thread_local std::vector<Vec3> accPosedN;
    defPos.resize(nV);
    accRestN.assign(nV, Vec3{});
    accPosedN.assign(nV, Vec3{});

    for (std::size_t i = 0; i < nV; ++i) {
        defPos[i] = neckNeutralPos[i] + outDeltas[i];
    }

    const auto* tris = psd.neckTrisLocal.data();
    for (std::size_t t = 0; t < nT; ++t) {
        const std::uint16_t i0 = tris[t * 3 + 0];
        const std::uint16_t i1 = tris[t * 3 + 1];
        const std::uint16_t i2 = tris[t * 3 + 2];
        const Vec3 fnRest = Cross(neckNeutralPos[i1] - neckNeutralPos[i0], neckNeutralPos[i2] - neckNeutralPos[i0]);
        const Vec3 fnPosed = Cross(defPos[i1] - defPos[i0], defPos[i2] - defPos[i0]);
        accRestN[i0] += fnRest; accRestN[i1] += fnRest; accRestN[i2] += fnRest;
        accPosedN[i0] += fnPosed; accPosedN[i1] += fnPosed; accPosedN[i2] += fnPosed;
    }

    // Weld smooth normals across posterior UV seam duplicates (`0.000 deg` seam!)
    for (std::size_t i = 0; i < nV; ++i) {
        const std::uint16_t partner = psd.neckVertWeldPair[i];
        if (partner != 0xFFFFu && partner > i) {
            const Vec3 sumR = accRestN[i] + accRestN[partner];
            const Vec3 sumP = accPosedN[i] + accPosedN[partner];
            accRestN[i] = sumR; accRestN[partner] = sumR;
            accPosedN[i] = sumP; accPosedN[partner] = sumP;
        }
    }

    for (std::size_t i = 0; i < nV; ++i) {
        if (!psd.neckFreeMask[i]) continue;
        const float lenR = Length(accRestN[i]);
        const float lenP = Length(accPosedN[i]);
        if (lenR > 1e-7f && lenP > 1e-7f) {
            outDeltaQuats[i] = ShortestArcNeckDeltaQuat(accRestN[i] * (1.0f / lenR), accPosedN[i] * (1.0f / lenP));
        }
    }
}

// Computes exact PSD muscle displacements AND smooth welded vertex normals + orthogonal Creation Engine
// tangent frames (N, T_u, B_v) for all active neck vertices (`< 0.025 ms`!).
// When `authoredRestBasis` is supplied (runtime & NIF-continuity tests), rotates the authored NIF
// 4-ring collar-welded basis incrementally (`0.000 deg` jump at w=0).
inline void EvaluateNeckMuscleDeltasAndNormals(
    const NeckMusclePsdPack& psd,
    const std::array<float, 6>& weights,
    const Vec3* neckNeutralPos, // [psd.header.numNeckVerts] current neutral+sculpt+expr positions
    std::vector<Vec3>& outDeltas,
    std::vector<PackedNeckVertexBasis>& outBasis,
    const PackedNeckVertexBasis* authoredRestBasis = nullptr)
{
    const std::size_t nV = psd.header.numNeckVerts;
    const std::size_t nT = psd.header.numNeckTris;
    if (authoredRestBasis != nullptr) {
        thread_local std::vector<NeckNormalDeltaQuat> deltaQuats;
        EvaluateNeckMuscleDeltasAndDeltaQuats(psd, weights, neckNeutralPos, outDeltas, deltaQuats);
        outBasis.resize(nV);
        for (std::size_t i = 0; i < nV; ++i) {
            if (!psd.neckFreeMask[i]) {
                outBasis[i] = authoredRestBasis[i];
            } else {
                ApplyNeckBasisDeltaRotation(authoredRestBasis[i], deltaQuats[i], outBasis[i]);
            }
        }
        return;
    }

    outDeltas.assign(nV, Vec3{});
    outBasis.resize(nV);

    for (int c = 0; c < 6; ++c) {
        const float wc = weights[c];
        if (std::abs(wc) <= 1e-5f) continue;
        const Vec3* ch = psd.channelDeltas[c].data();
        for (std::size_t i = 0; i < nV; ++i) {
            outDeltas[i] += ch[i] * wc;
        }
    }

    thread_local std::vector<Vec3> defPos;
    thread_local std::vector<Vec3> accN;
    thread_local std::vector<Vec3> accTu;
    thread_local std::vector<Vec3> accBv;
    defPos.resize(nV);
    accN.assign(nV, Vec3{});
    accTu.assign(nV, Vec3{});
    accBv.assign(nV, Vec3{});

    for (std::size_t i = 0; i < nV; ++i) {
        defPos[i] = neckNeutralPos[i] + outDeltas[i];
    }

    const auto* tris = psd.neckTrisLocal.data();
    const float* uvs = psd.neckBaseUV.data();
    for (std::size_t t = 0; t < nT; ++t) {
        const std::uint16_t i0 = tris[t * 3 + 0];
        const std::uint16_t i1 = tris[t * 3 + 1];
        const std::uint16_t i2 = tris[t * 3 + 2];
        const Vec3 e1 = defPos[i1] - defPos[i0];
        const Vec3 e2 = defPos[i2] - defPos[i0];
        const Vec3 fn = Cross(e1, e2);
        accN[i0] += fn;
        accN[i1] += fn;
        accN[i2] += fn;

        const float du1 = uvs[i1 * 2 + 0] - uvs[i0 * 2 + 0];
        const float dv1 = uvs[i1 * 2 + 1] - uvs[i0 * 2 + 1];
        const float du2 = uvs[i2 * 2 + 0] - uvs[i0 * 2 + 0];
        const float dv2 = uvs[i2 * 2 + 1] - uvs[i0 * 2 + 1];
        const float det = du1 * dv2 - du2 * dv1;
        if (std::abs(det) > 1e-10f) {
            const float invDet = 1.0f / det;
            const Vec3 tu = (e1 * dv2 - e2 * dv1) * invDet;
            const Vec3 bv = (e2 * du1 - e1 * du2) * invDet;
            accTu[i0] += tu; accTu[i1] += tu; accTu[i2] += tu;
            accBv[i0] += bv; accBv[i1] += bv; accBv[i2] += bv;
        }
    }

    // Weld smooth normals across posterior UV seam duplicates (`0.000 deg` seam!)
    for (std::size_t i = 0; i < nV; ++i) {
        const std::uint16_t partner = psd.neckVertWeldPair[i];
        if (partner != 0xFFFFu && partner > i) {
            const Vec3 sumN = accN[i] + accN[partner];
            accN[i] = sumN;
            accN[partner] = sumN;
        }
    }

    auto packU8 = [](float v) noexcept -> std::uint8_t {
        const float s = std::clamp(v * 0.5f + 0.5f, 0.0f, 1.0f);
        return static_cast<std::uint8_t>(std::lround(s * 255.0f));
    };

    auto safeNorm = [](const Vec3& v, const Vec3& fallback) noexcept -> Vec3 {
        const float len = Length(v);
        return (len > 1e-7f) ? (v * (1.0f / len)) : fallback;
    };

    for (std::size_t i = 0; i < nV; ++i) {
        const Vec3 N = safeNorm(accN[i], Vec3{ 0.0f, 1.0f, 0.0f });
        // Gram-Schmidt orthogonalize T_u and B_v against N
        const Vec3 tuRaw = accTu[i] - N * Dot(N, accTu[i]);
        const Vec3 Tu = safeNorm(tuRaw, safeNorm(Cross(Vec3{ 0.0f, 0.0f, 1.0f }, N), Vec3{ 1.0f, 0.0f, 0.0f }));
        Vec3 bvRaw = accBv[i] - N * Dot(N, accBv[i]) - Tu * Dot(Tu, accBv[i]);
        Vec3 Bv = safeNorm(bvRaw, Cross(N, Tu));
        auto& dst = outBasis[i];
        dst.nrmAndTuY[0] = packU8(N.x);
        dst.nrmAndTuY[1] = packU8(N.y);
        dst.nrmAndTuY[2] = packU8(N.z);
        dst.nrmAndTuY[3] = packU8(Tu.y);
        dst.bitAndTuZ[0] = packU8(Bv.x);
        dst.bitAndTuZ[1] = packU8(Bv.y);
        dst.bitAndTuZ[2] = packU8(Bv.z);
        dst.bitAndTuZ[3] = packU8(Tu.z);
        dst.tuX = Tu.x;
    }
}

} // namespace agy_m3
