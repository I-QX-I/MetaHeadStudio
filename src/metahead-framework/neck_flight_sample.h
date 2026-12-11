#pragma once

#include "../agy-m3-geometry-sculpt/geometry_sculpt_core.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace metahead_fw {

// A recorded neutral frame has three readable channels and no active weights.
// An unavailable channel makes the sample unknown, so its "morphs" field is omitted.
struct FlightMorphSnapshot {
    struct Channel {
        std::array<float,32> values{};
        unsigned count{};
    };
    std::array<Channel,3> channels{};
    std::array<Channel,3> activeChannels{};
    bool hasActiveChannels{};
    bool exprOverride{};

    template<class LockGuard,class Animation>
    bool capture(Animation& animation) {
        LockGuard guard(animation.lock);
        unsigned index=0;
        for (const auto* key : {&animation.expressionKeyFrame,&animation.modifierKeyFrame,&animation.phenomeKeyFrame}) {
            if (!key->values || !key->count) return false;
            auto& channel=channels[index++];
            channel.count=std::min<unsigned>(key->count,static_cast<unsigned>(channel.values.size()));
            std::copy_n(key->values,channel.count,channel.values.begin());
        }
        hasActiveChannels = false;
        exprOverride = false;
        if constexpr (requires { animation.expression3; animation.modifier3; animation.phoneme3; }) {
            unsigned aIdx = 0;
            bool ok = true;
            for (const auto* key : {&animation.expression3,&animation.modifier3,&animation.phoneme3}) {
                if (!key->values || !key->count) { ok = false; break; }
                auto& ch = activeChannels[aIdx++];
                ch.count = std::min<unsigned>(key->count, static_cast<unsigned>(ch.values.size()));
                std::copy_n(key->values, ch.count, ch.values.begin());
            }
            hasActiveChannels = ok;
        }
        if constexpr (requires { animation.exprOverride; }) {
            exprOverride = animation.exprOverride;
        }
        return true;
    }
};

// Cover every protocol collar class, including its last duplicate if split at
// a UV seam, then four extrema in each height band of the movable neck.
struct NeckFlightPlan {
    static constexpr unsigned missing = std::numeric_limits<unsigned>::max();
    static constexpr unsigned collarSlots = 52;
    std::array<unsigned, collarSlots + 12> indices;

    explicit NeckFlightPlan(const agy_m3::CanonicalGeometryPack& pack) {
        indices.fill(missing);
        if (pack.parts.empty()) return;
        const auto& rest = pack.parts.front().restPos;
        const auto& classes = pack.renderVertexClass;
        if (rest.size() != classes.size()) return;
        float low = std::numeric_limits<float>::max(), high = -low;
        const auto isFree = [&](int cls) { return cls >= 0 && static_cast<std::size_t>(cls) < pack.numFree; };
        for (std::size_t i = 0; i < rest.size(); ++i) {
            if (!isFree(classes[i])) continue;
            low = std::min(low, rest[i].z);
            high = std::max(high, rest[i].z);
        }
        std::array<float, 12> best;
        best.fill(-std::numeric_limits<float>::max());
        for (std::size_t i = 0; i < rest.size(); ++i) {
            const auto cls = classes[i];
            if (cls >= 1000 && cls < 1026) {
                const unsigned key = cls - 1000;
                indices[indices[key] == missing ? key : 26 + key] = static_cast<unsigned>(i);
                continue;
            }
            if (!isFree(cls)) continue;
            unsigned band = 0;
            if (high > low) band = std::min(2u, static_cast<unsigned>(3.0 * (double(rest[i].z) - low) / (double(high) - low)));
            const auto& p = rest[i];
            const std::array<float, 4> scores{-p.x, p.x, -p.y, p.y};
            for (unsigned side = 0; side < scores.size(); ++side) {
                const unsigned item = 4 * band + side;
                if (scores[side] > best[item]) {
                    best[item] = scores[side];
                    indices[collarSlots + item] = static_cast<unsigned>(i);
                }
            }
        }
    }
};
}
