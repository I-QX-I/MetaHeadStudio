#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <vector>

namespace metahead::advanced {
using Bytes = std::vector<std::uint8_t>;
using UV = std::array<float,2>;
inline constexpr unsigned side = 256;
inline constexpr unsigned stations = 2048;

inline std::uint32_t u32(const std::uint8_t* p) noexcept {
    std::uint32_t v;
    std::memcpy(&v,p,sizeof(v));
    return v;
}
inline std::uint64_t hashBytes(std::span<const std::uint8_t> bytes,std::uint64_t hash=14695981039346656037ull) noexcept {
    for (auto v:bytes) hash=(hash^v)*1099511628211ull;
    return hash;
}
#include "legacy_skin_coverage.inl"
#include "registered_nasal_uv.inl"

// The atlas may carry author-specific coverage or use a completely independent UV layout.
// Match just the source coordinates that would be replaced. All texels outside the measured
// surface and both confidence channels retain what the installed pack supplied.
inline bool applyRegisteredNasalUV(Bytes& map) {
    constexpr unsigned width = 512;
    if (map.size()!=148+8*width*width || std::memcmp(map.data(),"DDS ",4) ||
        std::memcmp(map.data()+84,"DX10",4) || u32(map.data()+128)!=11 ||
        u32(map.data()+12)!=width || u32(map.data()+16)!=width) return false;
    auto row = [&](unsigned y){ return map.data()+148+8*((nasalY+y)*width+nasalX); };
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned y=0;y<nasalHeight;++y) {
        const auto* p=row(y);
        for (unsigned x=0;x<nasalWidth;++x,p+=8) hash=hashBytes({p,4},hash);
    }
    if (hash!=nasalSourceHash) return false;
    for (unsigned y=0;y<nasalHeight;++y) {
        auto* p=row(y);
        for (unsigned x=0;x<nasalWidth;++x,p+=8) std::memcpy(p,&nasalCoordinates[y][2*x],4);
    }
    return true;
}

enum class ProjectionCoverage { unspecified, authored, compatible };

inline ProjectionCoverage coverageMode(const Bytes& map, unsigned neckStart) {
    if (map.size()<148 || std::memcmp(map.data(),"DDS ",4) || u32(map.data()+128)!=11)
        return ProjectionCoverage::unspecified;
    if (std::memcmp(map.data()+32,"SKW1",4)==0) return ProjectionCoverage::authored;
    if ((neckStart==1746 || neckStart==1556) && map.size()==148+512*512*8 &&
        hashBytes(map)==legacyProjectionHash) return ProjectionCoverage::compatible;
    return ProjectionCoverage::unspecified;
}

inline std::uint16_t compatibleCoverage(unsigned x,unsigned y,unsigned neckStart) {
    const auto& field=neckStart==1556 ? legacyV2 : legacyV1;
    const auto sx=std::clamp((float(x)+.5f)/8.f-.5f,0.f,63.f);
    const auto sy=std::clamp((float(y)+.5f)/8.f-.5f,0.f,63.f);
    const auto ix=static_cast<int>(sx),iy=static_cast<int>(sy);
    const auto jx=std::min(ix+1,63),jy=std::min(iy+1,63);
    const auto a=std::lerp(float(field[iy][ix]),float(field[iy][jx]),sx-ix);
    const auto b=std::lerp(float(field[jy][ix]),float(field[jy][jx]),sx-ix);
    return static_cast<std::uint16_t>(std::lround(257.f*std::lerp(a,b,sy-iy)));
}

struct ChartPoint {
    std::uint16_t u,v,confidence,column;
    std::uint16_t height;  // 0 at the rim, 65535 on the face
};
struct Chart {
    std::array<UV,stations> rim, adjacent;
    std::array<ChartPoint,side*side> points;
    std::uint64_t signature;
};

// Reduce the already-loaded pack atlas once. Only plain immutable data crosses to the baker.
inline std::shared_ptr<const Chart> makeChart(const Bytes& lut,Bytes lookup) {
    if (lut.size()<64 || std::memcmp(lut.data(),"AGYQLUT1",8)!=0 || u32(lut.data()+8)!=stations ||
        lookup.size()<148 || std::memcmp(lookup.data(),"DDS ",4)!=0 ||
        std::memcmp(lookup.data()+84,"DX10",4)!=0 || u32(lookup.data()+128)!=11) return {};
    const auto start=u32(lut.data()+12), rows=u32(lut.data()+16), roi=u32(lut.data()+20);
    const auto h=u32(lookup.data()+12), w=u32(lookup.data()+16);
    if (rows<2 || rows>=stations || start!=stations-rows || !w || !h || h>4096 || w>4096 ||
        lookup.size()<148ull+8ull*w*h || lut.size()!=64+8ull*(3ull*stations+roi)+16ull*stations*rows+4ull*stations*stations) return {};
    const auto coverage=coverageMode(lookup,start);
    applyRegisteredNasalUV(lookup);
    auto result=std::make_shared<Chart>();
    const auto* cuts=lut.data()+64;
    std::memcpy(result->rim.data(),cuts+16*stations,sizeof(result->rim));
    std::memcpy(result->adjacent.data(),cuts+8*stations,sizeof(result->adjacent));
    const auto* codes=lut.data()+lut.size()-4ull*stations*stations;
    auto code=[&](unsigned x,unsigned y){return u32(codes+4ull*(y*stations+x));};
    for (const auto* row:{&result->rim,&result->adjacent}) for (const auto& uv:*row)
        if (!std::isfinite(uv[0]) || !std::isfinite(uv[1]) || std::abs(uv[0])>1024 || std::abs(uv[1])>1024) return {};
    for (unsigned y=0;y<side;++y) for (unsigned x=0;x<side;++x) {
        const int xx=(2*x+1)*stations/(2*side), yy=(2*y+1)*stations/(2*side);
        auto c=code(xx,yy);
        auto kind=(c>>22)&3u;
        const int dx=int(c&2047)-xx, dy=int((c>>11)&2047)-yy;
        if (yy<int(start) && ((kind==3 && (yy+1)*(yy+1)<dx*dx+dy*dy) || (kind==0 && yy<4))) {
            const auto bottom=code(xx,stations-1);
            if (((bottom>>22)&3)==2) { c=bottom; kind=2; }
        }
        const unsigned sx=c&2047, sy=(c>>11)&2047;
        const bool neck=sy>=start;
        UV uv{(sx+.5f)/stations,(sy+.5f)/stations};
        if (neck) std::memcpy(uv.data(),cuts+sx*8,8);
        if (!std::isfinite(uv[0]) || !std::isfinite(uv[1])) return {};
        const auto mx=std::min(w-1,static_cast<unsigned>(std::clamp(uv[0],0.f,1.f)*w));
        const auto my=std::min(h-1,static_cast<unsigned>(std::clamp(uv[1],0.f,1.f)*h));
        auto& pt=result->points[y*side+x];
        const auto* sample=lookup.data()+148+8ull*(my*w+mx);
        std::memcpy(&pt,sample,6);
        std::uint16_t weight=65535;
        if (coverage==ProjectionCoverage::authored) std::memcpy(&weight,sample+6,2);
        else if (coverage==ProjectionCoverage::compatible) weight=compatibleCoverage(mx,my,start);
        pt.confidence=static_cast<std::uint16_t>((std::uint32_t(pt.confidence)*weight+32767u)/65535u);
        if (!kind) pt.confidence=0;
        pt.column=static_cast<std::uint16_t>(sx);
        pt.height=neck ? static_cast<std::uint16_t>((stations-1-sy)*65535u/(rows-1)) : 65535u;
        if (neck && (y==0 || y==side-1)) pt.height=0;
    }
    static_assert(sizeof(ChartPoint)==10 && sizeof(UV)==8);
    result->signature=hashBytes({reinterpret_cast<const std::uint8_t*>(result->points.data()),sizeof(result->points)});
    result->signature=hashBytes({reinterpret_cast<const std::uint8_t*>(result->rim.data()),sizeof(result->rim)},result->signature);
    result->signature=hashBytes({reinterpret_cast<const std::uint8_t*>(result->adjacent.data()),sizeof(result->adjacent)},result->signature);
    return result;
}
}
