#pragma once
#include "../agy-m3-geometry-sculpt/geometry_sculpt_core.h"
#include <algorithm>
#include <array>
#include <span>
#include <vector>

namespace metahead_fw {

struct NeckWidthSample {
    std::size_t vertex;
    float weight;
};

inline bool IntersectNeckWidthStation(const agy_m3::Vec3* face, std::span<const std::uint16_t> triangles,
    float cx, float radius, float planeY, float planeZ, float side, std::array<NeckWidthSample,3>& hits) noexcept
{
    double outer=.35*radius;
    bool found=false;
    for (std::size_t i=0;i<triangles.size();i+=3) {
        const auto ia=triangles[i], ib=triangles[i+1], ic=triangles[i+2];
        const auto& a=face[ia]; const auto& b=face[ib]; const auto& c=face[ic];
        if (planeZ<std::min({a.z,b.z,c.z}) || planeZ>std::max({a.z,b.z,c.z}) ||
            planeY<std::min({a.y,b.y,c.y}) || planeY>std::max({a.y,b.y,c.y})) continue;
        const double ay=a.y-c.y, az=a.z-c.z, by=b.y-c.y, bz=b.z-c.z;
        const double determinant=ay*bz-az*by;
        if (std::abs(determinant)<1e-8) continue;
        const double y=planeY-c.y, z=planeZ-c.z;
        const double wa=(y*bz-z*by)/determinant, wb=(ay*z-az*y)/determinant, wc=1.-wa-wb;
        if (std::min({wa,wb,wc}) < -1e-6) continue;
        const double distance=side*(wa*a.x+wb*b.x+wc*c.x-cx);
        if (distance<=outer) continue;
        found=true;
        outer=distance;
        hits={{{ia,static_cast<float>(side*wa/3.)},{ib,static_cast<float>(side*wb/3.)},{ic,static_cast<float>(side*wc/3.)}}};
    }
    return found;
}

// The visible neck tapers above its tilted seam. Sample both side walls above
// that seam, at the same fraction of the actor's neutral chin-to-collar height.
// Interpolate on the local (front/back, up/down) plane so a sparse retail face
// and a dense authored face can describe the same anatomical section.
inline bool FindNeckWidthSamples(const agy_m3::Vec3* face, std::size_t count,
    const agy_m3::CachedCollarTopology& ring, float cx, float cy, float radius,
    float neckLength, std::vector<NeckWidthSample>& samples, std::span<const std::uint16_t> triangles={})
{
    struct Point { std::size_t index; float y,z,d2; };
    samples.clear();
    if (triangles.size()%3 || std::any_of(triangles.begin(),triangles.end(),[count](auto i){return i>=count;})) return false;
    for (float side : {-1.f,1.f}) {
        for (float station : {-.16f,0.f,.16f}) {
            const float planeY=cy+station*radius;
            const agy_m3::Vec3 *below=nullptr,*above=nullptr;
            for (const auto i:ring.cycleVertices) {
                const auto& p=face[i];
                if ((p.x-cx)*side<=0.f) continue;
                if (p.y<=planeY && (!below || below->y<p.y)) below=&p;
                if (p.y>=planeY && (!above || above->y>p.y)) above=&p;
            }
            if (!below || !above) return false;
            const float t=above->y>below->y ? (planeY-below->y)/(above->y-below->y) : 0.f;
            const float planeZ=std::lerp(below->z,above->z,t)+std::clamp(.46f*neckLength,.9f,2.5f);
            if (!triangles.empty()) {
                std::array<NeckWidthSample,3> hits{};
                if (!IntersectNeckWidthStation(face,triangles,cx,radius,planeY,planeZ,side,hits)) return false;
                samples.insert(samples.end(),hits.begin(),hits.end());
                continue;
            }
            std::vector<Point> candidates;
            for (std::size_t i=0;i<count;++i) {
                const auto& p=face[i];
                if ((p.x-cx)*side<.35f*radius) continue;
                const float y=p.y-planeY,z=p.z-planeZ,d2=y*y+z*z;
                if (d2<16.f) candidates.push_back({i,y,z,d2});
            }
            std::sort(candidates.begin(),candidates.end(),[](const Point& a,const Point& b){
                return a.d2!=b.d2 ? a.d2<b.d2 : a.index<b.index;
            });
            std::array<Point,32> points{};
            std::size_t n=0;
            for (const auto& p:candidates) {
                if (std::any_of(points.begin(),points.begin()+n,[&](const Point& q){
                    return std::abs(p.y-q.y)<.0001f && std::abs(p.z-q.z)<.0001f;
                })) continue;
                points[n++]=p;
                if (n==points.size()) break;
            }
            float best=1e30f;
            std::array<NeckWidthSample,3> hits{};
            for (std::size_t i=0;i<n;++i) for (std::size_t j=i+1;j<n;++j) for (std::size_t k=j+1;k<n;++k) {
                const auto &a=points[i],&b=points[j],&c=points[k];
                const float cost=a.d2+b.d2+c.d2;
                if (cost>=best) continue;
                const float det=(b.z-c.z)*(a.y-c.y)+(c.y-b.y)*(a.z-c.z);
                if (std::abs(det)<1e-6f) continue;
                const float wa=(b.y*c.z-c.y*b.z)/det,wb=(c.y*a.z-a.y*c.z)/det,wc=1.f-wa-wb;
                if (std::min({wa,wb,wc})<-.00001f) continue;
                best=cost;
                hits={{{a.index,side*wa/3.f},{b.index,side*wb/3.f},{c.index,side*wc/3.f}}};
            }
            if (best==1e30f) return false;
            samples.insert(samples.end(),hits.begin(),hits.end());
        }
    }
    return true;
}

inline float ReadNeckWidth(const agy_m3::Vec3* face,const std::vector<NeckWidthSample>& samples) noexcept {
    double width=0;
    for (const auto& s:samples) width+=s.weight*face[s.vertex].x;
    return static_cast<float>(width);
}

// The TRI and the drawable face use the same vertex order. Only the throat
// triangles are needed when measuring the dressed, fitted neck.
inline std::vector<std::uint16_t> NeckSectionTriangles(std::span<const std::uint8_t> bytes,
    const std::vector<agy_m3::Vec3>& rest,const std::vector<std::int16_t>& classes,
    std::vector<std::uint16_t>* faceTriangles=nullptr) {
    if (faceTriangles) faceTriangles->clear();
    if (bytes.size()<64 || std::memcmp(bytes.data(),"FRTRI003",8)!=0) return {};
    const auto word=[&](std::size_t i) {std::uint32_t v;std::memcpy(&v,bytes.data()+i,4);return v;};
    const std::size_t nv=word(8),nf=word(12);
    if (!nv || nv>65535 || nv!=classes.size() || nv!=rest.size() || !nf || nv>(bytes.size()-64)/12 ||
        nf>(bytes.size()-64-nv*12)/12 || word(16)!=0) return {};
    for (std::size_t i=0;i<nv;++i) if (faceTriangles || classes[i]>=0) {
        agy_m3::Vec3 vertex;
        std::memcpy(&vertex,bytes.data()+64+12*i,12);
        const auto offset=vertex-rest[i];
        if (!(agy_m3::Dot(offset,offset)<=1.e-6f)) return {};
    }
    std::vector<std::uint16_t> neck;
    std::vector<std::uint16_t> all;
    if (faceTriangles) all.reserve(nf*3);
    for (std::size_t i=64+nv*12,end=i+nf*12;i<end;i+=12) {
        const auto a=word(i),b=word(i+4),c=word(i+8);
        if (a>=nv || b>=nv || c>=nv) return {};
        if (faceTriangles) {
            all.push_back(static_cast<std::uint16_t>(a));all.push_back(static_cast<std::uint16_t>(b));all.push_back(static_cast<std::uint16_t>(c));
        }
        if (classes[a]>=0 && classes[b]>=0 && classes[c]>=0) {
            neck.push_back(static_cast<std::uint16_t>(a));
            neck.push_back(static_cast<std::uint16_t>(b));
            neck.push_back(static_cast<std::uint16_t>(c));
        }
    }
    if (faceTriangles) *faceTriangles=std::move(all);
    return neck;
}

inline std::vector<std::uint16_t> NeckSectionTriangles(std::span<const std::uint8_t> bytes,
    const agy_m3::CanonicalGeometryPack& pack) {
    return pack.parts.empty() ? std::vector<std::uint16_t>{} :
        NeckSectionTriangles(bytes,pack.parts.front().restPos,pack.renderVertexClass);
}

struct FittedNeckSection {
    using Vec3=agy_m3::Vec3;
    using Ring=std::array<Vec3,26>;
    struct Vertex { Vec3 rest; std::array<Vec3,3> delta{}; std::int16_t region; std::uint16_t renderIndex; };
    std::vector<Vertex> vertices;
    std::vector<std::uint16_t> triangles;
    agy_m3::CachedCollarTopology rim;

    void Build(const agy_m3::CanonicalGeometryPack& pack,std::span<const std::uint16_t> indices) {
        *this={};
        if (indices.empty() || indices.size()%3 || pack.parts.empty() || pack.blocks.size()<3 ||
            pack.parts.front().restPos.size()!=pack.renderVertexClass.size()) return;
        const auto& classes=pack.renderVertexClass;
        std::vector<int> local(classes.size(),-1);
        std::array<int,26> stations;stations.fill(-1);
        const auto freeLim = static_cast<std::int16_t>(pack.numFree);
        for (std::size_t i=0;i<classes.size();++i) {
            const auto region=classes[i];
            if (!((region>=0 && region<freeLim) || (region>=1000 && region<1026))) continue;
            local[i]=static_cast<int>(vertices.size());
            vertices.push_back({pack.parts.front().restPos[i],{},region,static_cast<std::uint16_t>(i)});
            if (region>=1000) stations[region-1000]=local[i];
        }
        if (std::any_of(stations.begin(),stations.end(),[](int i){return i<0;})) return;
        for (int station:stations) rim.cycleVertices.push_back(static_cast<std::uint16_t>(station));
        for (std::size_t c=0;c<3;++c) {
            if (pack.blocks[c].empty()) return;
            const auto& block=pack.blocks[c].front();
            for (const auto& e:block.entries) if (local[e.v]>=0) {
                vertices[local[e.v]].delta[c]={e.qx*block.scale,e.qy*block.scale,e.qz*block.scale};
            }
        }
        for (std::size_t i=0;i<indices.size();i+=3) {
            const auto a=indices[i],b=indices[i+1],c=indices[i+2];
            if (a>=local.size() || b>=local.size() || c>=local.size()) return;
            if (local[a]>=0 && local[b]>=0 && local[c]>=0) {
                triangles.push_back(static_cast<std::uint16_t>(local[a]));
                triangles.push_back(static_cast<std::uint16_t>(local[b]));
                triangles.push_back(static_cast<std::uint16_t>(local[c]));
            }
        }
        rim.valid=!triangles.empty();
    }

    // Return a *local* correction for the receiving seam. The original
    // measurements stay in actor state and manual sliders are added later.
    float FitGirth(const agy_m3::CanonicalGeometryPack& pack,const Ring& target,const Ring& inward,
        float length,float desired,float h,float l,float g,float approximateSlope,float lengthPerGirth,
        float radiusRatio,float collarShift,bool measuredContour) const {
        if (!rim.valid || approximateSlope<=.05f) return g;
        Ring boundary{};
        std::array<Vec3,agy_m3::kMaxNeckFree> inside{};
        agy_m3::SolveNeckFreeDisplacements(pack,target,inward,boundary,inside);
        Vec3 center{};
        for (const auto& v:target) center+=v*(1.f/26);
        float radius=0.f;
        for (const auto& v:target) radius+=std::hypot(v.x-center.x,v.y-center.y)/26;
        std::vector<Vec3> base,fit(vertices.size());base.reserve(vertices.size());
        for (const auto& v:vertices) {
            const Vec3 weld=v.region<1000?inside[v.region]:boundary[v.region-1000];
            base.push_back(v.rest+weld+v.delta[0]*h+v.delta[1]*l);
        }
        std::vector<NeckWidthSample> samples;
        const float initialGirth=g;
        float expected=0.f;
        if (!measuredContour) {
            // The original scalar solve already includes an isotropic resize and
            // elevation of the rim. Only compensate the extra width introduced by
            // the receiving body's actual rim and surface directions. This keeps
            // existing sculpt proportions intact on a matching reference seam.
            auto referenceRim=pack.collarHeadRest;
            Vec3 referenceCenter{};
            for (const auto& p:referenceRim) referenceCenter+=p*(1.f/26);
            for (auto& p:referenceRim) {
                p.x=referenceCenter.x+(p.x-referenceCenter.x)*radiusRatio;
                p.y=referenceCenter.y+(p.y-referenceCenter.y)*radiusRatio;
                p.z+=collarShift;
            }
            Ring refEdge{};
            std::array<Vec3,agy_m3::kMaxNeckFree> refInside{};
            agy_m3::SolveNeckFreeDisplacements(pack,referenceRim,pack.bodyInwardRest,refEdge,refInside);
            for (std::size_t i=0;i<fit.size();++i) {
                const auto& v=vertices[i];
                const auto weld=v.region<1000 ? refInside[v.region] : refEdge[v.region-1000];
                fit[i]=v.rest+weld+v.delta[0]*h+v.delta[1]*l+v.delta[2]*g;
            }
            float referenceRadius=0.f;
            for (const auto& p:referenceRim) referenceRadius+=std::hypot(p.x-referenceCenter.x,p.y-referenceCenter.y)/26.f;
            const float referenceLength=length+center.z-referenceCenter.z-collarShift;
            if (!FindNeckWidthSamples(fit.data(),fit.size(),rim,referenceCenter.x,referenceCenter.y,
                referenceRadius,referenceLength,samples,triangles)) return g;
            expected=ReadNeckWidth(fit.data(),samples);
        }
        std::vector<std::vector<Vec3>> finalSurface;
        // Measure the finished lower surface on receivers with an independently authored rim.
        if (measuredContour && !pack.lowerNeck.rows.empty())
            finalSurface.push_back(pack.parts.front().restPos);
        float best=g,bestError=std::numeric_limits<float>::infinity();
        for (unsigned pass=0;pass<(measuredContour ? 5u : 3u);++pass) {
            const float dl=std::clamp(l+lengthPerGirth*(g-initialGirth),-2.45f,2.45f)-l;
            for (std::size_t i=0;i<fit.size();++i) fit[i]=base[i]+vertices[i].delta[2]*g+vertices[i].delta[1]*dl;
            if (!finalSurface.empty()) {
                for (std::size_t i=0;i<fit.size();++i) finalSurface[0][vertices[i].renderIndex]=fit[i];
                pack.lowerNeck.apply(finalSurface);
                for (std::size_t i=0;i<fit.size();++i) fit[i]=finalSurface[0][vertices[i].renderIndex];
            }
            if (!FindNeckWidthSamples(fit.data(),fit.size(),rim,center.x,center.y,radius,length,samples,triangles)) break;
            const float measured=ReadNeckWidth(fit.data(),samples);
            if (pass==0 && !measuredContour)
                desired=std::clamp(desired,std::min(measured,expected),std::max(measured,expected));
            const float error=desired-measured;
            if (std::abs(error)>=bestError) break;
            bestError=std::abs(error);
            best=g;
            if (bestError<.0025f) break;
            const float next=std::clamp(g+error/approximateSlope,-2.45f,2.45f);
            if (next==g) break;
            g=next;
        }
        return best;
    }
};
}
