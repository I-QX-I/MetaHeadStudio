#pragma once

#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace metahead::portrait {

inline bool NextGameplayLightFrame(std::optional<std::uint32_t>& previous,std::optional<std::uint32_t> current) {
    if (current && previous==current) return false;
    previous=current;
    return true;
}

template<class Point>
bool FiniteLightPosition(const Point& point) {
    return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
}

// Each rig belongs to one actor. The original Studio lamps themselves are ordinary
// scene lights, so hair, skin, clothing and nearby geometry use their own shaders.
template<class Scene,class Point,class Handle>
bool RegisterSceneLamp(Scene& scene,Point& point,Handle& handle) {
    if (handle) return false;
    typename Scene::LIGHT_CREATE_PARAMS params{};
    params.dynamic=true;
    params.neverFades=true;
    point.SetAppCulled(false);
    handle.reset(scene.AddLight(&point,params));
    return bool(handle);
}

template<class Point,class Lamps>
std::array<Point,3> OrientedLampPositions(const Point& anchor,float dx,float dy,const Lamps& lamps) {
    std::array<Point,3> result;
    for (std::size_t i=0;i<result.size();++i) {
        const auto& p=lamps[i].offset;
        result[i]={anchor.x-dy*p[0]+dx*p[1],anchor.y+dx*p[0]+dy*p[1],anchor.z+p[2]};
    }
    return result;
}

template<class Point,class Lamps>
std::array<Point,3> SceneLampPositions(const Point& anchor,const Point& camera,const Lamps& lamps) {
    float dx=camera.x-anchor.x,dy=camera.y-anchor.y;
    const float horizontal=std::sqrt(dx*dx+dy*dy);
    if (horizontal>1.f) { dx/=horizontal; dy/=horizontal; }
    else { dx=0.f; dy=-1.f; }
    return OrientedLampPositions(anchor,dx,dy,lamps);
}

// Keep a stable head offset in the owning reference's coordinate system.
// The gameplay camera (including first-person bob) never places these lights.
template<class Point>
class GameplayLightFollow {
    Point local{0,0,116}, goal{0,0,116};
    float exitYaw=0.f;
    std::uint64_t lastUpdate=0,nextMeasure=0;
    unsigned stance=0;
    const void* body=nullptr; // identity only; the live scene supplies every measurement
    bool initialized=false,pending=true;
    float elevation=0.f,lastReferenceZ=0.f;
    bool hasElevation=false,usedRenderRoot=false;
    float elevationHandoff=0.f;

    // Physics can step up an entire stair before the displayed skeleton finishes the step.
    // Only the visible full-body root represents foot placement. First-person arms do not.
    static bool UsableRoot(Point origin,const Point* root,float scale) {
        if (!root || !FiniteLightPosition(*root)) return false;
        const float dx=root->x-origin.x,dy=root->y-origin.y,dz=root->z-origin.z;
        return dx*dx+dy*dy+dz*dz<=64.f*64.f*scale*scale;
    }

    float FollowElevation(float reference,float sample,bool rendered,float scale,std::uint64_t now) {
        const auto elapsed=now>=lastUpdate ? now-lastUpdate : 0;
        if (!hasElevation || elapsed>250 || std::abs(reference-lastReferenceZ)>96.f*scale) {
            elevation=sample;
            elevationHandoff=0.f;
        } else {
            const float dt=.001f*static_cast<float>(elapsed);
            if (rendered) {
                if (!usedRenderRoot) elevationHandoff=std::clamp(elevation-sample,-8.f*scale,8.f*scale);
                if (elevationHandoff!=0.f) {
                    elevationHandoff*=std::exp(-30.f*dt);
                    if (std::abs(elevationHandoff)<.001f) elevationHandoff=0.f;
                }
                elevation=sample+elevationHandoff;
            } else if (std::abs(sample-elevation)<=.25f*scale) {
                // Follow a gentle ramp exactly once the displayed height has caught up.
                elevation=sample;
            } else {
                const float lag=std::clamp((elevation-sample)*std::exp(-32.f*dt),-8.f*scale,8.f*scale);
                elevation=std::abs(lag)<.001f ? sample : sample+lag;
            }
        }
        usedRenderRoot=rendered;
        lastReferenceZ=reference;
        hasElevation=true;
        return elevation;
    }

    static bool HeadOffset(Point origin,Point head,float scale,float dx,float dy,Point& result) {
        const float x=(head.x-origin.x)/scale,y=(head.y-origin.y)/scale,z=(head.z-origin.z)/scale;
        const float distance2=x*x+y*y+z*z;
        // A culled/rebuilt skeleton can still contain the last cell's world transform.
        if (!(distance2>1.f && distance2<512.f*512.f)) return false;
        result={dy*x-dx*y, dx*x+dy*y, z};
        return true;
    }

public:
    void Preview(Point origin,float yaw,float scale,Point head,Point camera,std::uint64_t now,const void* currentBody,
                 const Point* visibleRoot=nullptr) {
        if (!FiniteLightPosition(origin) || !FiniteLightPosition(head) || !FiniteLightPosition(camera) ||
            !(scale>0.f && std::isfinite(scale)) || !std::isfinite(yaw)) return;
        const float x=camera.x-head.x,y=camera.y-head.y;
        const float viewYaw=x*x+y*y>1.f ? std::atan2(x,y) : 3.14159265f;
        exitYaw=std::remainder(viewYaw-yaw,6.28318531f);
        usedRenderRoot=UsableRoot(origin,visibleRoot,scale);
        lastReferenceZ=origin.z;
        elevation=usedRenderRoot ? visibleRoot->z : origin.z;
        origin.z=elevation;
        hasElevation=true;
        elevationHandoff=0.f;
        if (HeadOffset(origin,head,scale,std::sin(yaw),std::cos(yaw),goal)) {
            local=goal;
            body=currentBody;
            pending=false;
        }
        initialized=true;
        lastUpdate=now;
    }

    template<class Lamps,class Measure>
    std::array<Point,3> Positions(Point origin,float yaw,float scale,const void* currentBody,unsigned posture,
                                  std::uint64_t now,const Lamps& lamps,Measure measureHead,const Point* visibleRoot=nullptr) {
        const float dx=std::sin(yaw),dy=std::cos(yaw);
        const bool rendered=UsableRoot(origin,visibleRoot,scale);
        const float sample=rendered ? visibleRoot->z : origin.z;
        const float anchoredZ=FollowElevation(origin.z,sample,rendered,scale,now);
        origin.z=sample;  // Measure bone height in the same model space as the visible feet.
        if ((currentBody && currentBody!=body) || posture!=stance) {
            // Stance flags change before the crouch/sit animation reaches its new height.
            nextMeasure=initialized && posture!=stance ? now+400 : now;
            pending=true;
            if (currentBody) body=currentBody;
            stance=posture;
        }
        if (currentBody && pending && now>=nextMeasure) {
            Point measured{};
            if (measureHead(measured) && HeadOffset(origin,measured,scale,dx,dy,goal)) pending=false;
            else nextMeasure=now+250;
        }
        if (exitYaw!=0.f || local.x!=goal.x || local.y!=goal.y || local.z!=goal.z) {
            const float dt=now>=lastUpdate ? static_cast<float>(now-lastUpdate)*.001f : 0.f;
            const float remaining=initialized ? std::exp(-7.f*dt) : 0.f;
            local={goal.x+(local.x-goal.x)*remaining,goal.y+(local.y-goal.y)*remaining,
                   goal.z+(local.z-goal.z)*remaining};
            if (std::abs(local.x-goal.x)+std::abs(local.y-goal.y)+std::abs(local.z-goal.z)<.0001f) local=goal;
            // An orbit picked in Studio hands off smoothly to the actor's forward axis.
            exitYaw*=remaining;
            if (std::abs(exitYaw)<.00001f) exitYaw=0.f;
        }
        initialized=true;
        lastUpdate=now;
        const Point anchor{origin.x+scale*(dy*local.x+dx*local.y),
                           origin.y+scale*(-dx*local.x+dy*local.y),anchoredZ+scale*local.z};
        if (exitYaw==0.f) return OrientedLampPositions(anchor,dx,dy,lamps);
        return OrientedLampPositions(anchor,std::sin(yaw+exitYaw),std::cos(yaw+exitYaw),lamps);
    }
};

template<class Cell>
const void* LightingSpaceIdentity(const Cell* cell) {
    if (!cell) return nullptr;
    if (!cell->IsInteriorCell() && cell->GetRuntimeData().worldSpace) return cell->GetRuntimeData().worldSpace;
    return cell;
}

template<class Cell>
bool SameLightingSpace(const Cell* target,const Cell* viewer) {
    return target && viewer && LightingSpaceIdentity(target)==LightingSpaceIdentity(viewer);
}

// A pinned background character can retain loaded 3D long after leaving the
// visible area. One exterior cell is 4096 units. Hysteresis avoids repeatedly
// queuing new lamps as a distant actor moves around that boundary.
template<class Point>
bool InPersistentLightRange(const Point& actor,const Point& camera,bool active) {
    const float limit=active ? 5120.f : 4096.f;
    const float x=actor.x-camera.x,y=actor.y-camera.y,z=actor.z-camera.z;
    return x*x+y*y+z*z<=limit*limit;
}

template<class Actor,class Cell,class Point>
bool LightOwnerInScene(Actor* actor,const Cell* viewerCell,const Point& viewerPosition,bool previewing,bool player,bool active) {
    return actor && !actor->IsDisabled() && !actor->IsDeleted() &&
        SameLightingSpace(actor->GetParentCell(),viewerCell) &&
        (previewing || player || InPersistentLightRange(actor->GetPosition(),viewerPosition,active));
}

template<class Actor,class Model>
Model* LightOwnerModel(Actor& actor,Model* body,bool previewing,bool player) {
    return !body && player && !previewing ? actor.Get3D(true) : body;
}

enum class LightRigAction { Remove, Create, Follow };
inline LightRigAction LightRigForFrame(bool eligible,bool sameScene,bool hasModel,bool gameplay,std::uint64_t sinceModel) {
    if (!eligible) return LightRigAction::Remove;
    if (hasModel) return sameScene ? LightRigAction::Follow : LightRigAction::Create;
    // A view change can briefly retire both player models. A disappearing actor,
    // different world or disabled lamp must never borrow another actor's light.
    return sameScene && gameplay && sinceModel<=200 ? LightRigAction::Follow : LightRigAction::Remove;
}

template<class Scene,class Point,class Handle>
void RemoveSceneLamp(Scene* scene,Point* point,Handle& handle) {
    if (point) {
        point->SetAppCulled(true);
        auto& light=point->GetLightRuntimeData();
        light.fade=0.f;
        light.diffuse={0,0,0};
    }
    if (scene && handle) scene->RemoveLight(handle);
    handle.reset();
}

} // namespace metahead::portrait
