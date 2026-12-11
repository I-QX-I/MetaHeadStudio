#pragma once
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <vector>

// Orthographic light-space reference rasterizer for released NIF triangles.
// Input vertices already use the same fitted pose as the draw-stream replay.
inline int rasterHairDepth(const std::filesystem::path& input,const std::filesystem::path& output) {
    std::ifstream in(input,std::ios::binary);
    auto take=[&](auto* dst,std::size_t count) {
        in.read(reinterpret_cast<char*>(dst),count*sizeof(*dst));
        if (!in) throw std::runtime_error("incomplete shadow fixture");
    };
    std::uint32_t header[2]; take(header,2);
    const auto side=header[0], meshes=header[1];
    if (side<8 || side>2048 || meshes>256) return 2;
    std::vector<float> z(std::size_t(side)*side,-std::numeric_limits<float>::infinity());
    struct Vertex {float x,y,z,u,v,alpha;};
    for (unsigned m=0;m<meshes;++m) {
        std::uint32_t h[6];take(h,6);
        const auto [nv,nt,width,height,test,threshold]=std::to_array(h);
        if (nv>2000000 || nt>4000000 || !width || !height || width>8192 || height>8192 || test>8) return 2;
        std::vector<Vertex> vertices(nv);take(vertices.data(),nv);
        std::vector<std::array<std::uint32_t,3>> triangles(nt);take(triangles.data(),nt);
        std::vector<std::uint8_t> alpha(std::size_t(width)*height);take(alpha.data(),alpha.size());
        for (const auto& tri:triangles) {
            if (std::max({tri[0],tri[1],tri[2]})>=nv) return 2;
            const auto a=vertices[tri[0]],b=vertices[tri[1]],c=vertices[tri[2]];
            const float bx=b.x-a.x, by=b.y-a.y, cx=c.x-a.x, cy=c.y-a.y, det=bx*cy-by*cx;
            if (!std::isfinite(det) || std::abs(det)<1.e-7f) continue;
            const int x0=std::max(0,int(std::ceil(std::min({a.x,b.x,c.x}))));
            const int x1=std::min(int(side)-1,int(std::floor(std::max({a.x,b.x,c.x}))));
            const int y0=std::max(0,int(std::ceil(std::min({a.y,b.y,c.y}))));
            const int y1=std::min(int(side)-1,int(std::floor(std::max({a.y,b.y,c.y}))));
            for (int y=y0;y<=y1;++y) for (int x=x0;x<=x1;++x) {
                const float u=((x-a.x)*cy-(y-a.y)*cx)/det,v=(bx*(y-a.y)-by*(x-a.x))/det,w=1.f-u-v;
                if (std::min({u,v,w})<0.f) continue;
                if (test!=0) {
                    const float tu=w*a.u+u*b.u+v*c.u,tv=w*a.v+u*b.v+v*c.v;
                    const auto ix=std::min(width-1,unsigned((tu-std::floor(tu))*width));
                    const auto iy=std::min(height-1,unsigned((tv-std::floor(tv))*height));
                    const auto opacity=static_cast<unsigned>(std::lround(alpha[iy*width+ix]*std::clamp(w*a.alpha+u*b.alpha+v*c.alpha,0.f,1.f)));
                    const std::array<bool,9> pass{true,opacity<threshold,opacity==threshold,opacity<=threshold,
                        opacity>threshold,opacity!=threshold,opacity>=threshold,false,opacity>=128};
                    if (!pass[test]) continue;
                }
                auto& cell=z[y*side+x];cell=std::max(cell,w*a.z+u*b.z+v*c.z);
            }
        }
    }
    std::ofstream out(output,std::ios::binary);
    out.write(reinterpret_cast<const char*>(z.data()),z.size()*sizeof(float));
    return out ? 0 : 2;
}
