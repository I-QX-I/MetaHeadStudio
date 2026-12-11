// Compile with the 3.5.36 release include directory and LEGACY_CAMERA_FOLLOW,
// then with the current release include directory. Both runs receive the same
// synthetic transforms and export lights in the renderer's actor-relative space.
#include "framework_state.h"
#include "portrait_light_scene.h"
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>

namespace portrait=metahead::portrait;
struct Point {float x,y,z;};
struct Model {};
struct Cell {
    bool IsInteriorCell() const {return true;}
    struct Data {const void* worldSpace=nullptr;} data;
    const Data& GetRuntimeData() const {return data;}
};
struct Receiver {
    Cell cell;
    Model torso,arms;
    bool hasTorso=true,hasArms=true;
    Point origin{};
    bool IsDisabled() const {return false;}
    bool IsDeleted() const {return false;}
    const Cell* GetParentCell() const {return &cell;}
    Point GetPosition() const {return origin;}
    Model* Get3D(bool first) {return first ? (hasArms?&arms:nullptr) : (hasTorso?&torso:nullptr);}
};

static Point inWorld(Point relative,Point actor,float yaw) {
    const float c=std::cos(yaw),s=std::sin(yaw);
    return {actor.x-c*relative.x-s*relative.y,actor.y+s*relative.x-c*relative.y,actor.z+relative.z};
}
static Point inPortrait(Point world,Point actor,float yaw) {
    const float c=std::cos(yaw),s=std::sin(yaw);
    const float x=world.x-actor.x,y=world.y-actor.y;
    return {-c*x+s*y,-s*x-c*y,world.z-actor.z-116};
}
template<class Lamps>
static void save(std::ofstream& file,const Lamps& lamps,const std::array<Point,3>& positions,
                 const Receiver& actor,float yaw,bool enabled) {
    for(size_t i=0;i<lamps.size();i++) {
        const auto p=inPortrait(positions[i],actor.origin,yaw);
        const auto& l=lamps[i];
        const std::array<float,8> sample{p.x,p.y,p.z,l.radius,l.radiance[0],l.radiance[1],l.radiance[2],enabled?1.f:0.f};
        file.write(reinterpret_cast<const char*>(sample.data()),sizeof(sample));
    }
}
int wmain(int argc,wchar_t**argv) {
    if(argc!=2)return 2;
    std::ofstream file(std::filesystem::path(argv[1]),std::ios::binary);
    constexpr float pi=3.14159265f;
    Receiver actor;actor.origin={1400,-720,153};
    float yaw=pi;
    const auto standing=inWorld({0,0,116},actor.origin,yaw);
    const auto straight=inWorld({0,-85,118},actor.origin,yaw);
    const auto side=inWorld({57,-62,129},actor.origin,yaw);
    for(auto camera:{straight,side}) {
        for(unsigned preset=0;preset<6;++preset) {
            metahead_fw::StudioLightConfig cfg;cfg.ApplyPreset(preset);
            auto lamps=metahead_fw::EvaluatePortraitLights(cfg);
            save(file,lamps,portrait::SceneLampPositions(standing,camera,lamps),actor,yaw,cfg.enabled);
        }
    }
    metahead_fw::StudioLightConfig cfg;cfg.ApplyPreset(1);
    const auto lamps=metahead_fw::EvaluatePortraitLights(cfg);
#ifndef LEGACY_CAMERA_FOLLOW
    portrait::GameplayLightFollow<Point> follow;
    follow.Preview(actor.origin,yaw,1.f,standing,side,2000,actor.Get3D(false));
    uint64_t lastModel=2000;bool sameScene=true;
#endif
    for(unsigned frame=0;frame<300;++frame) {
        const float t=frame/60.f;
        if(frame>0) {actor.origin.x+=.34f;actor.origin.y-=2.2f;}
        yaw=pi+std::clamp((static_cast<float>(frame)-212)/72.f,0.f,1.f)*1.25f;
        auto head=inWorld({1.1f*std::sin(12*t),.55f*std::sin(11*t),116+1.6f*std::sin(16*t)},actor.origin,yaw);
        const bool first=(frame>=150 && frame<195) || (frame>=235 && frame<265);
        const bool missing=frame==161 || frame==162;
        actor.hasTorso=!missing && frame!=168 && frame!=169;
        actor.hasArms=!missing;
        auto viewOffset=first ? Point{1.6f*std::sin(22*t),1.25f*std::cos(24*t),.6f*std::sin(14*t)}
                              : Point{7.5f*std::sin(3*t),100,12};
        auto camera=frame==0 ? side : inWorld(viewOffset,head,yaw);
        bool enabled;
        std::array<Point,3> positions;
#ifdef LEGACY_CAMERA_FOLLOW
        enabled=portrait::CurrentLightRoot(&actor,&actor.cell,camera,false,true,true)!=nullptr;
        positions=portrait::SceneLampPositions(head,camera,lamps);
#else
        const uint64_t now=2000+std::lround(1000*t);
        auto* body=actor.Get3D(false);
        auto* model=portrait::LightOwnerModel(actor,body,false,true);
        enabled=portrait::LightRigForFrame(true,sameScene,model!=nullptr,true,now-lastModel)!=portrait::LightRigAction::Remove;
        if(model)lastModel=now;
        sameScene=enabled;
        positions=follow.Positions(actor.origin,yaw,1.f,first?nullptr:body,0,now,lamps,[&](Point& p){p=head;return true;});
#endif
        save(file,lamps,positions,actor,yaw,enabled);
    }
    return file.good()?0:3;
}
