// Included inside agy_m3 after Vec3. Layout comes from public registered topology,
// while the hinge and falloff always come from this head's own neutral surface.
struct EarRange { std::uint16_t first, last; };
struct EarTopology {
    std::size_t vertices, triangles;
    std::uint64_t connectivity;
    std::span<const EarRange> roots, fixed, free;
};
#include "ear_topologies.inl"

inline constexpr float kEarOpenLimit = -8.f;
inline constexpr float kEarCloseLimit = 5.f;

class EarAperture {
    struct Hinge {
        std::array<std::uint16_t, 4> anchor{}; // median pair for X, then for Y
        Vec3 centre(const std::vector<Vec3>& p) const {
            return {(p[anchor[0]].x+p[anchor[1]].x)*.5f, (p[anchor[2]].y+p[anchor[3]].y)*.5f, 0.f};
        }
    };
    struct Vertex {
        std::uint16_t id;
        float signedWeight;
    };
    struct ScalpVertex { std::uint16_t id, face; };
    std::array<Hinge,2> hinges{};
    std::vector<Vertex> freeVertices;
    std::vector<ScalpVertex> scalpVertices;

    static std::uint64_t fingerprint(std::span<const std::uint16_t> tris) {
        std::vector<std::uint64_t> keys;
        keys.reserve(tris.size()/3);
        for (std::size_t i=0; i<tris.size(); i+=3) {
            std::array<std::uint16_t,3> abc{tris[i],tris[i+1],tris[i+2]};
            std::sort(abc.begin(),abc.end());
            keys.push_back((std::uint64_t{abc[0]}<<32)|(std::uint64_t{abc[1]}<<16)|abc[2]);
        }
        std::sort(keys.begin(),keys.end());
        std::uint64_t hash=14695981039346656037ULL;
        for (auto k: keys) hash=(hash^k)*1099511628211ULL;
        return hash;
    }
    static std::vector<std::uint16_t> sideVertices(std::span<const EarRange> ranges,
                                                   const std::vector<Vec3>& p,float side) {
        std::vector<std::uint16_t> ids;
        for (auto range:ranges) {
            for (std::size_t i=range.first; i<=range.last; ++i)
                if (p[i].x*side>0.f) ids.push_back(static_cast<std::uint16_t>(i));
        }
        return ids;
    }
public:
    bool available() const noexcept { return !freeVertices.empty(); }

    void build(const std::vector<Vec3>& p,const std::vector<std::uint16_t>& tris,
               const std::vector<std::uint16_t>& scalpMap) {
        freeVertices.clear();
        scalpVertices.clear();
        const auto topo=std::find_if(std::begin(kEarTopologies),std::end(kEarTopologies),[&](const auto& t){
            return t.vertices==p.size() && t.triangles*3==tris.size();
        });
        if (topo==std::end(kEarTopologies) || fingerprint(tris)!=topo->connectivity) return;
        std::vector<bool> mobile(p.size(),false);
        for (std::size_t s=0; s<2; ++s) {
            const float side=s ? 1.f : -1.f;
            auto edge=sideVertices(topo->roots,p,side);
            const auto fixed=sideVertices(topo->fixed,p,side);
            const auto free=sideVertices(topo->free,p,side);
            if (edge.size()<3 || fixed.empty() || free.empty()) continue;
            const auto [low,high]=std::minmax_element(edge.begin(),edge.end(),[&](auto a,auto b){return p[a].z<p[b].z;});
            const float reach=.30f*(p[*high].z-p[*low].z);
            if (!(reach>.0001f)) continue;
            std::sort(edge.begin(),edge.end(),[&](auto a,auto b){return p[a].y<p[b].y;});
            const float rank=.65f*static_cast<float>(edge.size()-1);
            const auto i=static_cast<std::size_t>(rank);
            const float front=std::lerp(p[edge[i]].y,p[edge[i+1]].y,rank-static_cast<float>(i));
            std::erase_if(edge,[&](auto v){return p[v].y<front;});
            if (edge.empty()) continue;
            const auto mid=edge.size()/2, prior=(edge.size()-1)/2;
            auto& hinge=hinges[s].anchor;
            hinge[2]=edge[prior]; hinge[3]=edge[mid];
            std::sort(edge.begin(),edge.end(),[&](auto a,auto b){return p[a].x<p[b].x;});
            hinge[0]=edge[prior]; hinge[1]=edge[mid];
            for (auto v:free) {
                float d2=reach*reach;
                for (auto pin:fixed) {
                    const auto d=p[v]-p[pin];
                    d2=std::min(d2,Dot(d,d));
                }
                const float t=std::clamp(std::sqrt(d2)/reach,0.f,1.f);
                const float weight=t*t*t*(10.f+t*(6.f*t-15.f));
                if (weight>0.f) { freeVertices.push_back({v,side*weight}); mobile[v]=true; }
            }
        }
        for (std::size_t i=0; i<scalpMap.size(); ++i) {
            const auto face=scalpMap[i];
            if (face<mobile.size() && mobile[face] && i<=65535)
                scalpVertices.push_back({static_cast<std::uint16_t>(i),face});
        }
    }

    void apply(float degrees,std::vector<std::vector<Vec3>>& parts) const {
        if (!available() || parts.empty() || !std::isfinite(degrees) || degrees==0.f) return;
        const float radians=-std::clamp(degrees,kEarOpenLimit,kEarCloseLimit)*std::numbers::pi_v<float>/180.f;
        auto& face=parts.front();
        const std::array pivot{hinges[0].centre(face),hinges[1].centre(face)};
        // The scalp has its own sculpt channels. Transfer only this edit's delta.
        if (parts.size()>8)
            for (auto [id,v]:scalpVertices) if (id<parts[8].size()) parts[8][id]=parts[8][id]-face[v];
        for (auto [id,weight]:freeVertices) {
            const auto c=pivot[weight>0.f];
            const float x=face[id].x-c.x, y=face[id].y-c.y;
            const float cs=std::cos(radians*weight), sn=std::sin(radians*weight);
            face[id].x=c.x+cs*x-sn*y;
            face[id].y=c.y+sn*x+cs*y;
        }
        if (parts.size()>8)
            for (auto [id,v]:scalpVertices) if (id<parts[8].size()) parts[8][id]+=face[v];
    }
};
