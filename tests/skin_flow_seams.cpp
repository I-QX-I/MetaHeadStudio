// Standalone fixture for the unmodified SkinFlow SeamMap.cpp at the attachment's source revision.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <vector>
#include "SeamMap.cpp"

using namespace skinflow::SeamMap;
using P=std::array<float,3>;
struct Vertex { P position, normal; float u,v; };
template <class T> T get(std::ifstream& f) {
    T t{}; if(!f.read(reinterpret_cast<char*>(&t),sizeof t)) throw std::runtime_error("Incomplete fixture"); return t;
}
unsigned oct(P n) {
    float sum=std::abs(n[0])+std::abs(n[1])+std::abs(n[2]);
    if (sum<1.e-6f) return 0;
    for (auto& f:n) f/=sum;
    if (n[2]<0) {
        const float x=n[0],y=n[1];
        n[0]=(1-std::abs(y))*(x>=0 ? 1 : -1);
        n[1]=(1-std::abs(x))*(y>=0 ? 1 : -1);
    }
    auto q=[](float f){return static_cast<unsigned>(std::round(std::clamp(f*.5f+.5f,0.f,1.f)*32767));};
    return 0x80000000u|(q(n[0])<<15)|q(n[1]);
}
Part capture(const char* file,unsigned dim) {
    std::ifstream src(file,std::ios::binary);
    unsigned nv=get<unsigned>(src), nt=get<unsigned>(src);
    if(!nv || nv>100000 || nt>250000) throw std::runtime_error("Invalid mesh counts");
    std::vector<Vertex> vertices(nv);src.read(reinterpret_cast<char*>(vertices.data()),nv*sizeof(Vertex));
    Part part{dim,0,std::vector<std::array<unsigned,4>>(dim*dim)};
    std::vector<float> scales(dim*dim);
    for(unsigned t=0;t<nt;++t) {
        auto tri=get<std::array<unsigned,3>>(src);
        auto &a=vertices.at(tri[0]),&b=vertices.at(tri[1]),&c=vertices.at(tri[2]);
        float ux=b.u-a.u,uy=b.v-a.v,vx=c.u-a.u,vy=c.v-a.v,det=ux*vy-uy*vx;
        if(std::abs(det)<1.e-12f) continue;
        P ab{},ac{},cross{};
        for(int i=0;i<3;i++){ab[i]=b.position[i]-a.position[i];ac[i]=c.position[i]-a.position[i];}
        for(int i=0;i<3;i++) cross[i]=ab[(i+1)%3]*ac[(i+2)%3]-ab[(i+2)%3]*ac[(i+1)%3];
        const float scale=std::sqrt(std::hypot(cross[0],cross[1],cross[2])/std::abs(det));
        int loX=std::max(0,int(std::floor(dim*std::min({a.u,b.u,c.u}))));
        int hiX=std::min(int(dim)-1,int(std::ceil(dim*std::max({a.u,b.u,c.u}))));
        int loY=std::max(0,int(std::floor(dim*std::min({a.v,b.v,c.v}))));
        int hiY=std::min(int(dim)-1,int(std::ceil(dim*std::max({a.v,b.v,c.v}))));
        for(int y=loY;y<=hiY;y++)for(int x=loX;x<=hiX;x++) {
            const float dx=(x+.5f)/dim-a.u, dy=(y+.5f)/dim-a.v;
            float w1=(dx*vy-dy*vx)/det,w2=(ux*dy-uy*dx)/det,w0=1-w1-w2;
            if(std::min({w0,w1,w2})<0)continue;
            P n{}; auto& p=part.texels[y*dim+x];
            for(int i=0;i<3;i++) {
                p[i]=std::bit_cast<unsigned>(a.position[i]*w0+b.position[i]*w1+c.position[i]*w2);
                n[i]=a.normal[i]*w0+b.normal[i]*w1+c.normal[i]*w2;
            }
            p[3]=oct(n);scales[y*dim+x]=scale;
        }
    }
    double sum=0;unsigned count=0;
    for(size_t i=0;i<scales.size();i++) if(part.texels[i][3]) {sum+=scales[i];count++;}
    if(!count) throw std::runtime_error("Empty UV coverage");
    part.texelWorld=float(sum/(dim*double(count)));
    return part;
}
int main(int argc,char** argv) {
    if(argc!=3)return 1;
    auto h=capture(argv[1],256),b=capture(argv[2],512);
    auto seams=Build({h,b});
    const auto a=seams[0].stats.sendsToOtherParts,c=seams[1].stats.sendsToOtherParts;
    for(auto& p:b.texels) if(p[3])p[0]=std::bit_cast<unsigned>(std::bit_cast<float>(p[0])+1000.f);
    auto far=Build({h,b}),closed=Build({h});
    auto separated=far[0].stats.sendsToOtherParts+far[1].stats.sendsToOtherParts;
    std::cout<<a<<" "<<c<<" "<<separated<<" "<<closed[0].stats.sendsToOtherParts<<"\n";
    return separated || closed[0].stats.sendsToOtherParts || !a || !c;
}
