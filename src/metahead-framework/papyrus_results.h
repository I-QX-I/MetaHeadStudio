#pragma once
#include "../../include/MetaHeadStudio/API.h"
#include <array>
#include <cstdint>
#include <mutex>
#include <optional>

namespace metahead_script {
// Keep completed requests independent of the number and speed of in-flight tasks.
// Results are session-bound, may be read repeatedly and contain no game pointers.
class Results {
public:
    static constexpr size_t capacity = 256;
    int32_t NewTicket() {
        std::lock_guard lock(mutex_);
        if (last_ == INT32_MAX) last_ = 0;
        return ++last_;
    }
    void Complete(uint64_t session, int32_t ticket, const MHS_Result& result) {
        std::lock_guard lock(mutex_);
        slots_[next_] = {session, ticket, result};
        next_ = (next_ + 1) % capacity;
    }
    std::optional<MHS_Result> Find(uint64_t session, int32_t ticket) const {
        if (ticket <= 0) return std::nullopt;
        std::lock_guard lock(mutex_);
        for (const auto& slot : slots_) {
            if (slot.ticket == ticket && slot.session == session) return slot.result;
        }
        return std::nullopt;
    }
private:
    struct Slot { uint64_t session{}; int32_t ticket{}; MHS_Result result{}; };
    mutable std::mutex mutex_;
    std::array<Slot, capacity> slots_{};
    size_t next_{};
    int32_t last_{};
};
}
