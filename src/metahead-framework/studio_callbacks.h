#pragma once

#include <atomic>
#include <cstdint>

namespace metahead_fw {

// All menu and face callbacks must be usable before SKSE records our listener.
template<class Register, class Publish>
bool InstallStudioCallbacks(bool hudReady, bool cursorReady, bool faceReady,
                            Register registerListener, Publish publishCallbacks) {
    if (!hudReady || !cursorReady || !faceReady || !registerListener()) return false;
    publishCallbacks();
    return true;
}

// An input poll may arrive again before SKSE has drained its game-thread queue.
class StudioFrameQueue {
public:
    // While the UI is visible its actual draws drive the portrait, including
    // frames without device events. Input remains the fallback for hidden menus.
    void Presented(std::uint64_t nowMs) noexcept {
        lastPresentation.store(nowMs, std::memory_order_release);
    }

    bool NeedsInputFrame(bool open, std::uint64_t nowMs) const noexcept {
        if (!open) return true;
        const auto last = lastPresentation.load(std::memory_order_acquire);
        return last == 0 || (nowMs >= last && nowMs - last >= 100);
    }

    template<class Schedule, class Frame>
    void Request(Schedule schedule, Frame frame) {
        if (pending.exchange(true, std::memory_order_acq_rel)) return;
        schedule([this, frame] {
            pending.store(false, std::memory_order_release);
            frame();
        });
    }

private:
    std::atomic<bool> pending{false};
    std::atomic<std::uint64_t> lastPresentation{0};
};

}  // namespace metahead_fw
