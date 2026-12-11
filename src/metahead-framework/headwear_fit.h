#pragma once
#include <atomic>
#include <cfloat>
#include <string_view>
#include <span>
#include "../agy-m3-geometry-sculpt/geometry_sculpt_core.h"

namespace metahead_fw {

// Measure the displacement of the bridge that carries glasses and other head
// accessories. The result depends only on the applied neutral face geometry.
inline agy_m3::Vec3 MeasureAccessoryBridge(std::span<const agy_m3::Vec3> rest,
                                         std::span<const agy_m3::Vec3> sculpted) {
    if (rest.empty() || rest.size() != sculpted.size()) return {};
    float lo = rest[0].z, hi = rest[0].z;
    for (const auto& p : rest) {
        lo = std::min(lo,p.z);
        hi = std::max(hi,p.z);
    }
    const float bottom = lo + 0.45f * (hi - lo);
    const float top = lo + 0.68f * (hi - lo);
    double x = 0, y = 0, z = 0;
    std::size_t count = 0;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (rest[i].z >= bottom && rest[i].z <= top && std::abs(rest[i].x) <= 7.5f) {
            x += sculpted[i].x - rest[i].x;
            y += sculpted[i].y - rest[i].y;
            z += sculpted[i].z - rest[i].z;
            ++count;
        }
    }
    if (!count) return {};
    const float scale = 1.0f / static_cast<float>(count);
    return {std::clamp(static_cast<float>(x)*scale,-2.5f,2.5f),
            std::clamp(static_cast<float>(y)*scale,-2.5f,2.5f),
            std::clamp(static_cast<float>(z)*scale,-2.5f,2.5f)};
}

// A helmet occupying biped slot 43 can hide BSDismember part 143 entirely.
// The ears in a continuous face mesh must follow the cheeks, including when
// a full-face mask hides the head. Independent ear accessories retain their slots.
template <class Partition>
inline unsigned BindLegacyEarPartitionsToFace(Partition* local,const Partition* source,int count) {
    if (!local || !source || local==source || count<=0 || count>64) return 0;
    const Partition* primary=nullptr;
    for (int i=0;i<count;++i) {
        if (local[i].slot==130) {primary=&local[i];break;}
        if (local[i].slot==30) primary=&local[i];
    }
    if (!primary) return 0;
    unsigned changed=0;
    for (int i=0;i<count;++i) {
        if (local[i].slot!=43 && local[i].slot!=143) continue;
        local[i].slot=primary->slot;
        local[i].editorVisible=primary->editorVisible;
        ++changed;
    }
    return changed;
}

// Only opaque sight openings affect the head pose. Equipment never sculpts the ears.
struct HeadwearShell {
    using Point = agy_m3::Vec3;
    std::vector<std::array<Point,3>> visor;
    Point eyeReference{};
    bool hasEyes = false;

    void Prepare(const agy_m3::CanonicalGeometryPack& pack) {
        visor.clear();
        hasEyes = pack.parts.size()>1 && !pack.parts[1].restPos.empty();
        eyeReference = {};
        if (hasEyes) {
            for (const auto& p : pack.parts[1].restPos) eyeReference += p;
            eyeReference = eyeReference*(1.f/pack.parts[1].restPos.size());
        }
    }
    void Add(Point a, Point b, Point c, bool opaque=true) {
        if (!std::isfinite(a.y) || !std::isfinite(b.y) || !std::isfinite(c.y) ||
            !std::isfinite(a.z) || !std::isfinite(b.z) || !std::isfinite(c.z)) return;
        if (!std::isfinite(a.x) || !std::isfinite(b.x) || !std::isfinite(c.x)) return;
        if (opaque && hasEyes && std::max({a.y,b.y,c.y})>eyeReference.y-1.5f &&
            std::max({a.z,b.z,c.z})>eyeReference.z-6.f && std::min({a.z,b.z,c.z})<eyeReference.z+7.f)
            visor.push_back({a,b,c});
    }
    // Intersect a vertical sight plane with the actual front surface. A cap
    // has no lower rim, and a solid mask has no bounded open interval.
    bool Window(Point eye, float x, float& center) const {
        std::vector<std::pair<float,float>> bands;
        for (const auto& tri : visor) {
            Point line[2]; unsigned count=0;
            for (unsigned i=0;i<3;++i) {
                const Point a=tri[i], b=tri[(i+1)%3];
                if ((a.x<=x)==(b.x<=x)) continue;
                line[count++]=a+(b-a)*((x-a.x)/(b.x-a.x));
            }
            if (count!=2) continue;
            auto a=line[0], b=line[1];
            const float front=eye.y+.15f;
            if (std::max(a.y,b.y)<front) continue;
            if (a.y<front) a=a+(b-a)*((front-a.y)/(b.y-a.y));
            if (b.y<front) b=b+(a-b)*((front-b.y)/(a.y-b.y));
            const auto bounds=std::minmax(a.z,b.z);
            bands.emplace_back(bounds.first,bounds.second);
        }
        std::sort(bands.begin(),bands.end());
        float top=-FLT_MAX;
        bool found=false;
        for (const auto& [lo,hi] : bands) {
            if (top!=-FLT_MAX && lo>top+.06f) {
                const float height=lo-top, mid=(lo+top)*.5f;
                if (height>=.70f && height<=4.9f && std::abs(mid-eye.z)<=2.25f &&
                    eye.z>=top-.65f && eye.z<=lo+.65f) {
                    if (found) return false;
                    center=mid; found=true;
                }
            }
            top=std::max(top,hi);
        }
        return found;
    }

    float VisorLift(const std::vector<Point>& eyes) const {
        if (visor.empty() || eyes.empty()) return 0.f;
        std::array<Point,2> centers{};
        std::array<unsigned,2> count{};
        for (auto p : eyes) {
            const unsigned side=p.x>eyeReference.x;
            centers[side]+=p; ++count[side];
        }
        float offsets[2]{};
        for (unsigned side=0;side<2;++side) {
            if (!count[side]) return 0.f;
            const Point eye=centers[side]*(1.f/count[side]);
            float z[3]{};
            for (int i=0;i<3;++i)
                if (!Window(eye,eye.x+(i-1)*.28f,z[i])) return 0.f;
            std::sort(z,z+3);
            if (z[2]-z[0]>.85f) return 0.f;
            offsets[side]=z[1]-eye.z;
        }
        if (std::abs(offsets[0]-offsets[1])>.70f) return 0.f;
        const float offset=.5f*(offsets[0]+offsets[1]);
        return std::abs(offset)<.25f ? 0.f : std::clamp(offset,-1.35f,1.35f);
    }

    float FitVisor(const agy_m3::CanonicalGeometryPack& pack,
                   const std::vector<std::vector<Point>>& evaluated, float lengthWeight) const {
        if (evaluated.size()<2 || pack.blocks.size()<2 || pack.blocks[1].size()<2) return 0.f;
        const float lift=VisorLift(evaluated[1]);
        if (lift==0.f) return 0.f;
        const auto& field=pack.blocks[1][1];
        // Older packs can lack a rigid eye/jaw length channel. Keep their authored pose.
        if (field.entries.empty() || field.entries.size()!=evaluated[1].size()) return 0.f;
        const float unit=field.entries.front().qz*field.scale;
        if (unit<.1f || std::abs(lengthWeight)>2.45f) return 0.f;
        for (const auto& e:field.entries)
            if (std::abs(e.qz*field.scale-unit)>.01f || e.qx || e.qy) return 0.f;
        return std::clamp(lengthWeight+lift/unit,-2.45f,2.45f)-lengthWeight;
    }
    float AlignVisor(const agy_m3::CanonicalGeometryPack& pack, const std::array<Point,26>* collar,
                     const std::array<Point,26>* inward, std::array<float,24>& weights,
                     std::vector<std::vector<Point>>& parts, float neckInclinationDeg = 0.f, float earApertureDeg = 0.f) const {
        const float offset = FitVisor(pack, parts, weights[1]);
        if (offset != 0.f) {
            weights[1] += offset;
            agy_m3::EvaluateMultiPartGeometry(pack, collar, inward, weights, parts, neckInclinationDeg, earApertureDeg);
        }
        return offset;
    }
};

enum class CollarSource { Live, CachedLive, Fallback };

// Keep a known live source first even when sibling order changes during scene refresh.
template<class Candidates,class Candidate>
void PreferCollarCandidate(Candidates& candidates,Candidate preferred) {
    if (!preferred) return;
    const auto pos=std::find(candidates.begin(),candidates.end(),preferred);
    if (pos!=candidates.end()) std::rotate(candidates.begin(),pos,std::next(pos));
}

struct LiveCollarHistory {
    struct Shape {
        agy_m3::Vec3 center{};
        float radius=0;
        bool valid() const { return radius>0 && std::isfinite(radius); }
        float Difference(const Shape& other) const {
            return std::max(agy_m3::Length(center-other.center),std::abs(radius-other.radius));
        }
    };
    template<class Ring> static Shape Measure(const Ring& ring) {
        Shape s{};
        if (ring.empty()) return s;
        const float inv=1.f/static_cast<float>(ring.size());
        for (const auto& p:ring) s.center+=p*inv;
        for (const auto& p:ring) s.radius+=std::hypot(p.x-s.center.x,p.y-s.center.y)*inv;
        return s;
    }
    std::string lastMesh, pendingMesh;
    std::uint64_t pendingSince = 0;
    Shape pendingShape{};

    CollarSource Choose(bool hasLive,bool cacheMatches,const std::string& mesh,std::uint64_t now,
                        Shape observed,Shape cached) {
        // Two different geometries can have the same shape name. Compare
        // the bind-space ring, never the live translations of animation bones.
        const bool discontinuity=observed.valid() && cached.valid() && observed.Difference(cached)>.35f;
        if (hasLive && cacheMatches && !lastMesh.empty() && (mesh!=lastMesh || discontinuity)) {
            if (pendingMesh!=mesh || (observed.valid() && pendingShape.valid() &&
                                      observed.Difference(pendingShape)>.15f)) {
                pendingMesh=mesh;
                pendingShape=observed;
                pendingSince=now;
            }
            if (now-pendingSince < 350) return CollarSource::CachedLive;
        } else {
            pendingMesh.clear();
        }
        if (hasLive) return CollarSource::Live;
        return cacheMatches ? CollarSource::CachedLive : CollarSource::Fallback;
    }
    CollarSource Choose(bool hasLive,bool cacheMatches,const std::string& mesh,std::uint64_t now) {
        return Choose(hasLive,cacheMatches,mesh,now,Shape{},Shape{});
    }
};

struct CollarSourceIdentity {
    std::string pack;
    std::uint32_t body = 0, race = 0, skin = 0;
    float weight = 0;
    bool isMale = false;
    bool operator==(const CollarSourceIdentity&) const = default;
};

// Coordinates suspending MetaHead on the player while ShowRaceMenu (`RaceSex Menu` /
// `RaceMenu`) is open so Skyrim/RaceMenu owns the live head during sex/race/weight
// edits, then holds briefly after close while body/FaceGen settle before re-capturing
// fresh original anatomy and re-equipping the gender-matched MetaHead.
struct RaceMenuSuspendGate {
    std::atomic<bool> open{ false };
    std::atomic<std::uint64_t> resumeNotBeforeMs{ 0 };

    static bool IsRaceMenuName(std::string_view name) noexcept {
        return name == "RaceSex Menu" || name == "RaceMenu";
    }
    bool onMenuEvent(std::string_view name, bool opening, std::uint64_t nowMs, std::uint64_t settleMs = 250ull) noexcept {
        if (!IsRaceMenuName(name)) return false;
        if (opening) {
            open.store(true, std::memory_order_release);
            resumeNotBeforeMs.store(0, std::memory_order_release);
        } else {
            open.store(false, std::memory_order_release);
            resumeNotBeforeMs.store(nowMs + settleMs, std::memory_order_release);
        }
        return true;
    }
    void clear() noexcept {
        open.store(false, std::memory_order_release);
        resumeNotBeforeMs.store(0, std::memory_order_release);
    }
    void allowImmediateResume() noexcept {
        if (!open.load(std::memory_order_acquire)) {
            resumeNotBeforeMs.store(0, std::memory_order_release);
        }
    }
    bool isPlayerSuspended(std::uint64_t nowMs, bool uiSaysOpen = false) const noexcept {
        if (uiSaysOpen || open.load(std::memory_order_acquire)) return true;
        const auto until = resumeNotBeforeMs.load(std::memory_order_acquire);
        return until != 0 && nowMs < until;
    }
};

inline constexpr bool IsHeadwearBipedSlotExcludedFromAccessorySocket(std::uint32_t bipedObjectIndex) noexcept {
    // Exclude solid headgear biped slots (kHead=0/slot 30, kHair=1/slot 31,
    // kLongHair=11/slot 41) from MH_AccSocket redirection so AlignVisor stays
    // aligned to NPC Head [Head]. Face accessories (kCirclet=12/slot 42,
    // kEars=13/slot 43, glasses slot 55, jewelry) remain eligible.
    return bipedObjectIndex == 0u || bipedObjectIndex == 1u || bipedObjectIndex == 11u;
}

inline constexpr bool IsHeadwearAlphaBlended(std::uint16_t alphaFlags) noexcept {
    // Skip translucent AlphaBlend overlays (bit 0x0001, e.g. iron helmet shades 0x10ED),
    // while retaining solid AlphaTest-only helmets (bit 0x0200, e.g. Dragonbone 0x12EC).
    return (alphaFlags & 0x0001u) != 0u;
}

}
