#pragma once
#include "../agy-m3-geometry-sculpt/geometry_sculpt_core.h"
#include <span>

namespace metahead_fw {

// Positions are in the receiver's fitted head-model space. Skinning still moves
// the boundary with the skeleton. All UV copies of a station belong to the weld.
struct FittedCollar {
    using Point = agy_m3::Vec3;
    struct Vertex { std::uint32_t index; Point original, target; };
    std::vector<Vertex> rim, interior, cranial;

    static bool same(Point a, Point b) {
        return a.x==b.x && a.y==b.y && a.z==b.z;
    }
    static float distSq(Point a, Point b) {
        const float dx=a.x-b.x, dy=a.y-b.y, dz=a.z-b.z;
        return dx*dx+dy*dy+dz*dz;
    }
    static Point retarget(Point drawn, Point neutral, Point previous, Point target) {
        return same(drawn,previous) ? target : agy_m3::RetargetNeutralVertex(drawn,neutral,target);
    }
    static Point retarget(Point drawn, Point neutral, Point previous, Point target, Point original) {
        if (same(drawn,previous)) return target;
        // If native FaceGen reset neutral back to unfitted original while draw
        // still carries `previous + expression`, measure expression against
        // `previous` so the fit offset is never applied twice.
        if (same(neutral,original) && !same(original,previous) &&
            distSq(drawn,previous) < distSq(drawn,original)) {
            return agy_m3::RetargetNeutralVertex(drawn,previous,target);
        }
        return agy_m3::RetargetNeutralVertex(drawn,neutral,target);
    }
    void bind(std::span<const std::int16_t> classes, std::span<const Point> original,
              std::span<const Point> fitted) {
        rim.clear();
        interior.clear();
        cranial.clear();
        if (classes.size()!=original.size() || classes.size()!=fitted.size()) return;
        for (std::uint32_t i=0;i<classes.size();++i) {
            if (classes[i]>=1000 && classes[i]<1026) rim.push_back({i,original[i],fitted[i]});
            else if (classes[i]>=0 && classes[i]<1000 && !same(original[i],fitted[i]))
                interior.push_back({i,original[i],fitted[i]});
            else if (classes[i]<0 && !same(original[i],fitted[i]))
                cranial.push_back({i,original[i],fitted[i]});
        }
    }
    // A native neutral-buffer refresh and a native draw-buffer refresh can be
    // independent. Repair the neutral before native expression evaluation.
    template<class Neutral>
    bool repairNeutral(Neutral* base) const {
        bool reset=false;
        for (const auto& v:rim) {
            auto& p=base[v.index];
            if (!same({p.x,p.y,p.z},v.target)) {
                p.x=v.target.x; p.y=v.target.y; p.z=v.target.z;
                reset=true;
            }
        }
        if (reset) {
            auto repairGroup=[&](const std::vector<Vertex>& group) {
                for (const auto& v:group) {
                    auto& p=base[v.index];
                    if (same({p.x,p.y,p.z},v.original)) {
                        p.x=v.target.x; p.y=v.target.y; p.z=v.target.z;
                    }
                }
            };
            repairGroup(interior);
            repairGroup(cranial);
        }
        return reset;
    }
    bool repairDraw(float* draw, bool neutralReset) const {
        bool changed=false;
        bool rimWasOriginal=false;
        for (const auto& v:rim) {
            float* p=draw+4ull*v.index;
            const Point cur{p[0],p[1],p[2]};
            if (!same(cur,v.target)) {
                if (same(cur,v.original)) rimWasOriginal=true;
                p[0]=v.target.x; p[1]=v.target.y; p[2]=v.target.z;
                changed=true;
            }
        }
        // While rejoining a reset rim, restore unfitted vertices. When native
        // FaceGen rebuilt draw from unfitted `original + morphDelta` before
        // neutral repair ran, shift the morphed vertex by `target - original`
        // so both the collar fit and active speech/expression are preserved.
        const bool fullReset = neutralReset || rimWasOriginal;
        auto repairGroup=[&](const std::vector<Vertex>& group, bool allowMorphShift) {
            for (const auto& v:group) {
                float* p=draw+4ull*v.index;
                const Point cur{p[0],p[1],p[2]};
                if (same(cur,v.original)) {
                    p[0]=v.target.x; p[1]=v.target.y; p[2]=v.target.z;
                    changed=true;
                } else if (allowMorphShift) {
                    const float d2=distSq(v.target,v.original);
                    if (d2>1.e-4f) {
                        const float o2=distSq(cur,v.original);
                        const float t2=distSq(cur,v.target);
                        if (o2 < 0.25f*d2 && o2 < 0.25f*t2) {
                            p[0]+=v.target.x-v.original.x;
                            p[1]+=v.target.y-v.original.y;
                            p[2]+=v.target.z-v.original.z;
                            changed=true;
                        }
                    }
                }
            }
        };
        if (changed || neutralReset) repairGroup(interior, fullReset);
        if (fullReset) repairGroup(cranial, true);
        return changed;
    }
};
}
