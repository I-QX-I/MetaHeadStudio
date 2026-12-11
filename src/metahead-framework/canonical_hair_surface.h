#pragma once

#include "../agy-m3-geometry-sculpt/geometry_sculpt_core.h"
#include "hair_clearance_profile.h"
#include <limits>
#include <memory>
#include <mutex>

namespace metahead_fw {

struct HairFaceAnchor {
    std::uint16_t vertex, u, v;
};

// Released face layouts can share the rigid cranium while using different
// neck rings. A one-UV-per-vertex TRI proves the chart and vertex order.
inline std::vector<HairFaceAnchor> ReadHairFaceAnchors(const std::vector<std::uint8_t>& tri,
                                                       const std::vector<std::int16_t>& vertexClass) {
    if (tri.size() < 64 || std::memcmp(tri.data(),"FRTRI003",8)) return {};
    const auto word = [&](std::size_t off) {
        std::uint32_t out; std::memcpy(&out,tri.data()+off,sizeof(out)); return out;
    };
    const auto nv=word(8), nf=word(12);
    if (!nv || nv>65535 || nv!=vertexClass.size() || !nf || nf>1000000 ||
        word(16) || word(20) || word(24) || word(28)!=nv || !(word(32)&1u)) return {};
    const std::size_t faces=64+12ull*nv, uv=faces+12ull*nf, uvFaces=uv+8ull*nv;
    if (tri.size()<uvFaces+12ull*nf || std::memcmp(tri.data()+faces,tri.data()+uvFaces,12ull*nf)) return {};
    std::vector<HairFaceAnchor> result;
    result.reserve(nv);
    for (std::size_t i=0;i<nv;++i) if (vertexClass[i]==-1) {
        std::array<float,2> pair;
        std::memcpy(pair.data(),tri.data()+uv+8*i,8);
        if (!(pair[0]>=0.f && pair[0]<=1.f && pair[1]>=0.f && pair[1]<=1.f)) return {};
        result.push_back({static_cast<std::uint16_t>(i),static_cast<std::uint16_t>(std::lround(pair[0]*65535.f)),
                          static_cast<std::uint16_t>(std::lround(pair[1]*65535.f))});
    }
    return result;
}

// Extend the measured displacement of corresponding skin vertices into the
// surrounding volume. Hair roots, ribbon tips and their joint pivots sample
// the same continuous field. A ponytail outside the grid keeps its length.
class CanonicalHairSurface {
    using Vec3 = agy_m3::Vec3;
    std::array<int, 3> size_{};
    Vec3 origin_{};
    float step_ = .75f;
    std::vector<Vec3> delta_;
    struct Eye {
        Vec3 lo{}, hi{};
        bool valid = false;
    };
    std::array<Eye,2> eyes_{};
    float middleX_ = 0.f;
    bool shapeChanged_ = false;
    bool retainPreviousFit_ = false;
    std::shared_ptr<const HairClearanceProfile> donorSkin_,receiverSkin_;

    std::size_t index(int x, int y, int z) const noexcept {
        return (static_cast<std::size_t>(z) * size_[1] + y) * size_[0] + x;
    }

public:
    bool valid() const noexcept { return !delta_.empty(); }
    void retainPreviousFit() noexcept { retainPreviousFit_=true; }
    void includeSkinProfiles(std::shared_ptr<const HairClearanceProfile> source,std::shared_ptr<const HairClearanceProfile> receiver) {
        donorSkin_=std::move(source); receiverSkin_=std::move(receiver);
    }

    // The public scalp map has a shared anatomical order even when authors use
    // different face/neck layouts. The same field drives hair vertices and pivots.
    bool build(const std::vector<Vec3>& owner, const std::vector<Vec3>& receiver,
               const std::vector<std::uint16_t>& ownerScalp, const std::vector<std::uint16_t>& receiverScalp,
               const std::vector<HairFaceAnchor>& ownerAnchors={}, const std::vector<HairFaceAnchor>& receiverAnchors={}) {
        if (owner.size() == receiver.size()) return build(owner, receiver);
        delta_.clear();
        if (ownerScalp.empty() || ownerScalp.size() != receiverScalp.size()) return false;
        std::vector<Vec3> from, to;
        const auto common=std::min(ownerAnchors.size(),receiverAnchors.size());
        if (common>ownerScalp.size()) {
            // One chart orientation for the whole face. Modern TRI writers may
            // reverse V; half-precision NIF UV roundoff is below 32/65535.
            const auto agrees=[&](std::size_t i,bool flip) {
                const auto a=ownerAnchors[i], b=receiverAnchors[i];
                return a.vertex<owner.size() && b.vertex<receiver.size() && std::abs(int(a.u)-b.u)<=32 &&
                       std::abs(int(a.v)-(flip ? 65535-b.v : b.v))<=32;
            };
            std::size_t direct=0, inverted=0;
            for (std::size_t i=0;i<common;++i) {
                direct+=agrees(i,false); inverted+=agrees(i,true);
            }
            if (std::max(direct,inverted)*100>=95*common) {
                from.reserve(common); to.reserve(common);
                for (std::size_t i=0;i<common;++i) if (agrees(i,inverted>direct)) {
                    from.push_back(owner[ownerAnchors[i].vertex]);
                    to.push_back(receiver[receiverAnchors[i].vertex]);
                }
                if (build(from,to)) return true;
                from.clear(); to.clear();
            }
        }
        from.reserve(ownerScalp.size());
        to.reserve(receiverScalp.size());
        for (std::size_t i = 0; i < ownerScalp.size(); ++i) {
            if (ownerScalp[i] >= owner.size() || receiverScalp[i] >= receiver.size()) return false;
            from.push_back(owner[ownerScalp[i]]);
            to.push_back(receiver[receiverScalp[i]]);
        }
        return build(from, to);
    }

    bool build(const std::vector<Vec3>& owner, const std::vector<Vec3>& receiver) {
        delta_.clear();
        eyes_ = {};
        shapeChanged_ = false;
        retainPreviousFit_ = false;
        donorSkin_.reset(); receiverSkin_.reset();
        if (owner.empty() || owner.size() != receiver.size()) return false;
        Vec3 lo = owner.front(), hi = lo, targetLo = receiver.front(), targetHi = targetLo;
        // Later differences are squared in single precision. Reject extreme
        // data before subtracting, rounding coordinates, or allocating a grid.
        const float coordinateLimit = std::sqrt(std::numeric_limits<float>::max())/16.f;
        const auto valid = [&](Vec3 p) {
            return std::max({std::abs(p.x),std::abs(p.y),std::abs(p.z)}) <= coordinateLimit &&
                   std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
        };
        const auto extend = [](Vec3 p,Vec3& low,Vec3& high) {
            low={std::min(low.x,p.x),std::min(low.y,p.y),std::min(low.z,p.z)};
            high={std::max(high.x,p.x),std::max(high.y,p.y),std::max(high.z,p.z)};
        };
        for (std::size_t i = 0; i < owner.size(); ++i) {
            const Vec3 p = owner[i], q = receiver[i];
            if (!valid(p) || !valid(q)) return false;
            shapeChanged_ |= agy_m3::Dot(q-p,q-p) > .000001f;
            extend(p,lo,hi); extend(q,targetLo,targetHi);
        }
        const auto span = hi - lo;
        const auto targetSpan = targetHi-targetLo;
        if (std::min({span.x,span.y,span.z,targetSpan.x,targetSpan.y,targetSpan.z}) <= 0.f) return false;
        middleX_ = 0.f;
        step_ = std::max(.75f, std::max({span.x,span.y,span.z}) / 48.f);
        const auto base = [&](float v) { return (std::floor(v / step_) - 2.f) * step_; };
        origin_ = {base(lo.x),base(lo.y),base(lo.z)};
        const auto cells = [&](float length) { return static_cast<int>(std::ceil(length / step_)) + 3; };
        const auto extent = hi - origin_;
        size_ = {cells(extent.x),cells(extent.y),cells(extent.z)};
        if (std::any_of(size_.begin(),size_.end(),[](int n){return n<3 || n>55;})) return false;
        delta_.resize(index(0,0,size_[2]));
        std::vector<unsigned> counts(delta_.size());
        std::vector<std::size_t> front, next;
        for (std::size_t i = 0; i < owner.size(); ++i) {
            const auto c = (owner[i] - origin_) * (1.f / step_);
            if (c.x<0.f || c.y<0.f || c.z<0.f || c.x+.5f>=size_[0] || c.y+.5f>=size_[1] || c.z+.5f>=size_[2]) {
                delta_.clear();
                return false;
            }
            const auto at = index(int(c.x+.5f),int(c.y+.5f),int(c.z+.5f));
            if (counts[at]++ == 0) front.push_back(at);
            delta_[at] += receiver[i] - owner[i];
        }
        std::vector<unsigned char> known(delta_.size());
        for (const auto at : front) {
            known[at] = 1;
            delta_[at] = delta_[at] * (1.f / counts[at]);
        }
        const auto plane = static_cast<std::size_t>(size_[0]) * size_[1];
        while (!front.empty()) {
            next.clear();
            for (const auto at : front) {
                const auto add = [&](std::size_t neighbor) {
                    if (known[neighbor]) return;
                    if (counts[neighbor]++ == 0) next.push_back(neighbor);
                    delta_[neighbor] += delta_[at];
                };
                const auto x = at % size_[0], y = (at / size_[0]) % size_[1];
                if (x) add(at-1);
                if (x+1 < static_cast<std::size_t>(size_[0])) add(at+1);
                if (y) add(at-size_[0]);
                if (y+1 < static_cast<std::size_t>(size_[1])) add(at+size_[0]);
                if (at >= plane) add(at-plane);
                if (at+plane < known.size()) add(at+plane);
            }
            for (const auto at : next) {
                known[at] = 1;
                delta_[at] = delta_[at] * (1.f / counts[at]);
            }
            front.swap(next);
        }
        // A scrambled vertex order can have the right count and bounding box.
        // Such a correspondence scrambles nearby displacements and cannot be
        // reproduced by a locally continuous field.
        double squaredError=0.;
        for (std::size_t i=0;i<owner.size();++i) {
            const auto error=fit(owner[i])-receiver[i];
            squaredError+=static_cast<double>(agy_m3::Dot(error,error));
        }
        const double limit=.08*std::max({targetSpan.x,targetSpan.y,targetSpan.z});
        if (!std::isfinite(squaredError) || squaredError>owner.size()*limit*limit) {
            delta_.clear();
            return false;
        }
        return true;
    }

    // The lash tips can project past the registered face, particularly when
    // borrowed bangs swing forward. Keep a smooth local corridor around the
    // actual eyeballs and the receiver's lash geometry, away from scalp roots.
    void includeEyes(const std::vector<Vec3>& eyes, bool defineMidline = false) {
        if (eyes.empty()) return;
        if (defineMidline) {
            const auto extrema=std::minmax_element(eyes.begin(),eyes.end(),[](Vec3 a,Vec3 b){return a.x<b.x;});
            middleX_=(extrema.first->x+extrema.second->x)*.5f;
        }
        for (auto p : eyes) {
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
            auto& eye=eyes_[p.x>=middleX_];
            if (!eye.valid) { eye.lo=eye.hi=p; eye.valid=true; }
            else {
                eye.lo={std::min(eye.lo.x,p.x),std::min(eye.lo.y,p.y),std::min(eye.lo.z,p.z)};
                eye.hi={std::max(eye.hi.x,p.x),std::max(eye.hi.y,p.y),std::max(eye.hi.z,p.z)};
            }
        }
    }

    Vec3 fit(Vec3 point) const noexcept {
        if (delta_.empty() || !std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) return point;
        const auto raw = (point-origin_) * (1.f/step_);
        const auto coord = [&](float value, int axis) {
            return std::clamp(value,0.f,static_cast<float>(size_[axis]-1));
        };
        const float x = coord(raw.x,0), y = coord(raw.y,1), z = coord(raw.z,2);
        const int i = std::min(int(x),size_[0]-2), j = std::min(int(y),size_[1]-2), k = std::min(int(z),size_[2]-2);
        const auto blend = [](Vec3 a, Vec3 b, float t) { return a+(b-a)*t; };
        const auto row = [&](int v, int w) {
            return blend(delta_[index(i,v,w)], delta_[index(i+1,v,w)], x-i);
        };
        auto mapped=point + blend(blend(row(j,k),row(j+1,k),y-j),blend(row(j,k+1),row(j+1,k+1),y-j),z-k);
        const auto smooth=[](float v) {
            const float t=std::clamp(v,0.f,1.f);
            return t*t*(3.f-2.f*t);
        };
        float forward=0.f;
        if (shapeChanged_) for (const auto& eye : eyes_) {
            if (!eye.valid) continue;
            const float unit=std::max(.3f,(eye.hi.z-eye.lo.z)*.50f);
            const float dx=std::max({eye.lo.x-mapped.x,mapped.x-eye.hi.x,0.f});
            const float dz=std::max({eye.lo.z-mapped.z,mapped.z-eye.hi.z,0.f});
            const float fade=smooth(1.f-dx/unit)*smooth(1.f-dz/unit)*smooth((mapped.y-eye.lo.y)/unit);
            forward=std::max(forward,(eye.hi.y+.35f*unit-mapped.y)*fade);
        }
        mapped.y+=forward;
        // A groom already fitted to an earlier revision has two constraints:
        // retain its authored position and follow the measured receiving face.
        // Their least-squares midpoint avoids applying the donor's full shape
        // change twice. A never-reviewed receiver gets the full correction.
        if (retainPreviousFit_) mapped=point+(mapped-point)*.5f;
        if (shapeChanged_ && donorSkin_ && receiverSkin_) {
            const auto retainGap=[&](auto sample) {
                float originalGap,receiverGap,sourceRadius,receiverRadius;
                Vec3 direction;
                if (((*donorSkin_).*sample)(point,originalGap,sourceRadius,direction,false) && originalGap>=0.f &&
                    ((*receiverSkin_).*sample)(mapped,receiverGap,receiverRadius,direction,true) && receiverGap<originalGap) {
                    const float clearanceWeight=smooth(1.f-std::max(0.f,receiverGap)/receiverRadius);
                    mapped+=direction*((originalGap-receiverGap)*clearanceWeight);
                }
            };
            retainGap(&HairClearanceProfile::neckGap);
            retainGap(&HairClearanceProfile::sideGap);
            if (!retainPreviousFit_) {
                // Below the nape the shoulder supports long locks. Shifting a
                // tip horizontally with the new skull can pull it into the
                // torso on a turn, even when both collar rings are identical.
                // The same continuous field also places the physics pivots.
                const Vec3 atCollar=point+(receiverSkin_->collarCenter()-donorSkin_->collarCenter());
                const float support=donorSkin_->shoulderSupport(point.z);
                mapped.x+=(atCollar.x-mapped.x)*support;
                mapped.y+=(atCollar.y-mapped.y)*support;
                mapped.z+=std::max(0.f,atCollar.z-mapped.z)*donorSkin_->collarSupport(point.z);
            }
        }
        return mapped;
    }
};

// Each receiver owns a weak index. The participating actors own the actual
// volume while they wear hair from that donor. Meshes are never copied on a hit.
class HairSurfaceCache {
    std::mutex mutex_;
    std::array<std::unordered_map<std::string,std::weak_ptr<const CanonicalHairSurface>>,2> entries_;
public:
    template<class Build>
    std::shared_ptr<const CanonicalHairSurface> acquire(const std::string& donor, Build make, bool retainPrevious=false) {
        std::scoped_lock lock(mutex_);
        auto& entries=entries_[retainPrevious];
        if (auto it=entries.find(donor); it!=entries.end())
            if (auto value=it->second.lock()) return value;
        std::erase_if(entries,[](const auto& item){return item.second.expired();});
        auto value=std::make_shared<CanonicalHairSurface>();
        make(*value);
        if (retainPrevious) value->retainPreviousFit();
        entries[donor]=value;
        return value;
    }
};

}
