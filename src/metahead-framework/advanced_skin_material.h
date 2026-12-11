#pragma once
#include "advanced_skin_chart.h"
#include <bit>
#include <functional>
#include <string>
#include <string_view>
#define BCDEC_STATIC
#define BCDEC_IMPLEMENTATION
#include "../../tools/vendor/bcdec/bcdec.h"
#undef BCDEC_IMPLEMENTATION
#undef BCDEC_STATIC

namespace metahead::advanced {
using Pixel=std::array<std::uint8_t,4>;
using Color=std::array<float,4>;

inline std::string texturePath(std::string_view path) {
    if (path.empty() || path.size()>512) return {};
    std::string s(path);
    for (auto& c:s) {
        if (c=='/') c='\\';
        else if (c>='A' && c<='Z') c+=32;
        if (static_cast<unsigned char>(c)<32 || c==':' || c=='*' || c=='?' || c=='|' || c=='"' || c=='<' || c=='>') return {};
    }
    if (s.starts_with("data\\")) s.erase(0,5);
    if (s.starts_with("textures\\")) s.erase(0,9);
    if (s.empty() || s.front()=='\\' || s.find("..")!=s.npos || s.find("\\\\")!=s.npos || !s.ends_with(".dds")) return {};
    return "textures\\"+s;
}
inline std::string companion(std::string_view spec,std::string_view normal,std::string_view suffix) {
    auto path=texturePath(spec);
    if (path.ends_with("_s.dds")) path.resize(path.size()-6);
    else {
        path=texturePath(normal);
        if (path.empty()) return {};
        if (path.ends_with("_msn.dds")) path.resize(path.size()-8);
        else if (path.ends_with("_n.dds")) path.resize(path.size()-6);
        else path.resize(path.size()-4);
    }
    return path+std::string(suffix);
}
struct CompanionMaps {
    std::string response, wet;
    bool operator==(const CompanionMaps&) const = default;
};
// Environment and multilayer slots have unrelated meanings on equipment. Only
// use these with an already qualified opaque skin material.
inline CompanionMaps skinCompanions(std::string_view spec,std::string_view normal,
                                    const CompanionMaps& declared={}) {
    return {declared.response.empty() ? companion(spec,normal,"_rfaos.dds") : declared.response,
            declared.wet.empty() ? companion(spec,normal,"_wet.dds") : declared.wet};
}
inline std::string siblingHead(std::string_view body,std::string_view suffix) {
    auto name=body.substr(body.find_last_of('\\')+1);
    auto pos=name.find("body");
    if (pos==name.npos || !name.ends_with(suffix)) return {};
    // Only infer a sibling from the receiver's own directory and body stem.
    return std::string(body.substr(0,body.size()-name.size()+pos))+"head"+std::string(suffix);
}
enum class Encoding {rgba,bgra,r8,rg8,bc1,bc2,bc3,bc4,bc5,bc7};
struct Mip {
    unsigned w=0,h=0;
    Encoding format{};
    Bytes bytes;
    unsigned blockSize() const {return format==Encoding::bc1 || format==Encoding::bc4 ? 8u : 16u;}
    unsigned pixelSize() const {
        if (format==Encoding::rgba || format==Encoding::bgra) return 4;
        if (format==Encoding::rg8) return 2;
        return format==Encoding::r8 ? 1 : 0;
    }
    unsigned pitch() const {return pixelSize() ? pixelSize()*w : (w+3)/4*blockSize();}
};
using ReadAt=std::function<bool(std::uint64_t,std::uint8_t*,std::size_t)>;
struct Layout { Mip mip; std::uint64_t offset=0; std::size_t size=0; };
// Read only the first mip at or below the working resolution. Short reads,
// nonlinear data, arrays and volume textures are ineligible for this linear atlas.
inline Layout describeMip(const ReadAt& read,bool material) {
    std::array<std::uint8_t,148> hdr{};
    if (!read(0,hdr.data(),128) || u32(hdr.data())!=0x20534444 ||
        u32(hdr.data()+4)!=124 || u32(hdr.data()+76)!=32 || u32(hdr.data()+24)>1 ||
        (u32(hdr.data()+112)&0x20fe00u)) return {};
    Mip mip;
    mip.h=u32(hdr.data()+12); mip.w=u32(hdr.data()+16);
    if (!mip.w || !mip.h || mip.w>16384 || mip.h>16384 || (material && std::min(mip.w,mip.h)<=32)) return {};
    unsigned count=std::max(1u,u32(hdr.data()+28));
    if (count>static_cast<unsigned>(std::bit_width(std::max(mip.w,mip.h)))) return {};
    std::uint64_t offset=128;
    switch (u32(hdr.data()+84)) {
    case 0x30315844: {
        if (!read(128,hdr.data()+128,20) || u32(hdr.data()+132)!=3 || (u32(hdr.data()+136)&4) || u32(hdr.data()+140)!=1) return {};
        switch(u32(hdr.data()+128)) {
        case 28:mip.format=Encoding::rgba;break; case 87:mip.format=Encoding::bgra;break;
        case 61:mip.format=Encoding::r8;break; case 49:mip.format=Encoding::rg8;break;
        case 71:mip.format=Encoding::bc1;break; case 74:mip.format=Encoding::bc2;break;
        case 80:mip.format=Encoding::bc4;break; case 83:mip.format=Encoding::bc5;break;
        case 77:mip.format=Encoding::bc3;break; case 98:mip.format=Encoding::bc7;break;
        default:return {};
        }
        offset=148;
        break;
    }
    case 0x31545844:mip.format=Encoding::bc1;break;
    case 0x33545844:mip.format=Encoding::bc2;break;
    case 0x35545844:mip.format=Encoding::bc3;break;
    case 0x31495441:case 0x55344342:mip.format=Encoding::bc4;break;
    case 0x32495441:case 0x55354342:mip.format=Encoding::bc5;break;
    case 0:
        if ((u32(hdr.data()+80)&0x20000) && u32(hdr.data()+88)==8 && u32(hdr.data()+92)==255) {
            mip.format=Encoding::r8; break;
        }
        if (u32(hdr.data()+88)!=32 || u32(hdr.data()+104)!=0xff000000 || u32(hdr.data()+96)!=0xff00) return {};
        if (u32(hdr.data()+92)==255 && u32(hdr.data()+100)==0xff0000) mip.format=Encoding::rgba;
        else if (u32(hdr.data()+92)==0xff0000 && u32(hdr.data()+100)==255) mip.format=Encoding::bgra;
        else return {};
        break;
    default:return {};
    }
    for (;;) {
        const auto size=std::size_t(mip.pitch())*(mip.pixelSize() ? mip.h : (mip.h+3)/4);
        if (count==1 || std::max(mip.w,mip.h)<=side*2) {
            return {std::move(mip),offset,size};
        }
        offset+=size; --count; mip.w=std::max(1u,mip.w/2); mip.h=std::max(1u,mip.h/2);
    }
}

inline Pixel pixelAt(const Mip& source,const std::uint8_t* row,unsigned x,unsigned y,
                     unsigned& previousBlock,std::array<Pixel,16>& block) {
    if (const auto stride=source.pixelSize()) {
        const auto* p=row+x*stride;
        if (stride==1) return {p[0],0,0,255};
        if (stride==2) return {p[0],p[1],0,255};
        return source.format==Encoding::bgra ? Pixel{p[2],p[1],p[0],p[3]} : Pixel{p[0],p[1],p[2],p[3]};
    }
    if (const unsigned column=x/4;column!=previousBlock) {
        const auto* data=row+column*source.blockSize();
        if (source.format==Encoding::bc4 || source.format==Encoding::bc5) {
            std::array<std::uint8_t,32> channels{};
            if (source.format==Encoding::bc4) bcdec_bc4(data,channels.data(),4);
            else bcdec_bc5(data,channels.data(),8);
            for (size_t i=0;i<16;++i)
                block[i]=source.format==Encoding::bc4 ? Pixel{channels[i],0,0,255} : Pixel{channels[2*i],channels[2*i+1],0,255};
        } else {
            switch(source.format) {
            case Encoding::bc1:bcdec_bc1(data,block.data(),16);break;
            case Encoding::bc2:bcdec_bc2(data,block.data(),16);break;
            case Encoding::bc3:bcdec_bc3(data,block.data(),16);break;
            default:bcdec_bc7(data,block.data(),16);break;
            }
        }
        previousBlock=column;
    }
    return block[(y%4)*4+x%4];
}

// VFS resources stay on their owning thread. Bound a single transfer step even for
// mipless 8K/16K files and keep at most a 512x512 image plus one source row per map.
struct MipTransfer {
    Layout layout;
    ReadAt read;
    Mip result;
    Bytes row;
    std::size_t position=0;
    unsigned previousRow=UINT32_MAX;

    MipTransfer()=default;
    MipTransfer(ReadAt source,bool material) {
        if (!source) return;
        layout=describeMip(source,material);
        if (!layout.size) return;
        read=std::move(source);
        const auto& m=layout.mip;
        if (std::max(m.w,m.h)<=side*2) {
            result={m.w,m.h,m.format,Bytes(layout.size)};
        } else {
            result.w=std::min(side*2,m.w); result.h=std::min(side*2,m.h);
            result.format=Encoding::rgba; result.bytes.resize(4ull*result.w*result.h);
            row.resize(m.pitch());
        }
    }
    std::size_t step(std::size_t budget) {
        if (!read) return 0;
        std::size_t used=0;
        bool ok=true;
        if (row.empty()) {
            used=std::min(budget,layout.size-position);
            ok=read(layout.offset+position,result.bytes.data()+position,used);
            position+=used;
            if (position==layout.size) read={};
        } else {
            if (budget<row.size()) return 0;
            const auto& m=layout.mip;
            const auto y=static_cast<unsigned>(position);
            const unsigned sy=(2*y+1)*m.h/(2*result.h),index=m.pixelSize() ? sy : sy/4;
            if (index!=previousRow) {
                used=row.size();
                ok=read(layout.offset+std::uint64_t(index)*row.size(),row.data(),used);
                previousRow=index;
            }
            if (ok) {
                alignas(8) std::array<Pixel,16> block{};
                unsigned last=UINT32_MAX;
                for (unsigned x=0;x<result.w;++x) {
                    auto p=pixelAt(m,row.data(),(2*x+1)*m.w/(2*result.w),sy,last,block);
                    std::memcpy(result.bytes.data()+4ull*(y*result.w+x),p.data(),4);
                }
            }
            if (++position==result.h) read={};
        }
        if (!ok) {read={};result={};}
        return used;
    }
};

struct Image {
    unsigned w,h;
    std::vector<Pixel> pixels;
    explicit Image(const Mip& mip):w(std::min(side*2,mip.w)),h(std::min(side*2,mip.h)),pixels(size_t(w)*h) {
        alignas(8) std::array<Pixel,16> block{};
        for (unsigned y=0;y<h;++y) {
            const auto sy=(2*y+1)*mip.h/(2*h);
            const auto* row=mip.bytes.data()+std::size_t(mip.pixelSize()?sy:sy/4)*mip.pitch();
            unsigned last=UINT32_MAX;
            for (unsigned x=0;x<w;++x)
                pixels[size_t(y)*w+x]=pixelAt(mip,row,(2*x+1)*mip.w/(2*w),sy,last,block);
        }
    }
    Color sample(float u,float v,bool wrap=false) const {
        const float x=(wrap ? u-std::floor(u) : std::clamp(u,0.f,1.f))*w-.5f;
        const float y=(wrap ? v-std::floor(v) : std::clamp(v,0.f,1.f))*h-.5f;
        const int ix=int(std::floor(x)),iy=int(std::floor(y));
        auto coord=[wrap](int i,unsigned n){return wrap ? (i+int(n))%int(n) : std::clamp(i,0,int(n)-1);};
        Color result{};
        for (int dy=0;dy<=1;++dy) for (int dx=0;dx<=1;++dx) {
            float weight=(dx ? x-ix : 1-(x-ix))*(dy ? y-iy : 1-(y-iy));
            auto& p=pixels[coord(iy+dy,h)*w+coord(ix+dx,w)];
            for (int c=0;c<4;++c) result[c]+=weight*p[c];
        }
        return result;
    }
};
inline float smooth(float t) { t=std::clamp(t,0.f,1.f); return t*t*(3-2*t); }
inline Pixel toPixel(Color v) {
    Pixel p{};
    for (int c=0;c<4;++c) p[c]=static_cast<std::uint8_t>(std::clamp(std::lround(v[c]),0l,255l));
    return p;
}
inline void normalizeWetNormal(Color& p) {
    const float x=p[0]-127.5f,y=p[1]-127.5f,z=p[2]-127.5f;
    const float length=std::sqrt(x*x+y*y+z*z);
    if (length>1e-4f) {
        p[0]=127.5f+127.5f*x/length;
        p[1]=127.5f+127.5f*y/length;
        p[2]=127.5f+127.5f*z/length;
    } else {p[0]=p[1]=127.5f;p[2]=255.f;}
}

inline Bytes linearDds(std::vector<Pixel> pixels,unsigned dim,bool vectorWet=false) {
    Bytes bytes(148);
    auto word=[&](size_t off,unsigned v){std::memcpy(bytes.data()+off,&v,4);};
    word(0,0x20534444); word(4,124); word(8,0x2100f); word(12,dim); word(16,dim);
    word(20,4*dim); word(28,std::bit_width(dim)); word(76,32); word(80,4); word(84,0x30315844);
    word(108,0x401008); word(128,28); word(132,3); word(140,1); word(144,4); // Independent channels.
    for (;;) {
        const auto* first=reinterpret_cast<const std::uint8_t*>(pixels.data());
        bytes.insert(bytes.end(),first,first+4ull*dim*dim);
        if (dim==1) break;
        for (unsigned y=0;y<dim/2;++y) for (unsigned x=0;x<dim/2;++x) {
            const auto i=2*y*dim+2*x;
            Pixel p{};
            for (int c=0;c<4;++c) p[c]=(pixels[i][c]+pixels[i+1][c]+pixels[i+dim][c]+pixels[i+dim+1][c]+2)/4;
            if (vectorWet) {
                Color sample{float(p[0]),float(p[1]),float(p[2]),float(p[3])};
                normalizeWetNormal(sample);
                p=toPixel(sample);
            }
            pixels[y*(dim/2)+x]=p;
        }
        dim/=2;
    }
    return bytes;
}
// Pull a tangent-space wet normal through the local UV frame. Tangent lengths are
// discarded, so chart stretching cannot amplify highlights. Unmapped charts retain coverage.
inline void orientWetNormal(Color& sample,UV du,UV dv) {
    const float det=du[0]*dv[1]-du[1]*dv[0],length=std::hypot(du[0],du[1]);
    if (length<1e-7f || std::abs(det)<1e-12f || length>.25f || std::hypot(dv[0],dv[1])>.25f) {
        sample[0]=sample[1]=127.5f;sample[2]=255.f;
        return;
    }
    const float x=sample[0]-127.5f,y=sample[1]-127.5f;
    sample[0]=127.5f+(du[0]*x+du[1]*y)/length;
    sample[1]=127.5f+std::copysign(1.f,det)*(-du[1]*x+du[0]*y)/length;
    normalizeWetNormal(sample);
}
inline UV uvDifference(UV a,UV b) {
    return {std::remainder(a[0]-b[0],1.f),std::remainder(a[1]-b[1],1.f)};
}
inline Bytes project(const Chart& chart,const std::array<UV,stations>& rim,const Image& body,const Image* head,
                     const std::array<UV,stations>* wetAdjacent=nullptr) {
    std::array<Color,stations> ring;
    std::array<Color,64> broad{};
    Color center{};
    for (unsigned i=0;i<stations;++i) {
        ring[i]=body.sample(rim[i][0],rim[i][1],true);
        if (wetAdjacent) orientWetNormal(ring[i],uvDifference(rim[(i+1)%stations],rim[(i+stations-1)%stations]),
            uvDifference((*wetAdjacent)[i],rim[i]));
        for (int c=0;c<4;++c) {
            broad[((i+16)/32)%64][c]+=ring[i][c]/32;
            center[c]+=ring[i][c]/stations;
        }
    }
    std::vector<Pixel> pixels(side*side);
    for (size_t i=0;i<pixels.size();++i) {
        auto& pt=chart.points[i];
        auto col=pt.column;
        const float h=pt.height/65535.f, faceWeight=smooth(h),fieldWeight=smooth(h/.12f);
        Color face=head && pt.confidence ? head->sample(pt.u/65535.f,pt.v/65535.f) : center;
        if (wetAdjacent && head && pt.confidence) {
            const unsigned x=static_cast<unsigned>(i%side),y=static_cast<unsigned>(i/side);
            const auto delta=[&](unsigned a,unsigned b)->UV {
                const auto& first=chart.points[a]; const auto& last=chart.points[b];
                if (!first.confidence || !last.confidence || first.height!=65535 || last.height!=65535) return {};
                return {float(int(last.u)-int(first.u))/65535.f,float(int(last.v)-int(first.v))/65535.f};
            };
            orientWetNormal(face,delta(y*side+(x ? x-1 : x),y*side+std::min(side-1,x+1)),
                delta((y ? y-1 : y)*side+x,std::min(side-1,y+1)*side+x));
        }
        Color out{};
        for (unsigned c=0;c<4;++c) {
            float field=std::lerp(broad[col/32][c],broad[(col/32+1)%64][c],(col%32)/32.f);
            float neck=std::lerp(ring[col][c],field,fieldWeight);
            out[c]=std::lerp(neck,std::lerp(center[c],face[c],pt.confidence/65535.f),faceWeight);
        }
        if (wetAdjacent) normalizeWetNormal(out);
        pixels[i]=toPixel(out);
    }
    return linearDds(std::move(pixels),side,wetAdjacent!=nullptr);
}
}
