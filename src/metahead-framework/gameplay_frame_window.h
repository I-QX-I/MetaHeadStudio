#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace metahead {
struct CrowdWork {
    std::uint64_t syncNs{}, nativeFaceNs{}, pluginFaceNs{};
    unsigned syncs{}, mountedHits{}, facePasses{}, skinComposes{};

    void add(const CrowdWork& other) noexcept {
        syncNs+=other.syncNs; nativeFaceNs+=other.nativeFaceNs; pluginFaceNs+=other.pluginFaceNs;
        syncs+=other.syncs; mountedHits+=other.mountedHits; facePasses+=other.facePasses; skinComposes+=other.skinComposes;
    }
};

struct FrameSummary {
    unsigned frames;
    double seconds;
    double p95UpperMs;
    double longestMs;
    unsigned over50Ms;
    CrowdWork work;
    double p50UpperMs;
    double p99UpperMs;
};

// Main-thread wall time includes rendering, the game and other mods. Keep only
// consecutive gameplay frames in the same cell with the same loaded head count.
class GameplayFrameWindow {
public:
    explicit GameplayFrameWindow(double windowSeconds = 15.0) noexcept : windowSeconds_(windowSeconds) {}
    std::optional<FrameSummary> sample(bool playing, std::uint64_t epoch,
        std::uintptr_t cell, unsigned heads, double seconds, const CrowdWork& work={}) noexcept {
        if (!playing || !cell || !std::isfinite(seconds) || seconds <= 0.0) {
            active_ = false;
            return {};
        }
        if (!active_ || epoch_ != epoch || cell_ != cell || heads_ != heads) {
            active_ = true;
            epoch_ = epoch;
            cell_ = cell;
            heads_ = heads;
            clearSamples();
            return {};
        }
        const double ms = seconds * 1000.0;
        const auto bin = static_cast<unsigned>(std::ceil(std::min(ms, 256.0)));
        ++bins_[bin];
        ++frames_;
        work_.add(work);
        elapsed_ += seconds;
        longest_ = std::max(longest_, ms);
        if (ms > 50.0) ++over50_;
        if (elapsed_ < windowSeconds_) return {};

        const auto upperAt = [&](unsigned rank) {
            unsigned cumulative = 0;
            for (unsigned i = 0; i < 256; ++i) {
                cumulative += bins_[i];
                if (cumulative >= rank) return static_cast<double>(i);
            }
            return longest_;
        };
        FrameSummary result{frames_, elapsed_, upperAt(frames_ - frames_ / 20), longest_, over50_, work_,
            upperAt(frames_ - frames_ / 2), upperAt(frames_ - frames_ / 100)};
        clearSamples();
        return result;
    }

private:
    void clearSamples() noexcept {
        bins_.fill(0);
        elapsed_ = longest_ = 0;
        frames_ = over50_ = 0;
        work_={};
    }
    std::array<unsigned, 257> bins_{};
    std::uint64_t epoch_{};
    std::uintptr_t cell_{};
    unsigned heads_{}, frames_{}, over50_{};
    double windowSeconds_, elapsed_{}, longest_{};
    bool active_{};
    CrowdWork work_{};
};
}
