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

    void Reset() noexcept {
        // Old queued callbacks cannot clear a newer request after a load.
        auto previous=ticket.load(std::memory_order_acquire);
        while (!ticket.compare_exchange_weak(previous,(previous|std::uint64_t{1})+1)) {}
        lastPresentation.store(0,std::memory_order_release);
    }

    template<class Schedule, class Frame>
    void Request(Schedule schedule, Frame frame) {
        auto idle=ticket.load(std::memory_order_acquire);
        if ((idle & 1u) || !ticket.compare_exchange_strong(idle,idle+1)) return;
        try {
            schedule([this, idle, frame] {
                auto pending=idle+1;
                if (ticket.compare_exchange_strong(pending,idle+2)) frame();
            });
        } catch (...) {
            auto pending=idle+1;
            ticket.compare_exchange_strong(pending,idle+2);
            throw;
        }
    }

private:
    std::atomic<std::uint64_t> ticket{0};
    std::atomic<std::uint64_t> lastPresentation{0};
};

}  // namespace metahead_fw
