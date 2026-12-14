#pragma once
#include <cmath>
#include <cstdint>

namespace metahead {

// Game-thread samples only. Keep the game and other overlays in sole control
// of their window procedure. A replacement HWND ends the old input session.
struct StudioWindowFocus {
    std::uintptr_t last{};
    struct Sample {
        bool focused{};
        bool changed{};
        bool blockOpen(bool freshRequest) const noexcept {
            return !focused || (changed && !freshRequest);
        }
    };
    Sample poll(std::uintptr_t window, std::uintptr_t foreground) noexcept {
        const auto active = window == foreground ? window : std::uintptr_t{};
        const bool changed = active != last;
        last = active;
        return {active != 0, changed};
    }
};

// Wait for the engine to receive a release before taking over input. Never
// replay a stale request across menus, focus loss or a change of save.
struct StudioOpenGate {
    std::uint64_t since{};
    bool waiting{};
    enum class Action { none, open, timeout };
    Action poll(bool request, bool blocked, bool gesture, std::uint64_t now) noexcept {
        if (blocked) { waiting=false; return Action::none; }
        if (request) { waiting=true; since=now; }
        if (!waiting) return Action::none;
        if (now<since || now-since>=2500) { waiting=false; return Action::timeout; }
        if (gesture) return Action::none;
        waiting=false;
        return Action::open;
    }
};

// Only a successful draw for THIS session keeps the input lease alive.
struct StudioDrawWatch {
    std::uint64_t last{};
    bool started{};
    void begin(std::uint64_t now) noexcept { last=now; started=false; }
    bool lost(std::uint64_t now, bool drew) noexcept {
        if (drew || now<last) { last=now; started|=drew; }
        return now-last >= (started ? 4000u : 8000u);
    }
};

template<class Point>
bool FiniteStagePoint(const Point& p) noexcept {
    // Includes large modded worldspaces. Avoid overflow in distance and pivot arithmetic.
    return std::abs(p.x)<1.e9f && std::abs(p.y)<1.e9f && std::abs(p.z)<1.e9f;
}
template<class Point>
bool UsableStageSubject(const Point& p, float heading, float scale) noexcept {
    return FiniteStagePoint(p) && std::isfinite(heading) && std::abs(heading)<1.e6f &&
           scale>0.f && scale<1.e4f;
}
template<class Point>
bool UsablePortraitBone(const Point& origin, const Point& head, float scale) noexcept {
    if (!FiniteStagePoint(head) || !FiniteStagePoint(origin)) return false;
    const auto delta=head-origin;
    const float limit=512.f*(scale>1.f?scale:1.f);
    return std::abs(delta.x)<=limit && std::abs(delta.y)<=limit && std::abs(delta.z)<=limit;
}

template<class Matrix>
bool UsablePoseRotation(const Matrix& r) noexcept {
    for (const auto& row:r.m) {
        const auto n=row[0]*row[0]+row[1]*row[1]+row[2]*row[2];
        if (!(n>.5f && n<1.5f)) return false;
    }
    return true;
}

template<class State>
constexpr bool MayRestoreView(const State& entry,const State& first,const State& third,const State& free) noexcept {
    return entry==first || entry==third || entry==free;
}
} // namespace metahead
