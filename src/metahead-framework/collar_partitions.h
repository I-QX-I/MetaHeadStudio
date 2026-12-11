#pragma once

#include "../agy-m3-geometry-sculpt/geometry_sculpt_core.h"
#include <span>

namespace metahead_fw {

// The palette of an SSE partition is local to that partition. triList may also
// contain local vertex indices, while a rendering buffer stores global indices.
struct CollarPartitionIndices {
    const std::uint16_t* indices{};
    const std::uint16_t* vertexMap{};
    std::size_t count{};
    std::size_t localVertices{};
    bool operator==(const CollarPartitionIndices&) const = default;
};

enum class CollarBoneRole : std::uint8_t { other, torso, head };

struct CollarWeights {
    float torso{}, head{};
    bool supportsTorso() const { return torso >= .45f && head < .45f; }
};

// VA_SKINNING in the SSE render stream indexes the geometry's full bone array.
// The partition palette belongs to the separate, partition-local weight records.
template<class RowAt, class DecodeHalf>
CollarWeights ReadPackedCollarWeights(std::span<const std::uint16_t> rim,
    std::span<const CollarBoneRole> bones, RowAt rowAt, DecodeHalf decode) {
    CollarWeights result;
    if (rim.empty()) return result;
    for (const auto vertex : rim) {
        const auto* row = rowAt(vertex);
        float total = 0.f;
        for (unsigned slot = 0; slot < 4; ++slot) {
            std::uint16_t bits{};
            std::memcpy(&bits, row + slot * 2, sizeof(bits));
            const float weight = decode(bits);
            if (weight == 0.f) continue;
            const auto bone = row[8 + slot];
            if (bone >= bones.size() || !(weight > 0.f && weight <= 1.f)) return {};
            total += weight;
            if (bones[bone] == CollarBoneRole::torso) result.torso += weight;
            if (bones[bone] == CollarBoneRole::head) result.head += weight;
        }
        if (std::abs(total - 1.f) > .02f) return {};
    }
    result.torso /= static_cast<float>(rim.size());
    result.head /= static_cast<float>(rim.size());
    return result;
}

struct CollarSkinTopology {
    agy_m3::CachedCollarTopology mesh;
    std::vector<std::uint8_t> ringPartitions;

    [[nodiscard]] std::uint64_t revision() const noexcept { return topologyRevision; }

    // Only connectivity and ring palette membership are retained. The caller
    // holds the partition alive and samples current positions, UVs and weights.
    template<class ReadPoint>
    void update(const void* owner, const void* buffer, std::uint32_t vertices, std::uint32_t stride,
                const agy_m3::Mat4& toHead, std::span<const CollarPartitionIndices> parts,
                std::uint64_t nowMs, ReadPoint readHeadSpace) {
        if (owner == lastOwner && buffer == lastBuffer && vertices == lastVertices && stride == lastStride &&
            std::memcmp(toHead.m,lastTransform.m,sizeof(toHead.m)) == 0 &&
            std::ranges::equal(lastPartitions,parts) && (mesh.valid || nowMs < retryAfterMs)) return;
        lastOwner = owner;
        lastBuffer = buffer;
        lastVertices = vertices;
        lastStride = stride;
        lastTransform = toHead;
        lastPartitions.assign(parts.begin(),parts.end());
        build(vertices,parts,readHeadSpace);
        ++topologyRevision;
        if (!mesh.valid) retryAfterMs = nowMs + 1000;
    }

private:
    std::uint64_t topologyRevision{};
    std::uint64_t retryAfterMs{};
    const void* lastOwner{};
    const void* lastBuffer{};
    std::uint32_t lastVertices{}, lastStride{};
    agy_m3::Mat4 lastTransform{};
    std::vector<CollarPartitionIndices> lastPartitions;

    template<class ReadPoint>
    void build(std::uint32_t vertices, std::span<const CollarPartitionIndices> parts, ReadPoint readHeadSpace) {
        mesh = {};
        ringPartitions.clear();
        if (vertices < 26 || vertices > 65535 || parts.empty() || parts.size() > 64) return;
        std::size_t count = 0;
        for (const auto& part : parts) {
            if ((part.count && !part.indices) || part.count % 3 || part.count > 3u * 65535u) return;
            count += part.count;
        }
        if (count < 36) return;
        std::vector<std::uint16_t> global;
        global.reserve(count);
        std::vector<std::uint8_t> firstPartition(vertices, 0xff);
        for (std::size_t p = 0; p < parts.size(); ++p) {
            const auto& part = parts[p];
            for (std::size_t j = 0; j < part.count; ++j) {
                auto v = part.indices[j];
                if (part.vertexMap) {
                    if (v >= part.localVertices) return;
                    v = part.vertexMap[v];
                }
                if (v >= vertices) return;
                global.push_back(v);
                if (firstPartition[v] == 0xff) firstPartition[v] = static_cast<std::uint8_t>(p);
            }
        }
        std::vector<agy_m3::Vec3> points(vertices);
        for (std::uint32_t v = 0; v < vertices; ++v) points[v] = readHeadSpace(v);
        if (!agy_m3::ExtractCollarTopology(points.data(), vertices, global.data(), count / 3, mesh)) return;
        ringPartitions.reserve(mesh.cycleVertices.size());
        for (auto v : mesh.cycleVertices) ringPartitions.push_back(firstPartition[v]);
    }
};

} // namespace metahead_fw
