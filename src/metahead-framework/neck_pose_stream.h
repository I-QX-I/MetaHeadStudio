#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace metahead_fw {
struct NeckNormalUpload {
    static bool needsPinnedRest(bool poseActive, bool pinned, bool hasAppliedBasis) noexcept {
        return !poseActive && pinned && hasAppliedBasis;
    }
    std::uint64_t requested{}, committed{};
    bool pending() const { return committed!=requested; }
    void queue() { ++requested; }
    void finish(std::uint64_t generation) { committed=std::max(committed,generation); }
};

// The active face owns its slot. A retired draw has no active registration and
// remains reachable only until its private partition can be detached.
template<class Slot>
struct NeckSceneSlots {
    std::unordered_map<std::uint64_t,Slot> active;
    std::vector<Slot> retired;
    std::uint64_t lastId{};
    std::uint64_t add(Slot slot) {
        const auto id=++lastId;
        active.emplace(id,std::move(slot));
        return id;
    }
    template<class Detach>
    void remove(std::uint64_t id,Detach needsRenderThread) {
        auto item=active.find(id);
        if (item==active.end()) return;
        if (needsRenderThread(item->second)) retired.push_back(std::move(item->second));
        active.erase(item);
    }
    template<class Restore>
    void drain(Restore restore) { std::erase_if(retired,restore); }
};
// FaceGen may replace any subset of a dynamic face. Keep the exact values we
// borrowed and wrote, so removing the overlay never involves subtracting an
// estimated displacement from a different native expression or base.
struct NeckPoseStream {
    using Point = std::array<float, 3>;
    std::vector<Point> native, drawn;
    bool applied = false;
    unsigned nativePasses = 0;

    template<class Indices, class Mask>
    void strip(float* stream, const Indices& indices, const Mask& writable) {
        if (!applied) return;
        for (std::size_t i=0; i<indices.size(); ++i) {
            if (!writable[i]) continue;
            float* p=stream+4u*indices[i];
            for (unsigned c=0;c<3;++c)
                if (p[c]==drawn[i][c]) p[c]=native[i][c];
        }
        applied=false;
    }

    // Overlapping scene passes borrow the native stream once. Only the final
    // completion can reapply the overlay, after all callers have left FaceGen.
    bool begin() { return nativePasses++ == 0; }
    bool finish() { return nativePasses && --nativePasses == 0; }
    template<class Indices>
    bool capture(const float* stream, const Indices& indices) {
        bool changed=native.size()!=indices.size();
        native.resize(indices.size());
        for (std::size_t i=0; i<indices.size(); ++i) {
            const float* p=stream+4u*indices[i];
            Point next{p[0],p[1],p[2]};
            changed |= native[i]!=next;
            native[i]=next;
        }
        return changed;
    }

    template<class Indices, class Mask>
    void apply(float* stream, const Indices& indices, const Mask& writable) {
        for (std::size_t i=0; i<indices.size(); ++i) {
            if (!writable[i]) continue;
            float* p=stream+4u*indices[i];
            for (unsigned c=0;c<3;++c) p[c]=drawn[i][c];
        }
        applied=true;
    }

    template<class Indices, class Mask>
    bool matchesDrawn(const float* stream, const Indices& indices, const Mask& writable) const {
        if (!applied || drawn.size()!=indices.size()) return false;
        for (std::size_t i=0; i<indices.size(); ++i) {
            if (!writable[i]) continue;
            const float* p=stream+4u*indices[i];
            if (p[0]!=drawn[i][0] || p[1]!=drawn[i][1] || p[2]!=drawn[i][2]) return false;
        }
        return true;
    }

    void clearDrawn() { drawn.clear(); }
};
}
