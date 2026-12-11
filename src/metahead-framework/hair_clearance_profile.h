#pragma once
#include "../agy-m3-geometry-sculpt/geometry_sculpt_core.h"
#include "hair_surface_grid.h"
#include <limits>
#include <memory>
#include <span>

namespace metahead_fw {

// Measure neck radius around the actual collar and the lateral silhouette of
// the delivered facial mesh. Each layout supplies its own triangle topology.
class HairClearanceProfile {
    using Vec3=agy_m3::Vec3;
    static constexpr int angles=96, levels=65, depths=160, heights=192;
    static constexpr float angularScale=angles/(2*std::numbers::pi_v<float>);
    HairSurfaceGrid<angles,levels,true> neck_;
    std::array<HairSurfaceGrid<depths,heights>,2> sides_,outerSides_;
    Vec3 center_{};
    float neckMin_{},neckMax_{},neckScale_{},back_{},depthScale_{},bottom_{},heightScale_{};

public:
    static std::shared_ptr<const HairClearanceProfile> Build(const std::vector<Vec3>& face,
        const std::vector<std::int16_t>& classes,std::span<const std::uint16_t> neck,std::span<const std::uint16_t> triangles) {
        if (triangles.empty() || triangles.size()%3 || neck.empty() || neck.size()%3 || face.size()!=classes.size()) return {};
        auto out=std::make_shared<HairClearanceProfile>();
        std::array<bool,26> seen{};
        const auto inf=std::numeric_limits<float>::infinity();
        float low=inf, high=-inf, back=inf,front=-inf,bottom=inf,top=-inf;
        for (std::size_t i=0;i<face.size();++i) {
            const auto p=face[i];
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
                std::max({std::abs(p.x),std::abs(p.y),std::abs(p.z)})>1.e6f) return {};
            back=std::min(back,p.y);front=std::max(front,p.y);bottom=std::min(bottom,p.z);top=std::max(top,p.z);
            if (classes[i]<0) continue;
            low=std::min(low,p.z); high=std::max(high,p.z);
            const int station=classes[i]-1000;
            if (station>=0 && station<26 && !seen[station]) {
                seen[station]=true;
                out->center_+=p*(1.f/26);
            }
        }
        if (!std::all_of(seen.begin(),seen.end(),[](bool x){return x;}) || !(high>low+.001f && front>back+.001f && top>bottom+.001f)) return {};
        out->neckMin_=low;out->neckMax_=high;out->neckScale_=(levels-1)/(high-low);
        out->bottom_=bottom;out->heightScale_=(heights-1)/(top-bottom);
        out->back_=back;out->depthScale_=(depths-1)/(front-back);
        std::vector<HairChartPoint> cylindrical(face.size()),lateral(face.size());
        for (std::size_t i=0;i<face.size();++i) {
            const auto p=face[i], d=p-out->center_;
            lateral[i]={(p.y-back)*out->depthScale_,(p.z-bottom)*out->heightScale_,std::abs(d.x)};
            if (classes[i]>=0) cylindrical[i]={std::atan2(d.y,d.x)*angularScale,(p.z-low)*out->neckScale_,std::hypot(d.x,d.y)};
        }
        for (std::size_t i=0;i<neck.size();i+=3) {
            const auto a=neck[i],b=neck[i+1],c=neck[i+2];
            if (std::max({a,b,c})>=face.size()) return {};
            out->neck_.add(cylindrical[a],cylindrical[b],cylindrical[c]);
        }
        for (std::size_t i=0;i<triangles.size();i+=3) {
            const auto a=triangles[i],b=triangles[i+1],c=triangles[i+2];
            if (std::max({a,b,c})>=face.size()) return {};
            const bool positive=face[a].x>=out->center_.x;
            if ((face[b].x>=out->center_.x)==positive && (face[c].x>=out->center_.x)==positive)
                out->sides_[positive].add(lateral[a],lateral[b],lateral[c]);
        }
        for (unsigned i=0;i<2;++i) out->outerSides_[i]=out->sides_[i].outerCellBounds();
        return out;
    }

    bool neckGap(Vec3 p,float& gap,float& radius,Vec3& direction,bool) const noexcept {
        const float height=(p.z-neckMin_)*neckScale_;
        if (!(height>=0 && height<levels-1)) return false;
        const auto d=p-center_;
        const float r=std::hypot(d.x,d.y);
        if (!(r>.001f)) return false;
        radius=neck_.sample(std::atan2(d.y,d.x)*angularScale,height);
        if (radius<=0) return false;
        gap=r-radius; direction={d.x/r,d.y/r,0}; return true;
    }
    bool sideGap(Vec3 p,float& gap,float& radius,Vec3& direction,bool outwardBound) const noexcept {
        const float dx=p.x-center_.x;
        // A straight edge between two fitted hair vertices can approach a convex
        // recipient more closely than either endpoint. Use a continuous bound on
        // the recipient's actual chart cell when preserving the authored clearance.
        const auto& charts=outwardBound ? outerSides_ : sides_;
        radius=charts[dx>=0].sample((p.y-back_)*depthScale_,(p.z-bottom_)*heightScale_);
        if (radius<=0) return false;
        gap=std::abs(dx)-radius; direction={dx>=0 ? 1.f : -1.f,0,0}; return true;
    }
    Vec3 collarCenter() const noexcept {return center_;}
    float shoulderSupport(float z) const noexcept {
        const float span=neckMax_-center_.z;
        if (!(span>.001f)) return 0.f;
        const float weight=std::clamp((center_.z-z)/(.25f*span),0.f,1.f);
        return weight*weight*(3.f-2.f*weight);
    }
    float collarSupport(float z) const noexcept {
        const float span=neckMax_-center_.z;
        if (!(span>.001f)) return 0.f;
        const float weight=std::clamp((neckMax_-z)/span,0.f,1.f);
        return weight*weight*(3.f-2.f*weight);
    }
};

}
