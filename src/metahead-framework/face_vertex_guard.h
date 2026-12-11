#pragma once

#include <algorithm>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace metahead_fw {

struct CleanFaceVertexSnapshot {
    std::uint64_t descriptor = 0;
    std::uint32_t vertexCount = 0;
    std::uint32_t stride = 0;
    std::uint32_t normalOffset = 0;
    std::uint32_t tangentOffset = 0;
    std::vector<std::uint8_t> bytes;
    std::vector<float> tangentX;
    std::uint32_t uvOffset = UINT32_MAX;
    std::vector<std::uint16_t> receiverVertices;

    [[nodiscard]] bool valid() const noexcept {
        return vertexCount > 0 && vertexCount <= UINT16_MAX && stride >= 12u && normalOffset != tangentOffset &&
               normalOffset <= stride - 4u && tangentOffset <= stride - 4u &&
               bytes.size() == static_cast<std::size_t>(vertexCount) * stride;
    }
};

// A FaceGen refresh can replace dynamic W while the other basis components
// still come from the pack. Use the matching authored W to rotate that basis.
inline float neckRestTangentX(std::span<const float> authored, std::size_t vertex, float fallback) noexcept {
    if (vertex<authored.size()) {
        const float value=authored[vertex];
        if (std::isfinite(value) && std::abs(value)<=1.001f) return value;
    }
    return std::isfinite(fallback) ? std::clamp(fallback,-1.0f,1.0f) : 0.0f;
}

// The GPU descriptor bounds its own resource. CPU data additionally needs the
// actor's original clone pointer and size, captured before publication.
struct FaceStreamLayout {
    std::uint64_t descriptor{};
    std::uint32_t vertices{}, stride{}, normal{}, tangent{}, gpuBytes{};
    [[nodiscard]] bool valid() const noexcept {
        return vertices && vertices <= UINT16_MAX && stride >= 12 && stride <= 60 &&
               normal != tangent && normal <= stride - 4 && tangent <= stride - 4 &&
               std::size_t(vertices) * stride <= gpuBytes;
    }
    [[nodiscard]] bool matches(const CleanFaceVertexSnapshot& clean) const noexcept {
        return valid() && clean.valid() && descriptor == clean.descriptor && vertices == clean.vertexCount &&
               stride == clean.stride && normal == clean.normalOffset && tangent == clean.tangentOffset;
    }
    [[nodiscard]] std::span<const std::uint8_t> knownCpuBytes(
        const CleanFaceVertexSnapshot& clean, const std::uint8_t* live,
        const std::uint8_t* owned, std::size_t ownedBytes) const noexcept {
        if (!live || live != owned || !matches(clean) || clean.bytes.size() > ownedBytes) return {};
        return {live,clean.bytes.size()};
    }
};

// Sanity-checks that a captured NiSkinPartition vertex stream contains authentic
// unit-length packed normals (not zeroed/garbage memory) before freezing it as the
// immutable pack reference.
[[nodiscard]] inline bool ValidateFaceVertexSnapshotNormals(
    std::span<const std::uint8_t> bytes,
    std::uint32_t vertexCount,
    std::uint32_t stride,
    std::uint32_t normalOffset) noexcept
{
    if (!vertexCount || vertexCount > UINT16_MAX || stride < 12u || normalOffset > stride - 4u) return false;
    if (bytes.size() < static_cast<std::size_t>(vertexCount) * stride) return false;
    std::uint32_t validNormals = 0;
    for (std::uint32_t i = 0; i < vertexCount; ++i) {
        const std::uint8_t* p = bytes.data() + static_cast<std::size_t>(i) * stride + normalOffset;
        const float nx = static_cast<float>(p[0]) / 127.5f - 1.0f;
        const float ny = static_cast<float>(p[1]) / 127.5f - 1.0f;
        const float nz = static_cast<float>(p[2]) / 127.5f - 1.0f;
        const float len2 = nx * nx + ny * ny + nz * nz;
        if (len2 >= 0.30f && len2 <= 2.25f) ++validNormals;
    }
    return validNormals * 100u >= vertexCount * 95u;
}

namespace detail {
using NeckFreeLookup = std::bitset<1u << 16u>;
inline void BuildNeckFreeLookup(
    std::uint32_t vertexCount,
    std::span<const std::uint16_t> neckVertIndices,
    std::span<const std::uint8_t> neckFreeMask,
    NeckFreeLookup& isNeckFree,
    std::uint32_t& firstNeckFree) noexcept
{
    isNeckFree.reset();
    firstNeckFree = vertexCount;
    if (neckVertIndices.size() != neckFreeMask.size()) return;
    for (std::size_t k = 0; k < neckVertIndices.size(); ++k) {
        const std::uint32_t vi = neckVertIndices[k];
        if (neckFreeMask[k] != 0u && vi < vertexCount) {
            isNeckFree[vi] = 1u;
            if (vi < firstNeckFree) firstNeckFree = vi;
        }
    }
}
} // namespace detail

// Counts non-neck vertices whose NiSkinPartition vertex bytes differ from the
// immutable pack reference (e.g. external SKSE plugins writing partition-local
// 0..17563 normals directly into a 22643-vertex multi-partition head buffer).
[[nodiscard]] inline std::uint32_t CountMutatedNonNeckFaceVertices(
    std::span<const std::uint8_t> liveBytes,
    const CleanFaceVertexSnapshot& clean,
    std::span<const std::uint16_t> neckVertIndices,
    std::span<const std::uint8_t> neckFreeMask) noexcept
{
    if (!clean.valid() || liveBytes.size() < clean.bytes.size()) return 0u;
    const std::uint32_t nv = clean.vertexCount;
    const std::uint32_t stride = clean.stride;

    std::uint32_t firstNeckFree = nv;
    if (neckVertIndices.size() == neckFreeMask.size()) {
        for (std::size_t k = 0; k < neckVertIndices.size(); ++k) {
            if (neckFreeMask[k] != 0u && neckVertIndices[k] < firstNeckFree) {
                firstNeckFree = neckVertIndices[k];
            }
        }
    }

    std::uint32_t mutated = 0u;
    const std::size_t prefixBytes = static_cast<std::size_t>(firstNeckFree) * stride;
    if (prefixBytes > 0 && std::memcmp(liveBytes.data(), clean.bytes.data(), prefixBytes) != 0) {
        for (std::uint32_t i = 0; i < firstNeckFree; ++i) {
            const std::size_t off = static_cast<std::size_t>(i) * stride;
            if (std::memcmp(liveBytes.data() + off, clean.bytes.data() + off, stride) != 0) {
                ++mutated;
            }
        }
    }
    if (firstNeckFree < nv) {
        thread_local detail::NeckFreeLookup isNeckFree;
        std::uint32_t dummyFirst = nv;
        detail::BuildNeckFreeLookup(nv, neckVertIndices, neckFreeMask, isNeckFree, dummyFirst);
        for (std::uint32_t i = firstNeckFree; i < nv; ++i) {
            if (isNeckFree[i]) continue;
            const std::size_t off = static_cast<std::size_t>(i) * stride;
            if (std::memcmp(liveBytes.data() + off, clean.bytes.data() + off, stride) != 0) {
                ++mutated;
            }
        }
    }
    return mutated;
}

// Restores all non-neck vertices in `targetBytes` from `clean.bytes`, preserving
// every writable neck PSD vertex (`neckFreeMask[k] != 0`).
inline std::uint32_t RestoreNonNeckFaceVertices(
    std::span<std::uint8_t> targetBytes,
    const CleanFaceVertexSnapshot& clean,
    std::span<const std::uint16_t> neckVertIndices,
    std::span<const std::uint8_t> neckFreeMask) noexcept
{
    if (!clean.valid() || targetBytes.size() < clean.bytes.size()) return 0u;
    const std::uint32_t nv = clean.vertexCount;
    const std::uint32_t stride = clean.stride;

    thread_local detail::NeckFreeLookup isNeckFree;
    std::uint32_t firstNeckFree = nv;
    detail::BuildNeckFreeLookup(nv, neckVertIndices, neckFreeMask, isNeckFree, firstNeckFree);

    std::uint32_t restored = 0u;
    const std::size_t prefixBytes = static_cast<std::size_t>(firstNeckFree) * stride;
    if (prefixBytes > 0 && std::memcmp(targetBytes.data(), clean.bytes.data(), prefixBytes) != 0) {
        for (std::uint32_t i = 0; i < firstNeckFree; ++i) {
            const std::size_t off = static_cast<std::size_t>(i) * stride;
            if (std::memcmp(targetBytes.data() + off, clean.bytes.data() + off, stride) != 0) {
                std::memcpy(targetBytes.data() + off, clean.bytes.data() + off, stride);
                ++restored;
            }
        }
    }
    for (std::uint32_t i = firstNeckFree; i < nv; ++i) {
        if (isNeckFree[i]) continue;
        const std::size_t off = static_cast<std::size_t>(i) * stride;
        if (std::memcmp(targetBytes.data() + off, clean.bytes.data() + off, stride) != 0) {
            std::memcpy(targetBytes.data() + off, clean.bytes.data() + off, stride);
            ++restored;
        }
    }
    return restored;
}

// Restores corrupted tangentX (`dynamicData[4*i + 3]`) on non-neck vertices without
// touching dynamic positions (`dynamicData[4*i + 0..2]`).
inline std::uint32_t RestoreNonNeckTangentX(
    float* dynF4,
    std::uint32_t vertexCount,
    std::span<const float> cleanTanX,
    std::span<const std::uint16_t> neckVertIndices,
    std::span<const std::uint8_t> neckFreeMask) noexcept
{
    if (!dynF4 || !vertexCount || vertexCount > UINT16_MAX || cleanTanX.size() != vertexCount) return 0u;
    thread_local detail::NeckFreeLookup isNeckFree;
    std::uint32_t firstNeckFree = vertexCount;
    detail::BuildNeckFreeLookup(vertexCount, neckVertIndices, neckFreeMask, isNeckFree, firstNeckFree);

    std::uint32_t restored = 0u;
    for (std::uint32_t i = 0; i < vertexCount; ++i) {
        if (i >= firstNeckFree && isNeckFree[i]) continue;
        const float cur = dynF4[4u * i + 3u];
        const float ref = cleanTanX[i];
        if (!std::isfinite(cur) || std::abs(cur - ref) > 0.05f) {
            dynF4[4u * i + 3u] = ref;
            ++restored;
        }
    }
    return restored;
}

} // namespace metahead_fw
