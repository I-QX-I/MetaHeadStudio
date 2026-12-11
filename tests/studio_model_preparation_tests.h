#pragma once
#include "../src/metahead-framework/studio_model_preparation.h"
#include "../src/metahead-framework/face_membership_hint.h"
#include <array>
#include <memory>

inline bool verifyStudioModelPreparation() {
    using metahead_fw::FaceAddressBit;
    std::array<std::uintptr_t,64> faces{};
    const auto hints=[&] {return metahead_fw::FaceMembershipBits(faces,[](auto face){return face;});};
    if (hints()!=0 || FaceAddressBit(0)!=0) return false;
    for (std::size_t i=0;i<faces.size();++i) faces[i]=0x1000u+i*0x40u;
    for (auto face:faces) if (!(hints() & FaceAddressBit(face))) return false;
    faces.fill(0);
    faces[0]=0x1000;
    for (std::uintptr_t other=faces[0]+16;!faces[1];other+=16)
        if (FaceAddressBit(other)==FaceAddressBit(faces[0])) faces[1]=other;
    const auto firstBit=FaceAddressBit(faces[0]);
    faces[0]=0;
    if (!(hints()&firstBit)) return false; // shared bucket survives the other owner's detach
    faces[1]=0x1020;
    if (hints()!=FaceAddressBit(0x1020) || (hints()&firstBit)) return false;
    using Plan=metahead_fw::StudioModelPreparation<std::shared_ptr<int>>;
    using Moment=std::chrono::steady_clock::time_point;
    Moment clock{};
    const auto now=[&] {return clock;};
    unsigned calls=0;
    const auto demand=[&](const char*,std::shared_ptr<int>& source){
        source=std::make_shared<int>(++calls);
        clock+=std::chrono::milliseconds(4);
        return true;
    };
    std::weak_ptr<int> first;
    {
        Plan plan;
        plan.Add("mesh1");plan.Add("mesh1");plan.Add("");plan.Add("mesh2");
        if (plan.assets.size()!=2 || plan.Advance(demand,now)!=Plan::Result::more || calls!=1) return false;
        auto held=plan.Find("mesh1");
        first=held;
        if (!held || *held!=1 || plan.Find("mesh2")) return false;
        if (plan.Advance(demand,now)!=Plan::Result::ready || plan.frames!=2 || plan.peakMs!=4.0 ||
            plan.Find("mesh1")!=held || *plan.Find("mesh2")!=2) return false;
    }
    if (!first.expired()) return false;
    {
        Plan cancelled;
        cancelled.Add("first");cancelled.Add("broken");cancelled.Add("never-loaded");
        if (cancelled.Advance(demand,now)!=Plan::Result::more) return false;
        first=cancelled.Find("first");
        const auto missing=[](const char*,auto&){return false;};
        if (cancelled.Advance(missing,now)!=Plan::Result::failed || cancelled.next!=1 ||
            cancelled.assets[cancelled.next].path!="broken" || cancelled.Find("never-loaded")) return false;
    }
    if (!first.expired()) return false;
    Plan cheap;
    for (const char* p:{"a","b","c","d","e"}) cheap.Add(p);
    const auto cached=[](const char*,auto& source){source=std::make_shared<int>(7);return true;};
    return cheap.Advance(cached,now)==Plan::Result::more && cheap.next==4 &&
        cheap.Advance(cached,now)==Plan::Result::ready && cheap.next==5;
}
