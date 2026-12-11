#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <set>
#include <unordered_map>
#include <vector>

namespace metahead_fw {

// Most saves involve only the player or a few explicitly edited NPCs. Resolve those
// IDs on the game thread. Large saved rosters use the loaded high-process list instead.
template<class States, class Backups, class Resolve, class Scan>
void visitTrackedNpcs(const States& states, const Backups& backups, std::uint32_t player,
                      std::size_t highCount, Resolve resolveHigh, Scan scanHigh) {
    if (!highCount || ((states.empty() || (states.size() == 1 && states.begin()->first == player)) &&
                       (backups.empty() || (backups.size() == 1 && backups.begin()->first == player)))) return;
    if (states.size() + backups.size() > std::min<std::size_t>(64, highCount)) {
        scanHigh();
        return;
    }
    for (const auto& [id,state] : states) {
        if (id != player && (state.metaHeadEnabled || state.originalPartMask || backups.contains(id)))
            resolveHigh(id);
    }
    for (const auto& entry : backups)
        if (entry.first != player && !states.contains(entry.first)) resolveHigh(entry.first);
}

// Main-thread scans resolve the form ID again when work is consumed. No actor,
// scene node or GPU allocation is kept alive by this schedule.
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
                queuePortraitSettle(id,entry);
                continue;
            }
            const bool settleDue = pollRecurring && entry.pendingSettle && now >= entry.settleAtMs;
            if (cause != Cause::Watchdog || !entry.serviced || settleDue ||
                (pollRecurring && now >= entry.lastSync + entry.intervalMs))
            {
                if (settleDue) entry.pendingSettle = false;
                mark(id,entry, settleDue && cause == Cause::Watchdog ? Cause::NodeUpdate : cause, force);
            }
        }
        for (auto it = entries.begin(); it != entries.end();) {
            if (it->second.generation == rosterGeneration) {
                ++it;
            } else {
                unqueue(it->first,it->second);
                it = entries.erase(it);
            }
        }
    }

    void event(Id id, Cause cause) {
        auto it = entries.find(id);
        if (it != entries.end()) mark(id,it->second, cause, false);
    }

    std::optional<Request> take(std::uint64_t now) {
        if (routine.empty() && urgent.empty()) return {};
        // Keep the fallback alive even during sustained equipment notifications.
        const bool takeUrgent = !urgent.empty() && (routine.empty() || urgentStreak < 3);
        const Id id=(takeUrgent ? urgent : routine).front();
        urgentStreak = takeUrgent ? std::min(3u, urgentStreak + 1) : 0;
        return consume(id,entries.at(id),now);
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
            queuePortraitSettle(id,entry);
        } else if (entry.pendingSettle && now>=entry.settleAtMs) {
            entry.pendingSettle=false;
            mark(id,entry,Cause::NodeUpdate,true);
        } else if (!entry.sequence && (!entry.serviced || now-entry.lastSync >= 750)) {
            mark(id,entry,Cause::Watchdog,false);
        }
        if (!entry.sequence) return {};
        return consume(id,entry,now);
    }

    void remove(Id id) {
        auto it = entries.find(id);
        if (it == entries.end()) return;
        unqueue(id,it->second);
        entries.erase(it);
    }
    std::size_t size() const { return entries.size(); }

private:
    struct Entry {
        std::uint64_t generation{}, sequence{}, lastSync{}, intervalMs{}, settleAtMs{}, portraitSettleAt{};
        Cause cause{Cause::Watchdog};
        bool force{}, serviced{}, pendingSettle{}, settleInFlight{};
    };
    void queuePortraitSettle(Id id, Entry& entry) {
        entry.portraitSettleAt = 0;
        // Real equipment and node changes still need a full topology pass.
        if (entry.pendingSettle || (entry.sequence && entry.cause != Cause::Watchdog && entry.cause != Cause::ReceiverMaterial)) {
            entry.settleInFlight = true;
            mark(id,entry, Cause::NodeUpdate, true);
        } else {
            mark(id,entry, Cause::PortraitMaterial, false);
        }
    }

    std::optional<Request> consume(Id id, Entry& entry, std::uint64_t now) {
        Request work{id, entry.cause, entry.force};
        unqueue(id,entry);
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
        return work;
    }

    // A single pending event is common in normal play. Store the oldest event in-place
    // and allocate ordered overflow only when several actors are waiting at once.
    class PendingOrder {
        using Key=std::pair<std::uint64_t,Id>;
        std::optional<Key> oldest;
        std::set<Key> later;
    public:
        bool empty() const noexcept {return !oldest;}
        Id front() const noexcept {return oldest->second;}
        void add(Key key) {
            if (!oldest) {oldest=key;return;}
            if (key<*oldest) std::swap(key,*oldest);
            later.insert(key);
        }
        void erase(Key key) {
            if (oldest!=key) {later.erase(key);return;}
            if (later.empty()) {oldest.reset();return;}
            auto next=later.begin();
            oldest=*next;
            later.erase(next);
        }
    };
    void unqueue(Id id,const Entry& entry) {
        if (entry.sequence) (entry.cause==Cause::Watchdog ? routine : urgent).erase({entry.sequence,id});
    }

    void mark(Id id,Entry& entry, Cause cause, bool force) {
        if (!entry.sequence) {
            entry.sequence = ++nextSequence;
            entry.cause = cause;
            (cause==Cause::Watchdog ? routine : urgent).add({entry.sequence,id});
        } else if (cause != Cause::Watchdog && (cause!=Cause::ReceiverMaterial || entry.cause==Cause::Watchdog)) {
            if (entry.cause==Cause::Watchdog) {
                routine.erase({entry.sequence,id});
                urgent.add({entry.sequence,id});
            }
            entry.cause = cause;
        }
        if (cause == Cause::Equip || cause == Cause::NodeUpdate) {
            entry.pendingSettle = false;
        }
        entry.force |= force;
    }
    std::unordered_map<Id, Entry> entries;
    PendingOrder urgent,routine;
    std::uint64_t nextSequence{}, rosterGeneration{};
    unsigned urgentStreak{};
};

} // namespace metahead_fw
