#pragma once
#include <algorithm>
#include <array>
#include <cmath>

namespace metahead_fw {

struct HairChartPoint {float x,y,r;};

// The outermost triangle wins where one chart folds over itself, e.g. an ear.
template<int Width,int Height,bool Periodic=false>
class HairSurfaceGrid {
    std::array<float,Width*Height> values_{};
    static int column(int x) noexcept {
        if constexpr (Periodic) return (x%Width+Width)%Width;
        return x;
    }
public:
    void add(HairChartPoint a,HairChartPoint b,HairChartPoint c) noexcept {
        if constexpr (Periodic) {
            b.x=a.x+std::remainder(b.x-a.x,float(Width)); c.x=a.x+std::remainder(c.x-a.x,float(Width));
        }
        const float bx=b.x-a.x, by=b.y-a.y, cx=c.x-a.x, cy=c.y-a.y, det=bx*cy-by*cx;
        if (std::abs(det)<1.e-7f) return;
        int x0=int(std::ceil(std::min({a.x,b.x,c.x}))), x1=int(std::floor(std::max({a.x,b.x,c.x})));
        if constexpr (!Periodic) {x0=std::max(0,x0);x1=std::min(Width-1,x1);}
        const int y0=std::max(0,int(std::ceil(std::min({a.y,b.y,c.y}))));
        const int y1=std::min(Height-1,int(std::floor(std::max({a.y,b.y,c.y}))));
        for (int y=y0;y<=y1;++y) for (int x=x0;x<=x1;++x) {
            const float u=((x-a.x)*cy-(y-a.y)*cx)/det,v=(bx*(y-a.y)-by*(x-a.x))/det;
            if (u<-.0001f || v<-.0001f || u+v>1.0001f) continue;
            auto& cell=values_[y*Width+column(x)];
            cell=std::max(cell,a.r+(b.r-a.r)*u+(c.r-a.r)*v);
        }
    }
    float at(int x,int y) const noexcept { return values_[y*Width+x]; }
    float sample(float u,float v) const noexcept {
        if (!(v>=0 && v<Height-1)) return 0;
        if constexpr (!Periodic) {if (!(u>=0 && u<Width-1)) return 0;}
        const int x=int(std::floor(u)),y=int(v);
        const float a=values_[y*Width+column(x)], b=values_[y*Width+column(x+1)];
        const float c=values_[(y+1)*Width+column(x)], d=values_[(y+1)*Width+column(x+1)];
        if (std::min({a,b,c,d})<=0.f) return 0;
        return std::lerp(std::lerp(a,b,u-x),std::lerp(c,d,u-x),v-y);
    }
    HairSurfaceGrid outerCellBounds() const {
        HairSurfaceGrid result;
        for (int y=1;y<Height-1;++y) for (int x=1;x<Width-1;++x) {
            if (values_[y*Width+x]<=0.f) continue;
            float high=0;
            for (int j=-1;j<=1;++j) for (int i=-1;i<=1;++i)
                high=std::max(high,values_[(y+j)*Width+x+i]);
            result.values_[y*Width+x]=high;
        }
        return result;
    }
};

}
