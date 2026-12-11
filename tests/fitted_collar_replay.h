#pragma once
#include "../src/metahead-framework/fitted_collar.h"

// Use the same receiver fit as the native fitter. Rebuild the two FaceGen
// buffers independently. The former three neutral probes never read draw XYZ.
inline int replayFittedCollar(const fs::path& directory, const fs::path& fitted) {
    using namespace agy_m3;
    using metahead_fw::FittedCollar;
    CanonicalGeometryPack pack;
    std::string error;
    const auto neck=readFile(directory/"NeckBasis_G.bin"), sculpt=readFile(directory/"SculptBasis.bin");
    check(pack.LoadFromMemory(neck.data(),neck.size(),sculpt.data(),sculpt.size(),error),error);
    const auto& original=pack.parts.front().restPos;
    auto target=original;
    const auto bytes=readFile(fitted);
    check(target.size()*sizeof(Vec3)==bytes.size(),"wrong fitted vertex count");
    std::memcpy(target.data(),bytes.data(),bytes.size());
    FittedCollar fit;
    fit.bind(pack.renderVertexClass,original,target);
    check(fit.rim.size()>=26 && !fit.interior.empty(),"no fitted receiver rim/interior");
    // A second reference owns a different fit even while the same head is shared.
    auto otherTarget=target;
    for (auto& p:otherTarget) p.z+=.25f;
    FittedCollar other;
    other.bind(pack.renderVertexClass,original,otherTarget);
    auto neutral=target;
    std::vector<float> draw(4*target.size(),.625f);
    auto write=[&](std::size_t i,Vec3 p) { draw[4*i]=p.x; draw[4*i+1]=p.y; draw[4*i+2]=p.z; };
    auto read=[&](std::size_t i) { return Vec3{draw[4*i],draw[4*i+1],draw[4*i+2]}; };
    for (std::size_t i=0;i<target.size();++i) write(i,target[i]);
    float oldMax=0;
    for (const auto& v:fit.rim) oldMax=std::max(oldMax,Length(v.target-v.original));
    check(oldMax>1.e-4f,"fixture does not exercise a changed collar");
    const auto speaking=fit.interior.front().index;
    const Vec3 expressed=target[speaking]+Vec3{.17f,-.02f,.23f};
    for (unsigned f=0;f<180;++f) {
        const bool resetBase=f%4==1 || f%4==3;
        const bool resetDraw=f%4==2 || f%4==3;
        if (resetBase) neutral=original;
        if (resetDraw) for (const auto& v:fit.interior) write(v.index,v.original);
        for (const auto& v:fit.rim) {
            if (resetDraw && (f%4==3 || v.index%2)) write(v.index,v.original);
            // Even if FaceGen or a third-party TRI animates a duplicated seam
            // vertex, the fitted receiver boundary stays body-owned.
            if (f%11==0) write(v.index,v.target+Vec3{.13f,-.02f,.07f});
        }
        write(speaking,expressed);
        const bool reset=fit.repairNeutral(neutral.data());
        fit.repairDraw(draw.data(),reset);
        for (const auto& v:fit.rim) {
            check(FittedCollar::same(read(v.index),v.target) &&
                  FittedCollar::same(neutral[v.index],v.target) && draw[4*v.index+3]==.625f,
                  "fitted boundary or tangent changed");
            check(FittedCollar::same(FittedCollar::retarget(v.target,v.original,v.target,v.target),v.target),
                  "a stale neutral applied the same displacement twice");
        }
        for (const auto& v:fit.interior)
            check(FittedCollar::same(read(v.index),v.index==speaking ? expressed : v.target),
                  "interior native expression or fitted base changed");
        check(!fit.repairDraw(draw.data(),false),"unchanged draw dirtied");
    }
    const auto first=fit.rim.front().index;
    neutral[speaking]=expressed;
    neutral[first]=original[first];
    write(first,original[first]);
    check(fit.repairNeutral(neutral.data()) && fit.repairDraw(draw.data(),true),"single-point reset not repaired");
    check(FittedCollar::same(neutral[speaking],expressed) && FittedCollar::same(read(speaking),expressed),
          "single rim change erased an independent neutral morph or expression");
    // 3.5.13 regression: full native buffer rebuild with non-zero speech/modifier morph on a
    // shifted interior neck vertex (e.g. Ring 14) must shift `original + morph` -> `target + morph`
    // instead of leaving an unfitted cliff right next to the pinned rim!
    const FittedCollar::Vertex* largeShiftInterior = nullptr;
    float bestShift = 0.0f;
    for (const auto& v : fit.interior) {
        const float d = Length(v.target - v.original);
        if (d > bestShift) { bestShift = d; largeShiftInterior = &v; }
    }
    if (largeShiftInterior && bestShift > 0.25f) {
        const Vec3 speechMorph{0.015f, -0.010f, 0.045f};
        for (const auto& v : fit.rim) write(v.index, v.original);
        write(largeShiftInterior->index, largeShiftInterior->original + speechMorph);
        check(fit.repairDraw(draw.data(), true), "morphed reset draw not repaired");
        const Vec3 expectedMorphed = largeShiftInterior->target + speechMorph;
        check(Length(read(largeShiftInterior->index) - expectedMorphed) < 1e-4f,
              "interior neck vertex with active speech morph stayed unfitted after buffer reset");
    }
    // 3.5.13 regression: cranial vertices shifted by autoHead/autoLength must repair on neutral reset,
    // and 5-arg retarget must never double-apply fit when neutral resets while draw holds `previous + expr`.
    if (!fit.cranial.empty()) {
        const auto& cv = fit.cranial.front();
        neutral[first] = original[first];
        neutral[cv.index] = cv.original;
        check(fit.repairNeutral(neutral.data()) && FittedCollar::same(neutral[cv.index], cv.target),
              "cranial vertex stayed unfitted on neutral reset");
        const Vec3 cranialExpr{0.02f, -0.01f, 0.03f};
        const Vec3 retargeted = FittedCollar::retarget(cv.target + cranialExpr, cv.original, cv.target, cv.target, cv.original);
        check(Length(retargeted - (cv.target + cranialExpr)) < 1e-4f,
              "retarget double-applied cranial fit when neutral reset during active expression");
    }
    auto otherDraw=draw;
    other.repairDraw(otherDraw.data(),false);
    check(FittedCollar::same({otherDraw[4*first],otherDraw[4*first+1],otherDraw[4*first+2]},otherTarget[first]),
          "receiver swap retained old position");
    check(FittedCollar::same(read(first),target[first]),"other receiver overwrote old registered fit");
    fit.bind({},original,target);
    write(first,original[first]);
    check(!fit.repairDraw(draw.data(),false) && FittedCollar::same(read(first),original[first]),"disabled fit wrote");
    std::cout<<"collar_rewrite frames=180 rim_vertices="<<other.rim.size()<<" interior="<<other.interior.size()
             <<" uncorrected_max="<<oldMax<<" repaired_max=0 adjacent_expression=preserved receiver_swap=passed"<<'\n';
    return 0;
}
