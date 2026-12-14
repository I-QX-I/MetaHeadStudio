#pragma once
#include <map>
// ============================================================================
// MetaHeadFramework v3.5.0 — Standard pack/6 and pack/7 Registry, Cross-Pack
// Modular 3D Groom Ecosystem, Canonical k=4 Surface-Delta Groom Conformer,
// Zero-Deadlock UI Bridge & USVFS-Safe Preset/Cosave Codec.
// Shared between `MetaHeadFramework.dll` and `metahead_framework_test.exe`.
// ZERO pack-specific hardcoding: resource heads and legacy record heads use the same actor state.
// ============================================================================

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <immintrin.h>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <rapidjson/document.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>
#include "resource_parts.h"
#include "skin_surface.h"
#include "asset_stream.h"
#include "../common/asset_digest.h"

#include "../agy-m2-gpu-composer/gpu_composer_core.h"
#include "../agy-m3-geometry-sculpt/geometry_sculpt_core.h"
#include "neck_width_landmarks.h"
#include "canonical_hair_surface.h"
#include "external_hair_contact.h"
#include "hair_rest_cache.h"

namespace metahead_fw {

namespace fs = std::filesystem;

inline bool ReadSmallTextFile(const fs::path& path, std::size_t limit, std::string& text) {
    std::ifstream stream(path,std::ios::binary | std::ios::ate);
    if (!stream) return false;
    const auto length = static_cast<std::streamoff>(stream.tellg());
    if (length <= 0 || static_cast<std::uint64_t>(length) > limit) return false;
    text.resize(static_cast<std::size_t>(length));
    stream.seekg(0);
    return static_cast<bool>(stream.read(text.data(),length));
}

inline constexpr std::string_view kLegacyPackSchema = "metahead-pack/6";
// Framework release the pack "requires" block is compared with. plugin_main.cpp
// static_asserts that it equals the VERSION file used for the DLL resource.
inline constexpr std::array<int, 3> kFrameworkReleaseVersion{ 3, 5, 51 };

inline constexpr bool helgenIntroBlocksStudio(unsigned stage, bool wearingPlayerCuffs, bool inQuestScene,
    bool scriptedControls, bool seated) noexcept {
    return wearingPlayerCuffs || (stage < 240 && (inQuestScene || (scriptedControls && (stage > 0 || seated))));
}
// Capabilities a pack may demand in "requires.features". Packs may only list
// names from this table; each name stays supported once published.
inline constexpr std::array<std::string_view, 9> kPackFeatures{
    "resource-parts",        // metahead-pack/7 resource_parts graph
    "prefit-hair",           // prefit_pack_ids / prefit_face_sha256
    "static-hair-fallback",  // static_fallback_* hair branch
    "distance-lod",          // hair distance_lod bands
    "matte-fiber-beard",     // beards material_model matte_fiber
    "face-contact-shell",    // core_headparts.face_contact_geometry_node
    "neck-muscle-psd",       // NeckMusclePSD.bin pose-driven neck muscles
    "studio-expressions",    // studio_expressions presets
    "scene-light-registration", // rebuilt parts receive scene lights and shadows (3.5.7)
};
inline constexpr std::size_t      kCanonicalWeldedFaceVertexCount = 22676u;
// Exact algebraic 1.0x neutral identity in Skyrim `Lighting.hlsl` (`2*c*t*(1-t) + t^2 === t` at `c = 0.5`)
// AND Community Shaders `Hair.hlsli` (`(c - 0.5)*2 === 0.0` at `c = 0.5`):
inline constexpr float            kNeutralSkyrimHairTintChannel = 0.5f;
inline constexpr float            kDefaultBrowRootDarkening = 1.0f;
inline constexpr float            kMaxBrowRootDarkening = 2.0f;
inline constexpr float            kDefaultBrowAlphaScale = 0.60f;

[[nodiscard]] inline float EvalSkyrimHairTintShaderChannel(float texSrgb, float tintChannel) noexcept {
    const float t = std::clamp(texSrgb, 0.0f, 1.0f);
    const float c = std::clamp(tintChannel, 0.0f, 1.0f);
    const float term = c * t * 2.0f * (1.0f - t);
    return std::clamp(t * t + term, 0.0f, 1.0f);
}

[[nodiscard]] inline float HalfBitsToFloat16(std::uint16_t h) noexcept {
    const std::uint32_t sign = static_cast<std::uint32_t>(h & 0x8000u) << 16u;
    std::uint32_t exp = (h >> 10u) & 0x1Fu;
    std::uint32_t mant = h & 0x03FFu;
    std::uint32_t bits = 0u;
    if (exp == 0u) {
        if (mant == 0u) {
            bits = sign;
        } else {
            exp = 1u;
            while ((mant & 0x0400u) == 0u) {
                mant <<= 1u;
                --exp;
            }
            mant &= 0x03FFu;
            bits = sign | ((exp + (127u - 15u)) << 23u) | (mant << 13u);
        }
    } else if (exp == 31u) {
        bits = sign | 0x7F800000u | (mant << 13u);
    } else {
        bits = sign | ((exp + (127u - 15u)) << 23u) | (mant << 13u);
    }
    return std::bit_cast<float>(bits);
}

[[nodiscard]] inline std::uint16_t FloatToHalfBits16(float val) noexcept {
    if (!std::isfinite(val)) return 0u;
    const std::uint32_t bits = std::bit_cast<std::uint32_t>(val);
    const std::uint16_t sign = static_cast<std::uint16_t>((bits >> 16u) & 0x8000u);
    const std::int32_t exp = static_cast<std::int32_t>((bits >> 23u) & 0xFFu) - 127 + 15;
    std::uint32_t mant = bits & 0x007FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return sign;
        mant |= 0x00800000u;
        const int shift = 14 - exp;
        const std::uint32_t halfMant = (mant + (1u << (shift - 1))) >> shift;
        return static_cast<std::uint16_t>(sign | std::min<std::uint32_t>(halfMant, 0x03FFu));
    }
    if (exp >= 31) {
        return static_cast<std::uint16_t>(sign | 0x7BFFu);
    }
    const std::uint32_t rounded = mant + 0x00001000u;
    if ((rounded & 0x00800000u) != 0u) {
        if (exp + 1 >= 31) return static_cast<std::uint16_t>(sign | 0x7BFFu);
        return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(exp + 1) << 10u));
    }
    return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(exp) << 10u) | (rounded >> 13u));
}

// Align the canonical collar UV bounds to the live bounds using independent U/V scale and translation.
// Orientation and island ordering must be preserved for corresponding skin points to align.
inline void ComputeLiveCollarUvScaleOffset(
    const std::vector<std::pair<float, float>>& liveCollarUVs,
    float (&outScaleOffset)[4]) noexcept
{
    outScaleOffset[0] = 1.0f;
    outScaleOffset[1] = 1.0f;
    outScaleOffset[2] = 0.0f;
    outScaleOffset[3] = 0.0f;
    if (liveCollarUVs.size() < 12u) return;

    float uMin = 1e9f, uMax = -1e9f;
    float vMin = 1e9f, vMax = -1e9f;
    for (const auto& [u, v] : liveCollarUVs) {
        if (!std::isfinite(u) || !std::isfinite(v)) return;
        uMin = std::min(uMin, u);
        uMax = std::max(uMax, u);
        vMin = std::min(vMin, v);
        vMax = std::max(vMax, v);
    }
    const float uSpan = uMax - uMin;
    const float vSpan = vMax - vMin;
    if (uSpan < 0.015f || uSpan > 0.65f || vSpan < 0.015f || vSpan > 0.65f) {
        return;
    }
    constexpr float kRefU0 = 0.4597f, kRefU1 = 0.5405f;
    constexpr float kRefV0 = 0.5142f, kRefV1 = 0.5835f;
    if (std::abs(uMin - kRefU0) < 0.0025f && std::abs(uMax - kRefU1) < 0.0025f &&
        std::abs(vMin - kRefV0) < 0.0025f && std::abs(vMax - kRefV1) < 0.0025f)
    {
        return;
    }
    const float scaleU = uSpan / (kRefU1 - kRefU0);
    const float scaleV = vSpan / (kRefV1 - kRefV0);
    const float offU   = 0.5f * (uMin + uMax) - 0.5f * (kRefU0 + kRefU1) * scaleU;
    const float offV   = 0.5f * (vMin + vMax) - 0.5f * (kRefV0 + kRefV1) * scaleV;
    outScaleOffset[0] = scaleU;
    outScaleOffset[1] = scaleV;
    outScaleOffset[2] = offU;
    outScaleOffset[3] = offV;
}

// Distinguishes continuous single-chart body collar UVs (Vanilla, CBBE/3BA, UNP/BHUNP, HIMBO, TNG)
// from multi-chart split-UV body collars (e.g. UBE 2.0 or custom split-UV torsos/armors) purely
// from collar UV continuity, with zero mod-specific hardcoding.
inline bool IsSingleChartCollarUV(const std::vector<std::pair<float, float>>& liveCollarUVs) noexcept {
    const std::size_t n = liveCollarUVs.size();
    if (n < 12u) return true;
    float uMin = 1e9f, uMax = -1e9f;
    float vMin = 1e9f, vMax = -1e9f;
    float maxEdgeDelta = 0.0f;
    for (std::size_t i = 0; i < n; ++i) {
        const auto [u0, v0] = liveCollarUVs[i];
        const auto [u1, v1] = liveCollarUVs[(i + 1u) % n];
        if (!std::isfinite(u0) || !std::isfinite(v0) || !std::isfinite(u1) || !std::isfinite(v1)) return true;
        uMin = std::min(uMin, u0); uMax = std::max(uMax, u0);
        vMin = std::min(vMin, v0); vMax = std::max(vMax, v0);
        const float du = std::abs(u1 - u0);
        const float dv = std::abs(v1 - v0);
        maxEdgeDelta = std::max(maxEdgeDelta, std::max(du, dv));
    }
    const float uSpan = uMax - uMin;
    const float vSpan = vMax - vMin;
    return (uSpan <= 0.30f && vSpan <= 0.30f && maxEdgeDelta <= 0.08f);
}

// Builds exact 2048-column `(botBodyUV, topBodyUV)` lookup tables for any multi-chart UV body
// (such as UBE 2.0) directly from the body mesh's own collar-incident triangles. Because every
// collar edge `(va, vb)` and inward torso vertex `vc` come from a single real mesh triangle,
// UVs never interpolate across UV-chart seams or sample empty texture gutters!
template <class ReadPosFn, class ReadUvFn, class ForEachTriFn>
inline bool BuildMultiChartCollarUvTables(
    std::uint32_t vertexCount,
    const std::vector<std::uint16_t>& cycleVertices,
    ReadPosFn&& readPos,
    ReadUvFn&& readUv,
    ForEachTriFn&& forEachTri,
    std::vector<std::array<float, 2>>& outBotUV,
    std::vector<std::array<float, 2>>& outTopUV,
    std::uint64_t& outHash,
    std::uint32_t tableCols = 2048u)
{
    outBotUV.clear();
    outTopUV.clear();
    outHash = 0u;
    const std::size_t ringN = cycleVertices.size();
    if (ringN < 12u || vertexCount < 12u || tableCols < 64u || tableCols > 4096u) return false;

    std::vector<agy_m3::Vec3> ringPos(ringN);
    std::unordered_map<std::uint64_t, std::int32_t> posKeyToSlot;
    posKeyToSlot.reserve(ringN * 2u);
    auto makePosKey = [](const agy_m3::Vec3& p) noexcept -> std::uint64_t {
        const auto qx = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::lround(p.x * 500.0)) + 1048576ll) & 0x1FFFFFull;
        const auto qy = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::lround(p.y * 500.0)) + 1048576ll) & 0x1FFFFFull;
        const auto qz = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::lround(p.z * 500.0)) + 1048576ll) & 0x1FFFFFull;
        return (qx << 42) | (qy << 21) | qz;
    };
    for (std::size_t i = 0; i < ringN; ++i) {
        const agy_m3::Vec3 p = readPos(cycleVertices[i]);
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return false;
        ringPos[i] = p;
        posKeyToSlot.try_emplace(makePosKey(p), static_cast<std::int32_t>(i));
    }

    // Map every vertex (including UV-seam duplicates!) to its welded collar ring slot, or -1 if interior.
    std::vector<std::int32_t> vertToRingSlot(vertexCount, -1);
    for (std::uint32_t v = 0; v < vertexCount; ++v) {
        const agy_m3::Vec3 p = readPos(v);
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
        if (auto it = posKeyToSlot.find(makePosKey(p)); it != posKeyToSlot.end()) {
            vertToRingSlot[v] = it->second;
        }
    }

    struct EdgeUv {
        bool  found = false;
        float ua = 0.0f, va = 0.0f;
        float ub = 0.0f, vb = 0.0f;
        float inDu = 0.0f, inDv = 0.0f;
    };
    std::vector<EdgeUv> edges(ringN);

    forEachTri([&](std::uint16_t i0, std::uint16_t i1, std::uint16_t i2) {
        if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) return;
        const std::uint16_t tri[3] = { i0, i1, i2 };
        const std::int32_t s[3] = { vertToRingSlot[i0], vertToRingSlot[i1], vertToRingSlot[i2] };
        int rCount = 0;
        for (int k = 0; k < 3; ++k) if (s[k] >= 0) ++rCount;
        if (rCount != 2) return;
        int idxIn = (s[0] < 0) ? 0 : (s[1] < 0 ? 1 : 2);
        int idxA = (idxIn + 1) % 3;
        int idxB = (idxIn + 2) % 3;
        const std::size_t sa = static_cast<std::size_t>(s[idxA]);
        const std::size_t sb = static_cast<std::size_t>(s[idxB]);
        std::size_t edgeIdx = ringN;
        std::uint16_t vStart = 0, vEnd = 0;
        if ((sa + 1u) % ringN == sb) {
            edgeIdx = sa;
            vStart = tri[idxA];
            vEnd = tri[idxB];
        } else if ((sb + 1u) % ringN == sa) {
            edgeIdx = sb;
            vStart = tri[idxB];
            vEnd = tri[idxA];
        } else {
            return;
        }
        if (edges[edgeIdx].found) return;
        const auto [uA, vA] = readUv(vStart);
        const auto [uB, vB] = readUv(vEnd);
        const auto [uC, vC] = readUv(tri[idxIn]);
        if (!std::isfinite(uA) || !std::isfinite(vA) ||
            !std::isfinite(uB) || !std::isfinite(vB) ||
            !std::isfinite(uC) || !std::isfinite(vC)) return;
        const float midU = 0.5f * (uA + uB);
        const float midV = 0.5f * (vA + vB);
        float du = uC - midU;
        float dv = vC - midV;
        const float dLen = std::sqrt(du * du + dv * dv);
        if (dLen > 1e-6f) {
            const float targetStep = std::clamp(dLen * 2.5f, 0.012f, 0.045f);
            du *= (targetStep / dLen);
            dv *= (targetStep / dLen);
        } else {
            du = 0.0f;
            dv = 0.015f;
        }
        edges[edgeIdx] = { true, uA, vA, uB, vB, du, dv };
    });

    std::size_t foundCount = 0u;
    for (const auto& e : edges) if (e.found) ++foundCount;
    if (foundCount * 4u < ringN * 3u) return false;

    // Fill any isolated missing edge from its nearest found neighbor (same-chart fallback)
    for (std::size_t i = 0; i < ringN; ++i) {
        if (edges[i].found) continue;
        for (std::size_t step = 1u; step < ringN; ++step) {
            const std::size_t prev = (i + ringN - step) % ringN;
            if (edges[prev].found) {
                edges[i] = { true, edges[prev].ub, edges[prev].vb, edges[prev].ub, edges[prev].vb, edges[prev].inDu, edges[prev].inDv };
                break;
            }
            const std::size_t next = (i + step) % ringN;
            if (edges[next].found) {
                edges[i] = { true, edges[next].ua, edges[next].va, edges[next].ua, edges[next].va, edges[next].inDu, edges[next].inDv };
                break;
            }
        }
    }

    // Arc-length parameterization matching canonical QuatLUT column order (0=nape, 0.25=+X right, 0.5=front, 0.75=-X left, 1=nape)
    std::vector<double> cumArc(ringN + 1u, 0.0);
    for (std::size_t i = 0; i < ringN; ++i) {
        const auto& a = ringPos[i];
        const auto& b = ringPos[(i + 1u) % ringN];
        const double dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
        cumArc[i + 1u] = cumArc[i] + std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    const double totalArc = cumArc[ringN];
    if (totalArc <= 1e-5) return false;

    outBotUV.resize(tableCols);
    outTopUV.resize(tableCols);
    std::uint64_t h = 14695981039346656037ull;
    std::size_t seg = 0u;
    for (std::uint32_t col = 0u; col < tableCols; ++col) {
        const double s = (static_cast<double>(col) + 0.5) / static_cast<double>(tableCols) * totalArc;
        while (seg + 1u < ringN && cumArc[seg + 1u] < s) ++seg;
        const double segLen = std::max(cumArc[seg + 1u] - cumArc[seg], 1e-9);
        const float t = std::clamp(static_cast<float>((s - cumArc[seg]) / segLen), 0.0f, 1.0f);
        const auto& e = edges[seg];
        const float bu = e.ua + (e.ub - e.ua) * t;
        const float bv = e.va + (e.vb - e.va) * t;
        const float tu = std::clamp(bu + e.inDu, 0.0f, 1.0f);
        const float tv = std::clamp(bv + e.inDv, 0.0f, 1.0f);
        outBotUV[col] = { bu, bv };
        outTopUV[col] = { tu, tv };
        if ((col & 15u) == 0u) {
            for (float v : { bu, bv, tu, tv }) {
                h ^= static_cast<std::uint32_t>(std::lround(v * 4096.0f));
                h *= 1099511628211ull;
            }
        }
    }
    outHash = h;
    return true;
}

struct SculptChannelMeta {
    std::uint32_t index;
    std::uint32_t groupIndex;
    const char*   id;
    const char*   labelZh;
    const char*   poleNegZh;
    const char*   polePosZh;
    float         minVal;
    float         maxVal;
};

inline constexpr const char* kSculptGroupTitlesZh[5] = {
    "头颈比例",
    "脸型与下颌",
    "眼部与眉弓",
    "鼻部调节",
    "嘴唇与耳朵"
};

inline constexpr const char* kSculptGroupShortPillsZh[6] = {
    "全部", "头颈", "脸型下颌", "眼部", "鼻部", "嘴唇耳朵"
};

inline constexpr std::array<SculptChannelMeta, 24> kChannelMeta = {{
    {  0, 0, "HeadScale",            "头部大小",       "偏小",   "偏大", -1.8f, 1.8f },
    {  1, 0, "NeckLength",           "颈部长度",       "偏短",   "偏长", -2.0f, 2.0f },
    {  2, 0, "NeckThickness",        "颈部粗细",       "偏细",   "偏粗", -2.0f, 2.0f },

    {  3, 1, "UpperFaceWidth",       "颞部宽度",       "收窄",   "加宽", -2.0f, 2.0f },
    {  4, 1, "CheekboneProminence",  "颧骨突度",       "平缓",   "突出", -2.0f, 2.0f },
    {  5, 1, "JawWidthVLine",        "下颌宽度",       "收窄",   "加宽", -2.0f, 2.0f },
    {  6, 1, "ChinLength",           "下巴长度",       "偏短",   "偏长", -2.0f, 2.0f },
    {  7, 1, "ChinProjection",       "下巴突度",       "后缩",   "前突", -2.0f, 2.0f },

    {  8, 2, "EyeScale",             "眼部大小",       "偏小",   "偏大", -2.0f, 2.0f },
    {  9, 2, "EyeDistance",          "眼距宽窄",       "偏近",   "偏宽", -2.0f, 2.0f },
    { 10, 2, "EyeHeight",            "眼部高低",       "偏低",   "偏高", -2.0f, 2.0f },
    { 11, 2, "EyeCanthusTilt",       "外眼角倾角",     "下斜",   "上扬", -2.0f, 2.0f },
    { 12, 2, "UpperLidOpenness",     "上睑开合度",     "半合",   "睁大", -2.0f, 2.0f },
    { 13, 2, "BrowRidgeProminence",  "眉弓突度",       "平缓",   "突出", -2.0f, 2.0f },

    { 14, 3, "NasionBridgeHeight",   "鼻根高度",       "偏低",   "偏高", -2.0f, 2.0f },
    { 15, 3, "NoseBridgeWidth",      "鼻梁宽度",       "偏细",   "偏宽", -2.0f, 2.0f },
    { 16, 3, "NoseTipRefinement",    "鼻尖角度",       "下垂",   "上翘", -2.0f, 2.0f },
    { 17, 3, "NostrilAlarWidth",     "鼻翼宽度",       "收窄",   "加宽", -2.0f, 2.0f },

    { 18, 4, "MouthWidth",           "嘴部宽度",       "收窄",   "加宽", -2.0f, 2.0f },
    { 19, 4, "UpperLipFullness",     "上唇厚度",       "偏薄",   "偏厚", -2.0f, 2.0f },
    { 20, 4, "LowerLipFullness",     "下唇厚度",       "偏薄",   "偏厚", -2.0f, 2.0f },
    { 21, 4, "MouthCornerSmile",     "嘴角高度",       "下垂",   "上扬", -2.0f, 2.0f },
    { 22, 4, "EarScale",             "耳部大小",       "偏小",   "偏大", -2.0f, 2.0f },
    { 23, 4, "EarElfPoint",          "耳尖形态",       "圆耳",   "尖耳", -2.0f, 2.0f },
}};

struct SculptChannelLabelEn {
    const char* label;
    const char* poleNeg;
    const char* polePos;
};

inline constexpr const char* kSculptGroupTitlesEn[5] = {
    "Head & Neck",
    "Face & Jaw",
    "Eyes & Brow Ridge",
    "Nose",
    "Lips & Ears"
};

inline constexpr std::array<SculptChannelLabelEn, 24> kChannelMetaEn = {{
    { "Head Size",          "Smaller",  "Larger"   },
    { "Neck Length",        "Shorter",  "Longer"   },
    { "Neck Thickness",     "Thinner",  "Thicker"  },
    { "Temple Width",       "Narrower", "Wider"    },
    { "Cheekbones",         "Flatter",  "Higher"   },
    { "Jaw Width",          "Narrower", "Wider"    },
    { "Chin Length",        "Shorter",  "Longer"   },
    { "Chin Projection",    "Recessed", "Forward"  },
    { "Eye Size",           "Smaller",  "Larger"   },
    { "Eye Spacing",        "Closer",   "Wider"    },
    { "Eye Height",         "Lower",    "Higher"   },
    { "Canthal Tilt",       "Down",     "Up"       },
    { "Upper Lid Opening",  "Hooded",   "Open"     },
    { "Brow Ridge",         "Flatter",  "Deeper"   },
    { "Nasal Bridge Height","Lower",    "Higher"   },
    { "Nose Bridge Width",  "Narrower", "Wider"    },
    { "Nose Tip Rotation",  "Rounder",  "Upturned" },
    { "Nostril Width",      "Narrower", "Wider"    },
    { "Mouth Width",        "Narrower", "Wider"    },
    { "Upper Lip Volume",   "Thinner",  "Fuller"   },
    { "Lower Lip Volume",   "Thinner",  "Fuller"   },
    { "Mouth Corners",      "Down",     "Up"       },
    { "Ear Size",           "Smaller",  "Larger"   },
    { "Ear Tip",            "Round",    "Pointed"  },
}};

struct OrigHeadPartRef {
    bool operator==(const OrigHeadPartRef&) const = default;

    std::string   pluginName;
    std::uint32_t localFormID = 0;
    std::string   editorID;
};

enum class GroomCategory : std::uint8_t {
    kHair    = 0,
    kEyebrow = 1,
    kEyelash = 2,
    kBeard   = 3
};

// Pack cutoffs describe a unit-scale head at 80 degrees on a 1080-line display.
// Zooming or enlarging the actor preserves detail for the larger projected head.
inline float GroomDetailDistance(float range, float worldFov, float scale, int viewportHeight) noexcept {
    if (!std::isfinite(range) || range <= 0.f || !std::isfinite(scale) || scale <= 0.f ||
        !(worldFov > 1.f && worldFov < 170.f) || viewportHeight <= 0) return 0.f;
    constexpr float radiansPerHalfDegree = .00872664626f;
    return range * std::tan(worldFov * radiansPerHalfDegree) / std::tan(80.f * radiansPerHalfDegree)
        * (1080.f / static_cast<float>(viewportHeight)) / scale;
}

struct ModularGroomEntry {
    std::string              groomKey;         // Global ID: "<pack_id>:<id>"
    std::string              groomId;          // Local ID within owner pack
    std::string              ownerPackId;
    std::string              ownerPackNameZh;
    std::string              ownerPackNameEn;
    std::string              ownerGender;      // "female" | "male"
    GroomCategory            category = GroomCategory::kHair;
    std::string              displayNameZh;
    std::string              displayNameEn;
    std::string              plugin;           // ESL/ESP plugin owning the BGSHeadPart
    std::uint32_t            localFormID = 0;
    std::vector<std::string> geometryNodes;    // BSGeometry/BSDynamicTriShape node names
    std::vector<std::string> previousHairKeys;
    std::vector<std::pair<std::string,float>> distanceLOD; // Visual-only card or strand layers, in reference-view Skyrim units.
    std::vector<std::string> prefitPackIds;    // Exact target heads authored and tested in the same fit.
    std::map<std::string, std::string, std::less<>> prefitFaceSha256;
    std::uint32_t            staticFallbackLocalFormID = 0;
    std::vector<std::string> staticFallbackGeometryNodes;
    std::string              scalpNode;        // Optional dynamic scalp mesh node name
    bool                     matteFiber = false;  // ordinary lighting + authored diffuse and a neutral recolouring atlas
    float                    defaultTintRGB[3] = { 0.135f, 0.116f, 0.104f };

    std::uint32_t FormForPhysics(bool fsmpLoaded) const noexcept {
        return !fsmpLoaded && staticFallbackLocalFormID ? staticFallbackLocalFormID : localFormID;
    }
    const std::vector<std::string>& NodesForPhysics(bool fsmpLoaded) const noexcept {
        return !fsmpLoaded && staticFallbackLocalFormID ? staticFallbackGeometryNodes : geometryNodes;
    }
    float DetailCutoff(std::string_view node) const noexcept {
        for (const auto& [name,limit] : distanceLOD)
            if (name == node) return limit;
        return 0.f;
    }
    bool CullDetailAt(std::string_view node, float distance, bool alreadyHidden) const noexcept {
        const float limit=DetailCutoff(node);
        return limit>0.f && distance > limit * (alreadyHidden ? .95f : 1.05f);
    }
};

// In linked mode brow pigment comes from the selected head hair. A beard
// keeps its author's pigment unless the player explicitly colours facial hair.
inline const float* FacialPartPigment(bool linked, const ModularGroomEntry* groom,
                                       const float* selectedColour) noexcept {
    return linked && groom && groom->category == GroomCategory::kBeard ? groom->defaultTintRGB : selectedColour;
}

struct HeadAnatomyMetrics {
    bool operator==(const HeadAnatomyMetrics&) const = default;

    float headWidth    = 0.0f; // Temporal/zygomatic inter-ear cranial width in bind space (excludes pointed elf ear tips)
    float headHeight   = 0.0f; // Anterior chin-to-crown cranial height in bind space
    float collarRadius = 0.0f; // Mean 26-station neck collar radius in bind space
    float collarZ      = 0.0f; // Mean 26-station neck collar elevation in bind space
    bool  valid        = false;
    bool  measuredCollar = false; // True only for an actual closed neck boundary.
    float neckLength = 0.f; // Neutral chin elevation above the mean of the open collar. Zero means unavailable.
    // Package only: change in that distance per unit of HeadScale, NeckLength and NeckThickness.
    std::array<float,3> chinResponse{};
    float midNeckWidth=0.f;
    std::array<float,3> widthResponse{};
    float weldWidthPerRadiusRatio=0.f;
    float weldWidthPerHeight=0.f;
    bool widthFromTriangles=false;
    std::shared_ptr<const FittedNeckSection> fittedNeckSection; // Shared lookup for an authored pack only.
    // Provenance of the measured original actor head (`-1` / empty = legacy save before 3.5.8).
    std::int8_t capturedSex = -1;     // -1 = unknown/legacy, 0 = male, 1 = female
    float       capturedWeight = -1.f; // < 0 = unknown/legacy, else [0, 1]
    std::string capturedRaceId;        // empty = unknown/legacy, else race EditorID (e.g. "NordRace")
    bool independentCollarContour=false; // Measured original rim is distinct from the 26-station reference.
};

inline bool OriginalAnatomySameProvenance(const HeadAnatomyMetrics& a, const HeadAnatomyMetrics& b) noexcept {
    if (a.capturedSex >= 0 && b.capturedSex >= 0 && a.capturedSex != b.capturedSex) return false;
    if (!a.capturedRaceId.empty() && !b.capturedRaceId.empty() && a.capturedRaceId != b.capturedRaceId) return false;
    if (a.capturedWeight >= 0.f && b.capturedWeight >= 0.f && std::abs(a.capturedWeight - b.capturedWeight) > 0.02f) return false;
    return true;
}

inline bool OriginalAnatomyMatchesActor(
    const HeadAnatomyMetrics& m,
    bool isMale,
    std::string_view raceId,
    float weight01) noexcept
{
    if (!m.valid) return false;
    const std::int8_t wantSex = isMale ? 0 : 1;
    if (m.capturedSex >= 0 && m.capturedSex != wantSex) return false;
    if (!m.capturedRaceId.empty() && !raceId.empty() && m.capturedRaceId != raceId) return false;
    if (m.capturedWeight >= 0.f && std::isfinite(weight01) &&
        std::abs(m.capturedWeight - std::clamp(weight01, 0.f, 1.f)) > 0.02f) return false;
    return true;
}

inline bool CanAdoptOriginalAnatomy(const HeadAnatomyMetrics* previous,
                                    const HeadAnatomyMetrics& candidate,bool restoringLegacyWidth) noexcept {
    if (!candidate.valid || (restoringLegacyWidth && !candidate.widthFromTriangles)) return false;
    if (previous && !OriginalAnatomySameProvenance(*previous, candidate)) return true;
    return !previous || ((!previous->measuredCollar || candidate.measuredCollar) &&
        (previous->neckLength<=0.f || candidate.neckLength>0.f) &&
        (previous->midNeckWidth<=0.f || candidate.midNeckWidth>0.f) &&
        (!previous->widthFromTriangles || candidate.widthFromTriangles));
}

struct StudioChannelWeight {
    std::uint32_t idx    = 0u;
    float         weight = 0.0f;
};

struct StudioExpressionPreset {
    std::uint32_t                    id = 0u;
    std::string                      nameZh;
    std::string                      nameEn;
    std::vector<StudioChannelWeight> exp;
    std::vector<StudioChannelWeight> mod;
    std::vector<StudioChannelWeight> phon;
};

inline constexpr std::array<const char*, 17> kFaceGenExpNames17 = {
    "DialogueAnger", "DialogueFear", "DialogueHappy", "DialogueSad",
    "DialogueSurprise", "DialoguePuzzled", "DialogueDisgust",
    "MoodNeutral", "MoodAnger", "MoodFear", "MoodHappy",
    "MoodSad", "MoodSurprise", "MoodPuzzled", "MoodDisgust",
    "CombatAnger", "CombatShout"
};

inline constexpr std::array<const char*, 17> kFaceGenModNames17 = {
    "BlinkLeft", "BlinkRight",
    "BrowDownLeft", "BrowDownRight", "BrowInLeft", "BrowInRight", "BrowUpLeft", "BrowUpRight",
    "LookDown", "LookLeft", "LookRight", "LookUp",
    "SquintLeft", "SquintRight",
    "HeadPitch", "HeadRoll", "HeadYaw"
};

inline constexpr std::array<const char*, 16> kFaceGenPhonNames16 = {
    "Aah", "BigAah", "BMP", "ChJSh", "DST", "Eee", "Eh", "FV",
    "I", "K", "N", "Oh", "OohQ", "R", "Th", "W"
};

inline std::array<StudioExpressionPreset, 7> MakeDefaultStudioExpressions() {
    return {{
        { 0u, "自然", "Neutral", {}, {}, {} },
        { 1u, "微笑", "Smile",
          { { 10u, 0.72f }, { 2u, 0.34f } },
          { { 12u, 0.28f }, { 13u, 0.28f }, { 6u, 0.12f }, { 7u, 0.12f } },
          { { 5u, 0.15f } } },
        { 2u, "大笑", "Laugh",
          { { 10u, 0.88f }, { 2u, 0.56f } },
          { { 12u, 0.34f }, { 13u, 0.34f }, { 6u, 0.22f }, { 7u, 0.22f } },
          { { 0u, 0.36f }, { 5u, 0.20f } } },
        { 3u, "严肃", "Stern",
          { { 15u, 0.76f }, { 8u, 0.58f } },
          { { 2u, 0.68f }, { 3u, 0.68f }, { 12u, 0.28f }, { 13u, 0.28f } },
          { { 3u, 0.18f } } },
        { 4u, "惊讶", "Surprise",
          { { 4u, 0.70f }, { 12u, 0.44f } },
          { { 6u, 0.60f }, { 7u, 0.60f } },
          { { 11u, 0.38f }, { 0u, 0.24f } } },
        { 5u, "悲伤", "Sad",
          { { 11u, 0.78f }, { 3u, 0.48f } },
          { { 4u, 0.68f }, { 5u, 0.68f }, { 6u, 0.24f }, { 7u, 0.24f } },
          { { 2u, 0.14f } } },
        { 6u, "闭眼", "Blink",
          { { 10u, 0.10f } },
          { { 0u, 1.00f }, { 1u, 1.00f } },
          {} }
    }};
}

struct PackRegistryEntry {
    std::string                   schema;
    std::string                   packId;
    int                           sortOrder = 100;
    std::string                   displayNameZh;
    std::string                   displayNameEn;
    std::string                   subtitleZh;
    std::string                   subtitleEn;
    std::string                   author;
    std::string                   authorZh;
    std::string                   gender;      // "female" | "male"
    std::string                   racePolicy = "humanoid_non_beast";
    std::string                   folder;

    // Standard pack/6 and pack/7 `core_headparts`
    std::string                   corePlugin;
    ResourceGraph                 resourceParts;
    std::uint32_t                 faceLocalFormID = 0;
    std::uint32_t                 eyesLocalFormID = 0;
    std::string                   faceGeometryNodeName;
    std::string                   faceNifSha256; // Measured from the winning VFS mesh during registration.
    std::string                   eyesGeometryNodeName;
    std::string                   faceContactNode;
    std::vector<std::string>      coreGeometryNodes;
    std::string                   staticFaceDiffuse,staticFaceNormal,staticEyesDiffuse;

    // Standard pack/6 and pack/7 `modular_grooms` bundled by this pack
    std::vector<ModularGroomEntry> hairs;
    std::vector<ModularGroomEntry> eyebrows;
    std::vector<ModularGroomEntry> eyelashes;
    std::vector<ModularGroomEntry> beards;

    // Standard pack/6 and pack/7 `default_equipped_grooms` ("<pack_id>:<groom_id>" or "")
    std::string                   defaultEquippedHairKey;
    std::string                   defaultEquippedEyebrowKey;
    std::string                   defaultEquippedEyelashKey;
    std::string                   defaultEquippedBeardKey;

    float                         defaultHairTintRGB[3] = { 0.135f, 0.116f, 0.104f };
    std::uint32_t                 defaultBrowStyle = 0;
    float                         defaultBrowOpacity = 0.0f; // 0.0 = 100% clean bare skin (3D Eyebrow used instead)
    float                         defaultBrowTintRGB[3] = { 1.0f, 1.0f, 1.0f };
    float                         defaultBrowTintStrength = 0.0f;
    float                         defaultLipGlossBoost = 1.15f;
    float                         defaultEyeCubemapScale = 0.56f;
    std::uint32_t                 defaultDecalSlot = 0;      // 0 = 100% clean bare skin (3D Beard used instead)
    float                         defaultDecalAlpha = 0.0f;

    // 4-Layer Decoupled Live Pore-Preserving GPU Makeup Defaults
    std::uint32_t                 defaultLipStyle = 0, defaultEyeshadowStyle = 0, defaultEyelinerStyle = 0, defaultBlushStyle = 0;
    float                         defaultLowerLinerWeight = 1.0f;
    float                         defaultLipTintRGB[3]   = { 0.68f, 0.24f, 0.29f };
    float                         defaultLipTintStrength = 0.0f;
    float                         defaultEyeshadowRGB[3] = { 0.58f, 0.33f, 0.28f };
    float                         defaultEyeshadowStrength = 0.0f;
    float                         defaultEyelinerRGB[3]  = { 0.10f, 0.07f, 0.07f };
    float                         defaultEyelinerStrength = 0.0f;
    float                         defaultBlushRGB[3]     = { 0.80f, 0.44f, 0.41f };
    float                         defaultBlushStrength   = 0.0f;

    // Optional precomputed standard head dimensions (`geometry_metrics` in `pack.json`, or auto-derived from `SculptBasis.bin`)
    HeadAnatomyMetrics            packHeadMetrics{}, estimatedHeadMetrics{};

    // P3 Data-Driven Studio 7 Expression Presets (`studio_expressions` in `pack.json`, with universal fallback)
    std::array<StudioExpressionPreset, 7> studioExpressions = MakeDefaultStudioExpressions();
};

struct ExternalGroomOption {
    std::string   pluginName;
    std::uint32_t localFormID = 0;
    std::string   editorID;
    std::string   displayName;
    bool          isMale = false;
    bool          isFemale = true;
};
using ExternalHairOption = ExternalGroomOption;

struct CanonicalGroomBinding {
    struct VtxBind {
        std::uint16_t idx[4] = { 0u, 0u, 0u, 0u };
        float         w[4]   = { 1.0f, 0.0f, 0.0f, 0.0f };
    };
    std::string          ownerPackId;
    std::size_t          boundFaceVertexCount = 0;
    std::vector<VtxBind> vtxBinds;
    bool                 valid = false;
};

struct LashPoseBinding {
    struct Root { CanonicalGroomBinding::VtxBind triangle; std::uint16_t vertex; agy_m3::Vec3 offset; };
    std::vector<Root> roots;
    std::vector<std::uint16_t> column;
    size_t faceVertices=0;

    template<class SampleFace>
    void SampleTargets(SampleFace sample,std::vector<agy_m3::Vec3>& targets) const {
        targets.resize(roots.size());
        for (size_t i=0;i<roots.size();++i) {
            const auto& r=roots[i];
            targets[i]=r.offset;
            for (int k=0;k<3;++k) targets[i]+=sample(r.triangle.idx[k])*r.triangle.w[k];
        }
    }
    template<class SampleLash,class MoveLash>
    bool CorrectColumns(std::vector<agy_m3::Vec3>& targets,SampleLash sample,MoveLash move) const {
        bool anyDisplacedRoot=false;
        for (size_t i=0;i<roots.size();++i) {
            targets[i]=targets[i]-sample(roots[i].vertex);
            const float d2=agy_m3::Dot(targets[i],targets[i]);
            if (!std::isfinite(d2) || d2>16.f) return false;
            anyDisplacedRoot |= d2>1.e-10f;
        }
        if (!anyDisplacedRoot) return false;
        bool changed=false;
        for (size_t i=0;i<column.size();++i) {
            const auto delta=targets[column[i]];
            if (agy_m3::Dot(delta,delta)>1.e-10f) { move(i,delta); changed=true; }
        }
        return changed;
    }
};

// Optional author-provided eyelid triangle for each lash vertex. Legacy head
// packs retain the general surface-fit path when this file is absent.
inline bool ReadLashRoots(const std::vector<std::uint8_t>& bytes, std::string_view packId,
                          const agy_m3::CanonicalGeometryPack& geometry,
                          std::string& node, CanonicalGroomBinding& binding,
                          std::shared_ptr<const LashPoseBinding>* poseOut=nullptr) {
    if (bytes.size()<44 || std::memcmp(bytes.data(),"MHL1",4)!=0 || geometry.parts.empty()) return false;
    const auto* rawName=reinterpret_cast<const char*>(bytes.data()+4);
    const auto nameEnd=std::find(rawName,rawName+32,'\0');
    if (nameEnd==rawName+32 || nameEnd==rawName) return false;
    const std::string name(rawName,nameEnd);
    std::uint32_t nv=0, nf=0;
    std::memcpy(&nv,bytes.data()+36,4);
    std::memcpy(&nf,bytes.data()+40,4);
    if (!nv || nv>65535 || nf!=geometry.parts[0].restPos.size() || bytes.size()!=44ull+18ull*nv) return false;
    const auto part=std::find_if(geometry.parts.begin(),geometry.parts.end(),[&](const auto& p){
        return p.name==name && p.restPos.size()==nv;
    });
    if (part==geometry.parts.end()) return false;
    CanonicalGroomBinding result;
    result.ownerPackId=packId;
    result.boundFaceVertexCount=nf;
    result.vtxBinds.resize(nv);
    for (size_t i=0;i<nv;++i) {
        auto& v=result.vtxBinds[i];
        const auto* record=bytes.data()+44+i*18;
        std::memcpy(v.idx,record,6);
        std::memcpy(v.w,record+6,12);
        float sum=0.f;
        for (int j=0;j<3;++j) {
            if(v.idx[j]>=nf || !std::isfinite(v.w[j]) || v.w[j]<0.f || v.w[j]>1.00001f) return false;
            sum+=v.w[j];
        }
        if(std::abs(sum-1.f)>.0001f) return false;
    }
    if (poseOut) {
        auto pose=std::make_shared<LashPoseBinding>();
        pose->faceVertices=nf;
        pose->column.resize(nv);
        std::unordered_map<std::string_view,std::uint16_t> columns;
        for (size_t i=0;i<nv;++i) {
            const auto& triangle=result.vtxBinds[i];
            const std::string_view record(reinterpret_cast<const char*>(bytes.data()+44+i*18),18);
            auto [it,fresh]=columns.try_emplace(record,static_cast<std::uint16_t>(pose->roots.size()));
            pose->column[i]=it->second;
            agy_m3::Vec3 offset=part->restPos[i];
            for(int k=0;k<3;++k) offset=offset-geometry.parts[0].restPos[triangle.idx[k]]*triangle.w[k];
            // The column's nearest vertex to its declared follicle is its root.
            if (fresh) pose->roots.push_back({triangle,static_cast<std::uint16_t>(i),offset});
            else {
                auto& root=pose->roots[it->second];
                if (agy_m3::Dot(offset,offset)<agy_m3::Dot(root.offset,root.offset)) {
                    root.vertex=static_cast<std::uint16_t>(i);
                    root.offset=offset;
                }
            }
        }
        for (const auto& root:pose->roots)
            if (agy_m3::Dot(root.offset,root.offset)>.01f) return false;
        *poseOut=std::move(pose);
    }
    result.valid=true;
    binding=std::move(result); node=name;
    return true;
}

struct LoadedHeadPack {
    PackRegistryEntry                                 meta{};
    std::array<std::string,2>                         admittedBasisHashes;
    std::uint64_t                                     geometryRetryAfterMs=0;
    std::uint64_t                                     lastGeometryUse=0;
    // A copied face job or deferred neck restore retains this token while using the basis.
    std::shared_ptr<const std::uint8_t>                geometryLease;
    bool                                              hasValidatedNeckPsd=false;
    std::vector<HairFaceAnchor>                       hairFaceAnchors;
    std::vector<std::uint16_t>                        cranialTriangles;
    std::vector<std::uint16_t>                        lowerHairContactTriangles;
    std::shared_ptr<const HairClearanceProfile>        hairSkinProfile;
    mutable std::shared_ptr<const ExternalHairContact> externalHairContact;
    std::shared_ptr<HairSurfaceCache>                 hairSurfaces=std::make_shared<HairSurfaceCache>();
    std::shared_ptr<HairRestCache>                    fittedHairStreams=std::make_shared<HairRestCache>();
    std::string                                       lashRootNode;
    CanonicalGroomBinding                             lashRoots;
    std::shared_ptr<const LashPoseBinding>            lashPose;
    agy_m2::CanonicalPackGPU                          gpuPack{};
    agy_m3::CanonicalGeometryPack                     geomPack{};
    agy_m3::NeckMusclePsdPack                         neckMusclePsd{};
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>  previewThumbSrv;
    Microsoft::WRL::ComPtr<ID3D11Texture2D>           eyeColorTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>  eyeColorSrv;
    Microsoft::WRL::ComPtr<ID3D11Texture2D>           eyeNormalTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>  eyeNormalSrv;
    bool                                              hasUserPortraitOverride = false;
    bool                                              gpuLoaded = false;
    bool                                              geomLoaded = false;

    void ReleaseGeometryPayload() noexcept {
        geomLoaded=false;
        geomPack={};
        neckMusclePsd={};
        decltype(hairFaceAnchors){}.swap(hairFaceAnchors);
        decltype(cranialTriangles){}.swap(cranialTriangles);
        decltype(lowerHairContactTriangles){}.swap(lowerHairContactTriangles);
        hairSkinProfile.reset();
        externalHairContact.reset();
        meta.packHeadMetrics.fittedNeckSection.reset();
        lashRootNode.clear();
        lashRoots={};
        lashPose.reset();
        geometryLease.reset();
    }
};

struct CustomMakeupSlotState {
    bool operator==(const CustomMakeupSlotState&) const = default;

    std::string   textureId;                           // Empty = inactive; matches CustomMakeupCatalogEntry::id
    std::uint32_t blendMode  = 0u;                     // 0=彩妆直混, 1=修容阴影, 2=珠光提亮
    float         strength   = 0.0f;                   // 0.00 .. 3.00
    float         tintRGB[3] = { 1.0f, 1.0f, 1.0f };
    float         glossBoost = 0.0f;                   // -1.00 .. +2.00
};

struct CustomMakeupCatalogEntry {
    std::string               id;
    std::string               displayNameZh;
    std::string               displayNameEn;
    std::string               category = "custom";
    std::uint32_t             defaultMode = 0u;
    float                     defaultStrength = 0.90f;
    float                     defaultTintRGB[3] = { 1.0f, 1.0f, 1.0f };
    float                     defaultGlossBoost = 0.0f;
    fs::path                  filePath;
    ID3D11ShaderResourceView* srv = nullptr;
};

template<class Resolve>
inline void BindCustomMakeup(const std::array<CustomMakeupSlotState,4>& slots,agy_m2::ComposeParams& params,Resolve resolve) {
    params.numCustomLayers=0;
    for (auto& layer:params.customLayers) layer={};
    for (const auto& slot:slots) {
        if (slot.textureId.empty() || slot.strength<=1e-4f) continue;
        auto* srv=resolve(slot.textureId);
        if (!srv) continue;
        auto& layer=params.customLayers[params.numCustomLayers++];
        layer.srv=srv;
        std::copy_n(slot.tintRGB,3,layer.tintRGB);
        layer.strength=slot.strength;
        layer.blendMode=std::min(slot.blendMode,3u);
        layer.glossBoost=slot.glossBoost;
    }
}

struct ExternalBrowFit {
    bool operator==(const ExternalBrowFit&) const = default;
    float scale=1.0f;
    float width=1.0f;
    float depth=1.0f;
    float height=1.0f;
    float x=0.0f;
    float y=0.0f;
    float z=0.0f;
    float pitch=0.0f;
    float yaw=0.0f;
    float roll=0.0f;
    template<class F> void visit(F f) const {
        for (float v : {scale, width, depth, height, x, y, z, pitch, yaw, roll}) f(v);
    }

    // Work in the receiver's head frame. All pieces share the centre of both brows.
    void apply(std::span<agy_m3::Vec3> points,agy_m3::Vec3 centre) const {
        if (*this == ExternalBrowFit{}) return;
        constexpr float radians=0.01745329252f;
        const float cx=std::cos(pitch*radians), sx=std::sin(pitch*radians);
        const float cz=std::cos(yaw*radians), sz=std::sin(yaw*radians);
        const float cy=std::cos(roll*radians), sy=std::sin(roll*radians);
        for (auto& p:points) {
            const float dx=(p.x-centre.x)*scale*width;
            const float dy=(p.y-centre.y)*scale*depth;
            const float dz=(p.z-centre.z)*scale*height;
            const float ry=cx*dy-sx*dz, rz=sx*dy+cx*dz;
            const float rx=cz*dx-sz*ry;
            p={centre.x+x+cy*rx+sy*rz,centre.y+y+sz*dx+cz*ry,centre.z+z-sy*rx+cy*rz};
        }
    }
};

struct ActorCustomizationState {
    bool operator==(const ActorCustomizationState&) const = default;

    bool                  metaHeadEnabled = true;
    std::string           packId;
    // An original face can override individual external parts. Old saves omit
    // the mask, including saves that retained a hairstyle after a full restore.
    enum OriginalPart : std::uint32_t { originalHair=1, originalBrow=2, originalBeard=8 };
    std::uint32_t         originalPartMask = 0;

    // 1. Modular / External Hair
    bool                  showMetaHair = true;
    std::uint32_t         hairMode = 0;            // 0 = Modular MetaHuman Hair, 1 = Vanilla/Mod Hair, 2 = Bald/Hidden
    std::string           selectedModularHairKey;  // "<pack_id>:<groom_id>"
    std::string           externalHairPlugin;
    std::uint32_t         externalHairLocalFormID = 0;
    std::string           externalHairEditorID;
    bool                  customHairColorEnabled = false;
    float                 hairColorRGB[3] = { 0.135f, 0.116f, 0.104f };
    float                 hairFitScale     = 1.0f;  // 0.70 .. 1.35
    float                 hairFitScaleX    = 1.0f;  // 0.70 .. 1.35
    float                 hairFitScaleY    = 1.0f;  // 0.70 .. 1.35
    float                 hairFitScaleZ    = 1.0f;  // 0.70 .. 1.35
    float                 hairFitOffsetX   = 0.0f;  // -5.0 .. +5.0
    float                 hairFitOffsetY   = 0.0f;  // -6.0 .. +6.0
    float                 hairFitOffsetZ   = 0.0f;  // -6.0 .. +6.0
    float                 hairFitPitchDeg  = 0.0f;  // -25.0 .. +25.0
    float                 hairFitYawDeg = 0.0f;    // around the vertical axis
    float                 hairFitRollDeg = 0.0f;   // tilt around the front/back axis
    // Two latitude bands of eight signed radial corrections, in canonical game units.
    // Old profiles and hand-adjusted styles have an empty correction.
    std::array<float,16> hairRootContact{};
    float                 hairSkullPushOut = 0.0f;  // 0.00 .. 2.50 (cranial anti-clip shell push)

    // 2. Modular 3D Eyebrows / External Eyebrows
    std::uint32_t         eyebrowMode = 0;         // 0 = Modular 3D Eyebrow, 1 = Vanilla/Mod Eyebrow, 2 = Bare/None
    std::string           selectedModularEyebrowKey;
    std::string           externalEyebrowPlugin;
    std::uint32_t         externalEyebrowLocalFormID = 0;
    std::string           externalEyebrowEditorID;
    ExternalBrowFit       browFit{};

    // 3. Modular 3D Eyelashes
    std::uint32_t         eyelashMode = 0;         // 0 = Modular 3D Eyelash, 1 = None
    std::string           selectedModularEyelashKey;

    // 4. Modular 3D Beard / External Beard
    std::uint32_t         beardMode = 2;           // 0 = Modular 3D Beard, 1 = Vanilla/Mod Beard, 2 = Clean Shaven
    std::uint32_t         facialHairMode = 2;      // Mirror of `beardMode` for legacy compatibility
    std::string           selectedModularBeardKey;
    std::string           externalBeardPlugin;
    std::uint32_t         externalBeardLocalFormID = 0;
    std::string           externalBeardEditorID;

    // Independent Tint & UE5 Physical Melanin Fiber Parameters (`RootU` Follicle Depth + `StrandSeed` Silver Strands)
    bool                  customFacialHairColorEnabled = false;
    float                 facialHairColorRGB[3] = { 0.128f, 0.114f, 0.104f };
    float                 hairRootDarkening  = 0.36f;
    float                 hairSilverRatio    = 0.00f;
    float                 beardRootDarkening = 0.34f;
    float                 browRootDarkening  = kDefaultBrowRootDarkening;
    float                 beardSilverRatio   = 0.00f;
    float                 browAlphaScale     = kDefaultBrowAlphaScale;
    float                 beardAlphaScale    = 1.00f;

    // Live Physical Eye & Cornea Optics (`ComposeEyeIrisCS` + `BSLightingShaderMaterialEye::envMapScale`)
    bool                  customEyeColorEnabled = false;
    float                 eyeColorRGB[3]   = { 0.36f, 0.23f, 0.14f };
    float                 eyeBrightness    = 1.00f;
    float                 scleraBrightness = 1.00f;
    float                 eyeCubemapScale  = 0.50f;

    std::array<float, 24> sculptWeights{};

    // Optional 2D Cosmetic Brow Overlay, Multi-Style Makeup (`0.00..3.00`), 3D Contour/Highlight & Custom Makeup Slots
    std::uint32_t         browStyle = 0;
    float                 browOpacity = 0.0f;      // Default 0.0 = clean bare skin!
    float                 browTintRGB[3] = { 1.0f, 1.0f, 1.0f };
    float                 browTintStrength = 0.0f;
    float                 lipGlossBoost = 1.15f;

    std::uint32_t         lipStyle        = 0;     // 0=水光全涂, 1=咬唇渐变, 2=微笑唇峰, 3=丝绒扩唇
    float                 lipTintRGB[3]   = { 0.68f, 0.24f, 0.29f };
    float                 lipTintStrength = 0.0f;  // 0.00 .. 3.00
    std::uint32_t         eyeshadowStyle  = 0;     // 0=晕染眼窝, 1=深邃截断, 2=桃花眼尾, 3=狐系小烟熏
    float                 eyeshadowRGB[3] = { 0.58f, 0.33f, 0.28f };
    float                 eyeshadowStrength = 0.0f;// 0.00 .. 3.00
    float                 eyeshadowShimmer  = 0.0f;// 0.00 .. 2.00
    std::uint32_t         eyelinerStyle   = 0;     // 0=经典微扬, 1=清透内眼线, 2=狐系全包微挑, 3=无辜下垂下至
    float                 eyelinerRGB[3]  = { 0.10f, 0.07f, 0.07f };
    float                 lowerLinerWeight = 1.0f;  // Upper to authored full-surround mask
    float                 eyelinerStrength = 0.0f; // 0.00 .. 3.00
    std::uint32_t         blushStyle      = 0;     // 0=元气苹果肌, 1=眼下宿醉微醺, 2=斜扫修容氛围, 3=晒伤鼻尖连涂
    float                 blushRGB[3]     = { 0.80f, 0.44f, 0.41f };
    float                 blushStrength   = 0.0f;  // 0.00 .. 3.00

    // 3D Sculpted Facial Contour & Pearl Highlight (`0.00 .. 3.00`)
    float                 noseContourRGB[3]   = { 0.36f, 0.27f, 0.24f };
    float                 noseContourStrength = 0.0f;
    float                 faceContourRGB[3]   = { 0.34f, 0.25f, 0.22f };
    float                 faceContourStrength = 0.0f;
    float                 underEyeRGB[3]      = { 0.42f, 0.26f, 0.25f };
    float                 underEyeStrength    = 0.0f;
    float                 highlightRGB[3]     = { 1.00f, 0.95f, 0.90f };
    float                 highlightStrength   = 0.0f;
    float                 highlightGloss      = 0.75f;

    // 4-Slot Custom User Makeup Layers (`Data/textures/MetaHeadMakeup` + `MetaHeadUser/CustomMakeup`)
    std::array<CustomMakeupSlotState, 4> customMakeupSlots{};

    // Optional Markings & RaceMenu Overlays (Default 0 = clean bare skin!)
    std::uint32_t         builtinDecalSlot = 0;
    float                 builtinDecalAlpha = 0.0f;
    bool                  enableDemoVanillaWarpaint = false;
    float                 vanillaWarpaintRGB[3] = { 0.76f, 0.11f, 0.15f };
    float                 vanillaWarpaintOpacity = 0.90f;
    bool                  enableDemoCrossNeckTattoo = false;
    float                 crossNeckTattooRGB[3] = { 0.78f, 0.10f, 0.16f };
    float                 crossNeckTattooOpacity = 0.94f;
    float                 bodyTatFeather = 0.52f;

    // Skin, Anthropometric Auto-Proportions & Subsystems
    float                 skinLightnessBias = 0.0f;
    bool                  autoSkinEnabled = true;
    bool                  geometryEngineEnabled = true;
    bool                  autoProportionEnabled = true;
    float                 collarAntiClipTuck = 0.0f;  // Opt-in clearance for restrictive collars.
    bool                  cervicalPoiseEnabled = false;
    float                 cervicalPoiseStrength = 0.45f;
    float                 neckMuscleStrength = 1.0f;
    float                 neckInclinationDeg = 0.f;
    float                 earApertureDeg = 0.f;
    bool                  antiClipEnabled = true;
    bool                  stressBlinkHappyDemo = false;

    // Headgear & 3D Accessory Fitting (MH_AccSocket)
    std::uint32_t         helmetHairPolicy = 0;       // 0 = Slot 31 (kHair) Auto, 1 = Always Show, 2 = Force Hide
    bool                  accessoryAutoTrackHead = true;
    float                 accessoryFitScale = 1.0f;
    float                 accessoryFitOffsetX = 0.0f;
    float                 accessoryFitOffsetY = 0.0f;
    float                 accessoryFitOffsetZ = 0.0f;
    float                 accessoryFitPitchDeg = 0.0f;

    // Cosave-only original actor headpart & pre-swap FaceGen dimension backup (isolated from user .mhpreset exports/imports!)
    bool                         hasCapturedOrigHeadParts = false;
    bool                         origWasChargenPreset = false;
    std::vector<OrigHeadPartRef> origHeadPartRefs;
    bool                         hasCapturedOrigHeadMetrics = false;
    HeadAnatomyMetrics           origHeadMetrics{};

    void ResetHairFit() noexcept {
        hairFitScale = 1.0f;
        hairFitScaleX = 1.0f;
        hairFitScaleY = 1.0f;
        hairFitScaleZ = 1.0f;
        hairFitOffsetX = 0.0f;
        hairFitOffsetY = 0.0f;
        hairFitOffsetZ = 0.0f;
        hairFitPitchDeg = 0.0f;
        hairFitYawDeg = 0.0f;
        hairFitRollDeg = 0.0f;
        hairRootContact.fill(0.f);
        hairSkullPushOut = 0.0f;
    }

    void SyncHairFlags() noexcept {
        hairMode = std::min(hairMode, 2u);
        showMetaHair = (hairMode != 2u);
        eyebrowMode = std::min(eyebrowMode, 2u);
        eyelashMode = std::min(eyelashMode, 1u);
        beardMode = std::min(beardMode, 2u);
        facialHairMode = beardMode;
    }

    void ResetMakeupToPackDefaults(const PackRegistryEntry& p) noexcept {
        for (int k = 0; k < 3; ++k) {
            lipTintRGB[k]   = std::clamp(p.defaultLipTintRGB[k], 0.0f, 1.0f);
            eyeshadowRGB[k] = std::clamp(p.defaultEyeshadowRGB[k], 0.0f, 1.0f);
            eyelinerRGB[k]  = std::clamp(p.defaultEyelinerRGB[k], 0.0f, 1.0f);
            blushRGB[k]     = std::clamp(p.defaultBlushRGB[k], 0.0f, 1.0f);
        }
        browStyle = std::min(p.defaultBrowStyle,4u);
        browOpacity = std::clamp(p.defaultBrowOpacity,0.f,1.50f);
        browTintStrength = std::clamp(p.defaultBrowTintStrength,0.f,1.f);
        for(int i=0;i<3;++i) browTintRGB[i] = std::clamp(p.defaultBrowTintRGB[i],0.f,1.f);
        builtinDecalSlot = std::min(p.defaultDecalSlot,3u);
        builtinDecalAlpha = std::clamp(p.defaultDecalAlpha,0.f,1.f);
        lipStyle          = std::min(p.defaultLipStyle, 3u);
        eyeshadowStyle    = std::min(p.defaultEyeshadowStyle, 3u);
        eyelinerStyle     = std::min(p.defaultEyelinerStyle, 3u);
        blushStyle        = std::min(p.defaultBlushStyle, 3u);
        lipTintStrength   = std::clamp(p.defaultLipTintStrength, 0.0f, 4.00f);
        eyeshadowStrength = std::clamp(p.defaultEyeshadowStrength, 0.0f, 4.00f);
        eyeshadowShimmer  = 0.0f;
        lowerLinerWeight  = std::clamp(p.defaultLowerLinerWeight, 0.0f, 1.0f);
        eyelinerStrength  = std::clamp(p.defaultEyelinerStrength, 0.0f, 4.00f);
        blushStrength     = std::clamp(p.defaultBlushStrength, 0.0f, 4.00f);
        lipGlossBoost     = std::clamp(p.defaultLipGlossBoost, 0.10f, 3.50f);
        noseContourStrength = 0.0f;
        faceContourStrength = 0.0f;
        underEyeStrength    = 0.0f;
        highlightStrength   = 0.0f;
        highlightGloss      = 0.75f;
        for (auto& sl : customMakeupSlots) {
            sl = CustomMakeupSlotState{};
        }
    }

    void ClearMakeupToBareSkin() noexcept {
        lipStyle            = 0u;
        eyeshadowStyle      = 0u;
        eyelinerStyle       = 0u;
        blushStyle          = 0u;
        lipTintStrength     = 0.0f;
        eyeshadowStrength   = 0.0f;
        eyeshadowShimmer    = 0.0f;
        eyelinerStrength    = 0.0f;
        lowerLinerWeight    = 1.0f;
        blushStrength       = 0.0f;
        lipGlossBoost       = 1.0f;
        noseContourStrength = 0.0f;
        faceContourStrength = 0.0f;
        underEyeStrength    = 0.0f;
        highlightStrength   = 0.0f;
        browOpacity         = 0.0f;
        builtinDecalSlot    = 0u;
        builtinDecalAlpha   = 0.0f;
        for (auto& sl : customMakeupSlots) {
            sl.strength = 0.0f;
            sl.textureId.clear();
        }
    }

    void ResetNeckControls() noexcept {
        autoProportionEnabled = true;
        collarAntiClipTuck = 0.0f;
        neckMuscleStrength = 1.0f;
        neckInclinationDeg = 0.f;
    }

    void ApplyPackDefaults(const PackRegistryEntry& p, bool resetSculptSliders = false) {
        metaHeadEnabled = true;
        originalPartMask = 0;
        if (packId != p.packId || resetSculptSliders) earApertureDeg = 0.f;
        packId = p.packId;

        selectedModularHairKey = p.defaultEquippedHairKey;
        hairMode = selectedModularHairKey.empty() ? 2u : 0u;
        showMetaHair = (hairMode != 2u);

        selectedModularEyebrowKey = p.defaultEquippedEyebrowKey;
        eyebrowMode = selectedModularEyebrowKey.empty() ? 2u : 0u;

        selectedModularEyelashKey = p.defaultEquippedEyelashKey;
        eyelashMode = selectedModularEyelashKey.empty() ? 1u : 0u;

        selectedModularBeardKey = p.defaultEquippedBeardKey;
        beardMode = selectedModularBeardKey.empty() ? 2u : 0u;
        facialHairMode = beardMode;

        customHairColorEnabled = false;
        customFacialHairColorEnabled = false;
        for (int k = 0; k < 3; ++k) {
            hairColorRGB[k]       = std::clamp(p.defaultHairTintRGB[k], 0.0f, 1.0f);
            facialHairColorRGB[k] = std::clamp(p.defaultHairTintRGB[k], 0.0f, 1.0f);
            browTintRGB[k]        = std::clamp(p.defaultBrowTintRGB[k], 0.0f, 1.0f);
        }
        ResetHairFit();
        collarAntiClipTuck = 0.0f;
        hairRootDarkening = 0.36f;
        hairSilverRatio = 0.00f;
        beardRootDarkening = 0.34f;
        browRootDarkening = kDefaultBrowRootDarkening;
        beardSilverRatio = 0.00f;
        browAlphaScale = kDefaultBrowAlphaScale;
        browFit={};
        beardAlphaScale = 1.00f;
        customEyeColorEnabled = false;
        eyeColorRGB[0] = 0.36f; eyeColorRGB[1] = 0.23f; eyeColorRGB[2] = 0.14f;
        eyeBrightness = 1.00f;
        scleraBrightness = 1.00f;
        eyeCubemapScale = std::clamp(p.defaultEyeCubemapScale, 0.05f, 1.45f);

        ResetMakeupToPackDefaults(p);
        if (resetSculptSliders) {
            ResetNeckControls();
            sculptWeights.fill(0.0f);
        }
    }

    std::uint64_t ComputeVisualHash() const noexcept {
        std::uint64_t h = 14695981039346656037ull;
        auto mixU32 = [&](std::uint32_t v) noexcept {
            h ^= v;
            h *= 1099511628211ull;
        };
        auto mixStr = [&](std::string_view sv) noexcept {
            mixU32(static_cast<std::uint32_t>(sv.size()));
            for (char c : sv) mixU32(static_cast<unsigned char>(c));
        };
        auto mixF = [&](float f) noexcept {
            mixU32(std::bit_cast<std::uint32_t>(f));
        };
        mixU32(metaHeadEnabled ? 1u : 0u);
        mixU32(originalPartMask);
        mixStr(packId);
        mixU32(hairMode);
        mixStr(selectedModularHairKey);
        mixU32(externalHairLocalFormID);
        mixStr(externalHairPlugin);
        mixStr(externalHairEditorID);

        mixU32(eyebrowMode);
        mixStr(selectedModularEyebrowKey);
        mixU32(externalEyebrowLocalFormID);
        mixStr(externalEyebrowPlugin);

        mixU32(eyelashMode);
        mixStr(selectedModularEyelashKey);

        mixU32(beardMode);
        mixStr(selectedModularBeardKey);
        mixU32(externalBeardLocalFormID);
        mixStr(externalBeardPlugin);

        mixU32(customHairColorEnabled ? 1u : 0u);
        mixF(hairColorRGB[0]); mixF(hairColorRGB[1]); mixF(hairColorRGB[2]);
        mixF(hairRootDarkening);
        mixF(hairSilverRatio);
        mixU32(customFacialHairColorEnabled ? 1u : 0u);
        mixF(facialHairColorRGB[0]); mixF(facialHairColorRGB[1]); mixF(facialHairColorRGB[2]);
        mixF(beardRootDarkening);
        mixF(browRootDarkening);
        mixF(beardSilverRatio);
        mixF(browAlphaScale);
        browFit.visit(mixF);
        mixF(beardAlphaScale);
        mixU32(customEyeColorEnabled ? 1u : 0u);
        mixF(eyeColorRGB[0]); mixF(eyeColorRGB[1]); mixF(eyeColorRGB[2]);
        mixF(eyeBrightness);
        mixF(scleraBrightness);
        mixF(eyeCubemapScale);

        mixU32(autoSkinEnabled ? 1u : 0u);
        mixU32(browStyle);
        mixF(browOpacity);
        mixF(browTintRGB[0]); mixF(browTintRGB[1]); mixF(browTintRGB[2]);
        mixF(browTintStrength);
        mixF(lipGlossBoost);
        mixU32(lipStyle);
        mixF(lipTintRGB[0]); mixF(lipTintRGB[1]); mixF(lipTintRGB[2]);
        mixF(lipTintStrength);
        mixU32(eyeshadowStyle);
        mixF(eyeshadowRGB[0]); mixF(eyeshadowRGB[1]); mixF(eyeshadowRGB[2]);
        mixF(eyeshadowStrength);
        mixF(eyeshadowShimmer);
        mixU32(eyelinerStyle);
        mixF(eyelinerRGB[0]); mixF(eyelinerRGB[1]); mixF(eyelinerRGB[2]);
        mixF(eyelinerStrength);
        if (eyelinerStyle == 2u) mixF(lowerLinerWeight);
        mixU32(blushStyle);
        mixF(blushRGB[0]); mixF(blushRGB[1]); mixF(blushRGB[2]);
        mixF(blushStrength);
        mixF(noseContourRGB[0]); mixF(noseContourRGB[1]); mixF(noseContourRGB[2]);
        mixF(noseContourStrength);
        mixF(faceContourRGB[0]); mixF(faceContourRGB[1]); mixF(faceContourRGB[2]);
        mixF(faceContourStrength);
        mixF(underEyeRGB[0]); mixF(underEyeRGB[1]); mixF(underEyeRGB[2]);
        mixF(underEyeStrength);
        mixF(highlightRGB[0]); mixF(highlightRGB[1]); mixF(highlightRGB[2]);
        mixF(highlightStrength);
        mixF(highlightGloss);
        for (const auto& sl : customMakeupSlots) {
            mixStr(sl.textureId);
            mixU32(sl.blendMode);
            mixF(sl.strength);
            mixF(sl.tintRGB[0]); mixF(sl.tintRGB[1]); mixF(sl.tintRGB[2]);
            mixF(sl.glossBoost);
        }
        mixU32(builtinDecalSlot);
        mixF(builtinDecalAlpha);
        mixU32(enableDemoVanillaWarpaint ? 1u : 0u);
        mixF(vanillaWarpaintRGB[0]); mixF(vanillaWarpaintRGB[1]); mixF(vanillaWarpaintRGB[2]);
        mixF(vanillaWarpaintOpacity);
        mixU32(enableDemoCrossNeckTattoo ? 1u : 0u);
        mixF(crossNeckTattooRGB[0]); mixF(crossNeckTattooRGB[1]); mixF(crossNeckTattooRGB[2]);
        mixF(crossNeckTattooOpacity);
        mixF(bodyTatFeather);
        mixF(skinLightnessBias);
        mixU32(helmetHairPolicy);
        return h;
    }

    // Strictly hashes inputs consumed by the 2048x2048 BC7 GPU skin composer (`ComposeActorOnGPU`).
    // Excludes hair/facial-hair groom tint/root/alpha/silver, eye iris/sclera/cubemap optics,
    // sculpt weights and helmet policy so dragging those sliders never triggers redundant 50-dispatch
    // BC7 skin recomposition.
    std::uint64_t ComputeSkinComposeHash() const noexcept {
        std::uint64_t h = 14695981039346656037ull;
        auto mixU32 = [&](std::uint32_t v) noexcept {
            h ^= v;
            h *= 1099511628211ull;
        };
        auto mixStr = [&](std::string_view sv) noexcept {
            mixU32(static_cast<std::uint32_t>(sv.size()));
            for (char c : sv) mixU32(static_cast<unsigned char>(c));
        };
        auto mixF = [&](float f) noexcept {
            mixU32(std::bit_cast<std::uint32_t>(f));
        };
        mixU32(metaHeadEnabled ? 1u : 0u);
        mixStr(packId);
        mixU32(autoSkinEnabled ? 1u : 0u);
        mixU32(browStyle);
        mixF(browOpacity);
        mixF(browTintRGB[0]); mixF(browTintRGB[1]); mixF(browTintRGB[2]);
        mixF(browTintStrength);
        mixF(lipGlossBoost);
        mixU32(lipStyle);
        mixF(lipTintRGB[0]); mixF(lipTintRGB[1]); mixF(lipTintRGB[2]);
        mixF(lipTintStrength);
        mixU32(eyeshadowStyle);
        mixF(eyeshadowRGB[0]); mixF(eyeshadowRGB[1]); mixF(eyeshadowRGB[2]);
        mixF(eyeshadowStrength);
        mixF(eyeshadowShimmer);
        mixU32(eyelinerStyle);
        mixF(eyelinerRGB[0]); mixF(eyelinerRGB[1]); mixF(eyelinerRGB[2]);
        mixF(eyelinerStrength);
        if (eyelinerStyle == 2u) mixF(lowerLinerWeight);
        mixU32(blushStyle);
        mixF(blushRGB[0]); mixF(blushRGB[1]); mixF(blushRGB[2]);
        mixF(blushStrength);
        mixF(noseContourRGB[0]); mixF(noseContourRGB[1]); mixF(noseContourRGB[2]);
        mixF(noseContourStrength);
        mixF(faceContourRGB[0]); mixF(faceContourRGB[1]); mixF(faceContourRGB[2]);
        mixF(faceContourStrength);
        mixF(underEyeRGB[0]); mixF(underEyeRGB[1]); mixF(underEyeRGB[2]);
        mixF(underEyeStrength);
        mixF(highlightRGB[0]); mixF(highlightRGB[1]); mixF(highlightRGB[2]);
        mixF(highlightStrength);
        mixF(highlightGloss);
        for (const auto& sl : customMakeupSlots) {
            mixStr(sl.textureId);
            mixU32(sl.blendMode);
            mixF(sl.strength);
            mixF(sl.tintRGB[0]); mixF(sl.tintRGB[1]); mixF(sl.tintRGB[2]);
            mixF(sl.glossBoost);
        }
        mixU32(builtinDecalSlot);
        mixF(builtinDecalAlpha);
        mixU32(enableDemoVanillaWarpaint ? 1u : 0u);
        mixF(vanillaWarpaintRGB[0]); mixF(vanillaWarpaintRGB[1]); mixF(vanillaWarpaintRGB[2]);
        mixF(vanillaWarpaintOpacity);
        mixU32(enableDemoCrossNeckTattoo ? 1u : 0u);
        mixF(crossNeckTattooRGB[0]); mixF(crossNeckTattooRGB[1]); mixF(crossNeckTattooRGB[2]);
        mixF(crossNeckTattooOpacity);
        mixF(bodyTatFeather);
        mixF(skinLightnessBias);
        return h;
    }

    std::uint64_t ComputeGeometryHash(bool includePoseStrength = true) const noexcept {
        std::uint64_t h = 14695981039346656037ull;
        auto mixU32 = [&](std::uint32_t v) noexcept {
            h ^= v;
            h *= 1099511628211ull;
        };
        auto mixStr = [&](std::string_view sv) noexcept {
            mixU32(static_cast<std::uint32_t>(sv.size()));
            for (char c : sv) mixU32(static_cast<unsigned char>(c));
        };
        auto mixQ = [&](float v) noexcept {
            mixU32(std::bit_cast<std::uint32_t>(std::round(v * 2048.0f) / 2048.0f));
        };
        mixU32(metaHeadEnabled ? 1u : 0u);
        mixU32(originalPartMask);
        mixStr(packId);
        mixU32(hairMode);
        mixStr(selectedModularHairKey);
        mixU32(externalHairLocalFormID);
        mixStr(externalHairPlugin);
        mixU32(eyebrowMode);
        mixStr(selectedModularEyebrowKey);
        mixU32(externalEyebrowLocalFormID);
        mixStr(externalEyebrowPlugin);
        mixU32(eyelashMode);
        mixStr(selectedModularEyelashKey);
        mixU32(beardMode);
        mixStr(selectedModularBeardKey);
        mixU32(externalBeardLocalFormID);
        mixStr(externalBeardPlugin);

        mixU32(helmetHairPolicy);
        mixU32(accessoryAutoTrackHead ? 1u : 0u);
        mixQ(accessoryFitScale);
        mixQ(accessoryFitOffsetX);
        mixQ(accessoryFitOffsetY);
        mixQ(accessoryFitOffsetZ);
        mixQ(accessoryFitPitchDeg);
        browFit.visit(mixQ);
        mixQ(hairFitScale);
        mixQ(hairFitScaleX);
        mixQ(hairFitScaleY);
        mixQ(hairFitScaleZ);
        mixQ(hairFitOffsetX);
        mixQ(hairFitOffsetY);
        mixQ(hairFitOffsetZ);
        mixQ(hairFitPitchDeg);
        mixQ(hairFitYawDeg);
        mixQ(hairFitRollDeg);
        mixQ(hairSkullPushOut);
        for (float delta : hairRootContact) mixQ(delta);
        mixU32(geometryEngineEnabled ? 1u : 0u);
        mixU32(autoProportionEnabled ? 1u : 0u);
        mixQ(collarAntiClipTuck);
        mixQ(neckInclinationDeg);
        mixQ(earApertureDeg);
        if (includePoseStrength) mixQ(neckMuscleStrength);
        for (float w : sculptWeights) {
            mixQ(w);
        }
        return h;
    }
};

// ============================================================================
// Anthropometric Body-to-Head Proportion Solver (`autoProportionEnabled`)
// 100% Static & Animation-Invariant: uses ONLY bind-pose collar geometry +
// static `TESNPC::weight` (NEVER live animated shoulder/neck bone positions,
// eliminating 100% of breathing/idle neck-length oscillation!).
// Conservative anatomical harmony without over-stretching lean NPC necks
// (`SolveNeckFreeDisplacements` already bridges exact 3D collar Z to 0.000mm!).
// ============================================================================
inline bool ExtractOriginalHeadCollar(const std::vector<agy_m3::Vec3>& pos,
    const std::vector<std::uint16_t>& tris, agy_m3::CachedCollarTopology& collar) {
    collar = {};
    if (pos.size() > 65535 || tris.size() < 36 || tris.size()%3) return false;
    // Retail FaceGen splits vertices at UV seams. Count geometric edges after
    // welding rest positions or the opening becomes part of the texture seam.
    std::map<std::array<int,3>,std::uint16_t> coincident;
    std::vector<std::uint16_t> representative(pos.size());
    for (std::size_t i=0;i<pos.size();++i) {
        const auto& p=pos[i];
        if (!(std::abs(p.x)<100000 && std::abs(p.y)<100000 && std::abs(p.z)<100000)) return false;
        const std::array<int,3> key{int(std::lround(p.x*1000)),int(std::lround(p.y*1000)),int(std::lround(p.z*1000))};
        const auto it=coincident.try_emplace(key,static_cast<std::uint16_t>(i)).first;
        representative[i]=it->second;
    }
    std::vector<std::uint16_t> welded;
    welded.reserve(tris.size());
    for (auto v : tris) {
        if (v>=pos.size()) return false;
        welded.push_back(representative[v]);
    }
    return agy_m3::ExtractCollarTopology(pos.data(),static_cast<std::uint32_t>(pos.size()),welded.data(),welded.size()/3,collar);
}

inline bool ComputeBindSpaceHeadMetrics(
    const agy_m3::Vec3* pos,
    std::size_t nv,
    const agy_m3::CachedCollarTopology* optCollar,
    HeadAnatomyMetrics& out, std::size_t* outChinVertex = nullptr,
    std::vector<NeckWidthSample>* outWidthSamples = nullptr,
    std::span<const std::uint16_t> originalTriangles = {}) noexcept
{
    out = {};
    if (outChinVertex) *outChinVertex=nv;
    if (!pos || nv < 120u) return false;
    for (std::size_t i=0;i<nv;++i) {
        if (!std::isfinite(pos[i].x) || !std::isfinite(pos[i].y) || !std::isfinite(pos[i].z)) return false;
    }

    double cx = 0.0, cy = 0.0, cz = 0.0;
    float collarR = 0.0f;
    const bool measured=optCollar && optCollar->valid && optCollar->cycleVertices.size() >= 12u;
    if (measured) {
        const std::size_t cn = optCollar->cycleVertices.size();
        for (std::uint16_t vi : optCollar->cycleVertices) {
            if (vi >= nv) return false;
            cx += pos[vi].x;
            cy += pos[vi].y;
            cz += pos[vi].z;
        }
        cx /= static_cast<double>(cn);
        cy /= static_cast<double>(cn);
        cz /= static_cast<double>(cn);
        double sr = 0.0;
        for (std::uint16_t vi : optCollar->cycleVertices) {
            if (vi < nv) {
                const double dx = pos[vi].x - cx;
                const double dy = pos[vi].y - cy;
                sr += std::sqrt(dx * dx + dy * dy);
            }
        }
        collarR = static_cast<float>(sr / static_cast<double>(cn));
    } else {
        float minZ = 1e30f;
        for (std::size_t i = 0; i < nv; ++i) minZ = std::min(minZ, pos[i].z);
        std::size_t cnt = 0u;
        for (std::size_t i = 0; i < nv; ++i) {
            if (pos[i].z <= minZ + 1.8f) {
                cx += pos[i].x;
                cy += pos[i].y;
                cz += pos[i].z;
                ++cnt;
            }
        }
        if (cnt < 8u) return false;
        cx /= static_cast<double>(cnt);
        cy /= static_cast<double>(cnt);
        cz /= static_cast<double>(cnt);
        double sr = 0.0;
        for (std::size_t i = 0; i < nv; ++i) {
            if (pos[i].z <= minZ + 1.8f) {
                const double dx = pos[i].x - cx;
                const double dy = pos[i].y - cy;
                sr += std::sqrt(dx * dx + dy * dy);
            }
        }
        collarR = static_cast<float>(sr / static_cast<double>(cnt));
    }

    const float collarZ = static_cast<float>(cz);
    std::size_t cranialCount=0;
    // Gate the jaw by the face's own anterior projection. A fixed Y plane cuts
    // through the anterior wall of a broad neck on the retail male mesh.
    float front=0.f;
    for (std::size_t i=0;i<nv;++i) {
        if (std::abs(pos[i].x-cx) <= .60f*collarR && pos[i].z>collarZ+2.f && pos[i].z<collarZ+20.f)
            front=std::max(front,pos[i].y-static_cast<float>(cy));
    }
    // Take the median lower edge across three sagittal strips. A single
    // protruding vertex cannot set the length, even on a coarse original NIF.
    const float halfWidth=std::clamp(.53f*collarR,1.6f,2.8f);
    std::array<std::size_t,3> lows{nv,nv,nv};
    for (std::size_t i = 0; i < nv; ++i) {
        const float pz = pos[i].z;
        if (pz >= collarZ + 3.0f) {
            ++cranialCount;
        }
        const float x=pos[i].x-static_cast<float>(cx);
        if (std::abs(x)<=halfWidth && pos[i].y-cy>=.60f*front &&
            pz>=collarZ+.4f && pz<=collarZ+12.5f && front>=5.f) {
            const std::size_t strip=x < -halfWidth/3.f ? 0 : (x > halfWidth/3.f ? 2 : 1);
            if (lows[strip]==nv || pz<pos[lows[strip]].z) lows[strip]=i;
        }
    }
    if (cranialCount < 64u) return false;
    // Use the third spatially distinct crown peak. Duplicate UV vertices and
    // dense eyelid/lip loops cannot change the measured top of the head.
    std::array<agy_m3::Vec3,3> peaks{};
    const float spacing2=std::pow(.20f*collarR,2.f);
    for (std::size_t k=0;k<peaks.size();++k) {
        std::size_t best=nv;
        for (std::size_t i=0;i<nv;++i) {
            if (pos[i].z<collarZ+3.f || (best!=nv && pos[i].z<=pos[best].z)) continue;
            bool separate=true;
            for (std::size_t j=0;j<k;++j) {
                const auto d=pos[i]-peaks[j];
                if (d.x*d.x+d.y*d.y<spacing2) {separate=false; break;}
            }
            if (separate) best=i;
        }
        if (best==nv) return false;
        peaks[k]=pos[best];
    }
    const float crownZ=peaks.back().z;
    float chinZ=collarZ+2.5f;
    if (std::none_of(lows.begin(),lows.end(),[nv](std::size_t i){return i==nv;})) {
        std::sort(lows.begin(),lows.end(),[pos](std::size_t a,std::size_t b){return pos[a].z<pos[b].z;});
        if (pos[lows.back()].z-pos[lows.front()].z<2.f) {
            chinZ=pos[lows[1]].z;
            if (measured) {
                out.neckLength=chinZ-collarZ;
                if (outChinVertex) *outChinVertex=lows[1];
            }
        }
    }
    const float headH = crownZ - chinZ;

    // Density-invariant horizontal-slice cranial width (immune to MetaHuman's 10x denser facial mesh AND Elf ear tips!):
    //   - Upper parietal vault (`chinZ + 0.54*H .. 0.86*H`, cleanly above protruding ears): max slice breadth
    //   - Anterior temple/cheek (`chinZ + 0.35*H .. 0.72*H`, `Y >= cy + 0.5`): max slice breadth
    // Strictly linear under uniform scaling (`headW(s*P) == s*headW(P)`) and eliminates the +15% MetaHuman skull bias!
    float wParietal = 0.0f;
    for (int k = 0; k < 6; ++k) {
        const float sLo = chinZ + (0.54f + 0.05f * static_cast<float>(k)) * headH;
        const float sHi = sLo + 0.055f * headH;
        float minX = 1e30f, maxX = -1e30f;
        std::size_t cnt = 0u;
        for (std::size_t i = 0; i < nv; ++i) {
            if (pos[i].z >= sLo && pos[i].z <= sHi) {
                minX = std::min(minX, pos[i].x);
                maxX = std::max(maxX, pos[i].x);
                ++cnt;
            }
        }
        if (cnt >= 6u) {
            wParietal = std::max(wParietal, maxX - minX);
        }
    }
    float wTemple = 0.0f;
    for (int k = 0; k < 6; ++k) {
        const float sLo = chinZ + (0.35f + 0.06f * static_cast<float>(k)) * headH;
        const float sHi = sLo + 0.065f * headH;
        float minX = 1e30f, maxX = -1e30f;
        std::size_t cnt = 0u;
        for (std::size_t i = 0; i < nv; ++i) {
            if (pos[i].z >= sLo && pos[i].z <= sHi && pos[i].y >= static_cast<float>(cy) + 0.5f) {
                minX = std::min(minX, pos[i].x);
                maxX = std::max(maxX, pos[i].x);
                ++cnt;
            }
        }
        if (cnt >= 6u) {
            wTemple = std::max(wTemple, maxX - minX);
        }
    }
    float headW = 0.0f;
    if (wParietal > 6.5f && wTemple > 5.5f) {
        headW = 0.65f * wParietal + 0.35f * wTemple;
    } else {
        const float zLo = chinZ + 0.25f * headH;
        const float zHi = chinZ + 0.78f * headH;
        std::vector<float> halfWidths;
        halfWidths.reserve(cranialCount);
        for (std::size_t i = 0; i < nv; ++i) {
            if (pos[i].z >= zLo && pos[i].z <= zHi && pos[i].y >= static_cast<float>(cy) - 1.5f) {
                halfWidths.push_back(std::abs(pos[i].x - static_cast<float>(cx)));
            }
        }
        if (halfWidths.size() < 32u) return false;
        std::sort(halfWidths.begin(), halfWidths.end());
        headW = 2.0f * halfWidths[std::min(halfWidths.size() - 1u, static_cast<std::size_t>(halfWidths.size() * 0.96))];
    }

    if (headW < 7.5f || headW > 17.5f || headH < 11.5f || headH > 26.0f || collarR < 2.2f || collarR > 8.2f) {
        return false;
    }
    if (measured && optCollar->cycleVertices.size()!=26) {
        std::vector<agy_m3::Vec3> rim;
        rim.reserve(optCollar->cycleVertices.size());
        for (auto v:optCollar->cycleVertices) rim.push_back(pos[v]);
        std::array<std::size_t,26> corners{};
        out.independentCollarContour=!agy_m3::FindSubdividedCollarCorners(rim,corners);
    }
    out.measuredCollar = measured;
    out.headWidth    = headW;
    out.headHeight   = headH;
    out.collarRadius = collarR;
    out.collarZ      = collarZ;
    out.valid        = true;
    if (out.neckLength>0.f) {
        std::vector<NeckWidthSample> local;
        auto& samples=outWidthSamples ? *outWidthSamples : local;
        const auto measureWidth=[&](std::span<const std::uint16_t> indices) {
            if (!FindNeckWidthSamples(pos,nv,*optCollar,static_cast<float>(cx),static_cast<float>(cy),collarR,out.neckLength,samples,indices)) return false;
            const float width=ReadNeckWidth(pos,samples);
            if (!(width>=3.f && width<=16.f)) return false;
            out.midNeckWidth=width;
            return true;
        };
        out.widthFromTriangles=!originalTriangles.empty() && measureWidth(originalTriangles);
        if (!out.widthFromTriangles && !measureWidth({})) samples.clear();
    }
    return true;
}

inline bool DerivePackHeadMetrics(const agy_m3::CanonicalGeometryPack& pack, HeadAnatomyMetrics& metrics,
                                  std::span<const std::uint16_t> sectionTriangles={}) {
    if (pack.parts.empty()) return false;
    const auto& face = pack.parts.front().restPos;
    std::array<bool,26> seen{};
    agy_m3::CachedCollarTopology ring{};
    for (std::size_t i=0;i<pack.renderVertexClass.size() && i<face.size() && i<65536;++i) {
        const int station=pack.renderVertexClass[i]-1000;
        if (station>=0 && station<26 && !seen[station]) {
            seen[station]=true;
            ring.cycleVertices.push_back(static_cast<std::uint16_t>(i));
        }
    }
    ring.valid=ring.cycleVertices.size()==26;
    std::size_t chin=face.size();
    std::vector<NeckWidthSample> widthSamples;
    if (!ComputeBindSpaceHeadMetrics(face.data(),face.size(),ring.valid ? &ring : nullptr,metrics,&chin,&widthSamples)) return false;
    if (chin!=face.size()) {
        for (std::size_t c=0;c<metrics.chinResponse.size() && c<pack.blocks.size();++c) {
            if (pack.blocks[c].empty()) continue;
            const auto& block=pack.blocks[c].front();
            float chinDz=0.f,collarDz=0.f;
            for (const auto& entry:block.entries) {
                const float dz=entry.qz*block.scale;
                if (entry.v==chin) chinDz=dz;
                if (entry.qx!=0) {
                    for (const auto& s:widthSamples)
                        if (s.vertex==entry.v) metrics.widthResponse[c]+=s.weight*entry.qx*block.scale;
                }
                if (entry.v<pack.renderVertexClass.size() && pack.renderVertexClass[entry.v]>=1000 &&
                    pack.renderVertexClass[entry.v]<1026 &&
                    std::find(ring.cycleVertices.begin(),ring.cycleVertices.end(),entry.v)!=ring.cycleVertices.end())
                    collarDz+=dz/26.f;
            }
            metrics.chinResponse[c]=chinDz-collarDz;
        }
    }
    double x=0,y=0,z=0, radius=0;
    for (const auto& p : pack.collarHeadRest) { x+=p.x; y+=p.y; z+=p.z; }
    x/=26; y/=26; z/=26;
    for (const auto& p : pack.collarHeadRest) radius += std::hypot(p.x-x,p.y-y);
    metrics.collarRadius = static_cast<float>(radius/26);
    metrics.collarZ = static_cast<float>(z);
    metrics.measuredCollar = true;
    if (!widthSamples.empty() && pack.neckGColMajor.size()==52u*pack.freeStride && pack.numFree<=agy_m3::kMaxNeckFree) {
        auto section=std::make_shared<FittedNeckSection>();
        section->Build(pack,sectionTriangles);
        if (section->rim.valid) metrics.fittedNeckSection=std::move(section);
        const auto freeLim=static_cast<std::int16_t>(pack.numFree);
        const auto weldWidth=[&](float radiusRatio,float shiftZ) {
            auto target=pack.collarHeadRest;
            for (auto& p:target) {
                p.x+=radiusRatio*(p.x-static_cast<float>(x));
                p.y+=radiusRatio*(p.y-static_cast<float>(y));
                p.z+=shiftZ;
            }
            std::array<agy_m3::Vec3,26> edge{};
            std::array<agy_m3::Vec3,agy_m3::kMaxNeckFree> inside{};
            agy_m3::SolveNeckFreeDisplacements(pack,target,pack.bodyInwardRest,edge,inside);
            float width=0.f;
            for (const auto& s:widthSamples) {
                if (s.vertex>=pack.renderVertexClass.size()) continue;
                const auto cls=pack.renderVertexClass[s.vertex];
                if (cls>=0 && cls<freeLim) width+=s.weight*inside[cls].x;
                if (cls>=1000 && cls<1026) width+=s.weight*edge[cls-1000].x;
            }
            return width;
        };
        metrics.weldWidthPerRadiusRatio=weldWidth(.06f,0.f)/.06f;
        metrics.weldWidthPerHeight=weldWidth(0.f,1.f);
    }
    return true;
}

inline void ComputeAnthropometricAutoProportionBiases(
    const std::array<agy_m3::Vec3, 26>& /*packRefCollar*/,
    const std::array<agy_m3::Vec3, 26>* optLiveCollar,
    float actorWeight01,
    float /*unusedShoulderSpanNorm*/,
    float /*unusedNeckBoneLenNorm*/,
    bool isMale,
    float& outHeadScaleBias,
    float& outNeckLenBias,
    float& outNeckThickBias,
    const HeadAnatomyMetrics* optPackMetrics = nullptr,
    const HeadAnatomyMetrics* optOrigActorMetrics = nullptr,
    const agy_m3::CanonicalGeometryPack* geometry = nullptr,
    const std::array<agy_m3::Vec3,26>* inward = nullptr)
{
    outHeadScaleBias = 0.0f;
    outNeckLenBias   = 0.0f;
    outNeckThickBias = 0.0f;

    const float wClamped = std::isfinite(actorWeight01) ? std::clamp(actorWeight01,0.f,1.f) : 1.f;
    const float weightRatio = (isMale ? 0.90f : 0.91f) + (isMale ? 0.10f : 0.09f) * wClamped;

    // Keep stature in the actor's original bind frame. Clothing changes and animation
    // cannot change the anchor height. The lower ring is separately welded to the torso.
    if (optPackMetrics && optPackMetrics->valid && optOrigActorMetrics && optOrigActorMetrics->valid &&
        optPackMetrics->headWidth > 1e-3f && optPackMetrics->headHeight > 1e-3f)
    {
        const float wRatio = optOrigActorMetrics->headWidth / optPackMetrics->headWidth;
        const float hRatio = optOrigActorMetrics->headHeight / optPackMetrics->headHeight;
        // A broad or narrow authored face should not change crown-to-chin
        // stature. Width can refine a uniform fit within one percent of that height.
        const float ratio = std::clamp(std::clamp(wRatio,.99f*hRatio,1.01f*hRatio),.804f,1.196f);
        outHeadScaleBias = (ratio - 1.f) / 0.08f;
        const float girth = (optOrigActorMetrics->measuredCollar && optPackMetrics->collarRadius > 1e-3f && optOrigActorMetrics->collarRadius > 1e-3f)
            ? std::clamp(optOrigActorMetrics->collarRadius/optPackMetrics->collarRadius, 0.84f, 1.16f) : weightRatio;
        // The authored mid-neck field changes lateral radius by 16% and depth by 12% per unit.
        outNeckThickBias = std::clamp((girth-1.f)/0.14f, -1.15f, 1.15f);
        const auto& response=optPackMetrics->chinResponse;
        if (optOrigActorMetrics->measuredCollar && optOrigActorMetrics->collarZ>=106.5f && optOrigActorMetrics->collarZ<=118.5f &&
            optOrigActorMetrics->neckLength>=.4f && optOrigActorMetrics->neckLength<=12.5f &&
            optPackMetrics->neckLength>=.4f && optPackMetrics->neckLength<=12.5f &&
            std::isfinite(response[1]) && response[1]>.05f) {
            const float collarHeight=optOrigActorMetrics->collarZ-optPackMetrics->collarZ;
            const float targetLift=optOrigActorMetrics->neckLength-optPackMetrics->neckLength+collarHeight;
            const auto& width=optPackMetrics->widthResponse;
            if (optOrigActorMetrics->midNeckWidth>=3.f && optOrigActorMetrics->midNeckWidth<=16.f &&
                optPackMetrics->midNeckWidth>=3.f && optPackMetrics->midNeckWidth<=16.f && width[2]>.05f) {
                // The lower weld already carries changes of body girth up into
                // the neck. Fit only the remaining lateral width of the skin.
                const float radiusRatio=optOrigActorMetrics->collarRadius/optPackMetrics->collarRadius;
                const float widthResidual=optOrigActorMetrics->midNeckWidth-optPackMetrics->midNeckWidth-
                    (radiusRatio-1.f)*optPackMetrics->weldWidthPerRadiusRatio-collarHeight*optPackMetrics->weldWidthPerHeight-
                    outHeadScaleBias*width[0];
                const float liftResidual=targetLift-outHeadScaleBias*response[0];
                const float slope=width[2]-width[1]*response[2]/response[1];
                if (slope>.05f) outNeckThickBias=std::clamp((widthResidual-width[1]*liftResidual/response[1])/slope,-2.45f,2.45f);
            }
            // Solve after head size and girth. Scaling about the skull pivot
            // also raises or lowers the chin, even when neck length is neutral.
            const float residual=targetLift-outHeadScaleBias*response[0]-outNeckThickBias*response[2];
            outNeckLenBias=std::clamp(residual/response[1],-2.45f,2.45f);
            if (geometry && optLiveCollar && inward && optOrigActorMetrics->widthFromTriangles &&
                optPackMetrics->fittedNeckSection &&
                optOrigActorMetrics->midNeckWidth>=3.f && optOrigActorMetrics->midNeckWidth<=16.f) {
                const float lengthPerGirth=-response[2]/response[1];
                const auto& width=optPackMetrics->widthResponse;
                const float slope=width[2]+width[1]*lengthPerGirth;
                float collarZ=0;
                for (const auto& p:*optLiveCollar) collarZ+=p.z/26.f;
                const float fittedLength=optOrigActorMetrics->neckLength+optOrigActorMetrics->collarZ-collarZ;
                const float previous=outNeckThickBias;
                outNeckThickBias=optPackMetrics->fittedNeckSection->FitGirth(*geometry,*optLiveCollar,*inward,
                    fittedLength,optOrigActorMetrics->midNeckWidth,outHeadScaleBias,outNeckLenBias,previous,slope,lengthPerGirth,
                    optOrigActorMetrics->collarRadius/optPackMetrics->collarRadius,collarHeight,optOrigActorMetrics->independentCollarContour);
                outNeckLenBias=std::clamp(outNeckLenBias+lengthPerGirth*(outNeckThickBias-previous),-2.45f,2.45f);
            }
        }
        return;
    }

    // Until original anatomy is available, only the actor's persistent body
    // weight influences proportions. The equipment ring drives the weld alone.
    outHeadScaleBias = (weightRatio - 1.f) * 1.35f;
    outNeckThickBias = (weightRatio - 1.f) * 1.35f;
}

inline void ApplyAutoProportionBiases(std::array<float,24>& weights, float head, float length, float girth) noexcept {
    weights[0]=std::clamp(weights[0]+head,-2.45f,2.45f);
    weights[1]=std::clamp(weights[1]+length,-2.45f,2.45f);
    weights[2]=std::clamp(weights[2]+girth,-2.45f,2.45f);
}

// ============================================================================
// Universal Cross-Pack Canonical `k=4` Surface-Delta Groom Conformer
// Uses a zero-heap-bucket flat 3D CSR spatial grid (`< 0.12 ms` one-time bind!)
// to bind any 3D Groom (`3D Eyebrow`, `3D Eyelash`, `3D Beard`, `Scalp`) to its
// owner pack's canonical `parts[0].restPos` (`22,676` vertices).
// ============================================================================
inline bool BindGroomToCanonicalFace(
    const std::vector<agy_m3::Vec3>& groomRestPos,
    const std::vector<agy_m3::Vec3>& ownerFaceRest0,
    std::string_view ownerPackId,
    CanonicalGroomBinding& outBinding)
{
    outBinding = CanonicalGroomBinding{};
    if (groomRestPos.empty() || ownerFaceRest0.empty() || ownerFaceRest0.size() > 65535u) {
        return false;
    }
    outBinding.ownerPackId = std::string(ownerPackId);
    outBinding.boundFaceVertexCount = ownerFaceRest0.size();
    outBinding.vtxBinds.resize(groomRestPos.size());

    agy_m3::Vec3 bMin = ownerFaceRest0[0], bMax = ownerFaceRest0[0];
    for (const auto& p : ownerFaceRest0) {
        bMin.x = std::min(bMin.x, p.x); bMin.y = std::min(bMin.y, p.y); bMin.z = std::min(bMin.z, p.z);
        bMax.x = std::max(bMax.x, p.x); bMax.y = std::max(bMax.y, p.y); bMax.z = std::max(bMax.z, p.z);
    }
    bMin.x -= 0.5f; bMin.y -= 0.5f; bMin.z -= 0.5f;
    bMax.x += 0.5f; bMax.y += 0.5f; bMax.z += 0.5f;

    constexpr float kCell = 0.95f;
    constexpr float kInvCell = 1.0f / kCell;
    const int nx = std::clamp(static_cast<int>(std::ceil((bMax.x - bMin.x) * kInvCell)) + 1, 2, 40);
    const int ny = std::clamp(static_cast<int>(std::ceil((bMax.y - bMin.y) * kInvCell)) + 1, 2, 40);
    const int nz = std::clamp(static_cast<int>(std::ceil((bMax.z - bMin.z) * kInvCell)) + 1, 2, 40);
    const std::size_t numCells = static_cast<std::size_t>(nx * ny * nz);

    auto cellCoord = [&](const agy_m3::Vec3& p, int& gx, int& gy, int& gz) noexcept {
        gx = std::clamp(static_cast<int>((p.x - bMin.x) * kInvCell), 0, nx - 1);
        gy = std::clamp(static_cast<int>((p.y - bMin.y) * kInvCell), 0, ny - 1);
        gz = std::clamp(static_cast<int>((p.z - bMin.z) * kInvCell), 0, nz - 1);
    };
    auto flatCell = [&](int gx, int gy, int gz) noexcept -> std::size_t {
        return static_cast<std::size_t>((gz * ny + gy) * nx + gx);
    };

    std::vector<std::uint32_t> offsets(numCells + 1u, 0u);
    std::vector<std::uint32_t> vCell(ownerFaceRest0.size());
    for (std::size_t i = 0; i < ownerFaceRest0.size(); ++i) {
        int gx = 0, gy = 0, gz = 0;
        cellCoord(ownerFaceRest0[i], gx, gy, gz);
        const std::size_t cid = flatCell(gx, gy, gz);
        vCell[i] = static_cast<std::uint32_t>(cid);
        ++offsets[cid + 1u];
    }
    for (std::size_t c = 0; c < numCells; ++c) {
        offsets[c + 1u] += offsets[c];
    }
    std::vector<std::uint32_t> writeCur = offsets;
    std::vector<std::uint16_t> csrIndices(ownerFaceRest0.size());
    for (std::size_t i = 0; i < ownerFaceRest0.size(); ++i) {
        csrIndices[writeCur[vCell[i]]++] = static_cast<std::uint16_t>(i);
    }

    // Memoize top-16 candidate face vertices per occupied groom grid cell (`~300-900` unique cells vs `20,000` beard verts -> `< 1.5 ms`!)
    constexpr std::size_t kCandK = 16u;
    std::vector<std::uint32_t> cellCandSlot(numCells, 0xFFFFFFFFu);
    std::vector<std::array<std::uint16_t, kCandK>> candTable;
    std::vector<std::uint8_t> candCounts;
    candTable.reserve(512u);
    candCounts.reserve(512u);

    auto ensureCellCandidates = [&](int cx, int cy, int cz) -> std::uint32_t {
        const std::size_t cid = flatCell(cx, cy, cz);
        if (cellCandSlot[cid] != 0xFFFFFFFFu) {
            return cellCandSlot[cid];
        }
        const agy_m3::Vec3 cc = {
            bMin.x + (static_cast<float>(cx) + 0.5f) * kCell,
            bMin.y + (static_cast<float>(cy) + 0.5f) * kCell,
            bMin.z + (static_cast<float>(cz) + 0.5f) * kCell
        };
        float bestD2[kCandK];
        std::uint16_t bestIdx[kCandK]{};
        for (std::size_t k = 0; k < kCandK; ++k) bestD2[k] = 1e30f;
        std::size_t found = 0;

        auto considerFace = [&](std::uint16_t hi) noexcept {
            const agy_m3::Vec3 d = ownerFaceRest0[hi] - cc;
            const float d2 = agy_m3::Dot(d, d);
            if (d2 >= bestD2[kCandK - 1u]) return;
            for (std::size_t k = 0; k < found; ++k) {
                if (bestIdx[k] == hi) return;
            }
            std::size_t ins = kCandK - 1u;
            while (ins > 0u && d2 < bestD2[ins - 1u]) {
                bestD2[ins] = bestD2[ins - 1u];
                bestIdx[ins] = bestIdx[ins - 1u];
                --ins;
            }
            bestD2[ins] = d2;
            bestIdx[ins] = hi;
            if (found < kCandK) ++found;
        };

        for (int radius = 0; radius <= 10; ++radius) {
            const int z0 = std::max(0, cz - radius), z1 = std::min(nz - 1, cz + radius);
            const int y0 = std::max(0, cy - radius), y1 = std::min(ny - 1, cy + radius);
            const int x0 = std::max(0, cx - radius), x1 = std::min(nx - 1, cx + radius);
            for (int gz = z0; gz <= z1; ++gz) {
                const bool zOnShell = (std::abs(gz - cz) == radius);
                for (int gy = y0; gy <= y1; ++gy) {
                    const bool yzOnShell = zOnShell || (std::abs(gy - cy) == radius);
                    const std::size_t rowBase = static_cast<std::size_t>((gz * ny + gy) * nx);
                    if (radius == 0 || yzOnShell) {
                        for (int gx = x0; gx <= x1; ++gx) {
                            const std::size_t sc = rowBase + static_cast<std::size_t>(gx);
                            for (std::uint32_t it = offsets[sc]; it < offsets[sc + 1u]; ++it) considerFace(csrIndices[it]);
                        }
                    } else {
                        if (cx - radius >= 0) {
                            const std::size_t cidL = rowBase + static_cast<std::size_t>(cx - radius);
                            for (std::uint32_t it = offsets[cidL]; it < offsets[cidL + 1u]; ++it) considerFace(csrIndices[it]);
                        }
                        if (cx + radius < nx) {
                            const std::size_t cidR = rowBase + static_cast<std::size_t>(cx + radius);
                            for (std::uint32_t it = offsets[cidR]; it < offsets[cidR + 1u]; ++it) considerFace(csrIndices[it]);
                        }
                    }
                }
            }
            if (found >= kCandK && radius >= 1) {
                const float safeShell = std::max(0.0f, (static_cast<float>(radius) - 0.5f) * kCell);
                if (bestD2[kCandK - 1u] <= safeShell * safeShell) break;
            }
        }
        if (found < 4u) {
            for (std::size_t hi = 0; hi < ownerFaceRest0.size(); hi += 8u) {
                considerFace(static_cast<std::uint16_t>(hi));
            }
            if (found < 4u) {
                for (std::size_t hi = 0; hi < ownerFaceRest0.size(); ++hi) {
                    considerFace(static_cast<std::uint16_t>(hi));
                }
            }
        }

        const auto slotIdx = static_cast<std::uint32_t>(candTable.size());
        std::array<std::uint16_t, kCandK> arr{};
        for (std::size_t k = 0; k < found; ++k) arr[k] = bestIdx[k];
        candTable.push_back(arr);
        candCounts.push_back(static_cast<std::uint8_t>(found));
        cellCandSlot[cid] = slotIdx;
        return slotIdx;
    };

    for (std::size_t v = 0; v < groomRestPos.size(); ++v) {
        const agy_m3::Vec3 q = groomRestPos[v];
        int cx = 0, cy = 0, cz = 0;
        cellCoord(q, cx, cy, cz);
        const std::uint32_t cSlot = ensureCellCandidates(cx, cy, cz);
        const auto& cands = candTable[cSlot];
        const std::size_t nCand = candCounts[cSlot];

        float bestD2[4] = { 1e30f, 1e30f, 1e30f, 1e30f };
        std::uint16_t bestIdx[4] = { 0u, 0u, 0u, 0u };
        std::size_t foundCount = 0;

        for (std::size_t ci = 0; ci < nCand; ++ci) {
            const std::uint16_t hi = cands[ci];
            const agy_m3::Vec3 d = ownerFaceRest0[hi] - q;
            const float d2 = agy_m3::Dot(d, d);
            if (d2 >= bestD2[3]) continue;
            int ins = 3;
            while (ins > 0 && d2 < bestD2[ins - 1]) {
                bestD2[ins] = bestD2[ins - 1];
                bestIdx[ins] = bestIdx[ins - 1];
                --ins;
            }
            bestD2[ins] = d2;
            bestIdx[ins] = hi;
            if (foundCount < 4u) ++foundCount;
        }

        CanonicalGroomBinding::VtxBind vb{};
        float sumW = 0.0f;
        const int kValid = static_cast<int>(std::min<std::size_t>(4u, foundCount));
        for (int j = 0; j < kValid; ++j) {
            vb.idx[j] = bestIdx[j];
            vb.w[j] = 1.0f / (std::sqrt(std::max(0.0f, bestD2[j])) + 0.08f);
            sumW += vb.w[j];
        }
        if (sumW > 1e-8f) {
            const float invW = 1.0f / sumW;
            for (int j = 0; j < 4; ++j) vb.w[j] *= invW;
        } else {
            vb.w[0] = 1.0f;
        }
        outBinding.vtxBinds[v] = vb;
    }

    outBinding.valid = true;
    return true;
}

inline bool EvaluateConformedGroom(
    const std::vector<agy_m3::Vec3>& groomRestPos,
    const CanonicalGroomBinding& binding,
    const std::vector<agy_m3::Vec3>& ownerFaceRest0,
    const std::vector<agy_m3::Vec3>& activeEvalFace0,
    std::vector<agy_m3::Vec3>& outConformedPos)
{
    if (!binding.valid ||
        binding.vtxBinds.size() != groomRestPos.size() ||
        ownerFaceRest0.size() != binding.boundFaceVertexCount ||
        activeEvalFace0.size() != ownerFaceRest0.size())
    {
        return false;
    }
    const std::size_t nv = groomRestPos.size();
    outConformedPos.resize(nv);
    for (std::size_t v = 0; v < nv; ++v) {
        const auto& b = binding.vtxBinds[v];
        agy_m3::Vec3 delta{};
        for (int j = 0; j < 4; ++j) {
            const std::size_t hi = b.idx[j];
            delta += (activeEvalFace0[hi] - ownerFaceRest0[hi]) * b.w[j];
        }
        outConformedPos[v] = groomRestPos[v] + delta;
    }
    return true;
}

inline void ComputeCranialDomeStats(
    const std::vector<agy_m3::Vec3>& faceVerts,
    const std::vector<std::size_t>& domeIndices,
    agy_m3::Vec3& outCenter,
    float& outMeanRadius) noexcept
{
    outCenter = { 0.0f, 0.0f, 120.0f };
    outMeanRadius = 10.0f;
    if (faceVerts.empty() || domeIndices.empty()) return;
    double sx = 0.0, sy = 0.0, sz = 0.0;
    for (std::size_t idx : domeIndices) {
        sx += faceVerts[idx].x;
        sy += faceVerts[idx].y;
        sz += faceVerts[idx].z;
    }
    const double invN = 1.0 / static_cast<double>(domeIndices.size());
    outCenter = {
        static_cast<float>(sx * invN),
        static_cast<float>(sy * invN),
        static_cast<float>(sz * invN)
    };
    double sr = 0.0;
    for (std::size_t idx : domeIndices) {
        sr += agy_m3::Length(faceVerts[idx] - outCenter);
    }
    outMeanRadius = std::max(1.0f, static_cast<float>(sr * invN));
}

inline bool HasPrefittedHairSurface(const ModularGroomEntry* groom, std::string_view targetPack,
                                    std::string_view faceNifSha256, bool matchingLegacyLayout = true) {
    if (!groom) return false;
    if (auto it = groom->prefitFaceSha256.find(targetPack); it != groom->prefitFaceSha256.end())
        return it->second == faceNifSha256;
    return matchingLegacyLayout && std::find(groom->prefitPackIds.begin(), groom->prefitPackIds.end(), targetPack) != groom->prefitPackIds.end();
}

inline void EvaluateCrossPackHairTransform(
    const std::vector<agy_m3::Vec3>& sourceFaceRest0,
    const std::vector<agy_m3::Vec3>& activeEvalFace0,
    float userFitScale,
    float userFitOffY,
    float userFitOffZ,
    agy_m3::Vec3& outOwnerPivot,
    float& outTotalScale,
    agy_m3::Vec3& outPivotToTargetOffset,
    bool prefitToTarget=false)
{
    outOwnerPivot = { 0.0f, -0.5f, 120.5f };
    outTotalScale = std::clamp(userFitScale, 0.75f, 1.35f);
    outPivotToTargetOffset = { 0.0f, userFitOffY, userFitOffZ };

    const auto& ownerFaceRest0=prefitToTarget ? activeEvalFace0 : sourceFaceRest0;
    if (ownerFaceRest0.empty() || activeEvalFace0.size() != ownerFaceRest0.size()) {
        return;
    }
    float zMin = ownerFaceRest0[0].z;
    float zMax = ownerFaceRest0[0].z;
    for (const auto& p : ownerFaceRest0) {
        zMin = std::min(zMin, p.z);
        zMax = std::max(zMax, p.z);
    }
    const float zThresh = zMin + 0.62f * (zMax - zMin);
    std::vector<std::size_t> domeIdx;
    domeIdx.reserve(ownerFaceRest0.size() / 3u);
    for (std::size_t i = 0; i < ownerFaceRest0.size(); ++i) {
        if (ownerFaceRest0[i].z >= zThresh) domeIdx.push_back(i);
    }
    if (domeIdx.empty()) return;

    agy_m3::Vec3 cOwner{}, cActive{};
    float rOwner = 10.0f, rActive = 10.0f;
    ComputeCranialDomeStats(ownerFaceRest0, domeIdx, cOwner, rOwner);
    if (prefitToTarget) {
        // Keep the authored coordinates. Manual rotations and scales still pivot
        // around the receiving crown, and explicit offsets remain active.
        outOwnerPivot=cOwner;
        return;
    }
    ComputeCranialDomeStats(activeEvalFace0, domeIdx, cActive, rActive);

    const float autoScale = std::clamp(rActive / std::max(1.0f, rOwner), 0.82f, 1.22f);
    outOwnerPivot = cOwner;
    outTotalScale = std::clamp(autoScale * userFitScale, 0.70f, 1.35f);
    outPivotToTargetOffset = {
        cActive.x - cOwner.x,
        (cActive.y - cOwner.y) + userFitOffY,
        (cActive.z - cOwner.z) + userFitOffZ
    };
}

// ============================================================================
// Universal Cranial Anti-Clip Depth Field + 9-DOF DIY Hair Fit + Smart Auto-Fit
// Works identically on `BSDynamicTriShape`, static `BSTriShape`, and Faster
// HDT-SMP bone-rigged external hairstyles without flattening outer strand volume!
// ============================================================================
struct CranialAntiClipField {
    static constexpr int kAzBins = 36;
    static constexpr int kElBins = 18;
    static constexpr float kElMin = -.60f;
    bool         valid = false;
    agy_m3::Vec3 center{};
    float        zFloor = 118.0f;
    float        zMax   = 128.0f;
    float        meanRadius = 8.5f;
    float        halfWidthX = 7.4f;
    float        frontBackDepthY = 17.5f;
    float        crownHeightZ = 10.0f;
    std::array<float, kAzBins * kElBins> radiusGrid{};

    [[nodiscard]] float SampleRadius(const agy_m3::Vec3& unitDir, float* azimuth=nullptr) const noexcept {
        if (!valid) return meanRadius;
        const float az = std::atan2(unitDir.y, unitDir.x); // [-pi, pi]
        if (azimuth) *azimuth=az;
        const float el = std::asin(std::clamp(unitDir.z, -1.0f, 1.0f)); // [-pi/2, pi/2]
        // Each measured radius is at the centre of its angular bin.
        constexpr float kElSpan = 1.5707963f - kElMin;
        const float uAz = ((az + 3.14159265f) / 6.2831853f) * static_cast<float>(kAzBins) - .5f;
        const float vEl = std::clamp((el - kElMin) / kElSpan * kElBins - .5f, 0.f, float(kElBins - 1));

        const int az0 = ((static_cast<int>(std::floor(uAz)) % kAzBins) + kAzBins) % kAzBins;
        const int az1 = (az0 + 1) % kAzBins;
        const float tAz = uAz - std::floor(uAz);

        const int el0 = std::clamp(static_cast<int>(std::floor(vEl)), 0, kElBins - 1);
        const int el1 = std::min(el0 + 1, kElBins - 1);
        const float tEl = vEl - static_cast<float>(el0);

        const float r00 = radiusGrid[el0 * kAzBins + az0];
        const float r10 = radiusGrid[el0 * kAzBins + az1];
        const float r01 = radiusGrid[el1 * kAzBins + az0];
        const float r11 = radiusGrid[el1 * kAzBins + az1];
        const float r0 = r00 + (r10 - r00) * tAz;
        const float r1 = r01 + (r11 - r01) * tAz;
        return r0 + (r1 - r0) * tEl;
    }
};

inline void BuildCranialAntiClipField(
    const std::vector<agy_m3::Vec3>& evalFace0,
    CranialAntiClipField& out, std::span<const std::uint16_t> triangles = {})
{
    out = CranialAntiClipField{};
    if (evalFace0.size() < 256u) return;

    float zMin = evalFace0[0].z, zMax = evalFace0[0].z;
    for (const auto& p : evalFace0) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
            std::max({std::abs(p.x),std::abs(p.y),std::abs(p.z)})>1.e6f) return;
        zMin = std::min(zMin, p.z);
        zMax = std::max(zMax, p.z);
    }
    const float spanZ = std::max(1.0f, zMax - zMin);
    const float domeZ = zMin + 0.62f * spanZ;
    // Floor sits at upper temple / brow ridge (`0.53` of collar-to-crown height, strictly above eyes/nose/cheeks!)
    out.zFloor = zMin + 0.53f * spanZ;
    out.zMax = zMax;

    double sx = 0.0, sy = 0.0, sz = 0.0;
    std::size_t cnt = 0u;
    float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
    for (const auto& p : evalFace0) {
        if (p.z >= domeZ) {
            sx += p.x; sy += p.y; sz += p.z;
            minX = std::min(minX, p.x); maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y); maxY = std::max(maxY, p.y);
            ++cnt;
        }
    }
    if (cnt < 32u) return;
    const double invC = 1.0 / static_cast<double>(cnt);
    out.center = { static_cast<float>(sx * invC), static_cast<float>(sy * invC), static_cast<float>(sz * invC) };
    out.halfWidthX = std::max(2.0f, 0.5f * (maxX - minX));
    out.frontBackDepthY = std::max(4.0f, maxY - minY);
    out.crownHeightZ = std::max(2.0f, zMax - out.center.z);

    std::array<float, CranialAntiClipField::kAzBins * CranialAntiClipField::kElBins> rawGrid{};
    rawGrid.fill(0.0f);
    double sumR = 0.0;
    std::size_t rCnt = 0u;
    constexpr float kElMin = CranialAntiClipField::kElMin;
    constexpr float kElSpan = 1.5707963f - kElMin;

    for (const auto& p : evalFace0) {
        if (p.z < out.zFloor - 1.2f) continue;
        const agy_m3::Vec3 d = p - out.center;
        const float r = agy_m3::Length(d);
        if (r < 1.0f) continue;
        const float el = std::asin(std::clamp(d.z / r, -1.0f, 1.0f));
        if (el < kElMin) continue;
        const float az = std::atan2(d.y, d.x);
        const int azBin = std::clamp(
            static_cast<int>(((az + 3.14159265f) / 6.2831853f) * CranialAntiClipField::kAzBins),
            0, CranialAntiClipField::kAzBins - 1);
        const int elBin = std::clamp(
            static_cast<int>(((el - kElMin) / kElSpan) * CranialAntiClipField::kElBins),
            0, CranialAntiClipField::kElBins - 1);
        float& cell = rawGrid[elBin * CranialAntiClipField::kAzBins + azBin];
        cell = std::max(cell, r);
        sumR += r;
        ++rCnt;
    }
    if (rCnt == 0u) return;
    out.meanRadius = static_cast<float>(sumR / static_cast<double>(rCnt));

    // Fill empty angular bins via 2-pass neighbor max-propagation, then 3x3 smooth envelope
    auto tmpGrid = rawGrid;
    for (int pass = 0; pass < 2; ++pass) {
        auto nextG = tmpGrid;
        for (int el = 0; el < CranialAntiClipField::kElBins; ++el) {
            for (int az = 0; az < CranialAntiClipField::kAzBins; ++az) {
                float best = tmpGrid[el * CranialAntiClipField::kAzBins + az];
                if (best > 0.5f) continue;
                for (int de = -1; de <= 1; ++de) {
                    const int ee = std::clamp(el + de, 0, CranialAntiClipField::kElBins - 1);
                    for (int da = -1; da <= 1; ++da) {
                        const int aa = (az + da + CranialAntiClipField::kAzBins) % CranialAntiClipField::kAzBins;
                        best = std::max(best, tmpGrid[ee * CranialAntiClipField::kAzBins + aa]);
                    }
                }
                nextG[el * CranialAntiClipField::kAzBins + az] = best;
            }
        }
        tmpGrid = nextG;
    }
    for (float& v : tmpGrid) {
        if (v <= 0.5f) v = out.meanRadius * 0.92f;
    }
    for (int el = 0; el < CranialAntiClipField::kElBins; ++el) {
        for (int az = 0; az < CranialAntiClipField::kAzBins; ++az) {
            float acc = 0.0f, wSum = 0.0f;
            for (int de = -1; de <= 1; ++de) {
                const int ee = std::clamp(el + de, 0, CranialAntiClipField::kElBins - 1);
                for (int da = -1; da <= 1; ++da) {
                    const int aa = (az + da + CranialAntiClipField::kAzBins) % CranialAntiClipField::kAzBins;
                    const float w = (de == 0 && da == 0) ? 4.0f : 1.0f;
                    acc += w * tmpGrid[ee * CranialAntiClipField::kAzBins + aa];
                    wSum += w;
                }
            }
            out.radiusGrid[el * CranialAntiClipField::kAzBins + az] = acc / wSum;
        }
    }
    if (!triangles.empty() && triangles.size()%3==0) {
        constexpr int width=CranialAntiClipField::kAzBins, height=CranialAntiClipField::kElBins;
        HairSurfaceGrid<width,height,true> surface;
        std::vector<HairChartPoint> chart(evalFace0.size());
        for (std::size_t i=0;i<evalFace0.size();++i) {
            auto d=evalFace0[i]-out.center;
            const float r=agy_m3::Length(d);
            chart[i]={(std::atan2(d.y,d.x)+3.14159265f)*width/6.2831853f-.5f,
                (std::asin(std::clamp(d.z/std::max(.001f,r),-1.f,1.f))-kElMin)*height/kElSpan-.5f,r};
        }
        for (std::size_t i=0;i<triangles.size();i+=3) {
            const auto a=triangles[i], b=triangles[i+1], c=triangles[i+2];
            if (std::max({a,b,c})>=chart.size()) return;
            surface.add(chart[a],chart[b],chart[c]);
        }
        for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
            const float measured=surface.at(x,y);
            if (measured>0.f) out.radiusGrid[y*width+x]=measured;
        }
    }
    out.valid = true;
}

inline std::vector<std::uint16_t> CranialSurfaceTriangles(const std::vector<agy_m3::Vec3>& face,
    std::span<const std::uint16_t> triangles,std::vector<std::uint16_t>* lower=nullptr) {
    if (lower) lower->clear();
    std::vector<std::uint16_t> result;
    if (face.empty() || triangles.size()%3) return result;
    const auto [lo,hi]=std::minmax_element(face.begin(),face.end(),[](auto a,auto b){return a.z<b.z;});
    const float floor=std::lerp(lo->z,hi->z,.45f);
    for (std::size_t i=0;i<triangles.size();i+=3) {
        const auto a=triangles[i], b=triangles[i+1], c=triangles[i+2];
        if (std::max({a,b,c})>=face.size()) return {};
        if (std::max({face[a].z,face[b].z,face[c].z})>=floor) result.insert(result.end(),{a,b,c});
        else if (lower) lower->insert(lower->end(),{a,b,c});
    }
    return result;
}

[[nodiscard]] inline bool HasNonDefaultHairFitParams(const ActorCustomizationState& st) noexcept {
    return (std::abs(st.hairFitScale - 1.0f) > 1e-4f) ||
           (std::abs(st.hairFitScaleX - 1.0f) > 1e-4f) ||
           (std::abs(st.hairFitScaleY - 1.0f) > 1e-4f) ||
           (std::abs(st.hairFitScaleZ - 1.0f) > 1e-4f) ||
           (std::abs(st.hairFitOffsetX) > 1e-4f) ||
           (std::abs(st.hairFitOffsetY) > 1e-4f) ||
           (std::abs(st.hairFitOffsetZ) > 1e-4f) ||
           (std::abs(st.hairFitPitchDeg) > 1e-4f) ||
           (std::abs(st.hairFitYawDeg) > 1e-4f) ||
           (std::abs(st.hairFitRollDeg) > 1e-4f) ||
           (st.hairSkullPushOut > 1e-4f) ||
           std::any_of(st.hairRootContact.begin(),st.hairRootContact.end(),[](float v){return v!=0.f;});
}

[[nodiscard]] inline agy_m3::Vec3 PushHairOutsideSkull(agy_m3::Vec3 q,
    const ActorCustomizationState& st,const CranialAntiClipField* optSkullField) noexcept {
    const float pushAmt = std::clamp(st.hairSkullPushOut, 0.0f, 2.50f);
    if (optSkullField && optSkullField->valid && pushAmt > 1e-4f && q.z > optSkullField->zFloor) {
        const agy_m3::Vec3 d = q - optSkullField->center;
        const float r = agy_m3::Length(d);
        if (r > 2.5f) {
            const agy_m3::Vec3 dir = d * (1.0f / r);
            float azimuth=0.f;
            const float rSkin = optSkullField->SampleRadius(dir,&azimuth);
            // Skip internal helpers and distant styled layers before sampling root contact.
            if (r > rSkin * 0.60f && r < rSkin + std::min(4.5f,.51f*rSkin)) {
                const float wZ = agy_m3::SmoothstepC2Scalar((q.z - optSkullField->zFloor) / 2.2f);
                const float wInner = agy_m3::SmoothstepC2Scalar((r - rSkin * 0.60f) / std::max(0.5f, rSkin * 0.18f));
                const float rTarget = rSkin + pushAmt * 0.48f;
                const float azCell=(azimuth+3.14159265f)*(8.f/6.2831853f)-.5f;
                const int sector=static_cast<int>(std::floor(azCell));
                const float t=azCell-std::floor(azCell);
                const float lat=std::clamp((dir.z-.04f)/.72f,0.f,1.f);
                const auto band=[&](int start) {
                    return std::lerp(st.hairRootContact[start+((sector+8)%8)],
                        st.hairRootContact[start+((sector+9)%8)],t);
                };
                const float gap=r-rSkin;
                const float correction=std::lerp(band(0),band(8),lat);
                const float standOff=std::max(0.f,-correction);
                const float startFade=std::min(.95f,.11f*rSkin);
                // Spread inward seating smoothly through neighbouring layers.
                // The width bounds its radial gradient even for a loose root.
                const float fadeWidth=correction<0.f ? std::max(.14f*rSkin,2.4f*standOff) :
                    std::max(.1f,std::min(2.55f,.31f*rSkin)-startFade);
                const float shell=1.f-agy_m3::SmoothstepC2Scalar((gap-startFade)/fadeWidth);
                const float contact=correction*shell*wZ*wInner;
                const float pen = rTarget - (r+contact);
                // Smooth the floor only in a narrow contact interval. Hair already
                // outside this interval keeps its separation from the next layer.
                const float width=std::clamp(rSkin*.028f,.12f,.26f);
                const float blend=std::clamp((pen+width)/(2.f*width),0.f,1.f);
                const float softPush=std::max(0.f,pen-width)+width*blend*blend;
                const float fadeZero = std::min(1.0f, pushAmt / 0.12f);
                const float dr = softPush * wZ * wInner * fadeZero;
                q = q + dir * (contact+dr);
            }
        }
    }
    return q;
}

[[nodiscard]] inline agy_m3::Vec3 TransformHairVertexInCanonicalSpace(
    const agy_m3::Vec3& pCanon,
    const agy_m3::Vec3& pivotCanon,
    float baseAutoScale,
    const agy_m3::Vec3& basePivotToTargetOffset,
    const ActorCustomizationState& st,
    const CranialAntiClipField* optSkullField) noexcept
{
    const float uScale = std::clamp(baseAutoScale * st.hairFitScale, 0.65f, 1.45f);
    const float sX = uScale * std::clamp(st.hairFitScaleX, 0.70f, 1.35f);
    const float sY = uScale * std::clamp(st.hairFitScaleY, 0.70f, 1.35f);
    const float sZ = uScale * std::clamp(st.hairFitScaleZ, 0.70f, 1.35f);

    agy_m3::Vec3 rel = pCanon - pivotCanon;
    rel.x *= sX;
    rel.y *= sY;
    rel.z *= sZ;

    if (std::abs(st.hairFitPitchDeg) > 1e-4f) {
        const float rad = std::clamp(st.hairFitPitchDeg, -25.0f, 25.0f) * (3.14159265f / 180.0f);
        const float cp = std::cos(rad);
        const float sp = std::sin(rad);
        const float ny = rel.y * cp - rel.z * sp;
        const float nz = rel.y * sp + rel.z * cp;
        rel.y = ny;
        rel.z = nz;
    }

    // The pivot stays fixed. Roll tips the crown toward +X, then yaw turns +Y toward +X.
    if (std::abs(st.hairFitRollDeg) > 1e-4f) {
        const float rad = std::clamp(st.hairFitRollDeg, -30.f, 30.f) * (3.14159265f / 180.f);
        const float c = std::cos(rad), s = std::sin(rad);
        rel = {c * rel.x + s * rel.z, rel.y, -s * rel.x + c * rel.z};
    }
    if (std::abs(st.hairFitYawDeg) > 1e-4f) {
        const float rad = std::clamp(st.hairFitYawDeg, -45.f, 45.f) * (3.14159265f / 180.f);
        const float c = std::cos(rad), s = std::sin(rad);
        rel = {c * rel.x + s * rel.y, -s * rel.x + c * rel.y, rel.z};
    }

    agy_m3::Vec3 q = {
        pivotCanon.x + rel.x + basePivotToTargetOffset.x + st.hairFitOffsetX,
        pivotCanon.y + rel.y + basePivotToTargetOffset.y,
        pivotCanon.z + rel.z + basePivotToTargetOffset.z
    };

    return PushHairOutsideSkull(q,st,optSkullField);
}

struct HairFitQuality {
    unsigned measuredSectors = 0, frontalSectors = 0, rearSectors = 0;
    float frontHoverBefore = 0.f, frontHoverAfter = 0.f;
    float rearGapBefore = 0.f, rearGapAfter = 0.f, rearOpening = 0.f;
    float errorBefore = 0.f;
    float errorAfter = 0.f;
    float insideBefore = 0.f;
    float insideAfter = 0.f;
    float insideAfterSurface = 0.f;
    float hoverBefore = 0.f, hoverAfter = 0.f;
};

inline bool SolveSmartExternalHairAutoFit(
    const std::vector<agy_m3::Vec3>& allHairCanonRestVerts,
    const std::vector<agy_m3::Vec3>& activeEvalFace0,
    ActorCustomizationState& ioSt,
    const std::vector<agy_m3::Vec3>* sourceFaceRest = nullptr,
    HairFitQuality* quality = nullptr, std::span<const std::uint16_t> triangles = {},
    const CranialAntiClipField* measuredSkull = nullptr)
{
    if (quality) *quality = {};
    CranialAntiClipField localSkull{};
    if (!measuredSkull) BuildCranialAntiClipField(activeEvalFace0,localSkull,triangles);
    const auto& skull=measuredSkull ? *measuredSkull : localSkull;
    if (!skull.valid || allHairCanonRestVerts.size() < 24u) return false;

    // Compare in the same frame the renderer uses after it applies the head sculpt.
    using agy_m3::Vec3;
    Vec3 pivot{}, offset{};
    float baseScale = 1.f;
    EvaluateCrossPackHairTransform(sourceFaceRest ? *sourceFaceRest : activeEvalFace0,
        activeEvalFace0, 1.f, 0.f, 0.f, pivot, baseScale, offset, !sourceFaceRest || sourceFaceRest==&activeEvalFace0);
    constexpr int azBins = 16, elBins = 5;
    constexpr float pi = 3.14159265f;
    struct Sample { Vec3 p; float gap; };
    std::array<std::vector<Sample>, azBins * elBins> bins;
    for (const auto& raw : allHairCanonRestVerts) {
        // Use the player's authored angles, width and lateral parting. Only the
        // front/back and vertical mounting offsets are unknowns in this solve.
        const Vec3 p=TransformHairVertexInCanonicalSpace(raw,pivot,baseScale,offset,ioSt,nullptr);
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || p.z < skull.zFloor) continue;
        const Vec3 d = p - skull.center;
        const float radius = agy_m3::Length(d);
        if (radius < 1.f) continue;
        const Vec3 direction = d * (1.f / radius);
        const float elev = std::asin(std::clamp(direction.z, -1.f, 1.f));
        if (elev < -.52f) continue;
        const float skin = skull.SampleRadius(direction);
        if (radius < skin * .62f || radius > skin * 1.48f) continue;
        const float az = std::atan2(direction.y, direction.x);
        const int a = std::clamp(int((az + pi) * (azBins / (2.f * pi))), 0, azBins - 1);
        const int e = std::clamp(int((elev + .52f) * (elBins / (pi * .5f + .52f))), 0, elBins - 1);
        bins[e * azBins + a].push_back({p, radius - skin});
    }

    // Compare the same inner-layer roots in every candidate. A long lock, a
    // dense material layer or a rear ornament cannot increase its voting area.
    struct Root { Vec3 point, deep; float gap, front, rear; };
    std::vector<Root> roots;
    roots.reserve(bins.size());
    unsigned quadrants=0, elevations=0, frontCount=0, rearCount=0;
    float frontMass=0.f, rearMass=0.f, frontInside=0.f, rearInside=0.f;
    for (int i=0;i<azBins*elBins;++i) {
        auto& bin=bins[i];
        if (bin.size()<2u) continue;
        const auto nearer=[](const Sample& a,const Sample& b) {
            if (a.gap!=b.gap) return a.gap<b.gap;
            if (a.p.x!=b.p.x) return a.p.x<b.p.x;
            if (a.p.y!=b.p.y) return a.p.y<b.p.y;
            return a.p.z<b.p.z;
        };
        auto inner=bin.begin()+bin.size()/5u;
        std::nth_element(bin.begin(),inner,bin.end(),nearer);
        auto contact=bin.begin()+bin.size()/20u;
        if (contact<inner) std::nth_element(bin.begin(),contact,inner,nearer);

        // +Y faces forward. Front and occipital weights fade at the crown.
        const auto d=inner->p-skull.center;
        const float toward=d.y/std::max(.001f,std::hypot(d.x,d.y));
        const float up=d.z/std::max(.001f,agy_m3::Length(d));
        const float height=(inner->p.z-skull.zFloor)/std::max(.001f,skull.zMax-skull.zFloor);
        const float band=agy_m3::SmoothstepC2Scalar((height-.08f)/.17f);
        const float front=band*agy_m3::SmoothstepC2Scalar((toward-.18f)/.58f)*
            (1.f-agy_m3::SmoothstepC2Scalar((up-.32f)/.47f));
        const float rear=band*agy_m3::SmoothstepC2Scalar((-toward-.20f)/.55f)*
            (1.f-agy_m3::SmoothstepC2Scalar((up-.45f)/.40f));
        roots.push_back({inner->p,contact->p,inner->gap,front,rear});
        frontMass+=front; rearMass+=rear;
        frontInside+=front*std::max(0.f,-inner->gap);
        rearInside+=rear*std::max(0.f,-inner->gap);
        if (front>.15f) ++frontCount;
        if (rear>.15f) ++rearCount;
        quadrants|=1u<<((i%azBins)/(azBins/4));
        elevations|=1u<<(i/azBins);
    }
    if (quality) quality->measuredSectors=static_cast<unsigned>(roots.size());
    if (roots.size()<12u || quadrants!=15u || (elevations&(elevations-1u))==0u) return false;

    using Pose=std::array<float,2>;  // fore/aft and height in receiver space
    struct ContactFit {
        Pose pose;
        float push=0.f,error=0.f,inside=0.f,rigidInside=0.f,hover=0.f;
        float frontError=0.f,frontHover=0.f,frontRigidInside=0.f;
        float rearGap=0.f,rearExcess=0.f,rearOpening=0.f,score=0.f;
    };
    const float radius=skull.meanRadius;
    const float targetGap=std::clamp(.009f*radius,.045f,.095f);
    const float noise=std::max(.015f,.002f*radius);
    const float rearRoom=.085f*radius; // Inner occipital layers may stand off the scalp.
    const auto gapAt=[&](Vec3 p) {
        const auto d=p-skull.center;
        const float r=agy_m3::Length(d);
        return r-skull.SampleRadius(d*(1.f/std::max(.001f,r)));
    };
    ioSt.hairRootContact.fill(0.f);
    const auto project=[&](const Pose& pose,bool useGuard,bool seatRoots=false) {
        ContactFit fit{pose};
        const Vec3 move{0.f,pose[0],pose[1]};
        float depth=0.f;
        for (const auto& root:roots) depth=std::max(depth,-gapAt(root.deep+move));
        const float standOff=std::min(.4f*targetGap+.08f*depth,.85f*targetGap);
        if (useGuard && (depth>noise || seatRoots))
            fit.push=std::clamp(std::round(100.f*standOff/.48f)*.01f,.12f,2.50f);
        ioSt.hairSkullPushOut=fit.push;
        for (const auto& root:roots) {
            const auto point=root.point+move;
            const float rigidGap=gapAt(point);
            const float gap=fit.push>0.f ? gapAt(PushHairOutsideSkull(point,ioSt,&skull)) : rigidGap;
            fit.frontError+=root.front*std::abs(gap-targetGap);
            fit.frontHover+=root.front*std::max(0.f,gap-targetGap);
            fit.frontRigidInside+=root.front*std::max(0.f,-rigidGap);
            fit.rearGap+=root.rear*std::max(0.f,gap);
            fit.rearExcess+=root.rear*std::min(std::max(0.f,gap-rearRoom),.20f*radius);
            fit.rearOpening+=root.rear*std::max(0.f,gap-std::max(root.gap,rearRoom));
            fit.error+=std::abs(gap-targetGap);
            fit.rigidInside+=std::max(0.f,-rigidGap);
            fit.inside+=std::max(0.f,-gap);
            fit.hover+=std::max(0.f,gap-targetGap);
        }
        const float n=static_cast<float>(roots.size());
        fit.error/=n; fit.rigidInside/=n; fit.inside/=n; fit.hover/=n;
        const float fm=std::max(.001f,frontMass),rm=std::max(.001f,rearMass);
        fit.frontError/=fm; fit.frontHover/=fm; fit.frontRigidInside/=fm;
        fit.rearGap/=rm; fit.rearOpening/=rm; fit.rearExcess/=rm;
        fit.score=fit.frontError+.8f*fit.frontRigidInside+fit.rigidInside+2.f*fit.inside+
            .55f*fit.rearExcess+.95f*fit.rearOpening+
            (.18f*pose[0]*pose[0]+.12f*pose[1]*pose[1])/std::max(.5f,.17f*radius);
        return fit;
    };
    const bool enoughFront=frontCount>=3 && frontMass>=1.5f;
    const bool enoughRear=rearCount>=3 && rearMass>=1.5f;
    const Pose initial=enoughFront ? Pose{} : Pose{ioSt.hairFitOffsetY,ioSt.hairFitOffsetZ};
    const auto before=project(initial,false);
    auto seated=project(initial,true);
    if (enoughFront && (seated.frontError>noise || frontInside>frontMass*noise || rearInside>rearMass*noise)) {
        // Only penetrating roots on the opposite side justify moving the whole
        // assembly farther. A loose front and a loose rear need local seating.
        const float travel=(enoughRear ? .070f : .035f)*radius;
        const float backLimit=travel+std::min(.10f*radius,rearInside/std::max(1.f,rearMass));
        const float foreLimit=travel+std::min(.10f*radius,frontInside/std::max(1.f,frontMass));
        const float heightLimit=.11f*radius;
        for (float step:{.060f*radius,.030f*radius,.015f*radius,.0075f*radius}) {
            for (int pass=0;pass<3;++pass) {
                const Pose origin=seated.pose;
                for (int y=-1;y<=1;++y) for (int z=-1;z<=1;++z) {
                    const Pose trial{std::clamp(origin[0]+y*step,-backLimit,foreLimit),
                                     std::clamp(origin[1]+z*step,-heightLimit,heightLimit)};
                    if (trial==origin) continue;
                    const auto fit=project(trial,true);
                    if (fit.frontHover<=before.frontHover+noise && fit.inside<=before.inside+.00001f &&
                        fit.rigidInside<=before.inside+.34f*targetGap && fit.rearOpening<=.035f*radius &&
                        fit.score+.00001f<seated.score) seated=fit;
                }
                if (seated.pose==origin) break;
            }
        }
        // Reuse the public, bounded contact field at the forehead. The upper
        // band and posterior are left at zero to preserve the haircut's volume.
        std::array<float,8> sum{},weight{};
        for (const auto& root:roots) {
            if (root.front<=.05f) continue;
            const auto point=root.point+Vec3{0.f,seated.pose[0],seated.pose[1]};
            const auto d=point-skull.center;
            const float gap=gapAt(point);
            if (gap>.32f*radius) continue;
            const float cell=(std::atan2(d.y,d.x)+pi)*(8.f/(2.f*pi))-.5f;
            const int first=static_cast<int>(std::floor(cell));
            for (int j=0;j<2;++j) {
                const unsigned k=(first+j+8)%8;
                if (k<4) continue;
                const float w=root.front*(1.f-std::abs(cell-float(first+j)));
                sum[k]+=w*std::clamp(gap-.022f*radius,0.f,.13f*radius);
                weight[k]+=w;
            }
        }
        for (unsigned k=4;k<8;++k) if (weight[k]>=.6f)
            ioSt.hairRootContact[k]=-std::min(.8f,std::round(100.f*sum[k]/weight[k])*.01f);
        if (std::any_of(ioSt.hairRootContact.begin(),ioSt.hairRootContact.end(),[](float v){return v<0.f;})) {
            const auto local=project(seated.pose,true,true);
            if (local.frontHover+noise<seated.frontHover && local.inside<=seated.inside+.001f) seated=local;
            else ioSt.hairRootContact.fill(0.f);
        }
    }
    ioSt.hairFitOffsetY=seated.pose[0];
    ioSt.hairFitOffsetZ=seated.pose[1];
    ioSt.hairSkullPushOut=seated.push;
    if (quality) {
        quality->frontalSectors=frontCount; quality->rearSectors=rearCount;
        quality->frontHoverBefore=before.frontHover; quality->frontHoverAfter=seated.frontHover;
        quality->rearGapBefore=before.rearGap; quality->rearGapAfter=seated.rearGap; quality->rearOpening=seated.rearOpening;
        quality->errorBefore=before.error; quality->errorAfter=seated.error;
        quality->insideBefore=before.inside; quality->insideAfter=seated.rigidInside; quality->insideAfterSurface=seated.inside;
        quality->hoverBefore=before.hover; quality->hoverAfter=seated.hover;
    }
    return true;
}

[[nodiscard]] inline std::string MakeExternalHairFitPresetFilename(
    std::string_view pluginName,
    std::uint32_t localFormID,
    std::string_view editorID)
{
    auto sanitize = [](std::string_view sv) {
        std::string s;
        s.reserve(sv.size());
        for (char c : sv) {
            const auto uc = static_cast<unsigned char>(c);
            if (std::isalnum(uc) || c == '_' || c == '-') {
                s.push_back(static_cast<char>(std::tolower(uc)));
            } else if (c == '.' || c == ' ') {
                s.push_back('_');
            }
        }
        if (s.size() > 48u) s.resize(48u);
        return s;
    };
    const std::string pClean = sanitize(pluginName.empty() ? "unknown" : pluginName);
    const std::string eClean = sanitize(editorID);
    char buf[160]{};
    if (!eClean.empty()) {
        std::snprintf(buf, sizeof(buf), "%s__%06X__%s.json", pClean.c_str(), localFormID & 0x00FFFFFFu, eClean.c_str());
    } else {
        std::snprintf(buf, sizeof(buf), "%s__%06X.json", pClean.c_str(), localFormID & 0x00FFFFFFu);
    }
    return std::string(buf);
}

inline bool IsSafePackId(std::string_view id) noexcept;

inline std::string HairFitStyleKey(const ActorCustomizationState& st) {
    if (st.hairMode==0 && !st.selectedModularHairKey.empty()) return "pack:"+st.selectedModularHairKey;
    if (st.hairMode!=1 || st.externalHairPlugin.empty() || !st.externalHairLocalFormID) return {};
    std::string key="external:"+st.externalHairPlugin;
    for (char& c:key) if (c>='A' && c<='Z') c=static_cast<char>(c-'A'+'a');
    return key+":"+std::to_string(st.externalHairLocalFormID);
}

inline bool SameHairFitTarget(const ActorCustomizationState& a,const ActorCustomizationState& b) {
    return a.packId==b.packId && HairFitStyleKey(a)==HairFitStyleKey(b);
}

inline fs::path HairFitProfilePath(const fs::path& dir,const ActorCustomizationState& st) {
    if (!IsSafePackId(st.packId)) return {};
    const auto key=HairFitStyleKey(st);
    if (key.empty()) return {};
    uint64_t hash=14695981039346656037ull;
    for (unsigned char c:key) hash=(hash^c)*1099511628211ull;
    char leaf[32]{};
    std::snprintf(leaf,sizeof(leaf),"%016llx.json",static_cast<unsigned long long>(hash));
    return dir/st.packId/leaf;
}

template<class Writer>
inline void WriteHairRootContact(Writer& w, const ActorCustomizationState& state) {
    if (std::all_of(state.hairRootContact.begin(),state.hairRootContact.end(),[](float v){return v==0.f;})) return;
    w.Key("hair_root_contact"); w.StartArray();
    for (float v:state.hairRootContact) w.Double(v);
    w.EndArray();
}
inline bool ReadHairRootContact(const rapidjson::Value& d,ActorCustomizationState& state) {
    state.hairRootContact.fill(0.f);
    if (!d.HasMember("hair_root_contact")) return true;
    const auto& a=d["hair_root_contact"];
    if (!a.IsArray() || a.Size()!=state.hairRootContact.size()) return false;
    auto result=state.hairRootContact;
    for (unsigned i=0;i<a.Size();++i) {
        if (!a[i].IsNumber() || !(std::abs(a[i].GetDouble())<=1.f)) return false;
        result[i]=float(a[i].GetDouble());
    }
    state.hairRootContact=result;
    return true;
}

struct HairFitParameter {
    const char* key;
    float ActorCustomizationState::*member;
    float low,high;
};
inline constexpr HairFitParameter kFitParameters[]={
    {"hair_fit_scale",&ActorCustomizationState::hairFitScale,.70f,1.35f},
    {"hair_fit_scale_x",&ActorCustomizationState::hairFitScaleX,.70f,1.35f},
    {"hair_fit_scale_y",&ActorCustomizationState::hairFitScaleY,.70f,1.35f},
    {"hair_fit_scale_z",&ActorCustomizationState::hairFitScaleZ,.70f,1.35f},
    {"hair_fit_offset_x",&ActorCustomizationState::hairFitOffsetX,-5,5},
    {"hair_fit_offset_y",&ActorCustomizationState::hairFitOffsetY,-6,6},
    {"hair_fit_offset_z",&ActorCustomizationState::hairFitOffsetZ,-6,6},
    {"hair_fit_pitch_deg",&ActorCustomizationState::hairFitPitchDeg,-25,25},
    {"hair_skull_push_out",&ActorCustomizationState::hairSkullPushOut,0,2.5f},
    {"hair_fit_yaw_deg",&ActorCustomizationState::hairFitYawDeg,-45,45},
    {"hair_fit_roll_deg",&ActorCustomizationState::hairFitRollDeg,-30,30}
};

inline bool SaveHairFitProfile(const fs::path& dir,const ActorCustomizationState& st) {
    const auto dest=HairFitProfilePath(dir,st);
    if (dest.empty()) return false;
    rapidjson::StringBuffer buf;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> w(buf);
    w.StartObject();
    w.Key("schema");w.String("metahead-hair-fit/2");
    w.Key("pack");w.String(st.packId.c_str());
    w.Key("style");w.String(HairFitStyleKey(st).c_str());
    WriteHairRootContact(w,st);
    for (const auto& field:kFitParameters) {
        float value=st.*field.member;
        if (!std::isfinite(value) || value<field.low || value>field.high) return false;
        w.Key(field.key);w.Double(value);
    }
    w.EndObject();
    std::error_code ec;
    fs::create_directories(dest.parent_path(),ec);
    if (ec) return false;
    static std::atomic<uint64_t> serial{};
    auto tmp=dest;
    tmp+=L"."+std::to_wstring(GetCurrentProcessId())+L"."+std::to_wstring(++serial)+L".tmp";
    {
        std::ofstream out(tmp,std::ios::binary|std::ios::trunc);
        if (!out) return false;
        out.write(buf.GetString(),buf.GetSize());
        out.close();
        if (!out) {fs::remove(tmp,ec);return false;}
    }
    if (MoveFileExW(tmp.c_str(),dest.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return true;
    fs::remove(tmp,ec);
    return false;
}

inline bool LoadHairFitProfile(const fs::path& dir,ActorCustomizationState& st,bool legacy=false) {
    auto path=HairFitProfilePath(dir,st);
    if (path.empty() || (legacy && st.hairMode!=1)) return false;
    if (legacy) path=dir/MakeExternalHairFitPresetFilename(st.externalHairPlugin,st.externalHairLocalFormID,st.externalHairEditorID);
    std::ifstream in(path,std::ios::binary|std::ios::ate);
    if (!in) return false;
    const auto n=in.tellg();
    if (n<=0 || n>65536) return false;
    in.seekg(0);
    std::string bytes(static_cast<size_t>(n),'\0');
    if (!in.read(bytes.data(),n)) return false;
    rapidjson::Document d;d.Parse<rapidjson::kParseIterativeFlag>(bytes.data(),bytes.size());
    if (d.HasParseError() || !d.IsObject()) return false;
    auto matches=[&](const char* key,std::string_view value) {
        return d.HasMember(key) && d[key].IsString() &&
               std::string_view(d[key].GetString(),d[key].GetStringLength())==value;
    };
    if (legacy) {
        if (!matches("schema","metahead-hair-fit/1") || !d.HasMember("plugin") || !d["plugin"].IsString() ||
            !d.HasMember("local_form_id") || !d["local_form_id"].IsUint()) return false;
        auto identity=st;
        identity.externalHairPlugin.assign(d["plugin"].GetString(),d["plugin"].GetStringLength());
        identity.externalHairLocalFormID=d["local_form_id"].GetUint();
        if (!SameHairFitTarget(st,identity)) return false;
    } else if (!matches("schema","metahead-hair-fit/2") || !matches("pack",st.packId) || !matches("style",HairFitStyleKey(st))) return false;
    auto candidate=st;
    candidate.ResetHairFit();
    if (!ReadHairRootContact(d,candidate)) return false;
    for (const auto& field:kFitParameters) {
        if (legacy && (field.member==&ActorCustomizationState::hairFitYawDeg || field.member==&ActorCustomizationState::hairFitRollDeg)) continue;
        if (!d.HasMember(field.key) || !d[field.key].IsNumber()) return false;
        const double value=d[field.key].GetDouble();
        if (!std::isfinite(value)) return false;
        candidate.*field.member=static_cast<float>(std::clamp(value,double(field.low),double(field.high)));
    }
    st=std::move(candidate);
    return true;
}

// ============================================================================
// Leaf Micro-SpinLock & Zero-Deadlock Main <-> Render Studio UI Bridge
// ============================================================================
class MicroSpinLock {
public:
    void lock() noexcept {
        while (flag_.test_and_set(std::memory_order_acquire)) {
            while (flag_.test(std::memory_order_relaxed)) {
                _mm_pause();
            }
        }
    }
    void unlock() noexcept {
        flag_.clear(std::memory_order_release);
    }
private:
    std::atomic_flag flag_ = ATOMIC_FLAG_INIT;
};

struct MicroSpinLockGuard {
    MicroSpinLock& lk;
    explicit MicroSpinLockGuard(MicroSpinLock& l) noexcept : lk(l) { lk.lock(); }
    ~MicroSpinLockGuard() noexcept { lk.unlock(); }
    MicroSpinLockGuard(const MicroSpinLockGuard&) = delete;
    MicroSpinLockGuard& operator=(const MicroSpinLockGuard&) = delete;
};

struct StudioHotkeyBinding {
    std::uint32_t dik = 0x3Cu; // DIK_F2
    std::uint32_t vk  = 0x71u; // VK_F2
    bool          shift = false;
    bool          ctrl  = false;
    bool          alt   = false;

    bool operator==(const StudioHotkeyBinding& o) const noexcept {
        return dik == o.dik && vk == o.vk &&
               shift == o.shift && ctrl == o.ctrl && alt == o.alt;
    }
    bool operator!=(const StudioHotkeyBinding& o) const noexcept {
        return !(*this == o);
    }
};

namespace detail_hotkey {
struct HotkeyKeyEntry {
    std::uint32_t dik;
    std::uint32_t vk;
    const char*   name;
};

inline constexpr HotkeyKeyEntry kHotkeyTable[] = {
    { 0x3Bu, 0x70u, "F1" },  { 0x3Cu, 0x71u, "F2" },  { 0x3Du, 0x72u, "F3" },  { 0x3Eu, 0x73u, "F4" },
    { 0x3Fu, 0x74u, "F5" },  { 0x40u, 0x75u, "F6" },  { 0x41u, 0x76u, "F7" },  { 0x42u, 0x77u, "F8" },
    { 0x43u, 0x78u, "F9" },  { 0x44u, 0x79u, "F10" }, { 0x57u, 0x7Au, "F11" }, { 0x58u, 0x7Bu, "F12" },

    { 0x02u, '1', "1" }, { 0x03u, '2', "2" }, { 0x04u, '3', "3" }, { 0x05u, '4', "4" }, { 0x06u, '5', "5" },
    { 0x07u, '6', "6" }, { 0x08u, '7', "7" }, { 0x09u, '8', "8" }, { 0x0Au, '9', "9" }, { 0x0Bu, '0', "0" },

    { 0x10u, 'Q', "Q" }, { 0x11u, 'W', "W" }, { 0x12u, 'E', "E" }, { 0x13u, 'R', "R" }, { 0x14u, 'T', "T" },
    { 0x15u, 'Y', "Y" }, { 0x16u, 'U', "U" }, { 0x17u, 'I', "I" }, { 0x18u, 'O', "O" }, { 0x19u, 'P', "P" },
    { 0x1Eu, 'A', "A" }, { 0x1Fu, 'S', "S" }, { 0x20u, 'D', "D" }, { 0x21u, 'F', "F" }, { 0x22u, 'G', "G" },
    { 0x23u, 'H', "H" }, { 0x24u, 'J', "J" }, { 0x25u, 'K', "K" }, { 0x26u, 'L', "L" },
    { 0x2Cu, 'Z', "Z" }, { 0x2Du, 'X', "X" }, { 0x2Eu, 'C', "C" }, { 0x2Fu, 'V', "V" }, { 0x30u, 'B', "B" },
    { 0x31u, 'N', "N" }, { 0x32u, 'M', "M" },

    { 0x29u, 0xC0u, "`" },  { 0x0Cu, 0xBDu, "-" }, { 0x0Du, 0xBBu, "=" },
    { 0x1Au, 0xDBu, "[" },  { 0x1Bu, 0xDDu, "]" }, { 0x2Bu, 0xDCu, "\\" },
    { 0x27u, 0xBAu, ";" },  { 0x28u, 0xDEu, "'" }, { 0x33u, 0xBCu, "," },
    { 0x34u, 0xBEu, "." },  { 0x35u, 0xBFu, "/" },

    { 0x39u, 0x20u, "Space" },   { 0x0Fu, 0x09u, "Tab" },     { 0x1Cu, 0x0Du, "Enter" },
    { 0x0Eu, 0x08u, "Back" },    { 0x3Au, 0x14u, "CapsLock" },{ 0x46u, 0x91u, "ScrollLock" },
    { 0xC5u, 0x13u, "Pause" },   { 0x45u, 0x90u, "NumLock" },
    { 0xD2u, 0x2Du, "Insert" },  { 0xD3u, 0x2Eu, "Delete" },
    { 0xC7u, 0x24u, "Home" },    { 0xCFu, 0x23u, "End" },
    { 0xC9u, 0x21u, "PageUp" },  { 0xD1u, 0x22u, "PageDown" },
    { 0xC8u, 0x26u, "Up" },      { 0xD0u, 0x28u, "Down" },
    { 0xCBu, 0x25u, "Left" },    { 0xCDu, 0x27u, "Right" },

    { 0x52u, 0x60u, "Num0" }, { 0x4Fu, 0x61u, "Num1" }, { 0x50u, 0x62u, "Num2" },
    { 0x51u, 0x63u, "Num3" }, { 0x4Bu, 0x64u, "Num4" }, { 0x4Cu, 0x65u, "Num5" },
    { 0x4Du, 0x66u, "Num6" }, { 0x47u, 0x67u, "Num7" }, { 0x48u, 0x68u, "Num8" },
    { 0x49u, 0x69u, "Num9" }, { 0x37u, 0x6Au, "Num*" }, { 0x4Eu, 0x6Bu, "Num+" },
    { 0x4Au, 0x6Du, "Num-" }, { 0x53u, 0x6Eu, "Num." }, { 0xB5u, 0x6Fu, "Num/" }
};
} // namespace detail_hotkey

[[nodiscard]] inline std::uint32_t MapDikToVk(std::uint32_t dik) noexcept {
    for (const auto& e : detail_hotkey::kHotkeyTable) {
        if (e.dik == dik) return e.vk;
    }
    return 0u;
}

[[nodiscard]] inline std::uint32_t MapVkToDik(std::uint32_t vk) noexcept {
    for (const auto& e : detail_hotkey::kHotkeyTable) {
        if (e.vk == vk) return e.dik;
    }
    return 0u;
}

[[nodiscard]] inline bool IsBindableStudioKey(std::uint32_t dik, std::uint32_t vk) noexcept {
    if (dik == 0u || dik == 0x01u || vk == 0u || vk == 0x1Bu) return false;
    return MapDikToVk(dik) != 0u || MapVkToDik(vk) != 0u;
}

[[nodiscard]] inline bool IsAllowedStudioHotkey(const StudioHotkeyBinding& key) noexcept {
    const bool saveKey=key.dik==0x3Fu || key.dik==0x43u || key.vk==0x74u || key.vk==0x78u;
    return IsBindableStudioKey(key.dik,key.vk) && (!saveKey || key.ctrl || key.alt || key.shift);
}

[[nodiscard]] inline std::string FormatStudioHotkeyLabel(const StudioHotkeyBinding& hk) {
    std::string out;
    if (hk.ctrl)  out += "Ctrl+";
    if (hk.alt)   out += "Alt+";
    if (hk.shift) out += "Shift+";

    const char* keyName = nullptr;
    for (const auto& e : detail_hotkey::kHotkeyTable) {
        if (e.dik == hk.dik) {
            keyName = e.name;
            break;
        }
    }
    if (!keyName && hk.vk != 0u) {
        for (const auto& e : detail_hotkey::kHotkeyTable) {
            if (e.vk == hk.vk) {
                keyName = e.name;
                break;
            }
        }
    }
    if (keyName) {
        out += keyName;
    } else if (hk.dik != 0u) {
        char buf[24]{};
        std::snprintf(buf, sizeof(buf), "Key0x%02X", hk.dik);
        out += buf;
    } else {
        out += "F2";
    }
    return out;
}

#ifdef IMGUI_VERSION
[[nodiscard]] inline bool MapImGuiKeyToDikAndVk(
    ImGuiKey key,
    std::uint32_t& outDik,
    std::uint32_t& outVk) noexcept
{
    outDik = 0u;
    outVk = 0u;
    const int k = static_cast<int>(key);
    std::uint32_t vk = 0u;
    if (k >= static_cast<int>(ImGuiKey_F1) && k <= static_cast<int>(ImGuiKey_F12)) {
        vk = 0x70u + static_cast<std::uint32_t>(k - static_cast<int>(ImGuiKey_F1));
    } else if (k >= static_cast<int>(ImGuiKey_A) && k <= static_cast<int>(ImGuiKey_Z)) {
        vk = static_cast<std::uint32_t>('A' + (k - static_cast<int>(ImGuiKey_A)));
    } else if (k >= static_cast<int>(ImGuiKey_0) && k <= static_cast<int>(ImGuiKey_9)) {
        vk = static_cast<std::uint32_t>('0' + (k - static_cast<int>(ImGuiKey_0)));
    } else if (k >= static_cast<int>(ImGuiKey_Keypad0) && k <= static_cast<int>(ImGuiKey_Keypad9)) {
        vk = 0x60u + static_cast<std::uint32_t>(k - static_cast<int>(ImGuiKey_Keypad0));
    } else {
        switch (key) {
            case ImGuiKey_Tab:            vk = 0x09u; break;
            case ImGuiKey_LeftArrow:      vk = 0x25u; break;
            case ImGuiKey_RightArrow:     vk = 0x27u; break;
            case ImGuiKey_UpArrow:        vk = 0x26u; break;
            case ImGuiKey_DownArrow:      vk = 0x28u; break;
            case ImGuiKey_PageUp:         vk = 0x21u; break;
            case ImGuiKey_PageDown:       vk = 0x22u; break;
            case ImGuiKey_Home:           vk = 0x24u; break;
            case ImGuiKey_End:            vk = 0x23u; break;
            case ImGuiKey_Insert:         vk = 0x2Du; break;
            case ImGuiKey_Delete:         vk = 0x2Eu; break;
            case ImGuiKey_Backspace:      vk = 0x08u; break;
            case ImGuiKey_Space:          vk = 0x20u; break;
            case ImGuiKey_Enter:          vk = 0x0Du; break;
            case ImGuiKey_KeypadEnter:    vk = 0x0Du; break;
            case ImGuiKey_Apostrophe:     vk = 0xDEu; break;
            case ImGuiKey_Comma:          vk = 0xBCu; break;
            case ImGuiKey_Minus:          vk = 0xBDu; break;
            case ImGuiKey_Period:         vk = 0xBEu; break;
            case ImGuiKey_Slash:          vk = 0xBFu; break;
            case ImGuiKey_Semicolon:      vk = 0xBAu; break;
            case ImGuiKey_Equal:          vk = 0xBBu; break;
            case ImGuiKey_LeftBracket:    vk = 0xDBu; break;
            case ImGuiKey_Backslash:      vk = 0xDCu; break;
            case ImGuiKey_RightBracket:   vk = 0xDDu; break;
            case ImGuiKey_GraveAccent:    vk = 0xC0u; break;
            case ImGuiKey_CapsLock:       vk = 0x14u; break;
            case ImGuiKey_ScrollLock:     vk = 0x91u; break;
            case ImGuiKey_NumLock:        vk = 0x90u; break;
            case ImGuiKey_Pause:          vk = 0x13u; break;
            case ImGuiKey_KeypadDecimal:  vk = 0x6Eu; break;
            case ImGuiKey_KeypadDivide:   vk = 0x6Fu; break;
            case ImGuiKey_KeypadMultiply: vk = 0x6Au; break;
            case ImGuiKey_KeypadSubtract: vk = 0x6Du; break;
            case ImGuiKey_KeypadAdd:      vk = 0x6Bu; break;
            default: return false;
        }
    }
    const std::uint32_t dik = MapVkToDik(vk);
    if (dik == 0u) return false;
    outDik = dik;
    outVk = vk;
    return true;
}
#endif

inline bool ReadStudioSettingsFile(const fs::path&, StudioHotkeyBinding&, std::string*, StudioHotkeyBinding*);

inline bool SaveUserStudioSettings(const fs::path& iniPath, const StudioHotkeyBinding& hk, const char* preset = "", StudioHotkeyBinding diagnostic = {0,0}) {
    if (iniPath.empty() || !IsAllowedStudioHotkey(hk) ||
        (diagnostic.dik && (!IsAllowedStudioHotkey(diagnostic) || diagnostic==hk))) return false;
    std::error_code ec;
    if (!iniPath.parent_path().empty()) {
        fs::create_directories(iniPath.parent_path(), ec);
        if (ec) return false;
    }
    static std::atomic<std::uint64_t> serial{};
    auto tmpPath=iniPath;
    tmpPath+=L"."+std::to_wstring(GetCurrentProcessId())+L"."+std::to_wstring(++serial)+L".tmp";
    auto bakPath=iniPath;
    bakPath+=L".bak";
    {
        std::ofstream ofs(tmpPath, std::ios::trunc | std::ios::binary);
        if (!ofs) return false;
        char buf[384]{};
        const int n = std::snprintf(
            buf, sizeof(buf),
            "[Studio]\nStudioInstallPreset=%s\n"
            "StudioHotkeyDIK=0x%02X\n"
            "StudioHotkeyVK=0x%02X\n"
            "StudioHotkeyCtrl=%d\n"
            "StudioHotkeyAlt=%d\n"
            "StudioHotkeyShift=%d\nDiagnosticKey=%u\n",
            preset, hk.dik, hk.vk, hk.ctrl ? 1 : 0, hk.alt ? 1 : 0, hk.shift ? 1 : 0,
            diagnostic.dik | (unsigned(diagnostic.shift)<<8) | (unsigned(diagnostic.ctrl)<<9) | (unsigned(diagnostic.alt)<<10));
        if (n > 0 && static_cast<std::size_t>(n) < sizeof(buf)) ofs.write(buf, n);
        else ofs.setstate(std::ios::failbit);
        ofs.close();
        if (!ofs) { fs::remove(tmpPath,ec); return false; }
    }
    StudioHotkeyBinding previous, visible, visibleDiagnostic;
    std::string visiblePreset;
    // Keep a recovered backup when replacing a damaged primary. Some virtual
    // filesystems implement rename/replace but cannot do a three-path ReplaceFile.
    const bool replaced=ReadStudioSettingsFile(iniPath,previous,nullptr,nullptr) &&
        ReplaceFileW(iniPath.c_str(),tmpPath.c_str(),bakPath.c_str(),REPLACEFILE_IGNORE_MERGE_ERRORS,nullptr,nullptr);
    if (!replaced && !MoveFileExW(tmpPath.c_str(),iniPath.c_str(),MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::remove(tmpPath,ec);
        return false;
    }
    return ReadStudioSettingsFile(iniPath,visible,&visiblePreset,&visibleDiagnostic) &&
        visible==hk && visibleDiagnostic==diagnostic && visiblePreset==preset;
}

inline bool ReadStudioSettingsFile(const fs::path& p, StudioHotkeyBinding& out, std::string* savedPreset, StudioHotkeyBinding* diagnostic) {
    std::ifstream ifs(p);
    if (!ifs) return false;
    StudioHotkeyBinding parsed{};
    parsed.dik = 0u;
    parsed.vk  = 0u;
    bool sawKey = false;
    StudioHotkeyBinding diag{0,0};
    std::string preset;
    std::string line;
    auto trim = [](std::string& s) {
        while (!s.empty() && (s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
        std::size_t p0 = 0;
        while (p0 < s.size() && (s[p0] == ' ' || s[p0] == '\t')) ++p0;
        if (p0 > 0) s.erase(0, p0);
    };
    auto parseBool = [](const std::string& v) -> bool {
        return v == "1" || v == "true" || v == "TRUE" || v == "True";
    };
    ifs.seekg(0,std::ios::end);
    if (ifs.tellg()>4096) return false;
    ifs.seekg(0);
    while (std::getline(ifs, line)) {
        trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        trim(k);
        trim(v);
        try {
            if (k == "DiagnosticKey") {
                const auto bits=std::stoul(v,nullptr,0);
                if (bits<=2047) {
                    auto scan=std::uint32_t(bits & 255);
                    StudioHotkeyBinding key{scan,MapDikToVk(scan),bool(bits&256),bool(bits&512),bool(bits&1024)};
                    if (IsAllowedStudioHotkey(key)) diag=key;
                }
            } else if (k == "StudioInstallPreset") preset = v;
            else if (k == "StudioHotkeyDIK") {
                parsed.dik = static_cast<std::uint32_t>(std::stoul(v, nullptr, 0));
                sawKey = true;
            } else if (k == "StudioHotkeyVK") {
                parsed.vk = static_cast<std::uint32_t>(std::stoul(v, nullptr, 0));
                sawKey = true;
            } else if (k == "StudioHotkeyCtrl") {
                parsed.ctrl = parseBool(v);
            } else if (k == "StudioHotkeyAlt") {
                parsed.alt = parseBool(v);
            } else if (k == "StudioHotkeyShift") {
                parsed.shift = parseBool(v);
            }
        } catch (...) {
            return false;
        }
    }
    if (!sawKey) return false;
    if (parsed.vk == 0u && parsed.dik != 0u) parsed.vk = MapDikToVk(parsed.dik);
    if (parsed.dik == 0u && parsed.vk != 0u) parsed.dik = MapVkToDik(parsed.vk);
    if (!IsAllowedStudioHotkey(parsed)) return false;
    out = parsed;
    if (savedPreset) *savedPreset = std::move(preset);
    if (diagnostic) *diagnostic=diag==parsed ? StudioHotkeyBinding{0,0} : diag;
    return true;
}

inline bool LoadUserStudioSettings(const fs::path& iniPath, StudioHotkeyBinding& ioHotkey, std::string* savedPreset = nullptr, StudioHotkeyBinding* diagnostic=nullptr) {
    if (iniPath.empty()) return false;
    if (ReadStudioSettingsFile(iniPath,ioHotkey,savedPreset,diagnostic)) return true;
    auto bakPath=iniPath;
    bakPath+=L".bak";
    return ReadStudioSettingsFile(bakPath,ioHotkey,savedPreset,diagnostic);
}

// Keep a working mod-manager profile's existing settings. If it cannot publish
// a change, the per-user copy becomes authoritative for later launches.
struct StudioSettingsPaths {
    fs::path profile, user;

    bool Load(StudioHotkeyBinding& open, std::string& preset, StudioHotkeyBinding& diag) const {
        return LoadUserStudioSettings(user,open,&preset,&diag) || LoadUserStudioSettings(profile,open,&preset,&diag);
    }
    bool Save(const StudioHotkeyBinding& open,const char* preset,const StudioHotkeyBinding& diag) const {
        StudioHotkeyBinding prior;
        if (!LoadUserStudioSettings(user,prior) && SaveUserStudioSettings(profile,open,preset,diag)) return true;
        return !user.empty() && SaveUserStudioSettings(user,open,preset,diag);
    }
};

inline fs::path StudioUserSettingsFile(const fs::path& userRoot,const fs::path& gameDir) {
    if (userRoot.empty() || !gameDir.is_absolute()) return {};
    // FNV-1a on a normalized Windows path, stable across processes and locales.
    auto key=gameDir.lexically_normal().native();
    if (key.empty()) return {};
    std::wstring folded(key.size(),L' ');
    const int count=LCMapStringEx(LOCALE_NAME_INVARIANT,LCMAP_LOWERCASE,key.data(),static_cast<int>(key.size()),
                                  folded.data(),static_cast<int>(folded.size()),nullptr,nullptr,0);
    std::uint64_t id=14695981039346656037ull;
    for (wchar_t ch : count>0 ? folded : key) { id^=static_cast<std::uint16_t>(ch); id*=1099511628211ull; }
    wchar_t slot[17]{};
    std::swprintf(slot,std::size(slot),L"%016llx",static_cast<unsigned long long>(id));
    return userRoot / L"MetaHead Studio" / L"Settings" / slot / L"StudioSettings.ini";
}

struct StudioActorSummary {
    std::uint32_t formID = 0;
    std::uint32_t runtimeHandle = 0;
    std::string   displayName;
    std::string   badgeLabel;
    std::string   genderCode = "female";
    std::string   genderLabel = "女性";
    std::string   raceName = "诺德人";
    std::string   activePackId;
    bool          isPlayer = false;
    bool          isFrontSelected = false;
    bool          hasMetaHead = false;
    bool          isLiveGrafted = false;
    bool          canEquipMetaHead = false;
    bool          canEditOriginalParts = false;
    bool          isBeastRace = false;
};

template<class Actor>
bool StudioTargetAvailable(Actor* actor) {
    return actor && !actor->IsDeleted() && !actor->IsDisabled() && !actor->IsDead() && actor->Get3D(false);
}

struct StudioPackCardView {
    bool hasNeckMusclePsd=false;
    bool hasEarAperture=false;
    bool hasBuiltinMarkings=false;
    bool hasMakeupStyles=false;
    bool hasFaceContour=false;
    bool hasBrowPowder=false;
    PackRegistryEntry         meta{};
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> thumbSrv;
    bool                      hasUserPortraitOverride = false;
};

struct StudioLightConfig {
    static constexpr int kPresetCount = 6;
    static constexpr int kPresetOff   = 5;

    bool  enabled = false;
    bool keepInGame = false;
    int   presetIndex = kPresetOff;
    static constexpr float kComfortKey = 0.60f, kComfortFill = 0.45f, kComfortRim = 0.55f;
    float intensity = kComfortKey;
    float fillIntensity = kComfortFill;
    float rimIntensity = kComfortRim;
    float radius = 240.0f;
    float keyAzimuthDeg = 38.0f;
    float keyElevation = 16.0f;
    float colorRGB[3]     = { 1.00f, 0.97f, 0.93f };
    float fillColorRGB[3] = { 0.92f, 0.95f, 1.00f };
    float rimColorRGB[3]  = { 1.00f, 1.00f, 1.00f };

    bool EmitsLight() const noexcept {
        auto emits=[](float gain,const float (&color)[3]) {
            return gain>0 && (color[0]>0 || color[1]>0 || color[2]>0);
        };
        return enabled && (emits(intensity,colorRGB) || emits(fillIntensity,fillColorRGB) || emits(rimIntensity,rimColorRGB));
    }

    void ApplyPreset(int idx) noexcept {
        presetIndex = std::clamp(idx, 0, kPresetOff);
        auto set3 = [](float d[3], float r, float g, float b) noexcept { d[0] = r; d[1] = g; d[2] = b; };
        enabled = true;
        if (presetIndex!=kPresetOff) radius = 240.0f;
        switch (presetIndex) {
            case 0:
                intensity = kComfortKey; fillIntensity = kComfortFill; rimIntensity = kComfortRim; keyAzimuthDeg = 38.0f; keyElevation = 16.0f;
                set3(colorRGB, 1.00f, 0.97f, 0.93f); set3(fillColorRGB, 0.92f, 0.95f, 1.00f); set3(rimColorRGB, 1.00f, 1.00f, 1.00f);
                break;
            case 1:
                intensity = 1.35f; fillIntensity = 0.35f; rimIntensity = 0.90f; keyAzimuthDeg = 34.0f; keyElevation = 18.0f;
                set3(colorRGB, 1.00f, 0.76f, 0.52f); set3(fillColorRGB, 0.52f, 0.66f, 1.00f); set3(rimColorRGB, 1.00f, 0.84f, 0.66f);
                break;
            case 2:
                intensity = 1.10f; fillIntensity = 0.22f; rimIntensity = 1.30f; keyAzimuthDeg = 46.0f; keyElevation = 12.0f;
                set3(colorRGB, 0.68f, 0.80f, 1.00f); set3(fillColorRGB, 0.36f, 0.40f, 0.62f); set3(rimColorRGB, 1.00f, 0.66f, 0.38f);
                break;
            case 3:
                intensity = 1.60f; fillIntensity = 0.06f; rimIntensity = 0.55f; keyAzimuthDeg = 72.0f; keyElevation = 22.0f;
                set3(colorRGB, 1.00f, 0.92f, 0.82f); set3(fillColorRGB, 0.60f, 0.65f, 0.75f); set3(rimColorRGB, 0.85f, 0.90f, 1.00f);
                break;
            case 4:
                intensity = 0.95f; fillIntensity = 0.90f; rimIntensity = 0.30f; keyAzimuthDeg = 20.0f; keyElevation = 8.0f; radius = 260.0f;
                set3(colorRGB, 1.00f, 1.00f, 1.00f); set3(fillColorRGB, 1.00f, 1.00f, 1.00f); set3(rimColorRGB, 1.00f, 1.00f, 1.00f);
                break;
            default:
                enabled = false;
                keepInGame = false;
                break;
        }
    }

    void ResumeLighting() noexcept {
        enabled=true;
        presetIndex=-1;
        for (int i=0;i<kPresetOff;++i) {
            StudioLightConfig preset;
            preset.ApplyPreset(i);
            if (intensity==preset.intensity && fillIntensity==preset.fillIntensity && rimIntensity==preset.rimIntensity &&
                radius==preset.radius && keyAzimuthDeg==preset.keyAzimuthDeg && keyElevation==preset.keyElevation &&
                std::equal(colorRGB,colorRGB+3,preset.colorRGB) && std::equal(fillColorRGB,fillColorRGB+3,preset.fillColorRGB) &&
                std::equal(rimColorRGB,rimColorRGB+3,preset.rimColorRGB)) {
                presetIndex=i;
                break;
            }
        }
    }
};

// Fixed little-endian LGT1 co-save record. Keep reference lighting out of
// portable head presets and the appearance undo stack.
struct SavedPortraitLight {
    std::uint32_t actor, keep;
    std::int32_t preset;
    std::array<float,15> v;
    static SavedPortraitLight Pack(std::uint32_t actor,const StudioLightConfig& c) {
        return {actor,c.enabled && c.keepInGame ? 1u:0u,c.enabled ? c.presetIndex : c.kPresetOff,{c.intensity,c.fillIntensity,c.rimIntensity,c.radius,
            c.keyAzimuthDeg,c.keyElevation,c.colorRGB[0],c.colorRGB[1],c.colorRGB[2],
            c.fillColorRGB[0],c.fillColorRGB[1],c.fillColorRGB[2],c.rimColorRGB[0],c.rimColorRGB[1],c.rimColorRGB[2]}};
    }
    bool Read(StudioLightConfig& out) const {
        if (!actor || keep>1 || preset < -1 || preset>StudioLightConfig::kPresetOff ||
            (preset==StudioLightConfig::kPresetOff && keep)) return false;
        constexpr float lo[]={0,0,0,1,-180,-85,0,0,0,0,0,0,0,0,0};
        constexpr float hi[]={4,4,4,1000,180,85,1,1,1,1,1,1,1,1,1};
        for (size_t i=0;i<v.size();++i) if (!std::isfinite(v[i]) || v[i]<lo[i] || v[i]>hi[i]) return false;
        out.enabled=preset!=StudioLightConfig::kPresetOff; out.keepInGame=keep!=0; out.presetIndex=preset;
        out.intensity=v[0]; out.fillIntensity=v[1]; out.rimIntensity=v[2]; out.radius=v[3];
        out.keyAzimuthDeg=v[4]; out.keyElevation=v[5];
        std::copy_n(v.begin()+6,3,out.colorRGB); std::copy_n(v.begin()+9,3,out.fillColorRGB);
        std::copy_n(v.begin()+12,3,out.rimColorRGB);
        return true;
    }
};
static_assert(sizeof(SavedPortraitLight)==72 && std::is_trivially_copyable_v<SavedPortraitLight>);

// Camera coordinates: x points to camera right, y toward the lens, z upward.
struct PortraitLamp {
    std::array<float,3> offset, radiance;
    float radius;
};
inline std::array<PortraitLamp,3> EvaluatePortraitLights(const StudioLightConfig& cfg) {
    auto place=[](float azimuth,float elevation,float distance,float radius,const float* color,float gain) {
        constexpr float rad=0.01745329252f;
        const float flat=distance*std::cos(elevation*rad);
        return PortraitLamp{{flat*std::sin(azimuth*rad),flat*std::cos(azimuth*rad),distance*std::sin(elevation*rad)},
                            {gain*color[0],gain*color[1],gain*color[2]},radius};
    };
    const float az=std::clamp(cfg.keyAzimuthDeg,-180.0f,180.0f);
    const float el=std::clamp(cfg.keyElevation,-85.0f,85.0f);
    return {place(az,el,68,cfg.radius,cfg.colorRGB,cfg.intensity),
            place(-az-14,-4,74,cfg.radius*0.92f,cfg.fillColorRGB,cfg.fillIntensity),
            place(az+180,23,67,185,cfg.rimColorRGB,cfg.rimIntensity)};
}

struct StudioTelemetryView {
    float         lastHorizonRollInDeg = 0.0f;
    float         lastHorizonRollOutDeg = 0.0f;
    float         lastNeckSharedYawDeg = 0.0f;
    float         lastUprightWeight = 1.0f;
    double        lastGpuSubmitMs = 0.0;
    double        lastCpuGeomUs = 0.0;
    double        lastStudioFrameMs = 0.0;   // main-thread cost of the last Studio frame (stall diagnostics)
    double        maxStudioFrameMs = 0.0;    // worst Studio frame since the plugin loaded
    std::string   lastBodyMeshName = "Body";
    bool          lastBodyIsMSN = true;
    bool          lastHelmetOccluded = false;
    bool          fsmpActive = false;
    std::uint32_t anticlipClampTotal = 0;
    bool          diagRecordingActive = false;
    std::string   lastDiagPath;
};

struct StudioStaticCatalog {
    std::vector<ModularGroomEntry>        modularHairs;
    std::vector<ModularGroomEntry>        modularEyebrows;
    std::vector<ModularGroomEntry>        modularEyelashes;
    std::vector<ModularGroomEntry>        modularBeards;
    std::vector<ExternalGroomOption>      externalHairs;
    std::vector<ExternalGroomOption>      externalEyebrows;
    std::vector<ExternalGroomOption>      externalBeards;
    std::vector<CustomMakeupCatalogEntry> customMakeupCatalog;
    std::vector<std::string>              rejectedPackWarnings;
};

enum class HairFitCommand { none, measure, save, importLegacy, load };
struct HairFitRequest {
    HairFitCommand command=HairFitCommand::none;
    uint32_t actor=0;
    uint64_t session=0, headSerial=0;
    std::string pack,style;
    bool Matches(uint32_t fid,uint64_t currentSession,uint64_t currentSerial,const ActorCustomizationState& st) const {
        return command!=HairFitCommand::none && actor==fid && session==currentSession && headSerial==currentSerial &&
               (st.metaHeadEnabled || (st.originalPartMask&ActorCustomizationState::originalHair)) &&
               pack==st.packId && !style.empty() && style==HairFitStyleKey(st);
    }
};
// Expensive roster and actor snapshots are independent of cursor drawing and camera motion.
struct StudioSnapshotCadence {
    struct Revision {
        uint64_t session, state, catalog, headReply, fitReply, portrait, light, stateEdit{};
        uint32_t actor, expression;
        int camera;
        bool turnsHead;
        bool poseLocked{};
        bool operator==(const Revision&) const = default;
    };
    bool due(uint64_t nowMs, const Revision& current, bool force) {
        if (!force && previous == current && nowMs - publishedMs < 100) return false;
        previous = current;
        publishedMs = nowMs;
        return true;
    }
private:
    std::optional<Revision> previous;
    uint64_t publishedMs = 0;
};

struct StudioUiSnapshot {
    uint64_t fitNoticeSerial=0;
    uint32_t fitNoticeActor=0;
    HairFitCommand fitNotice=HairFitCommand::none;
    bool fitSucceeded=false, legacyFitAvailable=false;
    std::vector<std::pair<uint64_t,std::string>> extensionActions;
    std::uint64_t                    stateRevision = 0;
    std::uint32_t                    activeFid = 0;
    std::uint32_t                    activeHandle = 0;
    StudioActorSummary               playerActor{};
    StudioActorSummary               frontNpcActor{};
    std::vector<StudioActorSummary>  roster;
    ActorCustomizationState          activeState{};
    uint64_t stateEditRequest=0;
    uint64_t lightRequest=0;
    StudioLightConfig                lightCfg{};
    bool                             awaitingSceneLights=false, sceneLightsUnavailable=false;
    bool                             customMakeupReady=false;
    int                              cameraPreset = 2; // 0=特写 1=头部 2=头肩(default) 3=半身
    bool                             leftDragTurnsHead = true;
    bool                             poseLocked = false;
    bool                             preserveCamera = false;
    std::uint32_t                    studioPreviewExpr = 0;
    float                            studioHeadYawDeg = 0.0f;
    float                            studioHeadPitchDeg = 0.0f;
    StudioTelemetryView              telemetry{};
    std::vector<StudioPackCardView>  packCards;
    std::shared_ptr<const std::vector<StudioPackCardView>> sharedPackCards;
    const std::vector<StudioPackCardView>& Cards() const noexcept {
        return sharedPackCards ? *sharedPackCards : packCards;
    }

    // Optional shared immutable catalog built once per catalog revision (eliminates 750+ struct copies per frame!)
    std::shared_ptr<const StudioStaticCatalog> sharedCatalog;

    // Direct vector fields retained for standalone unit/UI tests that populate `StudioUiSnapshot` inline
    std::vector<ModularGroomEntry>   modularHairs;
    std::vector<ModularGroomEntry>   modularEyebrows;
    std::vector<ModularGroomEntry>   modularEyelashes;
    std::vector<ModularGroomEntry>   modularBeards;
    std::vector<ExternalGroomOption> externalHairs;
    std::vector<ExternalGroomOption> externalEyebrows;
    std::vector<ExternalGroomOption> externalBeards;
    std::vector<CustomMakeupCatalogEntry> customMakeupCatalog;
    std::vector<std::string>         rejectedPackWarnings;

    [[nodiscard]] const std::vector<ModularGroomEntry>& ModularHairs() const noexcept {
        return (sharedCatalog && modularHairs.empty()) ? sharedCatalog->modularHairs : modularHairs;
    }
    [[nodiscard]] const std::vector<ModularGroomEntry>& ModularEyebrows() const noexcept {
        return (sharedCatalog && modularEyebrows.empty()) ? sharedCatalog->modularEyebrows : modularEyebrows;
    }
    [[nodiscard]] const std::vector<ModularGroomEntry>& ModularEyelashes() const noexcept {
        return (sharedCatalog && modularEyelashes.empty()) ? sharedCatalog->modularEyelashes : modularEyelashes;
    }
    [[nodiscard]] const std::vector<ModularGroomEntry>& ModularBeards() const noexcept {
        return (sharedCatalog && modularBeards.empty()) ? sharedCatalog->modularBeards : modularBeards;
    }
    [[nodiscard]] const std::vector<ExternalGroomOption>& ExternalHairs() const noexcept {
        return (sharedCatalog && externalHairs.empty()) ? sharedCatalog->externalHairs : externalHairs;
    }
    [[nodiscard]] const std::vector<ExternalGroomOption>& ExternalEyebrows() const noexcept {
        return (sharedCatalog && externalEyebrows.empty()) ? sharedCatalog->externalEyebrows : externalEyebrows;
    }
    [[nodiscard]] const std::vector<ExternalGroomOption>& ExternalBeards() const noexcept {
        return (sharedCatalog && externalBeards.empty()) ? sharedCatalog->externalBeards : externalBeards;
    }
    [[nodiscard]] const std::vector<CustomMakeupCatalogEntry>& CustomMakeupCatalog() const noexcept {
        return (sharedCatalog && customMakeupCatalog.empty()) ? sharedCatalog->customMakeupCatalog : customMakeupCatalog;
    }
    [[nodiscard]] const std::vector<std::string>& RejectedPackWarnings() const noexcept {
        return (sharedCatalog && rejectedPackWarnings.empty()) ? sharedCatalog->rejectedPackWarnings : rejectedPackWarnings;
    }

    bool                             hasFemaleShowcasePlugin = false;
    bool                             hasMaleShowcasePlugin = false;
    std::uint32_t                    femaleShowcaseRefFid = 0;
    std::uint32_t                    maleShowcaseRefFid = 0;
    StudioHotkeyBinding              studioHotkey{}, diagnosticKey{0,0};
    std::string                      vfsWarningZh;
    std::string                      vfsWarningEn;
    std::uint64_t portraitSerial=0;
    bool portraitUpdated=false;
    std::uint64_t                    headActionSerial=0;
    std::uint64_t                    headActionRequest=0;
    std::uint64_t                    studioSession=0;
    bool                             activeMaterialPending=false;
    bool                             activeSavedHeadMissing=false;
    std::string                      headActionDetailZh,headActionDetailEn;
    std::uint32_t                    headActionActor=0;
    int                              headActionResult=0;
};

inline auto StudioHeadPartFields(const ActorCustomizationState& s) {
    return std::tie(s.metaHeadEnabled, s.packId, s.originalPartMask, s.hairMode, s.selectedModularHairKey,
            s.externalHairPlugin, s.externalHairLocalFormID, s.externalHairEditorID,
            s.eyebrowMode, s.selectedModularEyebrowKey, s.externalEyebrowPlugin,
            s.externalEyebrowLocalFormID, s.externalEyebrowEditorID, s.eyelashMode,
            s.selectedModularEyelashKey, s.beardMode, s.selectedModularBeardKey,
            s.externalBeardPlugin, s.externalBeardLocalFormID, s.externalBeardEditorID);
}

inline auto CopyStudioHeadParts(const ActorCustomizationState& state) {
    return std::apply([](const auto&... field) { return std::make_tuple(field...); }, StudioHeadPartFields(state));
}

inline bool SameStudioHeadParts(const ActorCustomizationState& a, const ActorCustomizationState& b) {
    return StudioHeadPartFields(a) == StudioHeadPartFields(b);
}

enum class StudioHistoryAction { edit, undo, redo };

struct StudioEditHistory {
    std::vector<ActorCustomizationState> undoStack, redoStack;
    std::optional<ActorCustomizationState> frameUndo;
    std::uint64_t pendingRequest=0;
    StudioHistoryAction pendingAction=StudioHistoryAction::edit;
    ActorCustomizationState priorState{};

    void PushUndo(const ActorCustomizationState& before) {
        if (!frameUndo && !pendingRequest) frameUndo=before;
    }

    void RecordEdit(const ActorCustomizationState& before) {
        redoStack.clear();
        if (!undoStack.empty() && undoStack.back() == before) return;
        if (undoStack.size()>=32) undoStack.erase(undoStack.begin());
        undoStack.push_back(before);
    }

    void CompleteFrame() {
        if (frameUndo && !pendingRequest) RecordEdit(*frameUndo);
        frameUndo.reset();
    }

    void WaitForHead(std::uint64_t request, StudioHistoryAction action, const ActorCustomizationState& before) {
        pendingRequest=request;
        pendingAction=action;
        priorState=before;
        frameUndo.reset();
    }

    bool FinishHead(std::uint64_t request,bool accepted) {
        if (!pendingRequest || request!=pendingRequest) return false;
        if (accepted) {
            if (pendingAction==StudioHistoryAction::undo && !undoStack.empty()) {
                redoStack.push_back(priorState);
                undoStack.pop_back();
            } else if (pendingAction==StudioHistoryAction::redo && !redoStack.empty()) {
                undoStack.push_back(priorState);
                redoStack.pop_back();
            } else if (pendingAction==StudioHistoryAction::edit) {
                RecordEdit(priorState);
            }
        }
        pendingRequest=0;
        return true;
    }
};

struct StudioLightEdit {
    bool hasLightChange=false;
    uint64_t lightRequest=0,lightSession=0;
    std::uint32_t lightActor=0,lightHandle=0;
    StudioLightConfig newLightCfg{};
    bool ReadForReference(std::uint64_t session,std::uint32_t actor,std::uint32_t handle,StudioLightConfig& out) const {
        return hasLightChange && lightSession==session && lightActor==actor && lightHandle==handle &&
               SavedPortraitLight::Pack(actor,newLightCfg).Read(out);
    }
};

struct StudioLightEdits : StudioLightEdit {
    // Normally all drag events coalesce into the last value for one reference.
    // A snapshot may switch owners between a main-thread drain and its next draw.
    std::vector<StudioLightEdit> previousOwners;
    template<class Apply> void ForEachLight(Apply apply) const {
        for (const auto& edit:previousOwners) apply(edit);
        if (hasLightChange) apply(static_cast<const StudioLightEdit&>(*this));
    }
};

struct StudioUiCommandBatch : StudioLightEdits {
    uint64_t actionToken=0, actionSession=0;
    uint32_t actionActor=0;
    bool                    hasStateEdit = false;
    std::uint32_t           stateEditFid = 0;
    ActorCustomizationState editedState{};
    bool                    forceFullRecompose = false;
    std::uint64_t           stateEditHeadSerial = 0;
    std::uint64_t           stateEditSession = 0;
    std::uint64_t           stateEditRequest = 0;

    bool                    hasPackCheckboxCmd = false;
    std::uint32_t           packCheckboxFid = 0;
    std::string             packCheckboxPackId;
    bool                    packCheckboxChecked = false;
    ActorCustomizationState packCheckboxNextState{};
    std::uint64_t           packCheckboxHeadSerial = 0;
    std::uint64_t           packCheckboxRequest = 0;
    std::uint64_t           packCheckboxSession = 0;
    bool                    loadHairFitPreset = false;

    bool                    hasHoldCompareChange = false;
    bool                    holdCompareActive = false;
    std::uint32_t compareActor=0;
    std::uint64_t compareSession=0;

    std::uint32_t           selectTargetFid = 0;
    std::uint32_t           selectTargetHandle = 0, selectFromHandle = 0;
    std::uint64_t           selectSession = 0;

    bool                    summonFemaleShowcase = false;
    bool                    summonMaleShowcase = false;
    bool                    dismissShowcaseNpcs = false;

    int                     cameraPresetCmd = -1;
    float                   orbitDeltaYawRad = 0.0f;
    float                   orbitDeltaPitchRad = 0.0f;
    float                   zoomDeltaUnits = 0.0f;
    float                   panDeltaRight = 0.0f;
    float                   panDeltaUp = 0.0f;

    float                   headDeltaYawRad = 0.0f;
    float                   headDeltaPitchRad = 0.0f;
    bool                    resetHeadPose = false;
    bool                    hasLeftDragModeCmd = false;
    bool                    newLeftDragTurnsHead = true;

    std::uint32_t portraitActor=0;
    std::uint64_t portraitSession=0;
    std::string             capturePortraitPackId;
    std::string             resetPortraitPackId;
    bool                    reloadCustomMakeupCmd = false;
    bool                    openCustomMakeupLibrary = false;
    bool                    exportUvTemplateCmd = false;
    bool                    triggerDiagCaptureCmd = false;
    HairFitRequest hairFitRequest;

    float                   stageCenterXNorm = -1.0f;

    bool                    requestCloseStudio = false;
    bool                    hasHotkeyChange = false, changeDiagnosticKey=false;
    StudioHotkeyBinding diagnosticKey{0,0};
    StudioHotkeyBinding     newHotkey{};

    template<class Actor, class Lookup, class Busy>
    Actor* ResolveTarget(Actor* current, Actor* player, std::uint64_t session, Lookup&& lookup, Busy&& busy) const {
        if (!StudioTargetAvailable(current)) return StudioTargetAvailable(player) ? player : nullptr;
        if (!selectTargetFid || selectSession!=session || selectFromHandle!=current->GetHandle().native_handle())
            return current;
        auto* target=lookup(selectTargetFid);
        if (!StudioTargetAvailable(target) || target->GetHandle().native_handle()!=selectTargetHandle || busy(target))
            return current;
        return target;
    }

    bool CanCommitEdit(std::uint64_t serial, const ActorCustomizationState& committed,std::uint64_t session=0) const {
        return hasStateEdit && stateEditFid && stateEditHeadSerial==serial && stateEditSession==session &&
            (!hasPackCheckboxCmd || packCheckboxFid!=stateEditFid) && SameStudioHeadParts(editedState,committed);
    }
};

class StudioUiStateBridge {
public:
    void PublishSnapshotFromMain(const StudioUiSnapshot& snap) {
        auto ptr = std::make_shared<const StudioUiSnapshot>(snap);
        MicroSpinLockGuard g(lock_);
        snapshot_ = std::move(ptr);
    }

    void PublishSnapshotFromMain(StudioUiSnapshot&& snap) {
        auto ptr = std::make_shared<const StudioUiSnapshot>(std::move(snap));
        MicroSpinLockGuard g(lock_);
        snapshot_ = std::move(ptr);
    }

    [[nodiscard]] std::shared_ptr<const StudioUiSnapshot> ReadSnapshotPtrForRender() const {
        MicroSpinLockGuard g(lock_);
        return snapshot_;
    }

    [[nodiscard]] StudioUiSnapshot ReadSnapshotForRender() const {
        const auto ptr = ReadSnapshotPtrForRender();
        return ptr ? *ptr : StudioUiSnapshot{};
    }

    std::uint64_t PushStateEditFromRender(std::uint32_t fid, const ActorCustomizationState& st, bool forceFull,
                                          std::uint64_t headSerial = 0, std::uint64_t session = 0) {
        MicroSpinLockGuard g(lock_);
        if (snapshot_ && snapshot_->studioSession!=session) return 0;
        if (cmds_.hasPackCheckboxCmd && cmds_.packCheckboxFid == fid) return 0;
        cmds_.hasStateEdit = true;
        cmds_.stateEditHeadSerial = headSerial;
        cmds_.stateEditSession = session;
        cmds_.stateEditFid = fid;
        cmds_.editedState = st;
        cmds_.forceFullRecompose = cmds_.forceFullRecompose || forceFull;
        return cmds_.stateEditRequest = ++nextRequest_;
    }

    std::uint64_t PushPackCheckboxFromRender(
        std::uint32_t fid,
        const std::string& packId,
        bool checked,
        const ActorCustomizationState& nextState,
        std::uint64_t headSerial = 0, bool loadHairFitPreset = false, std::uint64_t session = 0)
    {
        MicroSpinLockGuard g(lock_);
        if ((snapshot_ && snapshot_->studioSession!=session) || cmds_.hasPackCheckboxCmd) return 0;
        if (cmds_.hasStateEdit && cmds_.stateEditFid == fid) {
            cmds_.hasStateEdit = false;
            cmds_.forceFullRecompose = false;
        }
        cmds_.hasPackCheckboxCmd = true;
        cmds_.packCheckboxFid = fid;
        cmds_.packCheckboxPackId = packId;
        cmds_.packCheckboxChecked = checked;
        cmds_.packCheckboxNextState = nextState;
        cmds_.packCheckboxHeadSerial = headSerial;
        cmds_.loadHairFitPreset = loadHairFitPreset;
        cmds_.packCheckboxRequest = ++nextRequest_;
        cmds_.packCheckboxSession = session;
        return cmds_.packCheckboxRequest;
    }

    void PushHoldCompareFromRender(bool active,std::uint32_t fid,std::uint64_t session) {
        MicroSpinLockGuard g(lock_);
        if (!snapshot_ || snapshot_->activeFid!=fid || snapshot_->studioSession!=session) return;
        cmds_.compareActor=fid;
        cmds_.compareSession=session;
        cmds_.hasHoldCompareChange = true;
        cmds_.holdCompareActive = active;
    }

    void PushSelectTargetFromRender(const StudioActorSummary& target,const StudioUiSnapshot& view) {
        MicroSpinLockGuard g(lock_);
        if (!snapshot_ || !target.runtimeHandle || !view.activeHandle || view.studioSession!=snapshot_->studioSession ||
            view.activeFid!=snapshot_->activeFid || view.activeHandle!=snapshot_->activeHandle) return;
        cmds_.selectTargetFid = target.formID;
        cmds_.selectTargetHandle = target.runtimeHandle;
        cmds_.selectFromHandle = view.activeHandle;
        cmds_.selectSession = view.studioSession;
    }

    void PushExtensionAction(uint64_t token,uint32_t actor,uint64_t session) {
        MicroSpinLockGuard g(lock_);
        if (!snapshot_ || snapshot_->activeFid!=actor || snapshot_->studioSession!=session) return;
        cmds_.actionActor=actor;
        cmds_.actionSession=session;
        cmds_.actionToken=token;
    }

    uint64_t PushLightConfigFromRender(const StudioLightConfig& lcfg,const StudioUiSnapshot& view) {
        MicroSpinLockGuard g(lock_);
        if (!snapshot_ || !view.activeFid || view.studioSession==closedLightSession_ ||
            view.studioSession!=snapshot_->studioSession || view.activeFid!=snapshot_->activeFid ||
            view.activeHandle!=snapshot_->activeHandle) return 0;
        if (cmds_.hasLightChange && (cmds_.lightActor!=view.activeFid || cmds_.lightHandle!=view.activeHandle ||
            cmds_.lightSession!=view.studioSession)) cmds_.previousOwners.push_back(static_cast<const StudioLightEdit&>(cmds_));
        cmds_.hasLightChange = true;
        cmds_.newLightCfg = lcfg;
        cmds_.lightActor=view.activeFid; cmds_.lightHandle=view.activeHandle; cmds_.lightSession=view.studioSession;
        return cmds_.lightRequest=++nextRequest_;
    }

    StudioLightEdits TakeLightsForSave() {
        MicroSpinLockGuard g(lock_);
        return std::exchange(static_cast<StudioLightEdits&>(cmds_),StudioLightEdits{});
    }

    void PushCameraPresetFromRender(int preset) {
        MicroSpinLockGuard g(lock_);
        cmds_.cameraPresetCmd = preset;
    }

    void AccumulateCameraDragFromRender(float dYaw, float dPitch, float dZoom, float dPanR, float dPanU) {
        MicroSpinLockGuard g(lock_);
        cmds_.orbitDeltaYawRad += dYaw;
        cmds_.orbitDeltaPitchRad += dPitch;
        cmds_.zoomDeltaUnits += dZoom;
        cmds_.panDeltaRight += dPanR;
        cmds_.panDeltaUp += dPanU;
    }

    void AccumulateHeadPoseDragFromRender(float dYaw, float dPitch) {
        MicroSpinLockGuard g(lock_);
        cmds_.headDeltaYawRad += dYaw;
        cmds_.headDeltaPitchRad += dPitch;
    }

    void PushResetHeadPoseFromRender() {
        MicroSpinLockGuard g(lock_);
        cmds_.resetHeadPose = true;
    }

    void PushLeftDragModeFromRender(bool turnsHead) {
        MicroSpinLockGuard g(lock_);
        cmds_.hasLeftDragModeCmd = true;
        cmds_.newLeftDragTurnsHead = turnsHead;
    }

    void PushCapturePortraitFromRender(const std::string& packId,std::uint32_t actor,std::uint64_t session) {
        MicroSpinLockGuard g(lock_);
        if (!snapshot_ || snapshot_->activeFid!=actor || snapshot_->studioSession!=session) return;
        cmds_.portraitActor=actor;
        cmds_.portraitSession=session;
        cmds_.capturePortraitPackId = packId;
    }

    void PushResetPortraitFromRender(const std::string& packId,std::uint32_t actor,std::uint64_t session) {
        MicroSpinLockGuard g(lock_);
        if (!snapshot_ || snapshot_->activeFid!=actor || snapshot_->studioSession!=session) return;
        cmds_.portraitActor=actor;
        cmds_.portraitSession=session;
        cmds_.resetPortraitPackId = packId;
    }

    void PushReloadCustomMakeupFromRender(bool explicitRefresh=true) {
        MicroSpinLockGuard g(lock_);
        if (explicitRefresh) cmds_.reloadCustomMakeupCmd=true;
        else cmds_.openCustomMakeupLibrary=true;
    }

    void PushExportUvTemplateFromRender() {
        MicroSpinLockGuard g(lock_);
        cmds_.exportUvTemplateCmd = true;
    }

    void PushTriggerDiagCaptureFromRender() {
        MicroSpinLockGuard g(lock_);
        cmds_.triggerDiagCaptureCmd = true;
    }

    bool PushHairFitFromRender(HairFitCommand command,const StudioUiSnapshot& shown,const ActorCustomizationState& state) {
        MicroSpinLockGuard guard(lock_);
        HairFitRequest request{command,shown.activeFid,shown.studioSession,shown.headActionSerial,state.packId,HairFitStyleKey(state)};
        if (!snapshot_ || !request.Matches(snapshot_->activeFid,snapshot_->studioSession,snapshot_->headActionSerial,
                                           snapshot_->activeState)) return false;
        cmds_.hairFitRequest=std::move(request);
        return true;
    }

    void RequestCloseFromRender() {
        MicroSpinLockGuard g(lock_);
        cmds_.requestCloseStudio = true;
    }

    void PushStageLayoutFromRender(float centerXNorm) {
        MicroSpinLockGuard g(lock_);
        cmds_.stageCenterXNorm = std::clamp(centerXNorm, 0.15f, 0.85f);
    }

    void PushShowcaseActionFromRender(bool summonFemale, bool summonMale, bool dismissAll) {
        MicroSpinLockGuard g(lock_);
        if (summonFemale) cmds_.summonFemaleShowcase = true;
        if (summonMale) cmds_.summonMaleShowcase = true;
        if (dismissAll) cmds_.dismissShowcaseNpcs = true;
    }

    void PushHotkeyChangeFromRender(const StudioHotkeyBinding& hk) {
        if (!IsAllowedStudioHotkey(hk)) return;
        MicroSpinLockGuard g(lock_);
        cmds_.hasHotkeyChange = true;
        cmds_.newHotkey = hk;
    }

    void SetDiagnosticKeyFromRender(const StudioHotkeyBinding& key) {
        MicroSpinLockGuard guard(lock_); cmds_.changeDiagnosticKey=true; cmds_.diagnosticKey=key;
    }
    void CaptureDiagnosticKey() noexcept { hotkeyCaptureActive_.store(2); }
    bool IsCapturingDiagnosticKey() const noexcept { return hotkeyCaptureActive_.load()==2; }
    bool PushCapturedKey(const StudioHotkeyBinding& key) {
        if (!IsAllowedStudioHotkey(key)) return false;
        MicroSpinLockGuard guard(lock_);
        const auto target=hotkeyCaptureActive_.exchange(0,std::memory_order_acq_rel);
        if (!target) return false;
        if (target==2) { cmds_.changeDiagnosticKey=true; cmds_.diagnosticKey=key; }
        else { cmds_.hasHotkeyChange=true; cmds_.newHotkey=key; }
        return true;
    }
    void SetHotkeyCaptureFromRender(bool active) noexcept {
        hotkeyCaptureActive_.store(active ? 1u:0u, std::memory_order_release);
    }

    [[nodiscard]] bool IsHotkeyCaptureActive() const noexcept {
        return hotkeyCaptureActive_.load(std::memory_order_acquire);
    }

    template <typename Fn>
    void SubmitCommandFromRender(Fn&& fn) {
        MicroSpinLockGuard g(lock_);
        fn(cmds_);
    }

    StudioUiCommandBatch DrainCommandsOnMain(bool closing=false) {
        MicroSpinLockGuard g(lock_);
        if (closing && snapshot_) closedLightSession_=snapshot_->studioSession;
        StudioUiCommandBatch out = std::move(cmds_);
        cmds_ = StudioUiCommandBatch{};
        return out;
    }

private:
    mutable MicroSpinLock                     lock_;
    std::shared_ptr<const StudioUiSnapshot>   snapshot_{ std::make_shared<const StudioUiSnapshot>() };
    StudioUiCommandBatch                      cmds_{};
    std::uint64_t                             nextRequest_ = 0;
    std::uint64_t                             closedLightSession_ = UINT64_MAX;
    std::atomic<unsigned>                     hotkeyCaptureActive_{0};
};

inline bool IsSafePackId(std::string_view id) noexcept {
    if (id.empty() || id.size() > 64 || IsWindowsReservedName(id)) return false;
    for (char c : id) {
        const auto uc = static_cast<unsigned char>(c);
        if (!(std::isalnum(uc) || c == '-' || c == '_')) return false;
    }
    return id != "." && id != "..";
}

inline std::uint32_t ParseJsonLocalFormID(const rapidjson::Value& obj, const char* key) noexcept {
    if (!obj.IsObject() || !obj.HasMember(key)) return 0u;
    const auto& v = obj[key];
    if (v.IsUint()) {
        return v.GetUint() <= 0x00FFFFFFu ? v.GetUint() : 0u;
    }
    // Strings follow the schema exactly: 0x plus one to six hexadecimal digits.
    // No octal, sign, whitespace or wrap-around, so creator and runtime agree.
    if (v.IsString()) {
        const std::string_view text(v.GetString(), v.GetStringLength());
        if (text.size() < 3 || text.size() > 8 || text[0] != '0' || (text[1] != 'x' && text[1] != 'X')) return 0u;
        std::uint32_t parsed = 0;
        for (const char c : text.substr(2)) {
            unsigned digit;
            if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') digit = static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') digit = static_cast<unsigned>(c - 'A' + 10);
            else return 0u;
            parsed = parsed * 16u + digit;
        }
        return parsed;
    }
    return 0u;
}

inline bool ParseModularGroomArray(
    const rapidjson::Value& parent,
    const char* arrayKey,
    GroomCategory cat,
    const PackRegistryEntry& owner,
    std::vector<ModularGroomEntry>& outList,
    std::string& outRejectReason)
{
    outList.clear();
    if (!parent.IsObject() || !parent.HasMember(arrayKey)) return true;
    const auto& arr = parent[arrayKey];
    if (!arr.IsArray()) {
        outRejectReason = std::string("modular_grooms.") + arrayKey + " is not an array";
        return false;
    }
    for (const auto& gi : arr.GetArray()) {
        if (!gi.IsObject() || !gi.HasMember("id") || !gi["id"].IsString()) {
            outRejectReason = std::string("modular_grooms.") + arrayKey + " item missing string 'id'";
            return false;
        }
        ModularGroomEntry ge{};
        ge.groomId.assign(gi["id"].GetString(), gi["id"].GetStringLength());
        if (!IsSafePackId(ge.groomId)) {
            outRejectReason = "Unsafe modular groom id: " + ge.groomId;
            return false;
        }
        if (std::any_of(outList.begin(), outList.end(), [&](const auto& existing) {
                return _stricmp(existing.groomId.c_str(), ge.groomId.c_str()) == 0;
            })) {
            outRejectReason = "Duplicate modular groom id '" + ge.groomId + "' in " + arrayKey;
            return false;
        }
        ge.groomKey        = owner.packId + ":" + ge.groomId;
        // Read no source filenames from retired entries. Only their existing card part can migrate.
        if (cat == GroomCategory::kHair && (gi.HasMember("native_groom") || _stricmp(ge.groomId.c_str(),"individual-fibers") == 0)) continue;
        if (gi.HasMember("previous_ids")) {
            const auto& ids = gi["previous_ids"];
            if (cat != GroomCategory::kHair || !ids.IsArray() || ids.Size() > 64) {
                outRejectReason = "Invalid previous hair IDs"; return false;
            }
            for (const auto& id : ids.GetArray()) {
                if (!id.IsString() || !IsSafePackId({id.GetString(), id.GetStringLength()})) {
                    outRejectReason = "Invalid previous hair ID"; return false;
                }
                ge.previousHairKeys.push_back(owner.packId + ":" + id.GetString());
            }
        }
        ge.ownerPackId     = owner.packId;
        ge.ownerPackNameZh = owner.displayNameZh;
        ge.ownerPackNameEn = owner.displayNameEn;
        ge.ownerGender     = owner.gender;
        ge.category        = cat;
        ge.displayNameZh   = (gi.HasMember("display_name_zh") && gi["display_name_zh"].IsString())
            ? gi["display_name_zh"].GetString() : ge.groomId;
        ge.displayNameEn   = (gi.HasMember("display_name_en") && gi["display_name_en"].IsString())
            ? gi["display_name_en"].GetString() : ge.groomId;
        if (owner.schema==kResourceSchema && gi.HasMember("plugin")) {
            outRejectReason="Resource groom cannot declare a game plugin";
            return false;
        }
        ge.plugin          = (gi.HasMember("plugin") && gi["plugin"].IsString())
            ? gi["plugin"].GetString() : owner.corePlugin;
        ge.localFormID     = ParseJsonLocalFormID(gi, "local_form_id");
        if (ge.plugin.empty() || ge.localFormID == 0u) {
            outRejectReason = "Modular groom '" + ge.groomKey + "' missing valid plugin or local_form_id";
            return false;
        }
        if (gi.HasMember("geometry_nodes") && gi["geometry_nodes"].IsArray()) {
            for (const auto& nv : gi["geometry_nodes"].GetArray()) {
                if (!nv.IsString() || nv.GetStringLength() == 0) {
                    outRejectReason = "Modular groom '" + ge.groomKey + "' geometry_nodes must contain only non-empty strings";
                    return false;
                }
                std::string node(nv.GetString(), nv.GetStringLength());
                if (std::any_of(ge.geometryNodes.begin(), ge.geometryNodes.end(), [&](const auto& earlier) {
                        return _stricmp(earlier.c_str(), node.c_str()) == 0;
                    })) {
                    outRejectReason = "Modular groom '" + ge.groomKey + "' repeats geometry node '" + node + "'";
                    return false;
                }
                ge.geometryNodes.push_back(std::move(node));
            }
        }
        if (ge.geometryNodes.empty()) {
            outRejectReason = "Modular groom '" + ge.groomKey + "' has empty geometry_nodes";
            return false;
        }
        if (gi.HasMember("scalp_node")) {
            const auto& scalp = gi["scalp_node"];
            if (cat != GroomCategory::kHair || !scalp.IsString()) {
                outRejectReason = "scalp_node must identify geometry in its own hairstyle: " + ge.groomKey;
                return false;
            }
            ge.scalpNode.assign(scalp.GetString(), scalp.GetStringLength());
            if (std::find(ge.geometryNodes.begin(), ge.geometryNodes.end(), ge.scalpNode) == ge.geometryNodes.end()) {
                outRejectReason = "scalp_node is outside the hairstyle's geometry_nodes: " + ge.groomKey;
                return false;
            }
        }
        if (gi.HasMember("distance_lod")) {
            const auto& lod=gi["distance_lod"];
            outRejectReason="Invalid visual distance levels in " + ge.groomKey;
            if (cat!=GroomCategory::kHair || !lod.IsObject() || lod.MemberCount()>=ge.geometryNodes.size()) return false;
            for (auto it=lod.MemberBegin(); it!=lod.MemberEnd(); ++it) {
                const std::string node(it->name.GetString(),it->name.GetStringLength());
                if (!it->value.IsNumber() || !(it->value.GetDouble()>=1 && it->value.GetDouble()<=100000) ||
                    node==ge.scalpNode || std::find(ge.geometryNodes.begin(),ge.geometryNodes.end(),node)==ge.geometryNodes.end() ||
                    std::any_of(ge.distanceLOD.begin(),ge.distanceLOD.end(),[&](const auto& row){return row.first==node;}))
                    return false;
                ge.distanceLOD.emplace_back(node,it->value.GetFloat());
            }
            outRejectReason.clear();
        }
        if (gi.HasMember("material_model")) {
            const auto& model = gi["material_model"];
            if (cat != GroomCategory::kBeard || !model.IsString() ||
                std::string_view(model.GetString(),model.GetStringLength()) != "matte_fiber") {
                outRejectReason = "Invalid material_model in " + ge.groomKey;
                return false;
            }
            ge.matteFiber = true;
        }
        if (gi.HasMember("prefit_pack_ids")) {
            const auto& ids = gi["prefit_pack_ids"];
            outRejectReason = "Invalid prefit_pack_ids in " + ge.groomKey;
            if (cat != GroomCategory::kHair || !ids.IsArray()) return false;
            for (const auto& value : ids.GetArray()) {
                if (!value.IsString()) return false;
                std::string id(value.GetString(), value.GetStringLength());
                if (!IsSafePackId(id) || id.size() < 2 || id.size() > 48 ||
                    id.front() == '_' || id.front() == '-' ||
                    std::any_of(id.begin(), id.end(), [](char c) { return c >= 'A' && c <= 'Z'; }) ||
                    std::find(ge.prefitPackIds.begin(), ge.prefitPackIds.end(), id) != ge.prefitPackIds.end()) return false;
                ge.prefitPackIds.push_back(std::move(id));
            }
            outRejectReason.clear();
        }
        if (gi.HasMember("prefit_face_sha256")) {
            const auto& hashes = gi["prefit_face_sha256"];
            outRejectReason = "Invalid prefit_face_sha256 in " + ge.groomKey;
            if (cat != GroomCategory::kHair || !hashes.IsObject()) return false;
            for (auto row = hashes.MemberBegin(); row != hashes.MemberEnd(); ++row) {
                const std::string id(row->name.GetString(), row->name.GetStringLength());
                if (std::find(ge.prefitPackIds.begin(), ge.prefitPackIds.end(), id) == ge.prefitPackIds.end() ||
                    !row->value.IsString() || row->value.GetStringLength() != 64) return false;
                const std::string hash(row->value.GetString(), row->value.GetStringLength());
                if (hash.find_first_not_of("0123456789abcdef") != std::string::npos ||
                    !ge.prefitFaceSha256.emplace(id, hash).second) return false;
            }
            outRejectReason.clear();
        }
        if (gi.HasMember("static_fallback_geometry_nodes") || gi.HasMember("static_fallback_local_form_id")) {
            ge.staticFallbackLocalFormID = ParseJsonLocalFormID(gi, "static_fallback_local_form_id");
            outRejectReason = "Invalid static hair fallback in " + ge.groomKey;
            if (cat != GroomCategory::kHair || !ge.staticFallbackLocalFormID ||
                ge.staticFallbackLocalFormID == ge.localFormID || !gi.HasMember("static_fallback_geometry_nodes") ||
                !gi["static_fallback_geometry_nodes"].IsArray() || gi["static_fallback_geometry_nodes"].Empty()) return false;
            for (const auto& value : gi["static_fallback_geometry_nodes"].GetArray()) {
                if (!value.IsString() || !value.GetStringLength()) return false;
                std::string node(value.GetString(), value.GetStringLength());
                if (std::find(ge.staticFallbackGeometryNodes.begin(), ge.staticFallbackGeometryNodes.end(), node)
                    != ge.staticFallbackGeometryNodes.end()) return false;
                ge.staticFallbackGeometryNodes.push_back(std::move(node));
            }
            outRejectReason.clear();
        }
        for (int k = 0; k < 3; ++k) {
            ge.defaultTintRGB[k] = owner.defaultHairTintRGB[k];
        }
        if (gi.HasMember("default_tint_rgb")) {
            const auto& color = gi["default_tint_rgb"];
            if (!color.IsArray() || color.Size() != 3u) {
                outRejectReason = "Expected three default_tint_rgb channels in " + ge.groomKey;
                return false;
            }
            for (rapidjson::SizeType k = 0; k < 3u; ++k) {
                if (!color[k].IsNumber() || !(color[k].GetDouble() >= 0.0 && color[k].GetDouble() <= 1.0)) {
                    outRejectReason = "Invalid default_tint_rgb channel in " + ge.groomKey;
                    return false;
                }
                ge.defaultTintRGB[k] = static_cast<float>(color[k].GetDouble());
            }
        }
        outList.push_back(std::move(ge));
    }
    if (cat == GroomCategory::kHair) {
        for (const auto& old : arr.GetArray()) {
            if (!old.HasMember("native_groom") && _stricmp(old["id"].GetString(), "individual-fibers") != 0) continue;
            const auto form = ParseJsonLocalFormID(old, "local_form_id");
            auto matchesForm = [form](const auto& hair) { return form != 0 && hair.localFormID == form; };
            auto paired = std::find_if(outList.begin(), outList.end(), matchesForm);
            if (paired == outList.end() && outList.size() == 1) paired = outList.begin();
            if (paired != outList.end() && std::count_if(outList.begin(), outList.end(), matchesForm) <= 1) {
                const auto key = owner.packId + ":" + old["id"].GetString();
                if (std::find(paired->previousHairKeys.begin(),paired->previousHairKeys.end(),key)==paired->previousHairKeys.end())
                    paired->previousHairKeys.push_back(key);
            }
        }
        std::set<std::string> keys;
        auto unique = [&](std::string key) {
            std::transform(key.begin(),key.end(),key.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
            return keys.insert(std::move(key)).second;
        };
        for (const auto& hair : outList) {
            if (!unique(hair.groomKey) || !std::all_of(hair.previousHairKeys.begin(),hair.previousHairKeys.end(),unique)) {
                outRejectReason = "Ambiguous current or previous hair ID"; return false;
            }
        }
    }
    return true;
}

inline bool ParsePackEntryValue(
    const rapidjson::Value& item,
    PackRegistryEntry& e,
    std::string_view fallbackFolder = "",
    std::string* outRejectReason = nullptr)
{
    auto fail = [&](std::string msg) -> bool {
        if (outRejectReason) *outRejectReason = std::move(msg);
        return false;
    };

    if (!item.IsObject()) return fail("pack.json root is not a JSON object");
    if (!item.HasMember("schema") || !item["schema"].IsString()) {
        return fail("Missing pack schema");
    }
    e = PackRegistryEntry{};
    e.schema = item["schema"].GetString();
    if (e.schema != kLegacyPackSchema && e.schema != kResourceSchema) {
        return fail("Unsupported pack schema '" + e.schema + "'");
    }
    if (!item.HasMember("pack_id") || !item["pack_id"].IsString()) {
        return fail("Missing string 'pack_id'");
    }
    e.packId = item["pack_id"].GetString();
    if (!IsSafePackId(e.packId)) {
        return fail("Invalid 'pack_id': " + e.packId);
    }
    // Optional forward-compatibility contract. Unknown top-level keys are ignored,
    // so a pack that needs newer behaviour states it here and older frameworks
    // reject only that pack with a readable reason.
    if (item.HasMember("requires")) {
        const auto& req = item["requires"];
        if (!req.IsObject()) return fail("'requires' must be an object");
        // The top level remains extensible. A mandatory condition we cannot
        // interpret cannot safely be treated as satisfied.
        for (auto m=req.MemberBegin(); m!=req.MemberEnd(); ++m) {
            const std::string_view key(m->name.GetString(),m->name.GetStringLength());
            if (key!="framework" && key!="features")
                return fail("Unknown mandatory requirement: "+std::string(key.substr(0,96)));
        }
        if (req.HasMember("framework")) {
            if (!req["framework"].IsString()) return fail("requires.framework must be a \"major.minor.patch\" string");
            const std::string text(req["framework"].GetString(), req["framework"].GetStringLength());
            std::array<int, 3> wanted{};
            std::size_t pos = 0;
            for (std::size_t k = 0; k < 3; ++k) {
                const auto end = text.find('.', pos);
                const auto piece = text.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
                if (piece.empty() || piece.size() > 4 || piece.find_first_not_of("0123456789") != std::string::npos ||
                    ((k < 2) == (end == std::string::npos)))
                    return fail("requires.framework must be a \"major.minor.patch\" string");
                wanted[k] = std::stoi(piece);
                pos = end == std::string::npos ? text.size() : end + 1;
            }
            if (wanted > kFrameworkReleaseVersion)
                return fail("This head needs MetaHead Studio " + text + " or newer");
        }
        if (req.HasMember("features")) {
            if (!req["features"].IsArray()) return fail("requires.features must be an array of strings");
            for (const auto& feature : req["features"].GetArray()) {
                if (!feature.IsString()) return fail("requires.features must be an array of strings");
                const std::string_view name(feature.GetString(), feature.GetStringLength());
                // Older mixed head packages may still provide a fully independent card assembly.
                if (name == "static-alembic-groom" || name == "paired-hair-motion") continue;
                if (std::find(kPackFeatures.begin(), kPackFeatures.end(), name) == kPackFeatures.end())
                    return fail("This head needs an unsupported framework feature '" + std::string(name) + "'");
            }
        }
    }

    if (item.HasMember("folder") && item["folder"].IsString() && item["folder"].GetStringLength() > 0) {
        e.folder = item["folder"].GetString();
    } else if (!fallbackFolder.empty()) {
        e.folder = std::string(fallbackFolder);
    } else {
        e.folder = e.packId;
    }
    if (!IsSafePackId(e.folder)) {
        return fail("Invalid 'folder': " + e.folder);
    }

    if (!item.HasMember("gender") || !item["gender"].IsString()) {
        return fail("Missing 'gender' ('female' | 'male')");
    }
    e.gender = item["gender"].GetString();
    if (e.gender != "female" && e.gender != "male") {
        return fail("Invalid gender '" + e.gender + "' (expected 'female' or 'male')");
    }

    if (item.HasMember("sort_order") && item["sort_order"].IsInt()) e.sortOrder = item["sort_order"].GetInt();
    e.displayNameZh = (item.HasMember("display_name_zh") && item["display_name_zh"].IsString())
        ? item["display_name_zh"].GetString() : e.packId;
    e.displayNameEn = (item.HasMember("display_name_en") && item["display_name_en"].IsString())
        ? item["display_name_en"].GetString() : e.packId;
    if (item.HasMember("subtitle_zh") && item["subtitle_zh"].IsString()) e.subtitleZh = item["subtitle_zh"].GetString();
    if (item.HasMember("subtitle_en") && item["subtitle_en"].IsString()) e.subtitleEn = item["subtitle_en"].GetString();
    if (item.HasMember("author") && item["author"].IsString()) e.author = item["author"].GetString();
    if (item.HasMember("author_zh") && item["author_zh"].IsString()) e.authorZh = item["author_zh"].GetString();
    if (item.HasMember("race_policy") && item["race_policy"].IsString()) e.racePolicy = item["race_policy"].GetString();

    if (!item.HasMember("core_headparts") || !item["core_headparts"].IsObject()) {
        return fail("Missing 'core_headparts' object");
    }
    const auto& ch = item["core_headparts"];
    if (e.schema==kResourceSchema) {
        if (ch.HasMember("plugin") || !ParseResourceGraph(item,e.resourceParts))
            return fail("Invalid resource_parts graph or unexpected core plugin");
        e.corePlugin=kResourceCarrier;
    } else {
        if (!ch.HasMember("plugin") || !ch["plugin"].IsString() || ch["plugin"].GetStringLength() == 0)
            return fail("core_headparts.plugin missing or empty");
        e.corePlugin = ch["plugin"].GetString();
        if (e.corePlugin.find_first_of("/\\:")!=std::string::npos || e.corePlugin.size()<5 ||
            _stricmp(e.corePlugin.c_str()+e.corePlugin.size()-4,".esp")!=0)
            return fail("Invalid core plugin basename");
    }
    auto staticPath=[&](const char* key,std::string& result) {
        if (!ch.HasMember(key) || !ch[key].IsString()) return false;
        result=ch[key].GetString();
        std::replace(result.begin(),result.end(),'/','\\');
        // Windows paths and the game's file system ignore case; so does this check.
        const std::string prefix="textures\\MetaHeadPacks\\"+e.folder+"\\";
        return result.size()>prefix.size()+4 && _strnicmp(result.c_str(),prefix.c_str(),prefix.size())==0 &&
            result.find("..")==std::string::npos && result.find(':')==std::string::npos &&
            _stricmp(result.c_str()+result.size()-4,".dds")==0;
    };
    if (!staticPath("static_face_diffuse",e.staticFaceDiffuse) || !staticPath("static_face_normal",e.staticFaceNormal) ||
        !staticPath("static_eyes_diffuse",e.staticEyesDiffuse)) return fail("Invalid static materials");
    e.faceLocalFormID = ParseJsonLocalFormID(ch, "face_local_form_id");
    e.eyesLocalFormID = ParseJsonLocalFormID(ch, "eyes_local_form_id");
    if (e.faceLocalFormID == 0u || e.eyesLocalFormID == 0u) {
        return fail("core_headparts face_local_form_id / eyes_local_form_id must be non-zero");
    }
    if (!ch.HasMember("face_geometry_node") || !ch["face_geometry_node"].IsString() || ch["face_geometry_node"].GetStringLength() == 0) {
        return fail("core_headparts.face_geometry_node missing");
    }
    if (!ch.HasMember("eyes_geometry_node") || !ch["eyes_geometry_node"].IsString() || ch["eyes_geometry_node"].GetStringLength() == 0) {
        return fail("core_headparts.eyes_geometry_node missing");
    }
    e.faceGeometryNodeName = ch["face_geometry_node"].GetString();
    e.eyesGeometryNodeName = ch["eyes_geometry_node"].GetString();
    if (ch.HasMember("core_geometry_nodes") && ch["core_geometry_nodes"].IsArray()) {
        for (const auto& nv : ch["core_geometry_nodes"].GetArray()) {
            if (!nv.IsString() || nv.GetStringLength() == 0)
                return fail("core_headparts.core_geometry_nodes must contain only non-empty strings");
            if (std::string_view(nv.GetString(),nv.GetStringLength()).find_first_of("/\\:.")!=std::string_view::npos)
                return fail("Invalid core geometry name");
            if (nv.GetStringLength() > kMaxSculptNodeName)
                return fail("Core geometry node names are limited to 31 characters (sculpt bind table field)");
            e.coreGeometryNodes.emplace_back(nv.GetString(), nv.GetStringLength());
        }
    }
    if (e.coreGeometryNodes.size() != 7u || e.coreGeometryNodes[0] != e.faceGeometryNodeName ||
        e.coreGeometryNodes[1] != e.eyesGeometryNodeName) {
        return fail("core_headparts.core_geometry_nodes requires seven ordered roles beginning with the declared face and eyes");
    }
    for (auto it = e.coreGeometryNodes.begin(); it != e.coreGeometryNodes.end(); ++it) {
        if (std::any_of(e.coreGeometryNodes.begin(), it, [&](const auto& earlier) { return _stricmp(earlier.c_str(), it->c_str()) == 0; })) {
            return fail("core_headparts.core_geometry_nodes has a duplicate node");
        }
    }

    auto parseRgb3 = [&](const char* key, float dst[3]) {
        if (item.HasMember(key) && item[key].IsArray() && item[key].Size() == 3) {
            for (rapidjson::SizeType k = 0; k < 3; ++k) {
                if (item[key][k].IsNumber()) {
                    dst[k] = std::clamp(static_cast<float>(item[key][k].GetDouble()), 0.0f, 1.0f);
                }
            }
        }
    };
    parseRgb3("default_hair_tint_rgb", e.defaultHairTintRGB);
    if (item.HasMember("default_brow_style") && item["default_brow_style"].IsUint()) e.defaultBrowStyle = item["default_brow_style"].GetUint();
    if (item.HasMember("default_brow_opacity") && item["default_brow_opacity"].IsNumber()) e.defaultBrowOpacity = std::clamp(static_cast<float>(item["default_brow_opacity"].GetDouble()), 0.0f, 1.0f);
    if (item.HasMember("default_brow_tint_strength") && item["default_brow_tint_strength"].IsNumber()) e.defaultBrowTintStrength = std::clamp(static_cast<float>(item["default_brow_tint_strength"].GetDouble()), 0.0f, 1.0f);
    if (item.HasMember("default_lip_gloss_boost") && item["default_lip_gloss_boost"].IsNumber()) e.defaultLipGlossBoost = std::clamp(static_cast<float>(std::clamp(item["default_lip_gloss_boost"].GetDouble(), 0.10, 3.50)), 0.10f, 3.50f);
    if (item.HasMember("default_eye_cubemap_scale") && item["default_eye_cubemap_scale"].IsNumber()) e.defaultEyeCubemapScale = std::clamp(static_cast<float>(item["default_eye_cubemap_scale"].GetDouble()), 0.05f, 1.45f);
    if (item.HasMember("default_decal_slot") && item["default_decal_slot"].IsUint()) e.defaultDecalSlot = item["default_decal_slot"].GetUint();
    if (item.HasMember("default_decal_alpha") && item["default_decal_alpha"].IsNumber()) e.defaultDecalAlpha = std::clamp(static_cast<float>(item["default_decal_alpha"].GetDouble()), 0.0f, 1.0f);
    parseRgb3("default_brow_tint_rgb", e.defaultBrowTintRGB);

    auto readMakeupStyle = [&](const char* name, std::uint32_t& style) {
        if (item.HasMember(name) && item[name].IsUint() && item[name].GetUint() <= 3u)
            style = item[name].GetUint();
    };
    readMakeupStyle("default_lip_style", e.defaultLipStyle);
    readMakeupStyle("default_eyeshadow_style", e.defaultEyeshadowStyle);
    readMakeupStyle("default_eyeliner_style", e.defaultEyelinerStyle);
    readMakeupStyle("default_blush_style", e.defaultBlushStyle);
    if (item.HasMember("default_lower_liner_weight") && item["default_lower_liner_weight"].IsNumber())
        e.defaultLowerLinerWeight = static_cast<float>(std::clamp(item["default_lower_liner_weight"].GetDouble(), 0.0, 1.0));
    parseRgb3("default_lip_tint_rgb", e.defaultLipTintRGB);
    if (item.HasMember("default_lip_tint_strength") && item["default_lip_tint_strength"].IsNumber()) {
        e.defaultLipTintStrength = std::clamp(static_cast<float>(item["default_lip_tint_strength"].GetDouble()), 0.0f, 1.80f);
    }
    parseRgb3("default_eyeshadow_rgb", e.defaultEyeshadowRGB);
    if (item.HasMember("default_eyeshadow_strength") && item["default_eyeshadow_strength"].IsNumber()) {
        e.defaultEyeshadowStrength = std::clamp(static_cast<float>(item["default_eyeshadow_strength"].GetDouble()), 0.0f, 1.80f);
    }
    parseRgb3("default_eyeliner_rgb", e.defaultEyelinerRGB);
    if (item.HasMember("default_eyeliner_strength") && item["default_eyeliner_strength"].IsNumber()) {
        e.defaultEyelinerStrength = std::clamp(static_cast<float>(item["default_eyeliner_strength"].GetDouble()), 0.0f, 1.80f);
    }
    parseRgb3("default_blush_rgb", e.defaultBlushRGB);
    if (item.HasMember("default_blush_strength") && item["default_blush_strength"].IsNumber()) {
        e.defaultBlushStrength = std::clamp(static_cast<float>(item["default_blush_strength"].GetDouble()), 0.0f, 1.80f);
    }

    if (item.HasMember("geometry_metrics") && item["geometry_metrics"].IsObject()) {
        const auto& gm = item["geometry_metrics"];
        if (gm.HasMember("head_width") && gm["head_width"].IsNumber() &&
            gm.HasMember("head_height") && gm["head_height"].IsNumber() &&
            gm.HasMember("collar_radius") && gm["collar_radius"].IsNumber() &&
            gm.HasMember("collar_z") && gm["collar_z"].IsNumber())
        {
            const float hw = static_cast<float>(gm["head_width"].GetDouble());
            const float hh = static_cast<float>(gm["head_height"].GetDouble());
            const float cr = static_cast<float>(gm["collar_radius"].GetDouble());
            const double rawZ = gm["collar_z"].GetDouble();
            const float cz = std::isfinite(rawZ) && std::abs(rawZ) <= 1000.0 ? static_cast<float>(rawZ) : 0.0f;
            if (hw >= 7.5f && hw <= 17.5f && hh >= 11.5f && hh <= 26.0f && cr >= 2.2f && cr <= 8.2f &&
                std::isfinite(rawZ) && std::abs(rawZ) <= 1000.0) {
                e.packHeadMetrics = { hw, hh, cr, cz, true, true };
            }
        }
    }

    if (item.HasMember("studio_expressions") && item["studio_expressions"].IsArray()) {
        auto parseNamedChannelMap = [](const rapidjson::Value& obj,
                                       const char* const* names,
                                       std::size_t numNames,
                                       std::vector<StudioChannelWeight>& outVec)
        {
            outVec.clear();
            if (!obj.IsObject()) return;
            for (auto mIt = obj.MemberBegin(); mIt != obj.MemberEnd(); ++mIt) {
                if (!mIt->name.IsString() || !mIt->value.IsNumber()) continue;
                std::string_view keySv(mIt->name.GetString(), mIt->name.GetStringLength());
                // The shipped TRI uses the longer form; historical presets use both.
                if (keySv == "MoodDisgusted") keySv = "MoodDisgust";
                if (keySv == "DialogueDisgusted") keySv = "DialogueDisgust";
                const float wVal = std::clamp(static_cast<float>(mIt->value.GetDouble()), -0.5f, 1.5f);
                if (std::abs(wVal) <= 1e-5f) continue;
                for (std::size_t idx = 0; idx < numNames; ++idx) {
                    if (keySv == names[idx]) {
                        outVec.push_back({ static_cast<std::uint32_t>(idx), wVal });
                        break;
                    }
                }
            }
        };
        for (const auto& exObj : item["studio_expressions"].GetArray()) {
            if (!exObj.IsObject() || !exObj.HasMember("id") || !exObj["id"].IsUint()) continue;
            const std::uint32_t exId = exObj["id"].GetUint();
            if (exId >= 7u) continue;
            auto& dstPreset = e.studioExpressions[exId];
            dstPreset.id = exId;
            if (exObj.HasMember("name_zh") && exObj["name_zh"].IsString()) dstPreset.nameZh = exObj["name_zh"].GetString();
            if (exObj.HasMember("name_en") && exObj["name_en"].IsString()) dstPreset.nameEn = exObj["name_en"].GetString();
            if (exObj.HasMember("exp"))  parseNamedChannelMap(exObj["exp"],  kFaceGenExpNames17.data(),  kFaceGenExpNames17.size(),  dstPreset.exp);
            if (exObj.HasMember("mod"))  parseNamedChannelMap(exObj["mod"],  kFaceGenModNames17.data(),  kFaceGenModNames17.size(),  dstPreset.mod);
            if (exObj.HasMember("phon")) parseNamedChannelMap(exObj["phon"], kFaceGenPhonNames16.data(), kFaceGenPhonNames16.size(), dstPreset.phon);
        }
    }

    if (!item.HasMember("modular_grooms")) {
        // The schema and creator treat a head without grooms as valid.
    } else if (!item["modular_grooms"].IsObject()) {
        return fail("'modular_grooms' must be an object");
    }
    static const rapidjson::Value kNoGrooms(rapidjson::kObjectType);
    const auto& mg = item.HasMember("modular_grooms") ? item["modular_grooms"] : kNoGrooms;
    std::string groomErr;
    if (!ParseModularGroomArray(mg, "hairs",     GroomCategory::kHair,    e, e.hairs,     groomErr) ||
        !ParseModularGroomArray(mg, "eyebrows",  GroomCategory::kEyebrow, e, e.eyebrows,  groomErr) ||
        !ParseModularGroomArray(mg, "eyelashes", GroomCategory::kEyelash, e, e.eyelashes, groomErr) ||
        !ParseModularGroomArray(mg, "beards",    GroomCategory::kBeard,   e, e.beards,    groomErr))
    {
        return fail(std::move(groomErr));
    }

    if (e.schema==kResourceSchema) {
        const auto& graph=e.resourceParts;
        if (!ResourceRootMatches(graph,e.faceLocalFormID,1,{}) || !ResourceRootMatches(graph,e.eyesLocalFormID,2,{}) ||
            graph.at(e.faceLocalFormID).node!=e.faceGeometryNodeName || graph.at(e.eyesLocalFormID).node!=e.eyesGeometryNodeName)
            return fail("Resource face or eyes record does not match the declared root");
        std::vector<std::string> names=e.coreGeometryNodes;
        if (ch.HasMember("face_contact_geometry_node")) {
            if (!ch["face_contact_geometry_node"].IsString()) return fail("Invalid contact node name");
            e.faceContactNode=ch["face_contact_geometry_node"].GetString();
            if (e.faceContactNode.empty() || std::any_of(names.begin(),names.end(),[&](const auto& n){return _stricmp(n.c_str(),e.faceContactNode.c_str())==0;}))
                return fail("Contact geometry must be separate from visible face parts");
            names.emplace_back(e.faceContactNode);
        }
        for (const auto& name:names)
            if (!ResourceRootMatches(graph,e.faceLocalFormID,1,{name}) && !ResourceRootMatches(graph,e.eyesLocalFormID,2,{name}))
                return fail("Unreachable core resource node "+name);
        std::map<std::string,std::uint32_t> categories;
        for (const auto& name:names) categories.emplace(name,7);
        auto uniqueCategory=[&](const auto& nodes,std::uint32_t kind) {
            for (const auto& n:nodes) if (categories.try_emplace(n,kind).first->second!=kind) return false;
            return true;
        };
        auto validGrooms=[&](const auto& styles,std::uint32_t kind) {
            for (const auto& g:styles) {
                if (!ResourceRootMatches(graph,g.localFormID,kind,g.geometryNodes,true)) return false;
                if (g.staticFallbackLocalFormID && !ResourceRootMatches(graph,g.staticFallbackLocalFormID,kind,g.staticFallbackGeometryNodes,true,true)) return false;
                if (!uniqueCategory(g.geometryNodes,kind) || !uniqueCategory(g.staticFallbackGeometryNodes,kind)) return false;
            }
            return true;
        };
        if (!validGrooms(e.hairs,3) || !validGrooms(e.eyebrows,6) || !validGrooms(e.eyelashes,0) || !validGrooms(e.beards,4))
            return fail("Unreachable modular resource or mismatched head part category");
        // Every private record must be reachable from face, eyes or a declared groom so
        // unused stub entries cannot consume shared carrier slots.
        std::set<std::uint32_t> usedKeys, visitPath;
        auto markFrom = [&](std::uint32_t rootKey) {
            visitPath.clear();
            VisitResourceParts(graph, rootKey, visitPath, usedKeys);
        };
        markFrom(e.faceLocalFormID);
        markFrom(e.eyesLocalFormID);
        for (auto list : { &e.hairs, &e.eyebrows, &e.eyelashes, &e.beards }) {
            for (const auto& g : *list) {
                markFrom(g.localFormID);
                if (g.staticFallbackLocalFormID) markFrom(g.staticFallbackLocalFormID);
            }
        }
        if (usedKeys.size() != graph.size())
            return fail("resource_parts contains unreachable records that are not referenced by face, eyes or modular_grooms");
    }
    auto normalizeKey = [&](std::string rawKey) -> std::string {
        if (rawKey.empty()) return {};
        if (rawKey.find(':') == std::string::npos) {
            return e.packId + ":" + rawKey;
        }
        return rawKey;
    };
    if (item.HasMember("default_equipped_grooms") && item["default_equipped_grooms"].IsObject()) {
        const auto& dg = item["default_equipped_grooms"];
        if (dg.HasMember("hair") && dg["hair"].IsString()) e.defaultEquippedHairKey = normalizeKey(dg["hair"].GetString());
        if (dg.HasMember("eyebrow") && dg["eyebrow"].IsString()) e.defaultEquippedEyebrowKey = normalizeKey(dg["eyebrow"].GetString());
        if (dg.HasMember("eyelash") && dg["eyelash"].IsString()) e.defaultEquippedEyelashKey = normalizeKey(dg["eyelash"].GetString());
        if (dg.HasMember("beard") && dg["beard"].IsString()) e.defaultEquippedBeardKey = normalizeKey(dg["beard"].GetString());
    } else {
        if (!e.hairs.empty())     e.defaultEquippedHairKey    = e.hairs.front().groomKey;
        if (!e.eyebrows.empty())  e.defaultEquippedEyebrowKey = e.eyebrows.front().groomKey;
        if (!e.eyelashes.empty()) e.defaultEquippedEyelashKey = e.eyelashes.front().groomKey;
        if (!e.beards.empty())    e.defaultEquippedBeardKey   = e.beards.front().groomKey;
    }
    for (const auto& hair : e.hairs)
        if (std::find(hair.previousHairKeys.begin(),hair.previousHairKeys.end(),e.defaultEquippedHairKey)!=hair.previousHairKeys.end())
            e.defaultEquippedHairKey=hair.groomKey;
    return true;
}

// Iterative shape check for author-supplied JSON. Rejects nesting deeper than
// `maxDepth`, more than `maxValues` values and (optionally) repeated object
// keys, whose winner differs between rapidjson (first) and Python (last).
inline const char* InspectJsonShape(const rapidjson::Value& root, bool rejectDuplicateKeys,
                                    std::size_t maxDepth = 64, std::size_t maxValues = 1u << 20) {
    struct Item { const rapidjson::Value* value; std::size_t depth; };
    std::vector<Item> stack{ { &root, 1 } };
    std::vector<std::string_view> keys;
    std::size_t values = 0;
    while (!stack.empty()) {
        const Item item = stack.back();
        stack.pop_back();
        if (++values > maxValues) return "JSON has too many values";
        if (item.depth > maxDepth) return "JSON nesting is deeper than 64 levels";
        if (item.value->IsString() && std::memchr(item.value->GetString(),0,item.value->GetStringLength()))
            return "JSON string contains a zero byte";
        if (item.value->IsObject()) {
            keys.clear();
            for (auto m = item.value->MemberBegin(); m != item.value->MemberEnd(); ++m) {
                if (std::memchr(m->name.GetString(),0,m->name.GetStringLength())) return "JSON key contains a zero byte";
                keys.emplace_back(m->name.GetString(), m->name.GetStringLength());
                stack.push_back({ &m->value, item.depth + 1 });
            }
            if (rejectDuplicateKeys) {
                std::sort(keys.begin(), keys.end());
                if (std::adjacent_find(keys.begin(), keys.end()) != keys.end()) return "JSON object repeats a key";
            }
        } else if (item.value->IsArray()) {
            for (const auto& child : item.value->GetArray()) stack.push_back({ &child, item.depth + 1 });
        }
    }
    return nullptr;
}

// Upper bound for one pack.json. Official manifests are a few tens of KiB.
inline constexpr std::size_t kMaxPackJsonBytes = 4u * 1024u * 1024u;

inline bool ParseSinglePackJson(
    const std::string& jsonText,
    PackRegistryEntry& outEntry,
    std::string_view fallbackFolder = "",
    std::string* outRejectReason = nullptr)
{
    if (jsonText.size() > kMaxPackJsonBytes) {
        if (outRejectReason) *outRejectReason = "pack.json is larger than 4 MiB";
        return false;
    }
    rapidjson::Document doc;
    // Iterative parsing keeps hostile nesting off the game thread's stack.
    if (jsonText.find('\0') != std::string::npos) {
        if (outRejectReason) *outRejectReason = "Unexpected zero byte in pack.json";
        return false;
    }
    std::string_view bytes=jsonText;
    if (bytes.starts_with("\xEF\xBB\xBF")) bytes.remove_prefix(3);
    doc.Parse<rapidjson::kParseIterativeFlag | rapidjson::kParseValidateEncodingFlag>(bytes.data(),bytes.size());
    if (doc.HasParseError() || !doc.IsObject()) {
        if (outRejectReason) *outRejectReason = "Malformed JSON syntax in pack.json";
        return false;
    }
    if (const char* shape = InspectJsonShape(doc, true)) {
        if (outRejectReason) *outRejectReason = std::string("pack.json rejected: ") + shape;
        return false;
    }
    return ParsePackEntryValue(doc, outEntry, fallbackFolder, outRejectReason);
}

inline bool CreateLinearThumbSrvFromDds(
    ID3D11Device* dev,
    const std::uint8_t* data,
    std::size_t size,
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& outSrv)
{
    if (!dev || !data || size < 4 + sizeof(agy_m2::DdsHeader)) return false;
    DXGI_FORMAT forceFmt = DXGI_FORMAT_UNKNOWN;
    if (std::memcmp(data, "DDS ", 4) == 0) {
        agy_m2::DdsHeader hdr{};
        std::memcpy(&hdr, data + 4, sizeof(hdr));
        if ((hdr.ddspf.flags & 0x4u) && hdr.ddspf.fourCC == 0x30315844u &&
            size >= 4 + sizeof(agy_m2::DdsHeader) + sizeof(agy_m2::DdsHeaderDX10))
        {
            agy_m2::DdsHeaderDX10 dx10{};
            std::memcpy(&dx10, data + 4 + sizeof(hdr), sizeof(dx10));
            if (dx10.dxgiFormat == DXGI_FORMAT_BC7_UNORM_SRGB) forceFmt = DXGI_FORMAT_BC7_UNORM;
            else if (dx10.dxgiFormat == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) forceFmt = DXGI_FORMAT_R8G8B8A8_UNORM;
        }
    }
    std::string err;
    return agy_m2::CreateSrvFromDdsBytes(dev, data, size, outSrv, err, forceFmt);
}

inline bool WriteRgba8PortraitDds(
    const fs::path& outPath,
    UINT width,
    UINT height,
    const std::uint8_t* rgbaBytes)
{
    if (!rgbaBytes || width == 0 || height == 0) return false;
    std::error_code ec;
    fs::create_directories(outPath.parent_path(), ec);
    if (fs::exists(outPath, ec)) {
        fs::path bak = outPath;
        bak += ".bak";
        fs::copy_file(outPath, bak, fs::copy_options::overwrite_existing, ec);
    }

    agy_m2::DdsHeader hdr{};
    hdr.size = 124u;
    hdr.flags = 0x1u | 0x2u | 0x4u | 0x1000u | 0x8u;
    hdr.height = height;
    hdr.width = width;
    hdr.pitchOrLinearSize = width * 4u;
    hdr.depth = 1u;
    hdr.mipMapCount = 1u;
    hdr.ddspf.size = 32u;
    hdr.ddspf.flags = 0x4u;
    hdr.ddspf.fourCC = 0x30315844u;
    hdr.caps = 0x1000u;

    agy_m2::DdsHeaderDX10 dx10{};
    dx10.dxgiFormat = static_cast<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM);
    dx10.resourceDimension = 3u;
    dx10.arraySize = 1u;

    fs::path pending=outPath;
    pending += ".tmp";
    std::ofstream ofs(pending, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write("DDS ", 4);
    ofs.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
    ofs.write(reinterpret_cast<const char*>(&dx10), sizeof(dx10));
    ofs.write(reinterpret_cast<const char*>(rgbaBytes), static_cast<std::streamsize>(width) * height * 4);
    ofs.close();
    if (ofs && ::MoveFileExW(pending.c_str(),outPath.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return true;
    fs::remove(pending,ec);
    return false;
}

class MultiPackRegistry {
public:
    using VirtualReaderFn = std::function<bool(const std::string& relPath, std::vector<std::uint8_t>& outBytes)>;
    using VirtualInspectorFn = std::function<bool(const std::string&, AssetInspection&)>;

    std::string                                     defaultPackId;
    std::vector<PackRegistryEntry>                  entries;
    std::unordered_map<std::string, LoadedHeadPack> loadedPacks;
    std::unordered_set<std::string>                 residentGeometryIds;
    std::uint64_t                                   geometryUseSequence=0,geometryGeneration=0;
    std::vector<ModularGroomEntry>                  modularHairs;
    std::vector<ModularGroomEntry>                  modularEyebrows;
    std::vector<ModularGroomEntry>                  modularEyelashes;
    std::vector<ModularGroomEntry>                  modularBeards;
    std::vector<std::string>                        rejectedPackWarnings;
    struct NameHash {
        using is_transparent=void;
        std::size_t operator()(std::string_view s) const noexcept {
            std::uint64_t h=14695981039346656037ull;
            for (const unsigned char c:s) h=(h^std::tolower(c))*1099511628211ull;
            return static_cast<std::size_t>(h);
        }
    };
    struct NameEqual {
        using is_transparent=void;
        bool operator()(std::string_view a,std::string_view b) const noexcept { return a==b || EqualsCI(a,b); }
    };
    struct NodeOwner { bool core=false; unsigned category=4; std::size_t index=0; };
    std::unordered_map<std::string,NodeOwner,NameHash,NameEqual> sceneNodes;
    std::unordered_map<std::string,std::size_t> entryPositions;
    bool sceneIndexesBuilt=false;
    std::array<std::size_t,4> indexedGroomCounts{};
    bool HaveCurrentGroomIndex() const noexcept {
        return sceneIndexesBuilt && indexedGroomCounts==std::array{modularHairs.size(),modularEyebrows.size(),
            modularEyelashes.size(),modularBeards.size()};
    }

    static fs::path DefaultPacksDiskDir() {
        wchar_t exeBuf[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, exeBuf, MAX_PATH) > 0) {
            const fs::path cand = fs::path(exeBuf).parent_path() / "Data" / "SKSE" / "Plugins" / "MetaHeadPacks";
            std::error_code ec;
            if (fs::exists(cand, ec)) return cand;
        }
        return fs::path("Data/SKSE/Plugins/MetaHeadPacks");
    }

    static bool ValidateRequiredPackAssetsInVfs(
        PackRegistryEntry& e,
        const VirtualReaderFn& readVfs,
        std::string& outRejectReason, bool validateBasesDuringLoad = false,
        const VirtualInspectorFn& inspector = {})
    {
        if (!readVfs) return true;
        static constexpr const char* kRequiredFiles[] = {
            "NeckBasis_G.bin",
            "SculptBasis.bin",
            "Canonical_NeckBridge_QuatLUT.bin",
            "Canonical_Albedo_Browless.dds",
            "Canonical_Makeup_Mask.dds",
            "Canonical_Normal_Gloss.dds",
            "Canonical_Soft.dds",
            "VanillaFaceUV_to_MetaUV.dds",
            "Eyes_Color.dds",
            "Eyes_Normal.dds",
            "preview_thumb.dds"
        };
        const std::string base = "SKSE\\Plugins\\MetaHeadPacks\\" + e.folder + "\\";
        std::vector<std::uint8_t> tmp;
        AssetInspection info;
        const auto inspect = [&](const std::string& path) {
            info = {};
            if (inspector) return inspector(path, info) && info.bytes > 0;
            tmp.clear();
            if (!readVfs(path, tmp) || tmp.empty()) return false;
            info.append(tmp.data(), tmp.size());
            return true;
        };
        for (const char* fn : kRequiredFiles) {
            // Registry admission reads and parses both complete bases before publishing the pack.
            if (validateBasesDuringLoad && (std::string_view(fn) == "NeckBasis_G.bin" || std::string_view(fn) == "SculptBasis.bin")) continue;
            if (!inspect(base + fn)) {
                outRejectReason = "Missing required standard asset '" + std::string(fn) + "' in " + base;
                return false;
            }
            const std::string_view name(fn);
            if (name == "Canonical_NeckBridge_QuatLUT.bin") {
                agy_m2::AgyQLutHeader h{};
                static_assert(sizeof(h) <= info.header.size());
                if (info.bytes >= sizeof(h)) std::memcpy(&h, info.header.data(), sizeof(h));
                if (!agy_m2::ValidNeckMaterialLookup(h, info.bytes)) {
                    outRejectReason = "Neck material lookup dimensions or payload do not match in " + base; return false;
                }
            }
            if (name == "Canonical_Albedo_Browless.dds" || name == "Canonical_Normal_Gloss.dds" ||
                name == "Canonical_Makeup_Mask.dds" || name == "Canonical_Soft.dds") {
                std::uint32_t dims[2]{};
                if (info.bytes >= 128) std::memcpy(dims, info.header.data()+12, sizeof(dims));
                if (dims[0] != 2048 || dims[1] != 2048 || std::memcmp(info.header.data(), "DDS ", 4) != 0) {
                    outRejectReason = "Expected 2048 x 2048 face sampling grid in " + base + fn; return false;
                }
            }
        }
        for (const auto& path:{e.staticFaceDiffuse,e.staticFaceNormal,e.staticEyesDiffuse}) {
            if (!inspect(path) || info.bytes<128) {outRejectReason="Missing static material "+path;return false;}
        }
        for (const auto& node:e.coreGeometryNodes) {
            const auto baseMesh="meshes\\MetaHeadPacks\\"+e.folder+"\\"+node;
            for (auto suffix:{".nif",".tri"}) {
                const auto path = baseMesh + suffix;
                if (node == e.faceGeometryNodeName && std::string_view(suffix) == ".nif") {
                    if (!readVfs(path, tmp) || tmp.size()<64) {outRejectReason="Missing core asset "+path;return false;}
                    e.faceNifSha256 = metahead::DigestAssetBytes(tmp.data(), tmp.size());
                } else if (!inspect(path) || info.bytes<64) {
                    outRejectReason="Missing core asset "+path;return false;
                }
            }
        }
        for (const auto& [key,part]:e.resourceParts) {
            if (std::find(e.coreGeometryNodes.begin(),e.coreGeometryNodes.end(),part.node)!=e.coreGeometryNodes.end()) {
                if (!part.morph) {outRejectReason="Core resource missing TRI declaration: "+part.node;return false;}
                continue;
            }
            const auto baseMesh="meshes\\MetaHeadPacks\\"+e.folder+"\\"+part.node;
            if (!inspect(baseMesh+".nif") || info.bytes<64 ||
                (part.morph && (!inspect(baseMesh+".tri") || info.bytes<64))) {
                outRejectReason="Missing resource mesh or morph: "+baseMesh;return false;
            }
        }
        return true;
    }

    void RebuildAggregatedModularGrooms() {
        modularHairs.clear();
        modularEyebrows.clear();
        modularEyelashes.clear();
        modularBeards.clear();
        for (const auto& e : entries) {
            modularHairs.insert(modularHairs.end(), e.hairs.begin(), e.hairs.end());
            modularEyebrows.insert(modularEyebrows.end(), e.eyebrows.begin(), e.eyebrows.end());
            modularEyelashes.insert(modularEyelashes.end(), e.eyelashes.begin(), e.eyelashes.end());
            modularBeards.insert(modularBeards.end(), e.beards.begin(), e.beards.end());
        }
        sceneNodes.clear();
        entryPositions.clear();
        for (std::size_t i=0;i<entries.size();++i) {
            const auto& e=entries[i];
            entryPositions.emplace(e.packId,i);
            for (const auto* n:{&e.faceGeometryNodeName,&e.eyesGeometryNodeName})
                if (!n->empty()) sceneNodes[*n].core=true;
            for (const auto& n:e.coreGeometryNodes) if (!n.empty()) sceneNodes[n].core=true;
        }
        for (unsigned cat=0;cat<4;++cat) {
            const auto& list=GetModularGrooms(static_cast<GroomCategory>(cat));
            for (std::size_t i=0;i<list.size();++i) {
                auto bind=[&](const std::string& name){
                    if (name.empty()) return;
                    auto& row=sceneNodes[name];
                    if (row.category==4) {row.category=cat; row.index=i;}
                };
                bind(list[i].scalpNode);
                for (const auto& n:list[i].geometryNodes) bind(n);
                for (const auto& n:list[i].staticFallbackGeometryNodes) bind(n);
            }
        }
        indexedGroomCounts={modularHairs.size(),modularEyebrows.size(),modularEyelashes.size(),modularBeards.size()};
        sceneIndexesBuilt=true;
    }

    void RemoveHeadsWithMissingCarrier() {
        std::erase_if(entries,[this](const auto& entry) {
            if (entry.resourceParts.empty()) return false;
            rejectedPackWarnings.emplace_back("["+entry.packId+"] Enable "+kResourceCarrier+" from the framework in MO2");
            loadedPacks.erase(entry.packId);
            residentGeometryIds.erase(entry.packId);
            return true;
        });
        RebuildAggregatedModularGrooms();
        defaultPackId=entries.empty() ? "" : entries.front().packId;
    }

    // Discovery of resource heads and legacy plugin-backed heads:
    //   - Scans `SKSE/Plugins/MetaHeadPacks/<folder>/pack.json`
    //   - Rejects any legacy/malformed/incomplete pack and records `rejectedPackWarnings`
    //   - Cleanly succeeds with `0` packs when only the pure framework is installed!
    bool InitializeFromVFS(
        const VirtualReaderFn& readVfs,
        std::string& outErr,
        const fs::path& customPacksDiskDir = {},
        const VirtualInspectorFn& inspector = {},
        std::size_t initialGeometryLimit = std::numeric_limits<std::size_t>::max())
    {
        outErr.clear();
        defaultPackId.clear();
        entries.clear();
        loadedPacks.clear();
        residentGeometryIds.clear();
        geometryUseSequence=0;
        ++geometryGeneration;
        modularHairs.clear();
        modularEyebrows.clear();
        modularEyelashes.clear();
        modularBeards.clear();
        rejectedPackWarnings.clear();

        std::unordered_map<std::string, std::size_t> seenById;
        const fs::path scanDir = customPacksDiskDir.empty() ? DefaultPacksDiskDir() : customPacksDiskDir;
        std::error_code ec;
        if (!scanDir.empty() && fs::exists(scanDir, ec) && fs::is_directory(scanDir, ec)) {
            std::vector<fs::path> subDirs;
            try {
                // Non-throwing increment: an unreadable entry ends the scan instead of the game.
                fs::directory_iterator it(scanDir, fs::directory_options::skip_permission_denied, ec);
                for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
                    if (it->is_directory(ec)) subDirs.push_back(it->path());
                }
            } catch (...) {
                rejectedPackWarnings.push_back("[MetaHeadPacks] The pack directory could not be listed completely");
            }
            std::sort(subDirs.begin(), subDirs.end());

            for (const fs::path& subPath : subDirs) {
                // Pack folders are ASCII IDs. Convert from UTF-16 without the code page,
                // so a folder named with emoji or CJK is reported instead of throwing.
                const std::wstring wideName = subPath.filename().wstring();
                std::string folderName;
                folderName.reserve(wideName.size());
                bool asciiName = true;
                for (const wchar_t ch : wideName) {
                    if (ch == 0 || ch > 0x7F) { asciiName = false; break; }
                    folderName.push_back(static_cast<char>(ch));
                }
                if (!asciiName) {
                    rejectedPackWarnings.push_back("[non-ASCII folder] Pack directory names must be ASCII pack IDs");
                    continue;
                }
                if (folderName.empty() || folderName[0] == '.') continue;
                if (!IsSafePackId(folderName)) {
                    rejectedPackWarnings.push_back("[" + folderName + "] Unsafe pack directory name");
                    continue;
                }
                try {
                std::vector<std::uint8_t> pjBytes;
                const std::string vfsPackJson = "SKSE\\Plugins\\MetaHeadPacks\\" + folderName + "\\pack.json";
                bool gotJson = (readVfs && readVfs(vfsPackJson, pjBytes));
                if (!gotJson) {
                    const fs::path diskJson = subPath / "pack.json";
                    if (fs::exists(diskJson, ec)) {
                        std::ifstream ifs(diskJson, std::ios::binary | std::ios::ate);
                        if (ifs) {
                            const auto sz = ifs.tellg();
                            if (sz > 0 && sz <= 4 * 1024 * 1024) {
                                pjBytes.resize(static_cast<std::size_t>(sz));
                                ifs.seekg(0);
                                ifs.read(reinterpret_cast<char*>(pjBytes.data()), sz);
                                gotJson = static_cast<bool>(ifs);
                            }
                        }
                    }
                }
                if (!gotJson || pjBytes.empty()) {
                    rejectedPackWarnings.push_back("[" + folderName + "] Missing pack.json");
                    continue;
                }

                const std::string txt(reinterpret_cast<const char*>(pjBytes.data()), pjBytes.size());
                PackRegistryEntry e{};
                std::string rejectWhy;
                if (!ParseSinglePackJson(txt, e, folderName, &rejectWhy)) {
                    rejectedPackWarnings.push_back("[" + folderName + "] " + rejectWhy);
                    continue;
                }
                if (e.folder != folderName || e.packId != folderName) {
                    rejectedPackWarnings.push_back("[" + folderName + "] Directory, folder and pack_id must match");
                    continue;
                }

                if (!ValidateRequiredPackAssetsInVfs(e, readVfs, rejectWhy, true, inspector)) {
                    rejectedPackWarnings.push_back("[" + e.packId + "] " + rejectWhy);
                    continue;
                }

                auto it = seenById.find(e.packId);
                if (it == seenById.end()) {
                    seenById.emplace(e.packId, entries.size());
                    entries.push_back(std::move(e));
                } else {
                    entries[it->second] = std::move(e);
                }
                } catch (const std::exception& ex) {
                    // One malformed pack never stops discovery of the others.
                    rejectedPackWarnings.push_back("[" + folderName + "] Pack could not be read: " + ex.what());
                } catch (...) {
                    rejectedPackWarnings.push_back("[" + folderName + "] Pack could not be read");
                }
            }
        }

        std::sort(entries.begin(), entries.end(), [](const PackRegistryEntry& a, const PackRegistryEntry& b) {
            if (a.sortOrder != b.sortOrder) return a.sortOrder < b.sortOrder;
            return a.packId < b.packId;
        });

        std::vector<PackRegistryEntry> validEntries;
        validEntries.reserve(entries.size());
        std::unordered_map<std::string,std::vector<std::string>> validatedPartNames;
        for (const auto& e : entries) {
            LoadedHeadPack lp{};
            lp.meta = e;
            loadedPacks.emplace(e.packId, std::move(lp));
            std::string geomErr;
            bool geometryReady = false;
            const bool admissionOnly = validEntries.size() >= initialGeometryLimit;
            try {
                geometryReady = EnsureGeometryLoaded(e.packId,readVfs,geomErr,admissionOnly,
                    entries.size()>initialGeometryLimit);
            } catch (const std::exception& ex) {
                geomErr = std::string("Geometry basis could not be read: ") + ex.what();
            } catch (...) {
                geomErr = "Geometry basis could not be read";
            }
            if (!geometryReady) {
                rejectedPackWarnings.push_back("[" + e.packId + "] " + geomErr);
                loadedPacks.erase(e.packId);
                continue;
            }
            const auto& gp = loadedPacks[e.packId].geomPack;
            if (gp.parts.empty() || gp.parts[0].restPos.size() != gp.renderVertexClass.size() ||
                gp.parts[0].restPos.size() < 1000u || gp.parts[0].restPos.size() > 65535u) {
                rejectedPackWarnings.push_back(
                    "[" + e.packId + "] Non-standard Face topology vertex count (" +
                    std::to_string(gp.parts.empty() ? 0u : gp.parts[0].restPos.size()) + ")");
                loadedPacks.erase(e.packId);
                continue;
            }
            if (gp.parts.front().name != e.faceGeometryNodeName ||
                !std::all_of(e.coreGeometryNodes.begin(), e.coreGeometryNodes.end(), [&](const auto& name) {
                    return std::count_if(gp.parts.begin(), gp.parts.end(), [&](const auto& part) { return part.name == name; }) == 1;
                })) {
                rejectedPackWarnings.push_back("[" + e.packId + "] Manifest core node names differ from the sculpt bind table");
                loadedPacks.erase(e.packId);
                continue;
            }
            auto& names=validatedPartNames[e.packId];
            for (const auto& part:gp.parts) names.push_back(part.name);
            if (admissionOnly) loadedPacks.at(e.packId).geomPack = {};
            validEntries.push_back(e);
        }

        // A FaceGen graph identifies geometry by its shape name. Reserve names across packs
        // before publishing any selection so a brow from one pack cannot classify another.
        // Prefer an existing v6 author's shapes, then a stable ID (independent of gallery/MO2 order).
        std::vector<const PackRegistryEntry*> byOwner;
        for (const auto& e:validEntries) byOwner.push_back(&e);
        std::sort(byOwner.begin(),byOwner.end(),[](const auto* a,const auto* b) {
            if (a->resourceParts.empty()!=b->resourceParts.empty()) return a->resourceParts.empty();
            return a->packId<b->packId;
        });
        std::map<std::string,std::string> owners;
        for (auto* candidate:byOwner) {
            const auto& e=*candidate;
            std::set<std::string> names;
            auto remember=[&](std::string name) {
                std::transform(name.begin(),name.end(),name.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
                if (!name.empty()) names.insert(std::move(name));
            };
            for (const auto& name:validatedPartNames.at(e.packId)) remember(name);
            for (const auto& [key,part]:e.resourceParts) remember(part.node);
            for (auto list:{&e.hairs,&e.eyebrows,&e.eyelashes,&e.beards}) {
                for (const auto& g:*list) {
                    for (const auto& n:g.geometryNodes) remember(n);
                    for (const auto& n:g.staticFallbackGeometryNodes) remember(n);
                }
            }
            std::string conflict;
            for (const auto& n:names) {
                // Old saves and v6 plugins retain the historical owners of published names.
                static constexpr std::pair<std::string_view, std::string_view> legacyNamespaces[]{
#include "../../include/MetaHeadStudio/LegacyNodeNamespaces.inc"
                };
                for (const auto& [prefix, owner] : legacyNamespaces) {
                    if (n.starts_with(prefix) && e.packId != owner) { conflict = owner; break; }
                }
                if (conflict.empty()) {
                    if (auto it = owners.find(n); it != owners.end()) conflict = it->second;
                }
                if (!conflict.empty()) {
                    rejectedPackWarnings.push_back("["+e.packId+"] Shape '"+n+"' already belongs to pack '"+conflict+"'. Use this pack's own node prefix.");
                    loadedPacks.erase(e.packId);
                    break;
                }
            }
            if (conflict.empty()) for (const auto& n:names) owners.emplace(n,e.packId);
        }
        std::erase_if(validEntries,[&](const auto& e){return !loadedPacks.contains(e.packId);});
        std::erase_if(residentGeometryIds,[&](const auto& id){return !loadedPacks.contains(id);});
        entries = std::move(validEntries);
        RebuildAggregatedModularGrooms();
        if (!entries.empty()) {
            defaultPackId = entries.front().packId;
        }
        return true;
    }

    // Keep a small number of unselected heads warm. All bases are still fully decoded and their
    // namespace reserved at admission. Already mounted packs stay resident for scene-worker leases.
    static constexpr std::size_t initialResidentHeadCount = 3;

    std::string ReleaseOneUnusedGeometry() {
        if (residentGeometryIds.size()<=initialResidentHeadCount) return {};
        LoadedHeadPack* oldest=nullptr;
        std::size_t unused=0;
        for (const auto& id:residentGeometryIds) {
            auto it=loadedPacks.find(id);
            if (it==loadedPacks.end()) continue;
            auto& pack=it->second;
            if (!pack.geometryLease || pack.geometryLease.use_count()!=1) continue;
            ++unused;
            if (!oldest || pack.lastGeometryUse<oldest->lastGeometryUse) oldest=&pack;
        }
        if (unused<=initialResidentHeadCount) return {};
        const auto id=oldest->meta.packId;
        oldest->ReleaseGeometryPayload();
        residentGeometryIds.erase(id);
        return id;
    }

    bool EnsureGeometryLoaded(const std::string& packId, const VirtualReaderFn& readVfs, std::string& outErr,
                              bool admissionOnly=false,bool recordDigest=false) {
        auto it = loadedPacks.find(packId);
        if (it == loadedPacks.end()) {
            outErr = "Unknown packId: " + packId;
            return false;
        }
        if (it->second.geomLoaded && it->second.geomPack.loaded) {
            it->second.lastGeometryUse=++geometryUseSequence;
            return true;
        }

        const std::string base = "SKSE\\Plugins\\MetaHeadPacks\\" + it->second.meta.folder + "\\";
        struct PartialLoad {
            LoadedHeadPack& pack;
            bool oldPsd;
            bool keep=false;
            ~PartialLoad() { if (!keep) {pack.ReleaseGeometryPayload();pack.hasValidatedNeckPsd=oldPsd;} }
        } partial{it->second,it->second.hasValidatedNeckPsd};
        std::vector<std::uint8_t> neckB, sculptB;
        if (!readVfs(base + "NeckBasis_G.bin", neckB) || !readVfs(base + "SculptBasis.bin", sculptB)) {
            outErr = "Missing NeckBasis_G.bin or SculptBasis.bin in " + base;
            return false;
        }
        auto& admitted=it->second.admittedBasisHashes;
        if (!admissionOnly && !recordDigest && !admitted[0].empty()) {
            const auto& meta=it->second.meta;
            const auto facePath="meshes\\MetaHeadPacks\\"+meta.folder+"\\"+meta.faceGeometryNodeName+".nif";
            std::vector<std::uint8_t> faceBytes;
            if (!readVfs(facePath,faceBytes) || faceBytes.empty() ||
                metahead::DigestAssetBytes(faceBytes.data(),faceBytes.size())!=meta.faceNifSha256) {
                outErr="Face mesh changed after registry admission for "+packId;
                return false;
            }
        }
        if (admissionOnly || recordDigest || !admitted[0].empty()) {
            std::array hashes{metahead::DigestAssetBytes(neckB.data(),neckB.size()),
                              metahead::DigestAssetBytes(sculptB.data(),sculptB.size())};
            if (!admitted[0].empty() && hashes!=admitted) {
                outErr="Geometry basis changed after registry admission for "+packId;
                return false;
            }
            if (admitted[0].empty()) admitted=std::move(hashes);
        }
        if (!it->second.geomPack.LoadFromMemory(neckB.data(), neckB.size(), sculptB.data(), sculptB.size(), outErr)) {
            return false;
        }
        // The gallery advertises neck pose support even before this particular head is worn.
        std::vector<std::uint8_t> psdBytes;
        it->second.neckMusclePsd={};
        if (!it->second.geomPack.parts.empty() && readVfs(base+"NeckMusclePSD.bin",psdBytes)) {
            std::string psdErr;
            it->second.neckMusclePsd.LoadForGeometry(psdBytes.data(),psdBytes.size(),it->second.geomPack,psdErr);
        }
        it->second.hasValidatedNeckPsd=it->second.neckMusclePsd.loaded;
        if (admissionOnly) {
            it->second.neckMusclePsd={};
            partial.keep=true;
            return true;
        }
        if (!it->second.geomPack.parts.empty()) {
            const auto& face=it->second.geomPack.parts.front().restPos;
            ComputeBindSpaceHeadMetrics(face.data(),face.size(),nullptr,it->second.meta.estimatedHeadMetrics);
        }
        // Calibrate against the actual delivered sculpt, including packs that
        // declare descriptive dimensions but no per-channel response.
        HeadAnatomyMetrics measured{};
        std::vector<std::uint8_t> faceTri;
        const auto& metadata=it->second.meta;
        if (!metadata.faceGeometryNodeName.empty()) {
            const bool read=readVfs("meshes\\MetaHeadPacks\\"+metadata.packId+"\\"+metadata.faceGeometryNodeName+".tri",faceTri);
            if (!recordDigest && !admitted[0].empty() && (!read || faceTri.size()<64)) {
                outErr="Required face morph disappeared after registry admission for "+packId;
                return false;
            }
        }
        it->second.hairFaceAnchors=ReadHairFaceAnchors(faceTri,it->second.geomPack.renderVertexClass);
        std::vector<std::uint16_t> faceTriangles,sectionTriangles;
        if (!it->second.geomPack.parts.empty()) {
            const auto& positions=it->second.geomPack.parts.front().restPos;
            const auto& classes=it->second.geomPack.renderVertexClass;
            sectionTriangles=NeckSectionTriangles(faceTri,positions,classes,&faceTriangles);
            it->second.geomPack.earAperture.build(positions,faceTriangles,it->second.geomPack.scalpToHeadRender);
            it->second.geomPack.lowerNeck.build(positions,classes,sectionTriangles,it->second.geomPack.scalpToHeadRender);
            it->second.cranialTriangles=CranialSurfaceTriangles(positions,faceTriangles,&it->second.lowerHairContactTriangles);
            it->second.hairSkinProfile=HairClearanceProfile::Build(positions,classes,sectionTriangles,faceTriangles);
        }
        if (DerivePackHeadMetrics(it->second.geomPack,measured,sectionTriangles))
            it->second.meta.packHeadMetrics=measured;
        std::vector<std::uint8_t> lashBytes;
        if (readVfs(base+"LashRoots.bin",lashBytes))
            ReadLashRoots(lashBytes,packId,it->second.geomPack,it->second.lashRootNode,it->second.lashRoots,&it->second.lashPose);
        it->second.geometryLease=std::make_shared<const std::uint8_t>(0);
        it->second.lastGeometryUse=++geometryUseSequence;
        residentGeometryIds.insert(packId);
        it->second.geomLoaded = true;
        partial.keep=true;
        return true;
    }

    bool LoadSinglePackThumb(
        LoadedHeadPack& lp,
        ID3D11Device* dev,
        const VirtualReaderFn& readVfs,
        const fs::path& userPortraitsDir = {}) try
    {
        if (!dev) return false;
        // A published Studio snapshot owns the SRV until its render frame completes.
        lp.previewThumbSrv.Reset();
        lp.hasUserPortraitOverride = false;

        if (!userPortraitsDir.empty() && IsSafePackId(lp.meta.packId)) {
            std::error_code ec;
            const fs::path ovrPath = userPortraitsDir / (lp.meta.packId + ".dds");
            if (fs::exists(ovrPath, ec)) {
                std::ifstream ifs(ovrPath, std::ios::binary | std::ios::ate);
                if (ifs) {
                    const auto sz = ifs.tellg();
                    // The in-game writer produces at most 768x768 RGBA. Allow larger
                    // custom portraits (including a full 2K RGBA mip chain), but do
                    // not allocate from an untrusted or accidentally replaced file.
                    constexpr std::streamoff maxPortraitBytes = 24 * 1024 * 1024;
                    if (sz > 148 && sz <= maxPortraitBytes) {
                        std::vector<std::uint8_t> ovrB(static_cast<std::size_t>(sz));
                        ifs.seekg(0);
                        if (ifs.read(reinterpret_cast<char*>(ovrB.data()), sz) &&
                            CreateLinearThumbSrvFromDds(dev, ovrB.data(), ovrB.size(), lp.previewThumbSrv) &&
                            lp.previewThumbSrv)
                        {
                            lp.hasUserPortraitOverride = true;
                            return true;
                        }
                    }
                }
            }
        }

        const std::string base = "SKSE\\Plugins\\MetaHeadPacks\\" + lp.meta.folder + "\\";
        std::vector<std::uint8_t> thumbB;
        if (readVfs && readVfs(base + "preview_thumb.dds", thumbB) && !thumbB.empty()) {
            return CreateLinearThumbSrvFromDds(dev, thumbB.data(), thumbB.size(), lp.previewThumbSrv) &&
                   static_cast<bool>(lp.previewThumbSrv);
        }
        return false;
    } catch (const std::bad_alloc&) {
        lp.previewThumbSrv.Reset();
        lp.hasUserPortraitOverride = false;
        return false;
    }

    bool ReloadPackThumbnail(
        const std::string& packId,
        ID3D11Device* dev,
        const VirtualReaderFn& readVfs,
        const fs::path& userPortraitsDir = {})
    {
        auto it = loadedPacks.find(packId);
        if (it == loadedPacks.end() || !dev) return false;
        return LoadSinglePackThumb(it->second, dev, readVfs, userPortraitsDir);
    }

    bool EnsureGpuPackLoaded(
        const std::string& packId,
        ID3D11Device* dev,
        const VirtualReaderFn& readVfs,
        std::string& outErr,
        bool keepSkinChart=false)
    {
        auto it = loadedPacks.find(packId);
        if (it == loadedPacks.end()) {
            outErr = "Unknown packId: " + packId;
            return false;
        }
        if (!dev) {
            outErr = "Null D3D11 device";
            return false;
        }
        const std::string base = "SKSE\\Plugins\\MetaHeadPacks\\" + it->second.meta.folder + "\\";
        if (!it->second.eyeColorSrv) {
            std::vector<std::uint8_t> eyeColB;
            if (readVfs(base + "Eyes_Color.dds", eyeColB) && !eyeColB.empty()) {
                std::string eyeErr;
                const bool loadedEye =
                    agy_m2::CreateSrvFromDdsBytes(dev, eyeColB.data(), eyeColB.size(), it->second.eyeColorSrv, eyeErr, DXGI_FORMAT_BC7_UNORM) ||
                    agy_m2::CreateSrvFromDdsBytes(dev, eyeColB.data(), eyeColB.size(), it->second.eyeColorSrv, eyeErr, DXGI_FORMAT_UNKNOWN);
                if (loadedEye && it->second.eyeColorSrv) {
                    Microsoft::WRL::ComPtr<ID3D11Resource> res;
                    it->second.eyeColorSrv->GetResource(&res);
                    if (res) (void)res.As(&it->second.eyeColorTex);
                }
            }
        }
        if (!it->second.eyeNormalSrv) {
            std::vector<std::uint8_t> eyeNrmB;
            if (readVfs(base + "Eyes_Normal.dds", eyeNrmB) && !eyeNrmB.empty()) {
                std::string eyeErr;
                const bool loadedEyeN =
                    agy_m2::CreateSrvFromDdsBytes(dev, eyeNrmB.data(), eyeNrmB.size(), it->second.eyeNormalSrv, eyeErr, DXGI_FORMAT_BC7_UNORM) ||
                    agy_m2::CreateSrvFromDdsBytes(dev, eyeNrmB.data(), eyeNrmB.size(), it->second.eyeNormalSrv, eyeErr, DXGI_FORMAT_UNKNOWN);
                if (loadedEyeN && it->second.eyeNormalSrv) {
                    Microsoft::WRL::ComPtr<ID3D11Resource> res;
                    it->second.eyeNormalSrv->GetResource(&res);
                    if (res) (void)res.As(&it->second.eyeNormalTex);
                }
            }
        }
        if (it->second.gpuLoaded && it->second.gpuPack.loaded) {
            auto& pack=it->second.gpuPack;
            if (keepSkinChart && !pack.triedSkinChart) {
                pack.triedSkinChart=true;
                std::vector<std::uint8_t> lut,uv;
                if (readVfs(base+"Canonical_NeckBridge_QuatLUT.bin",lut) && readVfs(base+"VanillaFaceUV_to_MetaUV.dds",uv))
                    pack.skinChart=metahead::advanced::makeChart(lut,std::move(uv));
            }
            return true;
        }
        const bool ok = it->second.gpuPack.LoadFromVirtualFiles(dev, [&](const char* name, std::vector<std::uint8_t>& bytes) {
            return readVfs(base + name, bytes);
        }, outErr,keepSkinChart);
        if (!ok) return false;
        it->second.gpuLoaded = true;
        return true;
    }

    [[nodiscard]] bool HasUnusedGpuPack(const std::unordered_set<std::string>& activePackIds) const noexcept {
        for (const auto& [pid, lp] : loadedPacks) {
            if ((lp.gpuLoaded || lp.gpuPack.loaded) && !activePackIds.contains(pid)) return true;
        }
        return false;
    }

    // Releases heavy CanonicalPackGPU (~55 MiB VRAM/pack) for packs with zero currently loaded
    // actors while keeping geometry, metadata, and lightweight Studio thumbnails resident.
    // Re-loads seamlessly on demand if an actor later mounts that pack (0% visual impact).
    std::size_t ReleaseUnusedGpuPacks(const std::unordered_set<std::string>& activePackIds) noexcept {
        std::size_t evicted = 0u;
        for (auto& [pid, lp] : loadedPacks) {
            if (!lp.gpuLoaded && !lp.gpuPack.loaded) continue;
            if (activePackIds.contains(pid)) continue;
            lp.gpuPack.Reset();
            lp.gpuLoaded = false;
            ++evicted;
        }
        return evicted;
    }

    void AdvanceGalleryThumbnail(
        std::size_t& next,
        ID3D11Device* dev,
        const VirtualReaderFn& readVfs,
        const fs::path& userPortraitsDir = {})
    {
        if (!dev || next >= entries.size()) return;
        // The catalog order also determines the order of head cards. Consume
        // missing or invalid previews once per opening so later cards can load.
        auto it = loadedPacks.find(entries[next++].packId);
        if (it != loadedPacks.end() && !it->second.previewThumbSrv) {
            LoadSinglePackThumb(it->second, dev, readVfs, userPortraitsDir);
        }
    }

    LoadedHeadPack* FindLoaded(const std::string& packId) noexcept {
        if (!packId.empty()) {
            auto it = loadedPacks.find(packId);
            if (it != loadedPacks.end()) return &it->second;
        }
        if (!defaultPackId.empty()) {
            auto itDef = loadedPacks.find(defaultPackId);
            if (itDef != loadedPacks.end()) return &itDef->second;
        }
        return nullptr;
    }

    const LoadedHeadPack* FindLoadedExact(const std::string& packId) const noexcept {
        auto it = loadedPacks.find(packId);
        return (it != loadedPacks.end()) ? &it->second : nullptr;
    }

    const PackRegistryEntry* FindEntry(const std::string& packId) const noexcept {
        if (packId.empty()) return nullptr;
        if (sceneIndexesBuilt && entryPositions.size()==entries.size()) {
            const auto pos=entryPositions.find(packId);
            if (pos!=entryPositions.end() && pos->second<entries.size() && entries[pos->second].packId==packId)
                return &entries[pos->second];
            if (pos==entryPositions.end()) return nullptr;
        }
        for (const auto& e : entries) {
            if (e.packId == packId) return &e;
        }
        return nullptr;
    }

    const PackRegistryEntry* FindDefaultEntryForGender(std::string_view genderCode) const noexcept {
        if (!genderCode.empty()) {
            for (const auto& e : entries) {
                if (e.gender == genderCode) return &e;
            }
        }
        return FindEntry(defaultPackId);
    }

    static bool EqualsCI(std::string_view a, std::string_view b) noexcept {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
                return false;
            }
        }
        return true;
    }

    const std::vector<ModularGroomEntry>& GetModularGrooms(GroomCategory cat) const noexcept {
        switch (cat) {
            case GroomCategory::kHair:    return modularHairs;
            case GroomCategory::kEyebrow: return modularEyebrows;
            case GroomCategory::kEyelash: return modularEyelashes;
            case GroomCategory::kBeard:   return modularBeards;
        }
        return modularHairs;
    }

    const ModularGroomEntry* FindModularGroom(GroomCategory cat, std::string_view key) const noexcept {
        if (key.empty()) return nullptr;
        for (const auto& g : GetModularGrooms(cat)) {
            if (EqualsCI(g.groomKey, key) || EqualsCI(g.groomId, key)) {
                return &g;
            }
        }
        return nullptr;
    }

    const ModularGroomEntry* FindModularGroomByGeometryNode(std::string_view nodeName) const noexcept {
        if (nodeName.empty()) return nullptr;
        if (HaveCurrentGroomIndex()) {
            const auto it=sceneNodes.find(nodeName);
            if (it==sceneNodes.end() || it->second.category==4) return nullptr;
            return &GetModularGrooms(static_cast<GroomCategory>(it->second.category))[it->second.index];
        }
        const std::vector<ModularGroomEntry>* lists[4] = {
            &modularHairs, &modularEyebrows, &modularEyelashes, &modularBeards
        };
        for (const auto* lst : lists) {
            for (const auto& g : *lst) {
                if (!g.scalpNode.empty() && EqualsCI(nodeName, g.scalpNode)) return &g;
                for (const auto& gn : g.geometryNodes) {
                    if (EqualsCI(nodeName, gn)) return &g;
                }
                for (const auto& gn : g.staticFallbackGeometryNodes) {
                    if (EqualsCI(nodeName, gn)) return &g;
                }
            }
        }
        return nullptr;
    }

    enum class HeadSurface { other, face, eyes };

    static HeadSurface HeadSurfaceFor(const PackRegistryEntry& pack, std::string_view node) noexcept {
        if (!node.empty() && EqualsCI(node, pack.faceGeometryNodeName)) return HeadSurface::face;
        if (!node.empty() && EqualsCI(node, pack.eyesGeometryNodeName)) return HeadSurface::eyes;
        return HeadSurface::other;
    }

    bool IsRegisteredCoreGeometryName(std::string_view nodeName) const noexcept {
        if (nodeName.empty()) return false;
        if (sceneIndexesBuilt && entryPositions.size()==entries.size()) {
            const auto it=sceneNodes.find(nodeName);
            return it!=sceneNodes.end() && it->second.core;
        }
        for (const auto& e : entries) {
            if (EqualsCI(nodeName, e.faceGeometryNodeName) || EqualsCI(nodeName, e.eyesGeometryNodeName)) return true;
            for (const auto& cn : e.coreGeometryNodes) {
                if (EqualsCI(nodeName, cn)) return true;
            }
        }
        return false;
    }

    bool IsRegisteredCarrierGeometryName(std::string_view nodeName) const noexcept {
        return IsRegisteredCoreGeometryName(nodeName) || (FindModularGroomByGeometryNode(nodeName) != nullptr);
    }

    bool IsRegisteredCarrierHeadPartForm(std::string_view pluginName, std::uint32_t localFid, std::string_view editorId) const noexcept {
        if (EqualsCI(pluginName,kResourceCarrier)) return true;
        const std::uint32_t lf = localFid & 0x00FFFFFFu;
        for (const auto& e : entries) {
            if (!pluginName.empty() && !EqualsCI(pluginName,e.corePlugin)) continue;
            if (!pluginName.empty() && EqualsCI(pluginName, e.corePlugin) && lf != 0u) {
                if (lf == e.faceLocalFormID || lf == e.eyesLocalFormID) return true;
            }
            if (!editorId.empty() && (EqualsCI(editorId, e.faceGeometryNodeName) || EqualsCI(editorId, e.eyesGeometryNodeName))) {
                return true;
            }
            if (!editorId.empty()) {
                for (const auto& cn : e.coreGeometryNodes) {
                    if (EqualsCI(editorId, cn)) return true;
                }
            }
        }
        const std::vector<ModularGroomEntry>* lists[4] = {
            &modularHairs, &modularEyebrows, &modularEyelashes, &modularBeards
        };
        for (const auto* lst : lists) {
            for (const auto& g : *lst) {
                if (!pluginName.empty() && !EqualsCI(pluginName,g.plugin)) continue;
                if (!pluginName.empty() && EqualsCI(pluginName, g.plugin) && lf != 0u &&
                    (lf == g.localFormID || lf == g.staticFallbackLocalFormID)) {
                    return true;
                }
                if (!editorId.empty()) {
                    for (const auto& gn : g.geometryNodes) {
                        if (EqualsCI(editorId, gn)) return true;
                    }
                    for (const auto& gn : g.staticFallbackGeometryNodes) {
                        if (EqualsCI(editorId, gn)) return true;
                    }
                }
            }
        }
        return false;
    }
};

// ============================================================================
// Dynamic Pack-Lifecycle Sanitization (Zero Orphan Assets on Pack Uninstall)
// ============================================================================
inline void SanitizeModularGroomSelectionsAgainstRegistry(
    const MultiPackRegistry& reg,
    const PackRegistryEntry& pEntry,
    ActorCustomizationState& st)
{
    // Strict Pack-Lifecycle Cleanup: if a modular groom's source HeadPack was uninstalled,
    // NEVER hijack another random HeadPack's asset (`modularHairs.front()`)! Fall back ONLY
    // to `pEntry`'s own default groom (if still installed), otherwise revert that slot to vanilla/bare!
    st.SyncHairFlags();
    if (st.hairMode == 0u && !st.selectedModularHairKey.empty()) {
        for (const auto& hair : reg.GetModularGrooms(GroomCategory::kHair)) {
            if (std::any_of(hair.previousHairKeys.begin(),hair.previousHairKeys.end(),
                [&](const auto& key){return reg.EqualsCI(key,st.selectedModularHairKey);})) {
                st.selectedModularHairKey=hair.groomKey;
                break;
            }
        }
    }
    if (st.hairMode == 0u &&
        !reg.FindModularGroom(GroomCategory::kHair, st.selectedModularHairKey))
    {
        if (!pEntry.defaultEquippedHairKey.empty() &&
            reg.FindModularGroom(GroomCategory::kHair, pEntry.defaultEquippedHairKey))
        {
            st.selectedModularHairKey = pEntry.defaultEquippedHairKey;
        } else {
            st.selectedModularHairKey.clear();
            st.hairMode = 2u;
            st.showMetaHair = false;
        }
    }
    if (st.eyebrowMode == 0u &&
        !reg.FindModularGroom(GroomCategory::kEyebrow, st.selectedModularEyebrowKey))
    {
        if (!pEntry.defaultEquippedEyebrowKey.empty() &&
            reg.FindModularGroom(GroomCategory::kEyebrow, pEntry.defaultEquippedEyebrowKey))
        {
            st.selectedModularEyebrowKey = pEntry.defaultEquippedEyebrowKey;
        } else {
            st.selectedModularEyebrowKey.clear();
            st.eyebrowMode = 2u;
        }
    }
    if (st.eyelashMode == 0u &&
        !reg.FindModularGroom(GroomCategory::kEyelash, st.selectedModularEyelashKey))
    {
        if (!pEntry.defaultEquippedEyelashKey.empty() &&
            reg.FindModularGroom(GroomCategory::kEyelash, pEntry.defaultEquippedEyelashKey))
        {
            st.selectedModularEyelashKey = pEntry.defaultEquippedEyelashKey;
        } else {
            st.selectedModularEyelashKey.clear();
            st.eyelashMode = 1u;
        }
    }
    if (st.beardMode == 0u &&
        !reg.FindModularGroom(GroomCategory::kBeard, st.selectedModularBeardKey))
    {
        if (!pEntry.defaultEquippedBeardKey.empty() &&
            reg.FindModularGroom(GroomCategory::kBeard, pEntry.defaultEquippedBeardKey))
        {
            st.selectedModularBeardKey = pEntry.defaultEquippedBeardKey;
        } else {
            st.selectedModularBeardKey.clear();
            st.beardMode = 2u;
            st.facialHairMode = 2u;
        }
    }
}

inline bool ShouldHideStudioHair(bool show,std::uint32_t hairMode,std::uint32_t policy,bool autoHide,bool playableHairSlot) noexcept {
    return !show || hairMode==2u || policy==2u || (policy==0u && autoHide && playableHairSlot);
}

// Resolve only explicitly selected stable external identities. A removed donor
// affects its own slot; reloading a save must never select the next mod in order.
template<class Available>
bool ReconcileMissingExternalParts(const MultiPackRegistry& registry,ActorCustomizationState& st,Available available) {
    using State=ActorCustomizationState;
    const auto* pack=st.metaHeadEnabled ? registry.FindEntry(st.packId) : nullptr;
    bool changed=false;
    const auto reconcile=[&](State::OriginalPart bit,GroomCategory category,std::uint32_t& mode,
        std::string& plugin,std::uint32_t& local,std::string& editor,std::string& modular,const std::string& fallback) {
        if (mode!=1u || (!pack && !(st.originalPartMask&bit)) ||
            (pack && plugin.empty() && !local) || (!plugin.empty() && local && available(category,plugin,local))) return;
        plugin.clear();local=0;editor.clear();
        st.originalPartMask &= ~bit;
        modular=fallback;
        mode=pack && !fallback.empty() && registry.FindModularGroom(category,fallback) ? 0u : 2u;
        if (bit==State::originalHair) st.ResetHairFit();
        changed=true;
    };
    reconcile(State::originalHair,GroomCategory::kHair,st.hairMode,st.externalHairPlugin,st.externalHairLocalFormID,
        st.externalHairEditorID,st.selectedModularHairKey,pack ? pack->defaultEquippedHairKey : "");
    reconcile(State::originalBrow,GroomCategory::kEyebrow,st.eyebrowMode,st.externalEyebrowPlugin,st.externalEyebrowLocalFormID,
        st.externalEyebrowEditorID,st.selectedModularEyebrowKey,pack ? pack->defaultEquippedEyebrowKey : "");
    reconcile(State::originalBeard,GroomCategory::kBeard,st.beardMode,st.externalBeardPlugin,st.externalBeardLocalFormID,
        st.externalBeardEditorID,st.selectedModularBeardKey,pack ? pack->defaultEquippedBeardKey : "");
    if (changed) st.SyncHairFlags();
    return changed;
}

inline bool IsBeastHeadShape(std::uint32_t form,std::string_view editorId) {
    std::string lower(editorId);
    std::transform(lower.begin(),lower.end(),lower.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
    return form==0x00013740u || form==0x0008883Au || form==0x00013745u || form==0x00088845u ||
           lower.find("argonian")!=std::string::npos || lower.find("khajiit")!=std::string::npos;
}

inline bool CanSelectHead(const MultiPackRegistry& registry,bool humanoid,bool child,bool beast,std::string_view gender) {
    if(!humanoid || child || beast || gender.empty())return false;
    return std::any_of(registry.entries.begin(),registry.entries.end(),[&](const auto& e){return e.gender==gender;});
}

inline void RestorePlayerSelectionAfterSexChange(ActorCustomizationState& st) {
    st = ActorCustomizationState{};
    st.metaHeadEnabled = false;
}

inline bool ApplyPlayerRaceMenuSexChange(std::optional<bool> enteredMale, bool currentMale, ActorCustomizationState& st) {
    if (!enteredMale || *enteredMale == currentMale) return false;
    RestorePlayerSelectionAfterSexChange(st);
    return true;
}

inline void ReconcileActorStateAgainstRegistry(
    const MultiPackRegistry& reg,
    std::string_view wantGender,
    ActorCustomizationState& st,
    bool playerReference = false)
{
    if (!st.metaHeadEnabled && st.originalPartMask) return;
    const auto* curEntry = reg.FindEntry(st.packId);
    if (!curEntry) {
        if (!st.packId.empty()) {
            // Source HeadPack `st.packId` was uninstalled! Cleanly disable MetaHead & restore original Skyrim head!
            st.metaHeadEnabled = false;
            return;
        }
        if (st.metaHeadEnabled) {
            if (const auto* matched = reg.FindDefaultEntryForGender(wantGender)) {
                st.ApplyPackDefaults(*matched, false);
                st.metaHeadEnabled = true;
            } else {
                st.metaHeadEnabled = false;
            }
        }
    } else if (!curEntry->gender.empty() && !wantGender.empty() && curEntry->gender != wantGender) {
        if (playerReference) {
            // The player owns the appearance selected in RaceMenu. This also
            // covers a late FaceGen refresh reporting the new sex after R.
            RestorePlayerSelectionAfterSexChange(st);
            return;
        }
        // Actor sex changed (ShowRaceMenu / sexchange): previously captured original-head anatomy
        // and vanilla headpart refs belong to the opposite sex and MUST be invalidated immediately.
        st.hasCapturedOrigHeadMetrics = false;
        st.origHeadMetrics = {};
        st.hasCapturedOrigHeadParts = false;
        st.origHeadPartRefs.clear();
        st.origWasChargenPreset = false;
        if (const auto* matched = reg.FindDefaultEntryForGender(wantGender)) {
            const bool keepEnabled = st.metaHeadEnabled;
            st.ApplyPackDefaults(*matched, false);
            st.metaHeadEnabled = keepEnabled;
        } else {
            st.metaHeadEnabled = false;
            st.packId.clear();
            return;
        }
    }
    if (const auto* validEntry = reg.FindEntry(st.packId)) {
        SanitizeModularGroomSelectionsAgainstRegistry(reg, *validEntry, st);
    }
}

// ============================================================================
// USVFS-Safe JSON Preset Serialization (`Data/SKSE/Plugins/MetaHeadUser/`)
// ============================================================================
inline std::string SanitizePresetName(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        const auto uc = static_cast<unsigned char>(c);
        if (std::isalnum(uc) || c == '_' || c == '-' || uc >= 0x80) {
            out.push_back(c);
        } else if (c == ' ') {
            out.push_back('_');
        }
    }
    if (out.empty()) out = "custom_preset";
    if (out.size() > 64) out.resize(64);
    return out;
}

inline std::string SerializeActorStateToJson(
    const ActorCustomizationState& st,
    std::string_view presetName = "",
    bool includeActorOrigBackup = false)
{
    rapidjson::StringBuffer sb;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> w(sb);
    w.SetIndent(' ', 2);

    w.StartObject();
    w.Key("schema"); w.String("agy-metahead-preset/6");
    if (!presetName.empty()) {
        w.Key("preset_name"); w.String(presetName.data(), static_cast<rapidjson::SizeType>(presetName.size()));
    }
    w.Key("metahead_enabled"); w.Bool(st.metaHeadEnabled);
    w.Key("original_part_mask"); w.Uint(st.metaHeadEnabled ? 0u : st.originalPartMask);
    w.Key("pack_id"); w.String(st.packId.c_str());

    w.Key("show_meta_hair"); w.Bool(st.hairMode != 2u);
    w.Key("hair_mode"); w.Uint(std::min(st.hairMode, 2u));
    w.Key("selected_modular_hair_key"); w.String(st.selectedModularHairKey.c_str());
    w.Key("external_hair_plugin"); w.String(st.externalHairPlugin.c_str());
    w.Key("external_hair_local_form_id"); w.Uint(st.externalHairLocalFormID);
    w.Key("external_hair_editor_id"); w.String(st.externalHairEditorID.c_str());

    w.Key("eyebrow_mode"); w.Uint(std::min(st.eyebrowMode, 2u));
    w.Key("selected_modular_eyebrow_key"); w.String(st.selectedModularEyebrowKey.c_str());
    w.Key("external_eyebrow_plugin"); w.String(st.externalEyebrowPlugin.c_str());
    w.Key("external_eyebrow_local_form_id"); w.Uint(st.externalEyebrowLocalFormID);
    w.Key("external_eyebrow_editor_id"); w.String(st.externalEyebrowEditorID.c_str());

    w.Key("eyelash_mode"); w.Uint(std::min(st.eyelashMode, 1u));
    w.Key("selected_modular_eyelash_key"); w.String(st.selectedModularEyelashKey.c_str());

    w.Key("beard_mode"); w.Uint(std::min(st.beardMode, 2u));
    w.Key("facial_hair_mode"); w.Uint(std::min(st.beardMode, 2u));
    w.Key("selected_modular_beard_key"); w.String(st.selectedModularBeardKey.c_str());
    w.Key("external_beard_plugin"); w.String(st.externalBeardPlugin.c_str());
    w.Key("external_beard_local_form_id"); w.Uint(st.externalBeardLocalFormID);
    w.Key("external_beard_editor_id"); w.String(st.externalBeardEditorID.c_str());

    w.Key("custom_hair_color_enabled"); w.Bool(st.customHairColorEnabled);
    w.Key("hair_color_rgb");
    w.StartArray();
    w.Double(st.hairColorRGB[0]); w.Double(st.hairColorRGB[1]); w.Double(st.hairColorRGB[2]);
    w.EndArray();
    w.Key("custom_facial_hair_color_enabled"); w.Bool(st.customFacialHairColorEnabled);
    w.Key("facial_hair_color_rgb");
    w.StartArray();
    w.Double(st.facialHairColorRGB[0]); w.Double(st.facialHairColorRGB[1]); w.Double(st.facialHairColorRGB[2]);
    w.EndArray();
    w.Key("hair_root_darkening"); w.Double(st.hairRootDarkening);
    w.Key("hair_silver_ratio"); w.Double(st.hairSilverRatio);
    w.Key("beard_root_darkening"); w.Double(st.beardRootDarkening);
    w.Key("brow_root_darkening"); w.Double(st.browRootDarkening);
    w.Key("beard_silver_ratio"); w.Double(st.beardSilverRatio);
    w.Key("brow_alpha_scale"); w.Double(st.browAlphaScale);
    w.Key("brow_fit_scale"); w.Double(st.browFit.scale);
    w.Key("brow_fit_width"); w.Double(st.browFit.width);
    w.Key("brow_fit_depth"); w.Double(st.browFit.depth);
    w.Key("brow_fit_height"); w.Double(st.browFit.height);
    w.Key("brow_fit_x"); w.Double(st.browFit.x);
    w.Key("brow_fit_y"); w.Double(st.browFit.y);
    w.Key("brow_fit_z"); w.Double(st.browFit.z);
    w.Key("brow_fit_pitch"); w.Double(st.browFit.pitch);
    w.Key("brow_fit_yaw"); w.Double(st.browFit.yaw);
    w.Key("brow_fit_roll"); w.Double(st.browFit.roll);
    w.Key("beard_alpha_scale"); w.Double(st.beardAlphaScale);
    w.Key("custom_eye_color_enabled"); w.Bool(st.customEyeColorEnabled);
    w.Key("eye_color_rgb");
    w.StartArray();
    w.Double(st.eyeColorRGB[0]); w.Double(st.eyeColorRGB[1]); w.Double(st.eyeColorRGB[2]);
    w.EndArray();
    w.Key("eye_brightness"); w.Double(st.eyeBrightness);
    w.Key("sclera_brightness"); w.Double(st.scleraBrightness);
    w.Key("eye_cubemap_scale"); w.Double(st.eyeCubemapScale);

    w.Key("hair_fit_scale"); w.Double(st.hairFitScale);
    w.Key("hair_fit_scale_x"); w.Double(st.hairFitScaleX);
    w.Key("hair_fit_scale_y"); w.Double(st.hairFitScaleY);
    w.Key("hair_fit_scale_z"); w.Double(st.hairFitScaleZ);
    w.Key("hair_fit_offset_x"); w.Double(st.hairFitOffsetX);
    w.Key("hair_fit_offset_y"); w.Double(st.hairFitOffsetY);
    w.Key("hair_fit_offset_z"); w.Double(st.hairFitOffsetZ);
    w.Key("hair_fit_pitch_deg"); w.Double(st.hairFitPitchDeg);
    w.Key("hair_fit_yaw_deg"); w.Double(st.hairFitYawDeg);
    w.Key("hair_fit_roll_deg"); w.Double(st.hairFitRollDeg);
    w.Key("hair_skull_push_out"); w.Double(st.hairSkullPushOut);
    WriteHairRootContact(w,st);

    w.Key("sculpt_weights");
    w.StartObject();
    for (std::size_t i = 0; i < 24u; ++i) {
        w.Key(kChannelMeta[i].id);
        w.Double(std::round(static_cast<double>(st.sculptWeights[i]) * 10000.0) / 10000.0);
    }
    w.EndObject();

    w.Key("brow_style"); w.Uint(st.browStyle);
    w.Key("brow_opacity"); w.Double(st.browOpacity);
    w.Key("brow_tint_rgb");
    w.StartArray();
    w.Double(st.browTintRGB[0]); w.Double(st.browTintRGB[1]); w.Double(st.browTintRGB[2]);
    w.EndArray();
    w.Key("brow_tint_strength"); w.Double(st.browTintStrength);
    w.Key("lip_gloss_boost"); w.Double(st.lipGlossBoost);

    w.Key("lip_style"); w.Uint(std::min(st.lipStyle, 3u));
    w.Key("lip_tint_rgb");
    w.StartArray();
    w.Double(st.lipTintRGB[0]); w.Double(st.lipTintRGB[1]); w.Double(st.lipTintRGB[2]);
    w.EndArray();
    w.Key("lip_tint_strength"); w.Double(st.lipTintStrength);

    w.Key("eyeshadow_style"); w.Uint(std::min(st.eyeshadowStyle, 3u));
    w.Key("eyeshadow_rgb");
    w.StartArray();
    w.Double(st.eyeshadowRGB[0]); w.Double(st.eyeshadowRGB[1]); w.Double(st.eyeshadowRGB[2]);
    w.EndArray();
    w.Key("eyeshadow_strength"); w.Double(st.eyeshadowStrength);
    w.Key("eyeshadow_shimmer"); w.Double(st.eyeshadowShimmer);

    w.Key("eyeliner_style"); w.Uint(std::min(st.eyelinerStyle, 3u));
    w.Key("eyeliner_rgb");
    w.StartArray();
    w.Double(st.eyelinerRGB[0]); w.Double(st.eyelinerRGB[1]); w.Double(st.eyelinerRGB[2]);
    w.EndArray();
    w.Key("lower_liner_weight"); w.Double(st.lowerLinerWeight);
    w.Key("eyeliner_strength"); w.Double(st.eyelinerStrength);

    w.Key("blush_style"); w.Uint(std::min(st.blushStyle, 3u));
    w.Key("blush_rgb");
    w.StartArray();
    w.Double(st.blushRGB[0]); w.Double(st.blushRGB[1]); w.Double(st.blushRGB[2]);
    w.EndArray();
    w.Key("blush_strength"); w.Double(st.blushStrength);

    w.Key("nose_contour_rgb");
    w.StartArray();
    w.Double(st.noseContourRGB[0]); w.Double(st.noseContourRGB[1]); w.Double(st.noseContourRGB[2]);
    w.EndArray();
    w.Key("nose_contour_strength"); w.Double(st.noseContourStrength);

    w.Key("face_contour_rgb");
    w.StartArray();
    w.Double(st.faceContourRGB[0]); w.Double(st.faceContourRGB[1]); w.Double(st.faceContourRGB[2]);
    w.EndArray();
    w.Key("face_contour_strength"); w.Double(st.faceContourStrength);

    w.Key("under_eye_rgb");
    w.StartArray();
    w.Double(st.underEyeRGB[0]); w.Double(st.underEyeRGB[1]); w.Double(st.underEyeRGB[2]);
    w.EndArray();
    w.Key("under_eye_strength"); w.Double(st.underEyeStrength);

    w.Key("highlight_rgb");
    w.StartArray();
    w.Double(st.highlightRGB[0]); w.Double(st.highlightRGB[1]); w.Double(st.highlightRGB[2]);
    w.EndArray();
    w.Key("highlight_strength"); w.Double(st.highlightStrength);
    w.Key("highlight_gloss"); w.Double(st.highlightGloss);

    w.Key("custom_makeup_slots");
    w.StartArray();
    for (const auto& sl : st.customMakeupSlots) {
        w.StartObject();
        w.Key("texture_id");  w.String(sl.textureId.c_str());
        w.Key("blend_mode");  w.Uint(std::min(sl.blendMode, 3u));
        w.Key("strength");    w.Double(sl.strength);
        w.Key("tint_rgb");
        w.StartArray();
        w.Double(sl.tintRGB[0]); w.Double(sl.tintRGB[1]); w.Double(sl.tintRGB[2]);
        w.EndArray();
        w.Key("gloss_boost"); w.Double(sl.glossBoost);
        w.EndObject();
    }
    w.EndArray();

    w.Key("builtin_decal_slot"); w.Uint(st.builtinDecalSlot);
    w.Key("builtin_decal_alpha"); w.Double(st.builtinDecalAlpha);
    w.Key("enable_demo_vanilla_warpaint"); w.Bool(st.enableDemoVanillaWarpaint);
    w.Key("vanilla_warpaint_rgb");
    w.StartArray();
    w.Double(st.vanillaWarpaintRGB[0]); w.Double(st.vanillaWarpaintRGB[1]); w.Double(st.vanillaWarpaintRGB[2]);
    w.EndArray();
    w.Key("vanilla_warpaint_opacity"); w.Double(st.vanillaWarpaintOpacity);

    w.Key("enable_demo_cross_neck_tattoo"); w.Bool(st.enableDemoCrossNeckTattoo);
    w.Key("cross_neck_tattoo_rgb");
    w.StartArray();
    w.Double(st.crossNeckTattooRGB[0]); w.Double(st.crossNeckTattooRGB[1]); w.Double(st.crossNeckTattooRGB[2]);
    w.EndArray();
    w.Key("cross_neck_tattoo_opacity"); w.Double(st.crossNeckTattooOpacity);
    w.Key("body_tat_feather"); w.Double(st.bodyTatFeather);

    w.Key("skin_lightness_bias"); w.Double(st.skinLightnessBias);
    w.Key("auto_skin_enabled"); w.Bool(st.autoSkinEnabled);
    w.Key("geometry_engine_enabled"); w.Bool(st.geometryEngineEnabled);
    w.Key("auto_proportion_enabled"); w.Bool(st.autoProportionEnabled);
    w.Key("collar_anti_clip_tuck"); w.Double(st.collarAntiClipTuck);
    w.Key("cervical_poise_enabled"); w.Bool(st.cervicalPoiseEnabled);
    w.Key("cervical_poise_strength"); w.Double(st.cervicalPoiseStrength);
    w.Key("neck_muscle_strength"); w.Double(st.neckMuscleStrength);
    w.Key("ear_aperture_deg"); w.Double(st.earApertureDeg);
    w.Key("neck_inclination_deg"); w.Double(st.neckInclinationDeg);
    w.Key("anti_clip_enabled"); w.Bool(st.antiClipEnabled);

    w.Key("helmet_hair_policy"); w.Uint(std::min(st.helmetHairPolicy, 2u));
    w.Key("accessory_auto_track_head"); w.Bool(st.accessoryAutoTrackHead);
    w.Key("accessory_fit_scale"); w.Double(st.accessoryFitScale);
    w.Key("accessory_fit_offset_x"); w.Double(st.accessoryFitOffsetX);
    w.Key("accessory_fit_offset_y"); w.Double(st.accessoryFitOffsetY);
    w.Key("accessory_fit_offset_z"); w.Double(st.accessoryFitOffsetZ);
    w.Key("accessory_fit_pitch_deg"); w.Double(st.accessoryFitPitchDeg);

    if (includeActorOrigBackup && st.hasCapturedOrigHeadParts) {
        w.Key("orig_was_chargen_preset"); w.Bool(st.origWasChargenPreset);
        w.Key("orig_head_part_refs");
        w.StartArray();
        for (const auto& ref : st.origHeadPartRefs) {
            w.StartObject();
            w.Key("plugin"); w.String(ref.pluginName.c_str());
            w.Key("local_form_id"); w.Uint(ref.localFormID);
            w.Key("editor_id"); w.String(ref.editorID.c_str());
            w.EndObject();
        }
        w.EndArray();
    }
    if (includeActorOrigBackup && st.hasCapturedOrigHeadMetrics && st.origHeadMetrics.valid) {
        w.Key("orig_head_metrics");
        w.StartObject();
        w.Key("head_width");    w.Double(st.origHeadMetrics.headWidth);
        w.Key("head_height");   w.Double(st.origHeadMetrics.headHeight);
        w.Key("measured_collar"); w.Bool(st.origHeadMetrics.measuredCollar);
        w.Key("collar_radius"); w.Double(st.origHeadMetrics.collarRadius);
        w.Key("collar_z");      w.Double(st.origHeadMetrics.collarZ);
        if (st.origHeadMetrics.measuredCollar && st.origHeadMetrics.neckLength>=.4f && st.origHeadMetrics.neckLength<=12.5f) {
            w.Key("neck_measurement_version"); w.Uint(1);
            w.Key("neck_length"); w.Double(st.origHeadMetrics.neckLength);
            if (st.origHeadMetrics.midNeckWidth>=3.f && st.origHeadMetrics.midNeckWidth<=16.f) {
                w.Key("mid_neck_width"); w.Double(st.origHeadMetrics.midNeckWidth);
                if (st.origHeadMetrics.widthFromTriangles) {w.Key("width_from_triangles"); w.Bool(true);}
                if (st.origHeadMetrics.independentCollarContour) {w.Key("independent_collar_contour"); w.Bool(true);}
            }
        }
        if (st.origHeadMetrics.capturedSex == 0 || st.origHeadMetrics.capturedSex == 1) {
            w.Key("captured_sex"); w.String(st.origHeadMetrics.capturedSex == 0 ? "male" : "female");
        }
        if (!st.origHeadMetrics.capturedRaceId.empty()) {
            w.Key("captured_race"); w.String(st.origHeadMetrics.capturedRaceId.c_str());
        }
        if (st.origHeadMetrics.capturedWeight >= 0.f && std::isfinite(st.origHeadMetrics.capturedWeight)) {
            w.Key("captured_weight"); w.Double(std::clamp(st.origHeadMetrics.capturedWeight, 0.f, 1.f));
        }
        w.EndObject();
    }
    w.EndObject();

    return std::string(sb.GetString(), sb.GetSize()) + "\n";
}

inline bool DeserializeActorStateFromJson(
    const std::string& jsonText,
    ActorCustomizationState& ioState,
    std::string& outErr,
    bool allowActorOrigBackup = false)
{
    rapidjson::Document d;
    std::string_view bytes=jsonText;
    if (bytes.starts_with("\xEF\xBB\xBF")) bytes.remove_prefix(3);
    if (bytes.size()>kMaxPackJsonBytes || bytes.find('\0')!=std::string_view::npos) {
        outErr="Invalid preset length or zero byte";
        return false;
    }
    d.Parse<rapidjson::kParseIterativeFlag | rapidjson::kParseValidateEncodingFlag>(bytes.data(),bytes.size());
    if (d.HasParseError() || !d.IsObject() || InspectJsonShape(d,true)) {
        outErr = "Failed to parse preset JSON";
        return false;
    }

    auto readU = [&](const char* k, std::uint32_t& dst, std::uint32_t hi) {
        if (d.HasMember(k) && d[k].IsUint()) dst = std::min(d[k].GetUint(), hi);
    };
    auto readF = [&](const char* k, float& dst, float lo, float hi) {
        if (d.HasMember(k) && d[k].IsNumber()) {
            const double dv = d[k].GetDouble();
            if (std::isfinite(dv)) {
                dst = std::clamp(static_cast<float>(dv), lo, hi);
            }
        }
    };
    auto readB = [&](const char* k, bool& dst) {
        if (d.HasMember(k) && d[k].IsBool()) dst = d[k].GetBool();
    };
    auto readS = [&](const char* k, std::string& dst) {
        if (d.HasMember(k) && d[k].IsString()) dst = d[k].GetString();
    };
    auto readRGB = [&](const char* k, float dst[3]) {
        if (d.HasMember(k) && d[k].IsArray() && d[k].Size() == 3) {
            for (rapidjson::SizeType i = 0; i < 3; ++i) {
                if (d[k][i].IsNumber()) {
                    const double dv = d[k][i].GetDouble();
                    if (std::isfinite(dv)) {
                        dst[i] = std::clamp(static_cast<float>(dv), 0.0f, 1.0f);
                    }
                }
            }
        }
    };

    readB("metahead_enabled", ioState.metaHeadEnabled);
    ioState.originalPartMask=0;
    readU("original_part_mask",ioState.originalPartMask,15u);
    ioState.originalPartMask &= ioState.metaHeadEnabled ? 0u : 11u;
    readS("pack_id", ioState.packId);
    if (d.HasMember("show_meta_hair") && d["show_meta_hair"].IsBool()) {
        ioState.showMetaHair = d["show_meta_hair"].GetBool();
        ioState.hairMode = ioState.showMetaHair ? 0u : 2u;
    }
    readU("hair_mode", ioState.hairMode, 2u);
    ioState.showMetaHair = (ioState.hairMode != 2u);
    readS("selected_modular_hair_key", ioState.selectedModularHairKey);
    readS("external_hair_plugin", ioState.externalHairPlugin);
    readU("external_hair_local_form_id", ioState.externalHairLocalFormID, 0x00FFFFFFu);
    readS("external_hair_editor_id", ioState.externalHairEditorID);

    readU("eyebrow_mode", ioState.eyebrowMode, 2u);
    readS("selected_modular_eyebrow_key", ioState.selectedModularEyebrowKey);
    readS("external_eyebrow_plugin", ioState.externalEyebrowPlugin);
    readU("external_eyebrow_local_form_id", ioState.externalEyebrowLocalFormID, 0x00FFFFFFu);
    readS("external_eyebrow_editor_id", ioState.externalEyebrowEditorID);

    readU("eyelash_mode", ioState.eyelashMode, 1u);
    readS("selected_modular_eyelash_key", ioState.selectedModularEyelashKey);

    if (d.HasMember("beard_mode") && d["beard_mode"].IsUint()) {
        readU("beard_mode", ioState.beardMode, 2u);
    } else if (d.HasMember("facial_hair_mode") && d["facial_hair_mode"].IsUint()) {
        readU("facial_hair_mode", ioState.beardMode, 2u);
    }
    ioState.facialHairMode = ioState.beardMode;
    readS("selected_modular_beard_key", ioState.selectedModularBeardKey);
    readS("external_beard_plugin", ioState.externalBeardPlugin);
    readU("external_beard_local_form_id", ioState.externalBeardLocalFormID, 0x00FFFFFFu);
    readS("external_beard_editor_id", ioState.externalBeardEditorID);

    readB("custom_hair_color_enabled", ioState.customHairColorEnabled);
    readRGB("hair_color_rgb", ioState.hairColorRGB);
    readB("custom_facial_hair_color_enabled", ioState.customFacialHairColorEnabled);
    readRGB("facial_hair_color_rgb", ioState.facialHairColorRGB);
    readF("hair_root_darkening", ioState.hairRootDarkening, 0.0f, 1.0f);
    readF("hair_silver_ratio", ioState.hairSilverRatio, 0.0f, 1.0f);
    readF("beard_root_darkening", ioState.beardRootDarkening, 0.0f, 1.0f);
    // Up to 3.4.4 one saved slider coloured both the beard and the brows.
    // Partial presets that specify neither field leave the current values alone.
    if (d.HasMember("brow_root_darkening"))
        readF("brow_root_darkening", ioState.browRootDarkening, 0.0f, kMaxBrowRootDarkening);
    else
        readF("beard_root_darkening", ioState.browRootDarkening, 0.0f, 1.0f);
    readF("beard_silver_ratio", ioState.beardSilverRatio, 0.0f, 1.0f);
    readF("brow_alpha_scale", ioState.browAlphaScale, 0.05f, 3.50f);
    ioState.browFit={};
    readF("brow_fit_scale",ioState.browFit.scale,0.6f,1.5f);
    readF("brow_fit_width",ioState.browFit.width,0.65f,1.45f);
    readF("brow_fit_depth",ioState.browFit.depth,0.65f,1.45f);
    readF("brow_fit_height",ioState.browFit.height,0.65f,1.45f);
    readF("brow_fit_x",ioState.browFit.x,-2.0f,2.0f);
    readF("brow_fit_y",ioState.browFit.y,-2.0f,2.0f);
    readF("brow_fit_z",ioState.browFit.z,-2.0f,2.0f);
    readF("brow_fit_pitch",ioState.browFit.pitch,-30.0f,30.0f);
    readF("brow_fit_yaw",ioState.browFit.yaw,-30.0f,30.0f);
    readF("brow_fit_roll",ioState.browFit.roll,-30.0f,30.0f);
    readF("beard_alpha_scale", ioState.beardAlphaScale, 0.05f, 3.50f);
    ioState.customEyeColorEnabled = false;
    ioState.eyeColorRGB[0] = 0.36f; ioState.eyeColorRGB[1] = 0.23f; ioState.eyeColorRGB[2] = 0.14f;
    readB("custom_eye_color_enabled", ioState.customEyeColorEnabled);
    readRGB("eye_color_rgb", ioState.eyeColorRGB);
    readF("eye_brightness", ioState.eyeBrightness, 0.50f, 2.20f);
    readF("sclera_brightness", ioState.scleraBrightness, 0.55f, 1.45f);
    readF("eye_cubemap_scale", ioState.eyeCubemapScale, 0.05f, 1.45f);

    readF("hair_fit_scale", ioState.hairFitScale, 0.70f, 1.35f);
    readF("hair_fit_scale_x", ioState.hairFitScaleX, 0.70f, 1.35f);
    readF("hair_fit_scale_y", ioState.hairFitScaleY, 0.70f, 1.35f);
    readF("hair_fit_scale_z", ioState.hairFitScaleZ, 0.70f, 1.35f);
    readF("hair_fit_offset_x", ioState.hairFitOffsetX, -5.0f, 5.0f);
    readF("hair_fit_offset_y", ioState.hairFitOffsetY, -6.0f, 6.0f);
    readF("hair_fit_offset_z", ioState.hairFitOffsetZ, -6.0f, 6.0f);
    readF("hair_fit_pitch_deg", ioState.hairFitPitchDeg, -25.0f, 25.0f);
    ioState.hairFitYawDeg = ioState.hairFitRollDeg = 0.f; // pre-3.2.1 presets describe a neutral yaw and roll
    readF("hair_fit_yaw_deg", ioState.hairFitYawDeg, -45.f, 45.f);
    readF("hair_fit_roll_deg", ioState.hairFitRollDeg, -30.f, 30.f);
    readF("hair_skull_push_out", ioState.hairSkullPushOut, 0.0f, 2.50f);
    ReadHairRootContact(d,ioState);

    if (d.HasMember("sculpt_weights") && d["sculpt_weights"].IsObject()) {
        ioState.sculptWeights.fill(0.0f);
        const auto& sw = d["sculpt_weights"];
        for (std::size_t i = 0; i < 24u; ++i) {
            const char* k = kChannelMeta[i].id;
            if (sw.HasMember(k) && sw[k].IsNumber()) {
                ioState.sculptWeights[i] = std::clamp(static_cast<float>(sw[k].GetDouble()), kChannelMeta[i].minVal, kChannelMeta[i].maxVal);
            }
        }
        if (!sw.HasMember("NeckThickness") && sw.HasMember("NeckSlender") && sw["NeckSlender"].IsNumber()) {
            ioState.sculptWeights[2] = std::clamp(-static_cast<float>(sw["NeckSlender"].GetDouble()), -2.0f, 2.0f);
        }
    }

    readU("brow_style", ioState.browStyle, 4u);
    readF("brow_opacity", ioState.browOpacity, 0.0f, 1.5f);
    readRGB("brow_tint_rgb", ioState.browTintRGB);
    readF("brow_tint_strength", ioState.browTintStrength, 0.0f, 1.0f);
    readF("lip_gloss_boost", ioState.lipGlossBoost, 0.10f, 3.50f);

    readU("lip_style", ioState.lipStyle, 3u);
    readRGB("lip_tint_rgb", ioState.lipTintRGB);
    readF("lip_tint_strength", ioState.lipTintStrength, 0.0f, 4.00f);
    readU("eyeshadow_style", ioState.eyeshadowStyle, 3u);
    readRGB("eyeshadow_rgb", ioState.eyeshadowRGB);
    readF("eyeshadow_strength", ioState.eyeshadowStrength, 0.0f, 4.00f);
    readF("eyeshadow_shimmer", ioState.eyeshadowShimmer, 0.0f, 3.00f);
    readU("eyeliner_style", ioState.eyelinerStyle, 3u);
    readRGB("eyeliner_rgb", ioState.eyelinerRGB);
    readF("lower_liner_weight", ioState.lowerLinerWeight, 0.0f, 1.0f);
    readF("eyeliner_strength", ioState.eyelinerStrength, 0.0f, 4.00f);
    readU("blush_style", ioState.blushStyle, 3u);
    readRGB("blush_rgb", ioState.blushRGB);
    readF("blush_strength", ioState.blushStrength, 0.0f, 4.00f);

    readRGB("nose_contour_rgb", ioState.noseContourRGB);
    readF("nose_contour_strength", ioState.noseContourStrength, 0.0f, 4.00f);
    readRGB("face_contour_rgb", ioState.faceContourRGB);
    readF("face_contour_strength", ioState.faceContourStrength, 0.0f, 4.00f);
    readRGB("under_eye_rgb", ioState.underEyeRGB);
    readF("under_eye_strength", ioState.underEyeStrength, 0.0f, 4.00f);
    readRGB("highlight_rgb", ioState.highlightRGB);
    readF("highlight_strength", ioState.highlightStrength, 0.0f, 4.00f);
    readF("highlight_gloss", ioState.highlightGloss, 0.0f, 3.00f);

    if (d.HasMember("custom_makeup_slots") && d["custom_makeup_slots"].IsArray()) {
        const auto& arr = d["custom_makeup_slots"].GetArray();
        for (rapidjson::SizeType si = 0; si < arr.Size() && si < 4u; ++si) {
            if (!arr[si].IsObject()) continue;
            auto& sl = ioState.customMakeupSlots[si];
            const auto& so = arr[si];
            if (so.HasMember("texture_id") && so["texture_id"].IsString()) sl.textureId = so["texture_id"].GetString();
            if (so.HasMember("blend_mode") && so["blend_mode"].IsUint()) sl.blendMode = std::min(so["blend_mode"].GetUint(), 3u);
            if (so.HasMember("strength") && so["strength"].IsNumber()) {
                const double dv = so["strength"].GetDouble();
                if (std::isfinite(dv)) sl.strength = std::clamp(static_cast<float>(dv), 0.0f, 4.00f);
            }
            if (so.HasMember("gloss_boost") && so["gloss_boost"].IsNumber()) {
                const double dv = so["gloss_boost"].GetDouble();
                if (std::isfinite(dv)) sl.glossBoost = std::clamp(static_cast<float>(dv), -1.0f, 3.00f);
            }
            if (so.HasMember("tint_rgb") && so["tint_rgb"].IsArray() && so["tint_rgb"].Size() == 3) {
                for (rapidjson::SizeType k = 0; k < 3; ++k) {
                    if (so["tint_rgb"][k].IsNumber()) {
                        const double dv = so["tint_rgb"][k].GetDouble();
                        if (std::isfinite(dv)) sl.tintRGB[k] = std::clamp(static_cast<float>(dv), 0.0f, 1.0f);
                    }
                }
            }
        }
    }

    readU("builtin_decal_slot", ioState.builtinDecalSlot, 3u);
    readF("builtin_decal_alpha", ioState.builtinDecalAlpha, 0.0f, 1.0f);
    readB("enable_demo_vanilla_warpaint", ioState.enableDemoVanillaWarpaint);
    readRGB("vanilla_warpaint_rgb", ioState.vanillaWarpaintRGB);
    readF("vanilla_warpaint_opacity", ioState.vanillaWarpaintOpacity, 0.0f, 1.0f);

    readB("enable_demo_cross_neck_tattoo", ioState.enableDemoCrossNeckTattoo);
    readRGB("cross_neck_tattoo_rgb", ioState.crossNeckTattooRGB);
    readF("cross_neck_tattoo_opacity", ioState.crossNeckTattooOpacity, 0.0f, 1.0f);
    readF("body_tat_feather", ioState.bodyTatFeather, 0.05f, 1.0f);

    readF("skin_lightness_bias", ioState.skinLightnessBias, -0.35f, 0.35f);
    readB("auto_skin_enabled", ioState.autoSkinEnabled);
    readB("geometry_engine_enabled", ioState.geometryEngineEnabled);
    readB("auto_proportion_enabled", ioState.autoProportionEnabled);
    readF("collar_anti_clip_tuck", ioState.collarAntiClipTuck, 0.0f, 2.0f);
    readB("cervical_poise_enabled", ioState.cervicalPoiseEnabled);
    readF("cervical_poise_strength", ioState.cervicalPoiseStrength, 0.0f, 1.0f);
    readF("neck_muscle_strength", ioState.neckMuscleStrength, 0.0f, 2.0f);
    ioState.earApertureDeg = 0.f;
    readF("ear_aperture_deg", ioState.earApertureDeg, agy_m3::kEarOpenLimit, agy_m3::kEarCloseLimit);
    readF("neck_inclination_deg", ioState.neckInclinationDeg, -10.0f, 10.0f);
    readB("anti_clip_enabled", ioState.antiClipEnabled);

    readU("helmet_hair_policy", ioState.helmetHairPolicy, 2u);
    readB("accessory_auto_track_head", ioState.accessoryAutoTrackHead);
    readF("accessory_fit_scale", ioState.accessoryFitScale, 0.80f, 1.25f);
    readF("accessory_fit_offset_x", ioState.accessoryFitOffsetX, -3.0f, 3.0f);
    readF("accessory_fit_offset_y", ioState.accessoryFitOffsetY, -3.0f, 3.0f);
    readF("accessory_fit_offset_z", ioState.accessoryFitOffsetZ, -4.0f, 4.0f);
    readF("accessory_fit_pitch_deg", ioState.accessoryFitPitchDeg, -15.0f, 15.0f);

    // Upgrade legacy v5 presets cleanly so 2D baked brows/stubble aren't forced onto v6 bare skin unless explicitly v6!
    // Only versions below 6 are legacy. A newer "/7+" preset written by a later
    // framework keeps the values this build understands unchanged.
    const bool isLegacyV5 = [&] {
        if (!d.HasMember("schema") || !d["schema"].IsString()) return true;
        const std::string_view schema(d["schema"].GetString(), d["schema"].GetStringLength());
        constexpr std::string_view prefix = "agy-metahead-preset/";
        if (!schema.starts_with(prefix)) return true;
        const auto digits = schema.substr(prefix.size());
        if (digits.empty() || digits.size() > 4 || digits.find_first_not_of("0123456789") != std::string_view::npos) return true;
        return std::stoi(std::string(digits)) < 6;
    }();
    if (isLegacyV5) {
        ioState.browOpacity = 0.0f;
        if (ioState.builtinDecalSlot == 1u) {
            ioState.builtinDecalSlot = 0u;
            ioState.builtinDecalAlpha = 0.0f;
        }
    }

    if (allowActorOrigBackup && d.HasMember("orig_head_part_refs") && d["orig_head_part_refs"].IsArray()) {
        ioState.origHeadPartRefs.clear();
        for (const auto& item : d["orig_head_part_refs"].GetArray()) {
            if (!item.IsObject()) continue;
            OrigHeadPartRef ref{};
            if (item.HasMember("plugin") && item["plugin"].IsString()) ref.pluginName = item["plugin"].GetString();
            if (item.HasMember("local_form_id") && item["local_form_id"].IsUint()) ref.localFormID = item["local_form_id"].GetUint();
            if (item.HasMember("editor_id") && item["editor_id"].IsString()) ref.editorID = item["editor_id"].GetString();
            if (!ref.pluginName.empty() || ref.localFormID != 0u || !ref.editorID.empty()) {
                ioState.origHeadPartRefs.push_back(std::move(ref));
            }
        }
        ioState.hasCapturedOrigHeadParts = !ioState.origHeadPartRefs.empty();
        if (d.HasMember("orig_was_chargen_preset") && d["orig_was_chargen_preset"].IsBool()) {
            ioState.origWasChargenPreset = d["orig_was_chargen_preset"].GetBool();
        }
    }
    if (allowActorOrigBackup && d.HasMember("orig_head_metrics") && d["orig_head_metrics"].IsObject()) {
        const auto& om = d["orig_head_metrics"];
        if (om.HasMember("head_width") && om["head_width"].IsNumber() &&
            om.HasMember("head_height") && om["head_height"].IsNumber() &&
            om.HasMember("collar_radius") && om["collar_radius"].IsNumber() &&
            om.HasMember("collar_z") && om["collar_z"].IsNumber())
        {
            const float hw = static_cast<float>(om["head_width"].GetDouble());
            const float hh = static_cast<float>(om["head_height"].GetDouble());
            const float cr = static_cast<float>(om["collar_radius"].GetDouble());
            const float cz = static_cast<float>(om["collar_z"].GetDouble());
            if (hw >= 7.5f && hw <= 17.5f && hh >= 11.5f && hh <= 26.0f && cr >= 2.2f && cr <= 8.2f && std::isfinite(cz)) {
                ioState.origHeadMetrics = { hw, hh, cr, cz, true,
                    om.HasMember("measured_collar") && om["measured_collar"].IsBool() && om["measured_collar"].GetBool() };
                if (ioState.origHeadMetrics.measuredCollar && om.HasMember("neck_measurement_version") &&
                    om["neck_measurement_version"].IsUint() && om["neck_measurement_version"].GetUint()==1 &&
                    om.HasMember("neck_length") && om["neck_length"].IsNumber()) {
                    const double length=om["neck_length"].GetDouble();
                    if (length>=.4 && length<=12.5 && cz>=106.5f && cz<=118.5f) {
                        ioState.origHeadMetrics.neckLength=static_cast<float>(length);
                        if (om.HasMember("mid_neck_width") && om["mid_neck_width"].IsNumber()) {
                            const double width=om["mid_neck_width"].GetDouble();
                            if (width>=3. && width<=16.) {
                                ioState.origHeadMetrics.midNeckWidth=static_cast<float>(width);
                                ioState.origHeadMetrics.widthFromTriangles=om.HasMember("width_from_triangles") &&
                                    om["width_from_triangles"].IsBool() && om["width_from_triangles"].GetBool();
                                ioState.origHeadMetrics.independentCollarContour=ioState.origHeadMetrics.widthFromTriangles &&
                                    om.HasMember("independent_collar_contour") && om["independent_collar_contour"].IsBool() &&
                                    om["independent_collar_contour"].GetBool();
                            }
                        }
                    }
                }
                if (om.HasMember("captured_sex") && om["captured_sex"].IsString()) {
                    const std::string_view sx = om["captured_sex"].GetString();
                    if (sx == "male") ioState.origHeadMetrics.capturedSex = 0;
                    else if (sx == "female") ioState.origHeadMetrics.capturedSex = 1;
                }
                if (om.HasMember("captured_race") && om["captured_race"].IsString()) {
                    const std::string_view rc = om["captured_race"].GetString();
                    if (!rc.empty() && rc.size() <= 128u) ioState.origHeadMetrics.capturedRaceId = std::string(rc);
                }
                if (om.HasMember("captured_weight") && om["captured_weight"].IsNumber()) {
                    const double cw = om["captured_weight"].GetDouble();
                    if (std::isfinite(cw)) ioState.origHeadMetrics.capturedWeight = std::clamp(static_cast<float>(cw), 0.f, 1.f);
                }
                ioState.hasCapturedOrigHeadMetrics = true;
            }
        }
    }
    ioState.SyncHairFlags();
    return true;
}

inline fs::path Utf8ToFsPath(std::string_view u8) noexcept {
    try {
        const std::u8string_view u8sv(reinterpret_cast<const char8_t*>(u8.data()), u8.size());
        return fs::path(u8sv);
    } catch (...) {
        return {};
    }
}

inline std::string FsPathToUtf8(const fs::path& p) noexcept {
    try {
        const std::u8string u8 = p.u8string();
        return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
    } catch (...) {
        return {};
    }
}

inline bool SavePresetToUserDir(const fs::path& userDir, std::string_view rawName, const ActorCustomizationState& st, std::string& outSavedName, std::string& outErr) {
    std::error_code ec;
    fs::create_directories(userDir, ec);
    if (ec) {
        outErr = "create_directories failed: " + ec.message();
        return false;
    }
    outSavedName = SanitizePresetName(rawName);
    const fs::path target = userDir / Utf8ToFsPath(outSavedName + ".mhpreset.json");
    if (fs::exists(target, ec)) {
        const fs::path bak = userDir / Utf8ToFsPath(outSavedName + ".mhpreset.json.bak");
        fs::copy_file(target, bak, fs::copy_options::overwrite_existing, ec);
    }
    const std::string body = SerializeActorStateToJson(st, outSavedName);
    std::ofstream ofs(target, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        outErr = "Failed to open preset file for writing";
        return false;
    }
    ofs.write(body.data(), static_cast<std::streamsize>(body.size()));
    ofs.flush();
    return static_cast<bool>(ofs);
}

inline bool LoadPresetFromUserDir(const fs::path& userDir, const std::string& presetStem, ActorCustomizationState& ioState, std::string& outErr) {
    const std::string safeStem = SanitizePresetName(presetStem);
    fs::path target = userDir / Utf8ToFsPath(safeStem + ".mhpreset.json");
    std::error_code ec;
    if (!fs::exists(target, ec)) {
        try {
            const fs::path acpFallback = userDir / (safeStem + ".mhpreset.json");
            if (fs::exists(acpFallback, ec)) target = acpFallback;
        } catch (...) {}
    }
    std::ifstream ifs(target, std::ios::binary | std::ios::ate);
    if (!ifs) {
        outErr = "Preset file not found";
        return false;
    }
    const auto fsz = ifs.tellg();
    if (fsz <= 0 || fsz > static_cast<std::streamoff>(4 * 1024 * 1024)) {
        outErr = "Preset file is empty or exceeds 4 MB safety limit";
        return false;
    }
    ifs.seekg(0, std::ios::beg);
    std::string body(static_cast<std::size_t>(fsz), '\0');
    if (!ifs.read(body.data(), fsz)) {
        outErr = "Failed to read preset file";
        return false;
    }
    return DeserializeActorStateFromJson(body, ioState, outErr, false);
}

inline bool DeletePresetFromUserDir(const fs::path& userDir, const std::string& presetStem, std::string& outErr) {
    const std::string safeStem = SanitizePresetName(presetStem);
    fs::path target = userDir / Utf8ToFsPath(safeStem + ".mhpreset.json");
    std::error_code ec;
    if (!fs::exists(target, ec)) {
        try {
            const fs::path acpFallback = userDir / (safeStem + ".mhpreset.json");
            if (fs::exists(acpFallback, ec)) target = acpFallback;
        } catch (...) {}
    }
    if (!fs::exists(target, ec)) {
        outErr = "Preset file not found";
        return false;
    }
    if (!fs::remove(target, ec) || ec) {
        outErr = ec ? ec.message() : "Failed to remove preset file";
        return false;
    }
    return true;
}

inline std::vector<std::string> ListPresetsInUserDir(const fs::path& userDir) {
    std::vector<std::string> out;
    std::error_code ec;
    if (!fs::exists(userDir, ec)) return out;
    for (const auto& de : fs::directory_iterator(userDir, ec)) {
        if (!de.is_regular_file(ec)) continue;
        const std::string fn = FsPathToUtf8(de.path().filename());
        constexpr std::string_view kSuffix = ".mhpreset.json";
        if (fn.size() > kSuffix.size() && fn.ends_with(kSuffix)) {
            out.push_back(fn.substr(0, fn.size() - kSuffix.size()));
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// ============================================================================
// Strict Torso Skin & Universal Anatomical Collar Gates + Per-Save Cosave Codec
// ============================================================================
inline bool ContainsSubstrCI(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty() || hay.size() < needle.size()) return false;
    for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            const unsigned char a = static_cast<unsigned char>(hay[i + j]);
            const unsigned char b = static_cast<unsigned char>(needle[j]);
            if (std::tolower(a) != std::tolower(b)) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

inline bool IsGenuineTorsoSkinGeometry(std::string_view nodeName, std::string_view diffPath,
                                       bool acceptUnlabelledForCollarProbe = false, bool matchesNakedSkinRecord = false) noexcept {
    if (metahead::isOverlaySkinInput(nodeName, diffPath) || metahead::isEquipmentSurfaceTexture(diffPath,matchesNakedSkinRecord)) return false;
    static constexpr std::string_view kBadNodeTokens[] = {
        "hand", "finger", "nail", "glove", "gauntlet",
        "feet", "foot", "toe", "boot", "shoe", "calf",
        "vagina", "anus", "canal", "clitoris", "genital", "penis", "schlong",
        "boxer", "brief", "panties", "bikini", "bra", "lingerie"
    };
    for (std::string_view tok : kBadNodeTokens) {
        if (ContainsSubstrCI(nodeName, tok)) return false;
    }
    // Bethesda's vanilla Skyrim female/male bodies and TNG 4.2.7 name their torso skin mesh
    // `FemaleUnderwearBody:0` / `MaleUnderwearBody:0`, alongside separate `FemaleUnderwear` /
    // `MaleUnderwear_1` cloth meshes. Reject underwear garments while accepting `*UnderwearBody*`
    // whose diffuse is actual body skin!
    if (ContainsSubstrCI(nodeName, "underwear")) {
        const bool isVanillaUnderwearBody = ContainsSubstrCI(nodeName, "body") && !ContainsSubstrCI(diffPath, "underwear");
        if (!isVanillaUnderwearBody) return false;
    }
    // An exact match to this actor's naked body diffuse is stronger than a
    // substring in a third-party package name ("Scarlett" or "Handmade").
    if (matchesNakedSkinRecord)
        return !metahead::isOtherBodyPartTexture(nodeName) && !metahead::isOtherBodyPartTexture(diffPath);

    static constexpr std::string_view kBadTexTokens[] = {
        "hand", "glove", "gauntlet",
        "feet", "foot", "boot", "shoe",
        "head", "face", "brow", "eye", "mouth", "teeth", "tongue", "hair", "beard", "scar",
        "vagina", "anus", "canal", "clitoris", "genital", "penis", "schlong",
        "underwear", "boxer", "brief", "panties", "bikini", "bra", "lingerie",
        "helmet", "shield", "weapon", "quiver", "arrow", "cloak", "cape"
    };
    for (std::string_view tok : kBadTexTokens) {
        if (ContainsSubstrCI(diffPath, tok)) return false;
    }

    const bool hasTorsoSkinTexHint =
        ContainsSubstrCI(diffPath, "body") ||
        ContainsSubstrCI(diffPath, "torso") ||
        ContainsSubstrCI(diffPath, "skin");
    const bool hasKnownTorsoNode =
        ContainsSubstrCI(nodeName, "3ba") ||
        ContainsSubstrCI(nodeName, "cbbe") ||
        ContainsSubstrCI(nodeName, "unp") ||
        ContainsSubstrCI(nodeName, "ube") ||
        ContainsSubstrCI(nodeName, "himbo") ||
        ContainsSubstrCI(nodeName, "sam") ||
        ContainsSubstrCI(nodeName, "sos") ||
        ContainsSubstrCI(nodeName, "torso") ||
        ContainsSubstrCI(nodeName, "body") ||
        nodeName == "BaseShape";

    if (diffPath.empty()) {
        return hasKnownTorsoNode || acceptUnlabelledForCollarProbe;
    }
    if ((ContainsSubstrCI(diffPath, "armor") || ContainsSubstrCI(diffPath, "clothes") ||
         ContainsSubstrCI(diffPath, "cuirass") || ContainsSubstrCI(diffPath, "plate")) &&
        !hasTorsoSkinTexHint)
    {
        return false;
    }
    return acceptUnlabelledForCollarProbe || hasTorsoSkinTexHint || hasKnownTorsoNode ||
           ContainsSubstrCI(diffPath, "actors\\character") ||
           ContainsSubstrCI(diffPath, "actors/character");
}

inline int TorsoSkinMaterialScore(std::string_view node, std::string_view diffuse, std::uint32_t vertices,
                                  bool matchesNakedSkinRecord = false) noexcept {
    if (!IsGenuineTorsoSkinGeometry(node, diffuse, false, matchesNakedSkinRecord)) return -1;
    int score = 100;
    if (node == "3BA" || node == "CBBE" || node == "BaseShape" || ContainsSubstrCI(node, "torso") ||
        ContainsSubstrCI(node, "body") || node == "UNP" || node == "BHUNP" || ContainsSubstrCI(node, "himbo")) score += 1000;
    if (ContainsSubstrCI(diffuse, "body")) score += 500;
    if (vertices > 1000) score += 250;
    return score;
}

inline int NakedModelSkinScore(std::string_view node,std::string_view diffuse,std::uint32_t vertices,
                              bool skinned,bool eligibleMaterial,bool verifiedCollar,bool recordedDiffuse) noexcept {
    if (!skinned || !eligibleMaterial || !IsGenuineTorsoSkinGeometry(node,diffuse,verifiedCollar,recordedDiffuse)) return -1;
    if (verifiedCollar) return std::numeric_limits<int>::max();
    return TorsoSkinMaterialScore(node,diffuse,vertices,recordedDiffuse);
}

inline bool IsAnatomicalCollarRingValid(
    const std::vector<agy_m3::Vec3>& liveRing,
    const std::array<agy_m3::Vec3, 26>& refCollar) noexcept
{
    if (liveRing.size() < 16u || liveRing.size() > 96u) return false;

    double rcx = 0.0, rcy = 0.0, rcz = 0.0;
    for (const auto& p : refCollar) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return false;
        rcx += p.x; rcy += p.y; rcz += p.z;
    }
    rcx /= 26.0; rcy /= 26.0; rcz /= 26.0;

    double rRef = 0.0;
    for (const auto& p : refCollar) {
        const double dx = p.x - rcx;
        const double dy = p.y - rcy;
        rRef += std::sqrt(dx * dx + dy * dy);
    }
    rRef /= 26.0;

    double cx = 0.0, cy = 0.0, cz = 0.0;
    for (const auto& p : liveRing) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return false;
        cx += p.x; cy += p.y; cz += p.z;
    }
    const double invN = 1.0 / static_cast<double>(liveRing.size());
    cx *= invN; cy *= invN; cz *= invN;

    // Compare the overall opening in bind space before checking its local contour.
    if (std::abs(cx - rcx) > 2.2 || std::abs(cy - rcy) > 3.6 || std::abs(cz - rcz) > 4.2) {
        return false;
    }

    double rMean = 0.0, rMax = 0.0, rMin = 1e9;
    for (const auto& p : liveRing) {
        const double dx = p.x - cx;
        const double dy = p.y - cy;
        const double r = std::sqrt(dx * dx + dy * dy);
        rMean += r;
        rMax = std::max(rMax, r);
        rMin = std::min(rMin, r);
    }
    rMean *= invN;

    if (std::abs(rMean - rRef) > 3.2 || rMax > rRef + 4.0 || rMin < std::max(1.6, rRef - 3.4)) {
        return false;
    }
    // A pair of displaced skin vertices can cancel out in the center and radius.
    // Compare heights at equal distances on the actual XY perimeter. Using a
    // physical span preserves tilted openings and unevenly subdivided body rims.
    const auto n = liveRing.size();
    std::array<double,96> edge{};
    double perimeter = 0.0;
    for (std::size_t i=0; i<n; ++i) {
        const auto& a=liveRing[i];
        const auto& b=liveRing[(i+1)%n];
        const double dx=b.x-a.x, dy=b.y-a.y;
        edge[i]=std::sqrt(dx*dx+dy*dy);
        perimeter+=edge[i];
    }
    if (perimeter<=1e-6) return false;
    const double span=perimeter/refCollar.size();
    const auto flankHeight=[&](std::size_t at,bool forward) {
        double remaining=span;
        for (std::size_t j=0; j<n; ++j) {
            const auto next=forward ? (at+1)%n : (at+n-1)%n;
            const double length=edge[forward ? at : next];
            if (length>0.0 && remaining<=length) {
                return liveRing[at].z+(liveRing[next].z-liveRing[at].z)*(remaining/length);
            }
            remaining-=length;
            at=next;
        }
        return static_cast<double>(liveRing[at].z);
    };
    for (std::size_t i=0; i<n; ++i) {
        const double localMean=.5*(flankHeight(i,false)+flankHeight(i,true));
        if (std::abs(liveRing[i].z-localMean)>.45*rMean) return false;
    }
    return true;
}

inline constexpr std::uint32_t kCosaveBlobMagicLegacyV6 = 0x36544341u; // 'ACT6' little-endian
inline constexpr std::uint32_t kCosaveBlobMagicLegacyV7 = 0x37544341u; // 'ACT7' little-endian
inline constexpr std::uint32_t kCosaveBlobMagicLegacyV8 = 0x38544341u; // 'ACT8' little-endian
inline constexpr std::uint32_t kCosaveBlobMagic         = 0x39544341u; // 'ACT9' little-endian
inline constexpr std::uint32_t kCosaveBlobVersion       = 1u;

inline std::vector<CustomMakeupCatalogEntry> ScanCustomMakeupDirectories(const std::vector<fs::path>& searchDirs) {
    std::vector<CustomMakeupCatalogEntry> out;
    std::unordered_map<std::string, std::size_t> seenIds;

    for (const auto& dir : searchDirs) {
        std::error_code ec;
        if (dir.empty() || !fs::exists(dir, ec) || !fs::is_directory(dir, ec)) continue;

        std::vector<fs::path> files;
        for (const auto& de : fs::directory_iterator(dir, ec)) {
            if (!de.is_regular_file(ec)) continue;
            std::string ext = FsPathToUtf8(de.path().extension());
            for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (ext != ".png" && ext != ".dds") continue;
            const std::string stem = FsPathToUtf8(de.path().stem());
            if (stem.empty() || stem.starts_with("_UV_Reference_Template")) continue;
            files.push_back(de.path());
        }
        std::sort(files.begin(), files.end());

        for (const auto& imgPath : files) {
            const std::string stem = FsPathToUtf8(imgPath.stem());
            if (stem.empty()) continue;
            std::string keyLow = stem;
            for (char& ch : keyLow) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

            CustomMakeupCatalogEntry item{};
            item.id            = stem;
            item.displayNameZh = stem;
            item.displayNameEn = stem;
            item.filePath      = imgPath;

            fs::path sidecar = imgPath;
            sidecar.replace_extension(L".json");
            if (fs::is_regular_file(sidecar, ec)) {
                std::string metadata;
                if (ReadSmallTextFile(sidecar,256u*1024u,metadata)) {
                    rapidjson::Document jd;
                    jd.Parse<rapidjson::kParseIterativeFlag>(metadata.data(),metadata.size());
                    if (!jd.HasParseError() && jd.IsObject()) {
                        if (jd.HasMember("name_zh") && jd["name_zh"].IsString()) item.displayNameZh = jd["name_zh"].GetString();
                        else if (jd.HasMember("display_name_zh") && jd["display_name_zh"].IsString()) item.displayNameZh = jd["display_name_zh"].GetString();

                        if (jd.HasMember("name_en") && jd["name_en"].IsString()) item.displayNameEn = jd["name_en"].GetString();
                        else if (jd.HasMember("display_name_en") && jd["display_name_en"].IsString()) item.displayNameEn = jd["display_name_en"].GetString();

                        if (jd.HasMember("category") && jd["category"].IsString()) item.category = jd["category"].GetString();
                        if (jd.HasMember("default_mode") && jd["default_mode"].IsUint()) item.defaultMode = std::min(jd["default_mode"].GetUint(), 3u);
                        if (jd.HasMember("default_strength") && jd["default_strength"].IsNumber()) {
                            item.defaultStrength = std::clamp(static_cast<float>(jd["default_strength"].GetDouble()), 0.0f, 3.00f);
                        }
                        if (jd.HasMember("default_gloss") && jd["default_gloss"].IsNumber()) {
                            item.defaultGlossBoost = std::clamp(static_cast<float>(jd["default_gloss"].GetDouble()), -1.0f, 2.00f);
                        } else if (jd.HasMember("default_gloss_boost") && jd["default_gloss_boost"].IsNumber()) {
                            item.defaultGlossBoost = std::clamp(static_cast<float>(jd["default_gloss_boost"].GetDouble()), -1.0f, 2.00f);
                        }
                        const char* colKey = jd.HasMember("default_color_rgb") ? "default_color_rgb" : (jd.HasMember("default_tint_rgb") ? "default_tint_rgb" : nullptr);
                        if (colKey && jd[colKey].IsArray() && jd[colKey].Size() == 3) {
                            for (rapidjson::SizeType k = 0; k < 3; ++k) {
                                if (jd[colKey][k].IsNumber()) {
                                    item.defaultTintRGB[k] = std::clamp(static_cast<float>(jd[colKey][k].GetDouble()), 0.0f, 1.0f);
                                }
                            }
                        }
                    }
                }
            }

            const auto it = seenIds.find(keyLow);
            if (it != seenIds.end()) {
                // Later searchDirs (e.g. player's `MetaHeadUser/CustomMakeup`) override earlier pack defaults!
                out[it->second] = std::move(item);
            } else {
                seenIds[keyLow] = out.size();
                out.push_back(std::move(item));
            }
        }
    }
    return out;
}

// Exports a 2048x2048 Meta-UV Anatomical Makeup Guide (`_UV_Reference_Template_2048.png`) + Chinese/English README
// so any player or artist can paint custom eyeshadows, nose contour, freckles, or markings in Photoshop/CSP/Procreate/Krita!
inline bool ExportCustomMakeupUvTemplate(const fs::path& outDir, fs::path& outPngPath, std::string& outErr) {
    constexpr UINT S = 2048u;
    std::vector<std::uint8_t> img(static_cast<std::size_t>(S) * static_cast<std::size_t>(S) * 4u, 0u);
    for (std::size_t i = 0; i < static_cast<std::size_t>(S) * S; ++i) {
        img[i * 4u + 0u] = 24u;
        img[i * 4u + 1u] = 22u;
        img[i * 4u + 2u] = 20u;
        img[i * 4u + 3u] = 255u;
    }

    auto putPx = [&](int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b, float a) noexcept {
        if (x < 0 || x >= static_cast<int>(S) || y < 0 || y >= static_cast<int>(S)) return;
        std::uint8_t* p = img.data() + (static_cast<std::size_t>(y) * S + static_cast<std::size_t>(x)) * 4u;
        const float w = std::clamp(a, 0.0f, 1.0f);
        p[0] = static_cast<std::uint8_t>(std::clamp(std::lround(p[0] * (1.0f - w) + r * w), 0l, 255l));
        p[1] = static_cast<std::uint8_t>(std::clamp(std::lround(p[1] * (1.0f - w) + g * w), 0l, 255l));
        p[2] = static_cast<std::uint8_t>(std::clamp(std::lround(p[2] * (1.0f - w) + b * w), 0l, 255l));
    };
    auto drawEllipseOutline = [&](float cx, float cy, float rx, float ry, std::uint8_t r, std::uint8_t g, std::uint8_t b, float thick = 2.0f) {
        const int x0 = std::max(0, static_cast<int>(cx - rx - thick - 2.0f));
        const int x1 = std::min(static_cast<int>(S) - 1, static_cast<int>(cx + rx + thick + 2.0f));
        const int y0 = std::max(0, static_cast<int>(cy - ry - thick - 2.0f));
        const int y1 = std::min(static_cast<int>(S) - 1, static_cast<int>(cy + ry + thick + 2.0f));
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const float u = (static_cast<float>(x) - cx) / std::max(rx, 1.0f);
                const float v = (static_cast<float>(y) - cy) / std::max(ry, 1.0f);
                const float rad = std::sqrt(u * u + v * v);
                const float distPx = std::abs(rad - 1.0f) * std::min(rx, ry);
                if (distPx <= thick) {
                    putPx(x, y, r, g, b, 0.85f * (1.0f - distPx / (thick + 0.5f)));
                }
            }
        }
    };
    auto drawRectOutline = [&](int x0, int y0, int x1, int y1, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
        for (int x = x0; x <= x1; ++x) { putPx(x, y0, r, g, b, 0.70f); putPx(x, y1, r, g, b, 0.70f); }
        for (int y = y0; y <= y1; ++y) { putPx(x0, y, r, g, b, 0.70f); putPx(x1, y, r, g, b, 0.70f); }
    };

    // Subtle 128px UV grid + center symmetry axis `x = 1024` + neck-seam boundary `y = 1648`
    for (int g = 128; g < 2048; g += 128) {
        for (int i = 0; i < 2048; ++i) {
            putPx(g, i, 56, 52, 48, 0.35f);
            putPx(i, g, 56, 52, 48, 0.35f);
        }
    }
    for (int y = 0; y < 2048; ++y) putPx(1024, y, 212, 184, 136, 0.75f);
    for (int x = 0; x < 2048; ++x) putPx(x, 1648, 224, 92, 92, 0.85f);

    // Active Face Box `[256..1792, 256..1648]` + Brow Box `[512..1536, 512..768]`
    drawRectOutline(256, 256, 1791, 1648, 128, 172, 216);
    drawRectOutline(512, 512, 1535, 767, 152, 198, 142);

    // Left & Right Eyes (`cx=792 / 1256, cy=780`), Upper Crease (`cy=742`), Aegyo-Sal (`cy=812`)
    for (float cx : { 792.0f, 1256.0f }) {
        drawEllipseOutline(cx, 780.0f, 118.0f, 24.0f, 96, 214, 232, 2.2f);
        drawEllipseOutline(cx, 742.0f, 148.0f, 48.0f, 218, 164, 118, 1.8f);
        drawEllipseOutline(cx, 812.0f, 108.0f, 14.0f, 236, 206, 142, 1.6f);
    }
    // Nasion `(1024, 768)` -> Nasal Sidewalls `(1024 +- 98)` -> Nose Tip `(1024, 965)`
    for (int y = 690; y <= 985; ++y) {
        putPx(1024 - 96, y, 188, 152, 126, 0.75f);
        putPx(1024 + 96, y, 188, 152, 126, 0.75f);
    }
    drawEllipseOutline(1024.0f, 965.0f, 44.0f, 30.0f, 244, 218, 168, 2.0f);
    // Cheek Blush (`710 / 1338, 1005`) & Cheekbone Contour (`568 / 1480, 1135`)
    drawEllipseOutline(710.0f, 1005.0f, 140.0f, 88.0f, 232, 134, 142, 1.8f);
    drawEllipseOutline(1338.0f, 1005.0f, 140.0f, 88.0f, 232, 134, 142, 1.8f);
    drawEllipseOutline(568.0f, 1135.0f, 88.0f, 120.0f, 174, 136, 112, 1.8f);
    drawEllipseOutline(1480.0f, 1135.0f, 88.0f, 120.0f, 174, 136, 112, 1.8f);
    // Lip Vermilion (`1024, 1206`) & Forehead Huadian center (`1024, 588`)
    drawEllipseOutline(1024.0f, 1206.0f, 168.0f, 54.0f, 228, 98, 118, 2.2f);
    drawEllipseOutline(1024.0f, 588.0f, 34.0f, 42.0f, 238, 198, 108, 2.0f);

    std::error_code ec;
    fs::create_directories(outDir, ec);
    outPngPath = outDir / L"_UV_Reference_Template_2048.png";
    if (!agy_m2::WriteRgba8PngFile(outPngPath, img.data(), S, S, outErr)) {
        return false;
    }

    const fs::path readmePath = outDir / L"README_自定义妆容制作指南.txt";
    std::ofstream rfs(readmePath, std::ios::binary | std::ios::trunc);
    if (rfs) {
        const char* doc =
            "=== MetaHead Studio 自定义妆容接口指南 (v2.2) ===\r\n"
            "1. 打开同目录下的 _UV_Reference_Template_2048.png (2048x2048 标准 Meta-UV 对位参考底图)：\r\n"
            "   - 金色竖线 (X=1024)：面部正中对称轴\r\n"
            "   - 青色椭圆 (792,786 / 1256,786)：左右眼裂开口；外圈橙线为眼窝眼影区，下方暖金线为卧蚕区\r\n"
            "   - 棕线走廊 (X=928 / 1120, Y=690..985) 与圆圈 (1024,965)：鼻根鼻梁阴影与鼻尖高光区\r\n"
            "   - 粉红椭圆：苹果肌腮红区；外侧棕圈：颧骨下颌修容区；玫红椭圆 (1024,1206)：双唇区\r\n"
            "   - 底部红线 (Y=1648)：颈部安全边界线（请在此红线上方绘制，保证颈部接缝平滑无痕）\r\n\r\n"
            "2. 在 Photoshop / Procreate / CSP / Krita 中新建透明图层绘制妆容，隐藏参考底图后导出为透明背景 .png 或 .dds (推荐 1024x1024 或 2048x2048)，放入：\r\n"
            "   - Data\\SKSE\\Plugins\\MetaHeadUser\\CustomMakeup\\  (个人自定义目录)\r\n"
            "   - 或 Data\\textures\\MetaHeadMakeup\\                  (妆容 Mod 发布目录)\r\n\r\n"
            "3. 游戏内打开 MetaHead Studio ->「肤色与妆容」->「自定义妆容」，点击「刷新妆容库」即可热加载并叠加最多 4 层自定义妆容！\r\n"
            "   支持 4 种混合模式：0=单色遮罩(可用调色盘任意改色)、1=全彩直混(保留贴图本身多色图案)、2=修容叠底、3=珠光提亮。\r\n";
        rfs.write(doc, static_cast<std::streamsize>(std::strlen(doc)));
    }
    return true;
}

inline constexpr std::uint32_t kMaxCosaveActors = 4096u;
inline constexpr std::uint32_t kMaxCosaveActorBytes = 65536u;
inline constexpr std::uint32_t kMaxCosaveRecordBytes = 12u + kMaxCosaveActors * (8u + kMaxCosaveActorBytes);

template <typename MapType>
inline std::vector<std::uint8_t> SerializeActorMapToCosaveBlob(const MapType& actorStates) {
    std::vector<std::uint8_t> out;
    auto writeU32 = [&](std::uint32_t v) {
        const auto oldSize = out.size();
        out.resize(oldSize + sizeof(v));
        std::memcpy(out.data() + oldSize, &v, sizeof(v));
    };
    writeU32(kCosaveBlobMagic);
    writeU32(kCosaveBlobVersion);
    writeU32(0u);
    std::uint32_t count = 0;
    // Deterministic order with the player (0x14) first, so the record limit can
    // never drop the player's own appearance.
    std::vector<std::uint32_t> order;
    order.reserve(actorStates.size());
    for (const auto& [fid, st] : actorStates) if (fid != 0u) order.push_back(static_cast<std::uint32_t>(fid));
    std::sort(order.begin(), order.end(), [](std::uint32_t a, std::uint32_t b) {
        if ((a == 0x14u) != (b == 0x14u)) return a == 0x14u;
        return a < b;
    });
    for (const auto fid : order) {
        const auto& st = actorStates.at(fid);
        std::string js = SerializeActorStateToJson(st, "", true);
        if (js.empty() || js.size() > kMaxCosaveActorBytes) continue;
        writeU32(static_cast<std::uint32_t>(fid));
        writeU32(static_cast<std::uint32_t>(js.size()));
        out.insert(out.end(), js.begin(), js.end());
        if (++count == kMaxCosaveActors) break;
    }
    std::memcpy(out.data() + 8u, &count, sizeof(count));
    return out;
}

template <typename ReadFn, typename MapType, typename FormIdResolverFn>
inline bool ReadActorMapFromCosaveRecord(
    std::size_t size,
    ReadFn&& read,
    MapType& outStates,
    FormIdResolverFn&& resolveFid)
{
    if (size < 12u || size > kMaxCosaveRecordBytes) return false;
    auto readExact = [&](void* dst, std::uint32_t bytes) {
        if (bytes > size || !read(dst, bytes)) return false;
        size -= bytes;
        return true;
    };
    auto readU32 = [&](std::uint32_t& v) { return readExact(&v, sizeof(v)); };
    std::uint32_t magic = 0u, ver = 0u, count = 0u;
    if (!readU32(magic) || !readU32(ver) || !readU32(count)) return false;
    if ((magic != kCosaveBlobMagic && magic != kCosaveBlobMagicLegacyV8 &&
         magic != kCosaveBlobMagicLegacyV7 && magic != kCosaveBlobMagicLegacyV6) ||
        ver != kCosaveBlobVersion || count > kMaxCosaveActors)
    {
        return false;
    }

    MapType loaded;
    for (std::uint32_t i = 0u; i < count; ++i) {
        std::uint32_t oldFid = 0u, jsLen = 0u;
        if (!readU32(oldFid) || !readU32(jsLen)) return false;
        if (jsLen == 0u || jsLen > kMaxCosaveActorBytes || jsLen > size) return false;
        std::string js(jsLen, '\0');
        if (!readExact(js.data(), jsLen)) return false;

        std::uint32_t newFid = 0u;
        if (!resolveFid(oldFid, newFid) || newFid == 0u) {
            continue;
        }
        ActorCustomizationState st{};
        std::string err;
        if (!DeserializeActorStateFromJson(js, st, err, true) || !loaded.emplace(newFid,std::move(st)).second) return false;
    }
    if (size != 0) return false;
    outStates = std::move(loaded);
    return true;
}

template <typename MapType, typename FormIdResolverFn>
inline bool DeserializeActorMapFromCosaveBlob(const std::uint8_t* data, std::size_t size,
    MapType& outStates, FormIdResolverFn&& resolveFid)
{
    if (!data) return false;
    return ReadActorMapFromCosaveRecord(size, [&](void* dst, std::uint32_t bytes) {
        std::memcpy(dst, data, bytes);
        data += bytes;
        return true;
    }, outStates, resolveFid);
}

struct FrameworkConfig {
    std::uint32_t studioHotkeyDIK = 0x3Cu; // DIK_F2 = 0x3C
    std::uint32_t studioHotkeyVK  = 0x71u; // VK_F2  = 0x71
    bool          studioHotkeyShift = false;
    bool          studioHotkeyCtrl  = false;
    bool          studioHotkeyAlt   = false;

    std::string   showcasePlugin;
    std::uint32_t showcaseFemaleLocalFormID = 0x000800u;
    std::uint32_t showcaseMaleLocalFormID   = 0x000810u;

    [[nodiscard]] StudioHotkeyBinding ToHotkeyBinding() const noexcept {
        StudioHotkeyBinding hk{};
        hk.dik   = studioHotkeyDIK;
        hk.vk    = studioHotkeyVK;
        hk.shift = studioHotkeyShift;
        hk.ctrl  = studioHotkeyCtrl;
        hk.alt   = studioHotkeyAlt;
        return hk;
    }

    void ApplyHotkeyBinding(const StudioHotkeyBinding& hk) noexcept {
        if (!IsAllowedStudioHotkey(hk)) return;
        studioHotkeyDIK   = hk.dik;
        studioHotkeyVK    = hk.vk;
        studioHotkeyShift = hk.shift;
        studioHotkeyCtrl  = hk.ctrl;
        studioHotkeyAlt   = hk.alt;
    }

    StudioHotkeyBinding diagnosticKey{0,0};
    bool DiagnosticShortcut(unsigned code,bool ctrl,bool alt,bool shift) const noexcept {
        return diagnosticKey.dik && code==diagnosticKey.dik && ctrl==diagnosticKey.ctrl && alt==diagnosticKey.alt && shift==diagnosticKey.shift;
    }
    enum class StudioShortcut { None, Close, Capture };
    [[nodiscard]] StudioShortcut StudioKey(unsigned code,bool down,bool ctrl,bool alt,bool shift,bool textBusy) const noexcept {
        if (!down) return StudioShortcut::None;
        const bool openBinding=code==studioHotkeyDIK && ctrl==studioHotkeyCtrl && alt==studioHotkeyAlt && shift==studioHotkeyShift;
        const bool functionKey=(code>=0x3bu && code<=0x44u) || code==0x57u || code==0x58u;
        if (code==0x01u || (openBinding && (!textBusy || ctrl || alt || functionKey))) return StudioShortcut::Close;
        if (!textBusy && DiagnosticShortcut(code,ctrl,alt,shift)) return StudioShortcut::Capture;
        if (!textBusy && code==0x0fu) return StudioShortcut::Close;
        return StudioShortcut::None;
    }
    enum class GameplayShortcut { None, OpenStudio, Capture, RefreshSkin };

    template<class Button, class Device>
    [[nodiscard]] GameplayShortcut GameplayButton(const Button& button, Device keyboard,
                                                  bool ctrl, bool alt, bool shift) const noexcept {
        if (button.GetDevice() != keyboard || !button.IsDown()) return GameplayShortcut::None;
        const auto code = button.GetIDCode();
        if (code == studioHotkeyDIK && ctrl == studioHotkeyCtrl && alt == studioHotkeyAlt && shift == studioHotkeyShift)
            return GameplayShortcut::OpenStudio;
        if (DiagnosticShortcut(code,ctrl,alt,shift)) return GameplayShortcut::Capture;
        if (ctrl || alt || shift) return GameplayShortcut::None;
        if (code == 0x57u && enableQuickFunctionKeys) return GameplayShortcut::RefreshSkin;
        return GameplayShortcut::None;
    }

    bool          enableSMF3Integration = true;
    bool          enableHelmetHairOcclusion = true;
    bool          enableQuickFunctionKeys = false; // same as the shipped INI when missing
    bool          preserveCamera = false;
    bool          enableBtps = false;
    bool          traceStudioOpen = false;
    bool          enableStudioExtensions = true;
    // Registers rebuilt head parts with the scene's light/shadow lists like the
    // game's own head-part attach. Off only for diagnosis.
    bool          enableSceneLightRegistration = true;
    // Skin compose output texture budget: 0 = Auto (2048 on >4.5 GB VRAM & >10 GB RAM,
    // 1024 on 4 GB VRAM / 8 GB RAM / 4 GB RAM rigs), 2048 = Always 2K, 1024 = Always 1K.
    std::uint32_t skinComposeResolution = 0u;
    float         defaultStudioLightIntensity = 1.18f;
    float         uiScaleOverride = 0.0f;
    std::string   uiLanguage = "zh";

    [[nodiscard]] static std::uint32_t ChooseSkinComposeDimension(
        std::uint32_t configuredMode,
        std::uint64_t totalSystemRamMiB,
        std::uint64_t dedicatedVideoRamMiB) noexcept
    {
        if (configuredMode == 2048u) return 2048u;
        if (configuredMode == 1024u) return 1024u;
        // Auto: zero visual compromise on normal/high-end PCs (>10 GiB RAM & >4.5 GiB VRAM);
        // on 8 GiB / 4 GiB RAM or <=4 GiB VRAM rigs, output 1024^2 BC7 (73% less VRAM/actor!)
        // downsampled cleanly from the full 2048^2 shader pass so collar seam accuracy stays exact.
        const bool constrainedRam  = (totalSystemRamMiB > 0u && totalSystemRamMiB <= 10240u);
        const bool constrainedVram = (dedicatedVideoRamMiB > 0u && dedicatedVideoRamMiB <= 4608u);
        return (constrainedRam || constrainedVram) ? 1024u : 2048u;
    }

    void LoadCompatibility(std::string_view text) {
        // A separate mod may override only compatibility settings, never bindings,
        // resolution, language or a user's stored choices.
        if (text.empty() || text.size()>4096 || text.find('\0')!=std::string_view::npos) return;
        FrameworkConfig tmp;
        tmp.preserveCamera=preserveCamera;
        tmp.enableBtps=enableBtps;
        tmp.traceStudioOpen=traceStudioOpen;
        tmp.enableStudioExtensions=enableStudioExtensions;
        tmp.LoadFromText(text);
        preserveCamera=tmp.preserveCamera;
        enableBtps=tmp.enableBtps;
        traceStudioOpen=tmp.traceStudioOpen;
        enableStudioExtensions=tmp.enableStudioExtensions;
    }

    void LoadFromText(std::string_view text) {
        if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
        if (text.find('\0')!=std::string_view::npos || text.size()>256u*1024u) return;
        const auto previousHotkey=ToHotkeyBinding();
        std::istringstream iss{ std::string(text) };
        std::string line;
        while (std::getline(iss, line)) {
            const auto hashPos = line.find_first_of(";#");
            if (hashPos != std::string::npos) line.resize(hashPos);
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            auto trim = [](std::string s) {
                while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
                while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
                return s;
            };
            const std::string k = trim(line.substr(0, eq));
            const std::string v = trim(line.substr(eq + 1));
            if (k.empty() || v.empty()) continue;
            auto parseBool = [](const std::string& val) noexcept {
                return (val == "1" || val == "true" || val == "True" || val == "TRUE");
            };
            try {
                if (k == "StudioHotkeyDIK") studioHotkeyDIK = static_cast<std::uint32_t>(std::stoul(v, nullptr, 0));
                else if (k == "StudioHotkeyVK") studioHotkeyVK = static_cast<std::uint32_t>(std::stoul(v, nullptr, 0));
                else if (k == "StudioHotkeyShift") studioHotkeyShift = parseBool(v);
                else if (k == "StudioHotkeyCtrl") studioHotkeyCtrl = parseBool(v);
                else if (k == "StudioHotkeyAlt") studioHotkeyAlt = parseBool(v);
                else if (k == "ShowcasePlugin") showcasePlugin = v;
                else if (k == "ShowcaseFemaleLocalFormID") showcaseFemaleLocalFormID = static_cast<std::uint32_t>(std::stoul(v, nullptr, 0)) & 0x00FFFFFFu;
                else if (k == "ShowcaseMaleLocalFormID") showcaseMaleLocalFormID = static_cast<std::uint32_t>(std::stoul(v, nullptr, 0)) & 0x00FFFFFFu;
                else if (k == "EnableSMF3Integration") enableSMF3Integration = parseBool(v);
                else if (k == "EnableHelmetHairOcclusion") enableHelmetHairOcclusion = parseBool(v);
                else if (k == "EnableQuickFunctionKeys") enableQuickFunctionKeys = parseBool(v);
                else if (k == "PreserveGameCamera") preserveCamera = parseBool(v);
                else if (k == "EnableBTPSIntegration") enableBtps = parseBool(v);
                else if (k == "TraceStudioOpen") traceStudioOpen = parseBool(v);
                else if (k == "EnableStudioExtensions") enableStudioExtensions = parseBool(v);
                else if (k == "EnableSceneLightRegistration") enableSceneLightRegistration = parseBool(v);
                else if (k == "SkinComposeResolution") {
                    if (v == "Auto" || v == "auto" || v == "AUTO" || v == "0") skinComposeResolution = 0u;
                    else if (v == "1024" || v == "1k" || v == "1K") skinComposeResolution = 1024u;
                    else if (v == "2048" || v == "2k" || v == "2K") skinComposeResolution = 2048u;
                }
                else if (k == "DefaultStudioLightIntensity" || k == "UIScaleOverride") {
                    const float value=std::stof(v);
                    if (std::isfinite(value)) {
                        if (k == "UIScaleOverride") uiScaleOverride=std::clamp(value,0.f,2.5f);
                        else defaultStudioLightIntensity=std::clamp(value,.1f,4.f);
                    }
                }
                else if (k == "UILanguage") {
                    if (v == "auto" || v == "Auto") uiLanguage = "auto";
                    else if (v == "en" || v == "EN" || v == "English") uiLanguage = "en";
                    else if (v == "zh" || v == "ZH" || v == "Chinese") uiLanguage = "zh";
                }
            } catch (...) {
            }
        }
        if (!IsAllowedStudioHotkey(ToHotkeyBinding())) ApplyHotkeyBinding(previousHotkey);
    }

    enum class InstallBinding { framework, existing, f2, f6, shiftF2, ctrlF2 };
    InstallBinding installBinding=InstallBinding::framework;

    void ApplyInstallOptions(std::string_view text) {
        if (text.size()>512u) return;
        std::istringstream stream{std::string(text)};
        std::string line;
        while (std::getline(stream,line)) {
            if (!line.empty() && line.back()=='\r') line.pop_back();
            if (line=="UILanguage=zh") uiLanguage="zh";
            else if (line=="UILanguage=en") uiLanguage="en";
            else if (line=="InstallHotkey=f2") installBinding=InstallBinding::f2;
            else if (line=="InstallHotkey=f6") installBinding=InstallBinding::f6;
            else if (line=="InstallHotkey=shift-f2") installBinding=InstallBinding::shiftF2;
            else if (line=="InstallHotkey=ctrl-f2") installBinding=InstallBinding::ctrlF2;
            else if (line=="InstallHotkey=existing") installBinding=InstallBinding::existing;
        }
        if (installBinding!=InstallBinding::framework) {
            StudioHotkeyBinding key{};
            key.dik=installBinding==InstallBinding::f6 ? 0x40u : 0x3cu;
            key.vk=installBinding==InstallBinding::f6 ? 0x75u : 0x71u;
            key.ctrl=installBinding==InstallBinding::ctrlF2;
            key.shift=installBinding==InstallBinding::shiftF2;
            key.alt=false;
            ApplyHotkeyBinding(key);
        }
    }

    const char* InstallPresetName() const noexcept {
        switch (installBinding) {
            case InstallBinding::f2: return "f2";
            case InstallBinding::f6: return "f6";
            case InstallBinding::shiftF2: return "shift-f2";
            case InstallBinding::ctrlF2: return "ctrl-f2";
            case InstallBinding::existing: return "existing";
            default: return "";
        }
    }

    // A single user-owned binding follows the player through installer upgrades.
    // Apply an explicit preset once. Subsequent starts honor edits made in the UI.
    bool ResolveUserHotkey(const StudioSettingsPaths& paths) {
        auto saved = ToHotkeyBinding();
        std::string previousPreset;
        const bool found = paths.Load(saved,previousPreset,diagnosticKey);
        const std::string_view preset = InstallPresetName();
        const bool keep = installBinding==InstallBinding::existing || installBinding==InstallBinding::framework;
        if (found && (keep || previousPreset==preset)) ApplyHotkeyBinding(saved);
        if (diagnosticKey==ToHotkeyBinding()) diagnosticKey={0,0};
        if (installBinding==InstallBinding::framework || (!found && keep) ||
            (found && (previousPreset==preset || (keep && previousPreset.empty())))) return true;
        return paths.Save(ToHotkeyBinding(),InstallPresetName(),diagnosticKey);
    }
    bool ResolveUserHotkey(const fs::path& path) { return ResolveUserHotkey(StudioSettingsPaths{path,{}}); }

    enum class ShortcutEdit { none, saved, conflict, failed };
    ShortcutEdit CommitShortcutEdit(const StudioUiCommandBatch& cmds,const StudioSettingsPaths& paths) {
        if (!cmds.changeDiagnosticKey && !cmds.hasHotkeyChange) return ShortcutEdit::none;
        const auto open=cmds.hasHotkeyChange ? cmds.newHotkey : ToHotkeyBinding();
        const auto diag=cmds.changeDiagnosticKey ? cmds.diagnosticKey : diagnosticKey;
        if (!IsAllowedStudioHotkey(open) || (diag.dik && (!IsAllowedStudioHotkey(diag) || diag==open ||
            (diag.dik==0x57u && !diag.ctrl && !diag.alt && !diag.shift && enableQuickFunctionKeys)))) return ShortcutEdit::conflict;
        if (!paths.Save(open,InstallPresetName(),diag)) return ShortcutEdit::failed;
        ApplyHotkeyBinding(open);
        diagnosticKey=diag;
        return ShortcutEdit::saved;
    }

    bool LoadFromLooseFile(const fs::path& customIniPath = {}) {
        auto tryPath = [&](const fs::path& p) -> bool {
            if (p.empty()) return false;
            std::error_code ec;
            if (!fs::exists(p, ec) || !fs::is_regular_file(p, ec)) return false;
            std::string text;
            if (!ReadSmallTextFile(p,256u*1024u,text)) return false;
            LoadFromText(text);
            return true;
        };
        if (!customIniPath.empty()) {
            return tryPath(customIniPath);
        }
        wchar_t exeBuf[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, exeBuf, MAX_PATH) > 0) {
            const fs::path exeIni = fs::path(exeBuf).parent_path() / "Data" / "SKSE" / "Plugins" / "MetaHeadFramework.ini";
            if (tryPath(exeIni)) return true;
        }
        return tryPath(fs::path("Data/SKSE/Plugins/MetaHeadFramework.ini"));
    }
};

} // namespace metahead_fw
