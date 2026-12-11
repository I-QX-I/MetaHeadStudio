// Frozen scheduler from 3.5.36, solely for behavioural and timing comparisons.
#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>
namespace baseline_36 {
class ActorSyncSchedule {
public:
    using Id = std::uint32_t;
    enum class Cause { Watchdog, ObjectLoaded, Equip, NodeUpdate, Refresh, PortraitMaterial, ReceiverMaterial };
    struct Request {
        Id id;
        Cause cause;
        bool force;
    };

    void reconcile(const std::vector<Id>& loaded, Id player, std::uint64_t now,
                   Cause cause = Cause::Watchdog, bool force = false, bool pollRecurring = true) {
        ++rosterGeneration;
        for (Id id : loaded) {
            auto& entry = entries[id];
            entry.generation = rosterGeneration;
            entry.intervalMs = id == player || loaded.size() == 1 ? 350 : 1250;
            const bool portraitDue = entry.portraitSettleAt && now >= entry.portraitSettleAt;
            if (portraitDue) {
                queuePortraitSettle(entry);
                continue;
            }
            const bool settleDue = pollRecurring && entry.pendingSettle && now >= entry.settleAtMs;
            if (cause != Cause::Watchdog || !entry.serviced || settleDue ||
                (pollRecurring && now >= entry.lastSync + entry.intervalMs))
            {
                if (settleDue) entry.pendingSettle = false;
                mark(entry, settleDue && cause == Cause::Watchdog ? Cause::NodeUpdate : cause, force);
            }
        }
        for (auto it = entries.begin(); it != entries.end();) {
            if (it->second.generation == rosterGeneration) {
                ++it;
            } else {
                if (it->second.sequence) --pending;
                it = entries.erase(it);
            }
        }
    }

    void event(Id id, Cause cause) {
        auto it = entries.find(id);
        if (it != entries.end()) mark(it->second, cause, false);
    }

    std::optional<Request> take(std::uint64_t now) {
        if (!pending) return {};
        auto routine = entries.end(), urgent = entries.end();
        for (auto it = entries.begin(); it != entries.end(); ++it) {
            if (!it->second.sequence) continue;
            auto& oldest = it->second.cause == Cause::Watchdog ? routine : urgent;
            if (oldest == entries.end() || it->second.sequence < oldest->second.sequence) oldest = it;
        }
        // Keep the fallback alive even during sustained equipment notifications.
        const bool takeUrgent = urgent != entries.end() && (routine == entries.end() || urgentStreak < 3);
        auto chosen = takeUrgent ? urgent : routine;
        urgentStreak = takeUrgent ? std::min(3u, urgentStreak + 1) : 0;
        return consume(chosen->first,chosen->second,now);
    }

    void portraitEquipped(Id id,std::uint64_t now) {
        auto& entry=entries[id];
        entry.portraitSettleAt=now+350;
        entry.lastSync=now;
        entry.serviced=true;
    }

    std::optional<Request> takePortrait(Id id,std::uint64_t now) {
        auto& entry=entries[id];
        if (entry.portraitSettleAt && now>=entry.portraitSettleAt) {
            queuePortraitSettle(entry);
        } else if (entry.pendingSettle && now>=entry.settleAtMs) {
            entry.pendingSettle=false;
            mark(entry,Cause::NodeUpdate,true);
        } else if (!entry.sequence && (!entry.serviced || now-entry.lastSync >= 750)) {
            mark(entry,Cause::Watchdog,false);
        }
        if (!entry.sequence) return {};
        return consume(id,entry,now);
    }

    void remove(Id id) {
        auto it = entries.find(id);
        if (it == entries.end()) return;
        if (it->second.sequence) --pending;
        entries.erase(it);
    }
    std::size_t size() const { return entries.size(); }

private:
    struct Entry {
        std::uint64_t generation{}, sequence{}, lastSync{}, intervalMs{}, settleAtMs{}, portraitSettleAt{};
        Cause cause{Cause::Watchdog};
        bool force{}, serviced{}, pendingSettle{}, settleInFlight{};
    };
    void queuePortraitSettle(Entry& entry) {
        entry.portraitSettleAt = 0;
        // Real equipment and node changes still need a full topology pass.
        if (entry.pendingSettle || (entry.sequence && entry.cause != Cause::Watchdog && entry.cause != Cause::ReceiverMaterial)) {
            entry.settleInFlight = true;
            mark(entry, Cause::NodeUpdate, true);
        } else {
            mark(entry, Cause::PortraitMaterial, false);
        }
    }

    std::optional<Request> consume(Id id, Entry& entry, std::uint64_t now) {
        Request work{id, entry.cause, entry.force};
        entry.sequence = 0;
        entry.force = false;
        entry.serviced = true;
        entry.lastSync = now;
        // Schedule one delayed settle pass after Equip/NodeUpdate so deferred SexLab/OStim/NiOverride
        // naked-body swaps and Face [Ovl*] attachments arriving 50-300 ms later are reconciled promptly.
        if (work.cause == Cause::Equip || work.cause == Cause::NodeUpdate) {
            if (!entry.settleInFlight) {
                entry.pendingSettle = true;
                entry.settleAtMs = now + 300;
                entry.settleInFlight = true;
            } else {
                entry.settleInFlight = false;
            }
        } else {
            entry.settleInFlight = false;
        }
        --pending;
        return work;
    }

    void mark(Entry& entry, Cause cause, bool force) {
        if (!entry.sequence) {
            entry.sequence = ++nextSequence;
            entry.cause = cause;
            ++pending;
        } else if (cause != Cause::Watchdog && (cause!=Cause::ReceiverMaterial || entry.cause==Cause::Watchdog)) {
            entry.cause = cause;
        }
        if (cause == Cause::Equip || cause == Cause::NodeUpdate) {
            entry.pendingSettle = false;
        }
        entry.force |= force;
    }
    std::unordered_map<Id, Entry> entries;
    std::size_t pending{};
    std::uint64_t nextSequence{}, rosterGeneration{};
    unsigned urgentStreak{};
};

} // namespace baseline_36
