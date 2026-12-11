#pragma once
#include "../agy-m3-geometry-sculpt/geometry_sculpt_core.h"
#include "hair_surface_grid.h"
#include <memory>
#include <DirectXMath.h>
#include <span>

namespace metahead_fw {

// A ray from inside the cranium hits the outer skin, including the forehead and
// cheeks. Six small perspective depth maps avoid angular seams at the crown.
class ExternalHairContact {
    using Vec3 = agy_m3::Vec3;
    static constexpr int size = 49;
    static constexpr float middle = (size - 1) * .5f;
    std::array<HairSurfaceGrid<size,size>,6> faces_{};
    Vec3 center_{};
    float near_{}, floor_{}, transition_{}, bottom_{},heightScale_{}, jawTop_{};
    static constexpr int angles=96, levels=81;
    static constexpr float angleScale=angles/(2.f*std::numbers::pi_v<float>);
    HairSurfaceGrid<angles,levels,true> horizontal_;
    bool hasLower_=false;

    static Vec3 view(Vec3 p, int side) noexcept {
        switch (side / 2) {
        case 0: return {p.y,p.z,side%2 ? -p.x : p.x};
        case 1: return {p.x,p.z,side%2 ? -p.y : p.y};
        default: return {p.x,p.y,side%2 ? -p.z : p.z};
        }
    }

    void add(Vec3 a, Vec3 b, Vec3 c, int side) {
        a=view(a,side); b=view(b,side); c=view(c,side);
        if (std::min({a.z,b.z,c.z})<=near_) return;
        const auto outside=[](Vec3 v, int edge) {
            switch (edge) {
            case 0: return v.x < -v.z;
            case 1: return v.x > v.z;
            case 2: return v.y < -v.z;
            default: return v.y > v.z;
            }
        };
        for (int edge=0;edge<4;++edge)
            if (outside(a,edge) && outside(b,edge) && outside(c,edge)) return;
        // Interpolate inverse depth on the projected triangle. The encoded
        // depth increases outward so overlapping triangles keep the outer skin.
        const auto project=[this](Vec3 v) -> HairChartPoint {
            return {middle*(1.f+v.x/v.z),middle*(1.f+v.y/v.z),1.f-near_/v.z};
        };
        faces_[side].add(project(a),project(b),project(c));
    }

public:
    static std::shared_ptr<const ExternalHairContact> build(const std::vector<Vec3>& face,
            std::span<const std::uint16_t> triangles,std::span<const std::uint16_t> lower={}) {
        if (face.empty() || triangles.empty() || triangles.size()%3) return {};
        Vec3 lo=face.front(),hi=lo;
        for (auto v:face) {
            if (!std::isfinite(v.x+v.y+v.z) || std::max({std::abs(v.x),std::abs(v.y),std::abs(v.z)})>1.e6f) return {};
            lo={std::min(lo.x,v.x),std::min(lo.y,v.y),std::min(lo.z,v.z)};
            hi={std::max(hi.x,v.x),std::max(hi.y,v.y),std::max(hi.z,v.z)};
        }
        const float h=hi.z-lo.z;
        if (std::min({hi.x-lo.x,hi.y-lo.y,h})<=.01f) return {};
        auto out=std::make_shared<ExternalHairContact>();
        out->center_={(hi.x+lo.x)*.5f,(hi.y+lo.y)*.5f,lo.z+h*.68f};
        out->near_=.02f*h;
        out->floor_=lo.z+.38f*h;
        out->transition_=.08f*h;
        out->bottom_=lo.z;
        out->heightScale_=(levels-1)/h;
        out->jawTop_=lo.z+.76f*h;
        if (!lower.empty()) {
            if (lower.size()%3) return {};
            std::vector<HairChartPoint> slices;
            slices.reserve(face.size());
            for (const auto p:face) {
                const auto d=p-out->center_;
                slices.push_back({std::atan2(d.y,d.x)*angleScale,(p.z-lo.z)*out->heightScale_,std::hypot(d.x,d.y)});
            }
            for (const auto indices:{triangles,lower}) for (std::size_t i=0;i<indices.size();i+=3) {
                const auto a=indices[i],b=indices[i+1],c=indices[i+2];
                if (std::max({a,b,c})>=slices.size()) return {};
                out->horizontal_.add(slices[a],slices[b],slices[c]);
            }
            out->hasLower_=true;
        }
        for (std::size_t i=0;i<triangles.size();i+=3) {
            const auto a=triangles[i], b=triangles[i+1], c=triangles[i+2];
            if (std::max({a,b,c})>=face.size()) return {};
            for (int side=0;side<6;++side)
                out->add(face[a]-out->center_,face[b]-out->center_,face[c]-out->center_,side);
        }
        return out;
    }

    // Signed radial distance to this receiver's outer skin. Interior samples
    // are meaningful even when a late physics step crossed the skull centre.
    bool skinRadius(Vec3 d,float& radius) const noexcept {
        const float x=std::abs(d.x), y=std::abs(d.y), z=std::abs(d.z);
        int side=(x>=y && x>=z) ? int(d.x<0) : (y>=z ? 2+int(d.y<0) : 4+int(d.z<0));
        const auto v=view(d,side);
        if (!(v.z>1.e-5f)) return false;
        const auto coord=[&](float a) { return std::clamp(middle*(1.f+a/v.z),0.f,float(size-1)-.0001f); };
        const float encoded=faces_[side].sample(coord(v.x),coord(v.y));
        if (!(encoded>0.f && encoded<1.f)) return false;
        radius=(near_/(1.f-encoded))*(agy_m3::Length(d)/v.z);
        return std::isfinite(radius);
    }

    bool drawSurface(Vec3 p,Vec3& direction,float& radius,float& length) const noexcept {
        direction=p-center_;
        if (hasLower_ && p.z<jawTop_) {
            radius=horizontal_.sample(std::atan2(direction.y,direction.x)*angleScale,(p.z-bottom_)*heightScale_);
            if (radius>0.f) {
                direction.z=0.f;
                length=agy_m3::Length(direction);
                return true;
            }
        }
        length=agy_m3::Length(direction);
        return skinRadius(direction,radius);
    }

    float clearance(Vec3 p) const noexcept {
        Vec3 direction;float radius{},length{};
        return drawSurface(p,direction,radius,length) ? length-radius : 0.f;
    }

    Vec3 outside(Vec3 p, bool collisionShell=false) const noexcept {
        if (!(p.z>floor_)) return p;
        const auto d=p-center_;
        const float x=std::abs(d.x), y=std::abs(d.y), z=std::abs(d.z);
        int side=(x>=y && x>=z) ? int(d.x<0) : (y>=z ? 2+int(d.y<0) : 4+int(d.z<0));
        const auto v=view(d,side);
        if (!(v.z>near_)) return p;
        const auto coord=[&](float a) { return std::clamp(middle*(1.f+a/v.z),0.f,float(size-1)-.0001f); };
        const float encoded=faces_[side].sample(coord(v.x),coord(v.y));
        if (!(encoded>0.f && encoded<1.f)) return p;
        const float depth=near_/(1.f-encoded);
        // Keep intentional outer volume and embedded internal helpers. A very
        // small margin on a coarse collision mesh also protects its triangle interiors.
        if (v.z>=depth || v.z<.48f*depth) return p;
        const float fade=agy_m3::SmoothstepC2Scalar((p.z-floor_)/transition_);
        const float target=depth*(collisionShell ? 1.012f : 1.002f);
        return p+d*((target/v.z-1.f)*fade);
    }

    // Only undo penetration introduced by a pose. Buried roots keep their
    // authored depth. A deep crossing must return to the strand's entry side.
    Vec3 drawCorrection(Vec3 rest,float restClear,Vec3 live) const noexcept {
        const float floor=hasLower_ ? bottom_ : floor_;
        if (!(live.z>floor) || agy_m3::Dot(live-rest,live-rest)<1.e-8f) return {};
        const auto origin=rest-center_;
        Vec3 d;float len{},r{};
        if (!drawSurface(live,d,r,len)) return {};
        const float allowed=std::min(restClear,0.f)-.015f;
        const float overlap=r+allowed-len;
        const bool crossed=agy_m3::Dot(d,origin)<0.f;
        if (overlap<=0.f && !crossed) return {};
        const float fade=agy_m3::SmoothstepC2Scalar((live.z-floor)/transition_);
        if (hasLower_ && live.z<jawTop_ && d.z==0.f) {
            // Once a lock crosses the midline, a nearest radial projection
            // can eject it through the opposite cheek. Keep its entry side
            // and solve on the same height slice, including around the jaw.
            const float length=std::hypot(origin.x,origin.y);
            const float facing=length>1.e-5f && len>1.e-5f ?
                (d.x*origin.x+d.y*origin.y)/(length*len) : 0.f;
            if (length>1.e-4f && (facing<.65f || len<.72f*r)) {
                if (crossed && overlap<=0.f) {
                    bool through=false;
                    for (int i=1;i<6 && !through;++i) {
                        const auto pt=rest+(live-rest)*(i/6.f);
                        through=pt.z>floor && clearance(pt)<allowed;
                    }
                    if (!through) return {};
                }
                const float surface=horizontal_.sample(std::atan2(origin.y,origin.x)*angleScale,(live.z-bottom_)*heightScale_);
                if (surface>0.f) {
                    const float reach=(surface+allowed+.04f)/length;
                    return Vec3{origin.x*reach-d.x,origin.y*reach-d.y,0.f}*fade;
                }
            }
        }
        if (!crossed && len>.70f*r) return d*(overlap*fade/len);
        // Trace from the known authored side. Stop outside the first
        // interval in skin, including a one-frame jump through the head.
        Vec3 safe=rest;
        for (unsigned step=1;step<=6;++step) {
            Vec3 blocked=rest+(live-rest)*(float(step)/6.f);
            if (blocked.z>floor && clearance(blocked)<allowed) {
                for (unsigned n=0;n<7;++n) {
                    const auto mid=(safe+blocked)*.5f;
                    if (clearance(mid)<allowed) blocked=mid; else safe=mid;
                }
                return (safe-live)*fade;
            }
            safe=blocked;
        }
        return {};
    }
};

// A fixed-size set of real weighted vertices per joint, shared by its visible
// layers. Keep axial and diagonal extremes and the sample closest to skin.
struct HairContactProbes {
    struct Point { agy_m3::Vec3 rest, local, mountDelta; float clearance{}; };
    static constexpr unsigned count=23;
    std::array<Point,count> samples{};
    std::array<float,count> scores{};
    unsigned used{};
    std::array<bool,count> assigned{};
    void add(const Point& p) noexcept {
        const auto& v=p.rest;
        const std::array<float,15> s{v.x,-v.x,v.y,-v.y,v.z,-v.z,-std::abs(p.clearance),
            v.x+v.y+v.z,v.x+v.y-v.z,v.x-v.y+v.z,v.x-v.y-v.z,
            -v.x+v.y+v.z,-v.x+v.y-v.z,-v.x-v.y+v.z,-v.x-v.y-v.z};
        for (unsigned i=0;i<s.size();++i) if (!assigned[i] || s[i]>scores[i]) {
            assigned[i]=true;scores[i]=s[i];samples[i]=p;
        }
        const unsigned octant=15+(p.local.x>=0.f)+2u*(p.local.y>=0.f)+4u*(p.local.z>=0.f);
        if (!assigned[octant] || p.clearance<scores[octant]) {
            assigned[octant]=true;scores[octant]=p.clearance;samples[octant]=p;
        }
    }
    void seal() noexcept {
        used=0;
        for (unsigned i=0;i<count;++i) if (assigned[i]) {
            bool duplicate=false;
            for (unsigned j=0;j<used;++j) {
                const auto d=samples[i].local-samples[j].local,r=samples[i].rest-samples[j].rest;
                if (agy_m3::Dot(d,d)+agy_m3::Dot(r,r)<1.e-9f) {duplicate=true;break;}
            }
            if (!duplicate) samples[used++]=samples[i];
        }
    }
    struct Result { agy_m3::Mat4 pose; agy_m3::Vec3 push{}; bool limited=false; };
    Result resolve(const ExternalHairContact& skin,const agy_m3::Mat4& restPose,const agy_m3::Mat4& posed) const noexcept {
        Result result{posed};
        if (!used) return result;
        const std::span<const Point> active(samples.data(),used);
        float overlap=0.f;
        bool swept=false;
        for (const auto& s:active) {
            const auto v=posed.TransformPoint(s.local)+s.mountDelta;
            const auto delta=skin.drawCorrection(s.rest,s.clearance,v);
            const float length=agy_m3::Dot(delta,delta);
            if (length>overlap) { overlap=length;result.push=delta; }
            const auto travel=v-s.rest;
            if (!swept && agy_m3::Dot(travel,travel)>2.25f) {
                for (float t:{.25f,.5f,.75f}) if (skin.clearance(s.rest+travel*t)<std::min(s.clearance,0.f)-.04f) {
                    swept=true;break;
                }
            }
        }
        if (overlap<1.e-7f && !swept) return result;
        // A small common slide retains the full simulated rotation. A large
        // translation can carry the far side of the same lock through the jaw.
        if (overlap<.16f && !swept) {
            bool clear=true;
            for (const auto& s:active) {
                const auto v=posed.TransformPoint(s.local)+s.mountDelta+result.push;
                if (skin.clearance(v)<std::min(s.clearance,0.f)-.06f) {clear=false;break;}
            }
            if (clear) return result;
        }

        // Follow a rigid interpolation from the authored pose to the live one.
        // The game still owns its bone. Only the displayed pose of this lock
        // stops at the first contact. The search has no previous-frame input.
        using namespace DirectX;
        const auto matrix=[](const agy_m3::Mat4& m) {
            XMFLOAT4X4 v;
            std::memcpy(&v,m.m,sizeof(v));
            return XMMatrixTranspose(XMLoadFloat4x4(&v));
        };
        XMVECTOR scale0,rot0,pos0,scale1,rot1,pos1;
        if (!XMMatrixDecompose(&scale0,&rot0,&pos0,matrix(restPose)) ||
            !XMMatrixDecompose(&scale1,&rot1,&pos1,matrix(posed))) return result;
        const auto interpolate=[&](float t) {
            const auto matrix=XMMatrixScalingFromVector(XMVectorLerp(scale0,scale1,t))*
                XMMatrixRotationQuaternion(XMQuaternionSlerp(rot0,rot1,t))*
                XMMatrixTranslationFromVector(XMVectorLerp(pos0,pos1,t));
            XMFLOAT4X4 out;
            XMStoreFloat4x4(&out,XMMatrixTranspose(matrix));
            agy_m3::Mat4 value;
            std::memcpy(value.m,&out,sizeof(out));
            return value;
        };
        const auto clear=[&](const agy_m3::Mat4& transform) {
            for (const auto& s:active) {
                const auto p=transform.TransformPoint(s.local)+s.mountDelta;
                if (skin.clearance(p)<std::min(s.clearance,.35f)-.02f) return false;
            }
            return true;
        };
        float safe=0.f;
        for (unsigned step=1;step<=6;++step) {
            float blocked=step/6.f;
            if (clear(interpolate(blocked))) {safe=blocked;continue;}
            for (unsigned i=0;i<7;++i) {
                const float mid=(safe+blocked)*.5f;
                if (clear(interpolate(mid))) safe=mid; else blocked=mid;
            }
            result.pose=interpolate(safe);
            result.push={};
            result.limited=true;
            return result;
        }
        // The chord test can intersect a cheek that the rigid arc clears.
        // Leave that valid physical motion intact.
        return {posed};
    }
};

enum class ExternalHeadShell { none, head, weighted };

// A combined head and chest collider can follow the cranium at head-weighted
// vertices while keeping its body contact surface in the authored frame.
template<class NameAt>
ExternalHeadShell externalHeadShell(bool anatomical, unsigned bones, NameAt nameAt) {
    if (!anatomical || !bones) return ExternalHeadShell::none;
    bool head=false, mixed=false;
    for (unsigned i=0;i<bones;++i) {
        const auto name=nameAt(i);
        if (name=="NPC Head [Head]") head=true;
        else if (name!="NPC Neck [Neck]" && name!="NPC Spine2 [Spn2]") mixed=true;
    }
    if (!head) return ExternalHeadShell::none;
    return mixed ? ExternalHeadShell::weighted : ExternalHeadShell::head;
}

}

