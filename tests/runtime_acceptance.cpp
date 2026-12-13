#include "studio_shader_stages_test.h"
#include "../src/metahead-framework/private_diagnostics.h"
#include <windows.h>
#include <psapi.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include "../src/metahead-framework/framework_state.h"
#include "ear_aperture_replay.h"
#include "../src/metahead-framework/reference_scene.h"
#include "../src/metahead-framework/portrait_light_scene.h"
#include "../src/metahead-framework/stage_portrait.h"
#include "../src/metahead-framework/extension_catalog.h"
using Microsoft::WRL::ComPtr;
namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
void verifyStudioClicks(const std::filesystem::path& installed = {}, bool extended = false);
void check(bool condition,const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
#include "hair_fit_controls.h"
#include "studio_shortcut_store.h"
#include "actor_sync_schedule.h"
#include "studio_model_preparation_tests.h"
#include "torso_skin_source.h"
#include "hair_fit_profiles.h"
#include "runtime_startup_replay.h"
#include "vfs_stream_replay.h"
#include "registry_io_replay.h"
#include "head_pack_scale.h"
#include "crowd_queue_scale.h"
#include "expression_sequence.h"
#include "../src/metahead-framework/neck_flight_sample.h"
#include "../src/metahead-framework/face_vertex_guard.h"

void checkFlightSamplePlan() {
    struct Key { float* values; unsigned count; };
    struct FixtureLock { bool held{}; float* native; };
    struct Guard {
        FixtureLock& lock;
        explicit Guard(FixtureLock& l):lock(l) { check(!lock.held,"Reentered diagnostic morph lock");lock.held=true; }
        ~Guard() { lock.held=false; lock.native[0]=0; } // simulate a native write just after sampling
    };
    struct Animation { FixtureLock lock; Key expressionKeyFrame,modifierKeyFrame,phenomeKeyFrame; };
    std::array<float,40> native{};
    native[0]=.8f;native[31]=.5f;
    Animation anim{{false,native.data()},{native.data(),40},{native.data(),1},{native.data(),16}};
    metahead_fw::FlightMorphSnapshot morphs;
    check(morphs.capture<Guard>(anim) && !anim.lock.held && native[0]==0.f &&
          morphs.channels[0].count==32 && morphs.channels[0].values[31]==.5f &&
          morphs.channels[1].values[0]==.8f && morphs.channels[2].values[0]==.8f,"Morph sample escaped its native lock");
    anim.phenomeKeyFrame.values=nullptr;
    check(!morphs.capture<Guard>(anim) && !anim.lock.held,"Missing morph channel was reported as neutral");
    anim.phenomeKeyFrame={native.data(),0};
    check(!morphs.capture<Guard>(anim) && !anim.lock.held,"Empty channel was reported as a sampled neutral pose");
    agy_m3::CanonicalGeometryPack pack;
    pack.parts.emplace_back();
    auto& rest = pack.parts.front().restPos;
    auto add = [&](int cls, float x, float y, float z) {
        pack.renderVertexClass.push_back(static_cast<std::int16_t>(cls));
        rest.push_back({x,y,z});
    };
    add(-1,100,100,100);
    for (int cls=0; cls<26; ++cls) add(1000+cls,0,0,0);
    add(1003,0,0,0);  // split UV seam
    for (int z=0; z<3; ++z) {
        add(z,-2,0,float(z)); add(z,3,0,float(z));
        add(z,0,-1,float(z)); add(z,0,5,float(z));
    }
    const metahead_fw::NeckFlightPlan plan(pack);
    for (unsigned i=0; i<26; ++i) check(plan.indices[i]==i+1,"Flight collar follows author classes");
    check(plan.indices[29]==27 && plan.indices[26]==plan.missing,"UV seam duplicate retained once");
    for (unsigned i=0; i<12; ++i) check(plan.indices[plan.collarSlots+i]==28+i,"Free-neck sample bounds");
    rest.clear();
    const metahead_fw::NeckFlightPlan absent(pack);
    for (const auto i:absent.indices) check(i==absent.missing,"Absent face must not supply a sample");
}
void checkStudioVisibility() {
    check(verifyStudioModelPreparation(),"First-use model staging lost its frame budget, ownership or failure behavior");
    std::cout<<"studio_model_preparation budget, source reuse, failure and release PASS\n";
    for (unsigned flags=0; flags<16; ++flags) {
        const bool playing=flags&1, stopping=flags&2, scenePackage=flags&4, sceneTurningHead=flags&8;
        const auto role=metahead::ClassifyStudioScene(playing,stopping,scenePackage,sceneTurningHead);
        const bool directed=stopping || (playing && (scenePackage || sceneTurningHead));
        check((role==metahead::StudioSceneRole::ControlsActor)==directed,"Scene controls the wrong actor");
        check((role==metahead::StudioSceneRole::Member)==(playing && !directed),"Scene alias vetoed an ordinary preview");
    }
    // The game's broad animation flag is also set by normal NPC idle packages.
    // Allow a deliberate portrait turn there while leaving movement to the engine.
    for (unsigned mask=0; mask<32; ++mask) {
        const bool absent=mask&1, paired=mask&2, sceneOwner=mask&4, posture=mask&8, animated=mask&16;
        const auto mode=metahead::ClassifyStudioPose(absent,paired,sceneOwner,posture,animated);
        const bool safe=!absent && !paired && !sceneOwner && !posture;
        check(metahead::StudioCanTurn(mode)==safe,"Portrait drag eligibility changed");
        check(metahead::StudioCanHold(mode)==(safe && !animated),"Ordinary animation lost movement ownership");
        check(metahead::StudioCanGuideGaze(mode,true)==safe &&
              metahead::StudioCanGuideGaze(mode,false)==(safe && !animated),"Native gaze ownership changed");
    }
    std::cout<<"studio_pose_ownership 32 combinations; intentional turn, idle gaze, movement lease PASS\n";
    struct Model {
        bool hidden;
        bool GetAppCulled() const {return hidden;}
        void SetAppCulled(bool h) {hidden=h;}
    };
    struct TestHandle {
        Model* p=nullptr;
        Model* get() const {return p;}
        Model* operator->() const {return p;}
        explicit operator bool() const {return p!=nullptr;}
        void reset(Model* next=nullptr) {p=next;}
    };
    Model player{false},replacement{true};
    metahead::PreviewVisibility<TestHandle> lease;
    lease.Set(&player,true); check(player.hidden,"NPC framing hides player");
    lease.Set(&replacement,false); check(!player.hidden && !replacement.hidden,"Skeleton swap restores released model");
    lease.Restore(); check(replacement.hidden,"Restore previously hidden model");
    lease.Set(&player,true); player.hidden=false; lease.Restore();
    check(!player.hidden,"Keep external visibility change");

    // A held turn or animated idle may move the head bone between scene passes.
    // Root motion, posture and a newly loaded head should still reframe the subject.
    metahead::StudioPortraitPivot<agy_m3::Vec3> pivot;
    int firstHead{}, secondHead{};
    agy_m3::Vec3 origin{17, 23, 8};
    for (unsigned i = 0; i < 300; ++i) {
        const auto liveHead = origin + agy_m3::Vec3{0, float(i % 2), 100.f + float(i % 3)};
        const auto result = pivot.Resolve(origin, &firstHead, liveHead, 0, 1.f);
        check(result.x == origin.x && result.y == origin.y && result.z == origin.z + 100,
              "Animated head fed movement back into the portrait camera");
        origin.x += .5f;
    }
    check(pivot.Resolve(origin, nullptr, origin, 0, 1.f).z == origin.z + 100,
          "Temporarily unloaded head displaced the camera");
    check(pivot.Resolve(origin, &secondHead, origin + agy_m3::Vec3{0, 0, 125}, 0, 1.f).z == origin.z + 125,
          "Rebuilt head did not establish its own framing");
    check(pivot.Resolve(origin, &secondHead, origin + agy_m3::Vec3{0, 0, 60}, 2, 1.f).z == origin.z + 60,
          "Seated actor kept the standing framing");
    check(pivot.Resolve(origin, &secondHead, origin + agy_m3::Vec3{0, 0, 120}, 2, 2.f).z == origin.z + 120,
          "Scaled actor kept the old framing");
    pivot = {};
    check(pivot.Resolve(origin, nullptr, origin + agy_m3::Vec3{0, 0, 80}, 0, 1.f).z == origin.z + 80,
          "Retarget inherited the former actor's pivot");

    // A mount, moving platform or root-motion step can translate the actor
    // between successive passes. The existing camera smoothing should only
    // interpolate a change in framing, never leave the subject behind.
    agy_m3::Vec3 previousOrigin{}, anchor{0, 0, 100};
    for (unsigned i = 0; i < 144; ++i) {
        agy_m3::Vec3 moved{i % 2 ? 4.f : -4.f, i % 3 ? 5.f : -5.f, i % 4 ? 2.f : -2.f};
        auto expected = moved + agy_m3::Vec3{0, 0, 100};
        anchor = metahead::FollowPortraitAnchor(anchor, previousOrigin, moved, expected, .2f);
        check(agy_m3::Length(anchor - expected) < 1e-4f, "Native actor translation shook the portrait");
        previousOrigin = moved;
    }
    const auto sitting = previousOrigin + agy_m3::Vec3{0, 0, 80};
    anchor = metahead::FollowPortraitAnchor(anchor, previousOrigin, previousOrigin, sitting, .2f);
    check(std::abs(anchor.z - (previousOrigin.z + 96.f)) < 1e-4f, "Posture transition lost camera smoothing");

    metahead::StudioGaze<agy_m3::Vec3> gaze;
    const agy_m3::Vec3 headAnchor{40, 100, 124};
    agy_m3::Vec3 looking = metahead::StudioGazeTarget(headAnchor, 0.f, 0.f, 0.f);
    check(std::abs(looking.x - 40.f) < 1e-4f && std::abs(looking.y - 240.f) < 1e-4f && std::abs(looking.z - 128.f) < 1e-4f,
          "Neutral StudioGazeTarget did not aim forward");
    const agy_m3::Vec3 turned = metahead::StudioGazeTarget(headAnchor, 0.f, .5f, .2f);
    check(turned.x < headAnchor.x - 50.f && turned.z > looking.z + 20.f,
          "Manual StudioGazeTarget sign did not match positive CCW yaw and upward pitch");
    unsigned aimed = 0, released = 0;
    agy_m3::Vec3 lastSubmitted{};
    auto stepGaze = [&](const void* process, const agy_m3::Vec3* target) {
        gaze.Update(process, target,
            [&](const auto& pt) { lastSubmitted = pt; ++aimed; }, [&] { ++released; });
    };
    for (unsigned i = 0; i < 144; ++i) stepGaze(&firstHead, &looking);
    check(aimed == 1 && released == 0, "Stable gaze kept resubmitting native head tracking");
    // Manual drag must drive native headtrack target without releasing it, then stay quiet once settled.
    for (unsigned i = 1; i <= 10; ++i) {
        const auto pt = metahead::StudioGazeTarget(headAnchor, 0.f, .05f * static_cast<float>(i), .02f * static_cast<float>(i));
        stepGaze(&firstHead, &pt);
    }
    const unsigned afterDragAimed = aimed;
    check(afterDragAimed == 11 && released == 0 && std::abs(lastSubmitted.x - turned.x) < 1e-3f && std::abs(lastSubmitted.z - turned.z) < 1e-3f,
          "Manual head drag failed to drive native head tracking");
    for (unsigned i = 0; i < 144; ++i) stepGaze(&firstHead, &turned);
    check(aimed == afterDragAimed && released == 0, "Settled manual head turn kept resubmitting native head tracking");
    // Closed-eyes preview / synced scene / sleep must release cleanly once.
    for (unsigned i = 0; i < 144; ++i) stepGaze(&firstHead, nullptr);
    check(aimed == afterDragAimed && released == 1, "Closed-eyes or synced scene release did not clear head tracking cleanly");
    stepGaze(&firstHead, &looking);
    looking.x += .02f;
    stepGaze(&firstHead, &looking);
    looking.x += 1.f;
    stepGaze(&firstHead, &looking);
    stepGaze(nullptr, nullptr);
    stepGaze(&secondHead, nullptr);
    check(aimed == afterDragAimed + 2 && released == 1, "Moved target, missing process or bystander ownership incorrect");
    stepGaze(&secondHead, &looking);
    stepGaze(&secondHead, nullptr);
    check(aimed == afterDragAimed + 3 && released == 2, "Replaced process or new target lost gaze ownership");

    metahead::StudioFreezeRoster roster;
    unsigned sweeps = 0;
    for (unsigned i = 0; i < 144; ++i) sweeps += roster.Due(i * 1000u / 144u, 32, 17, false);
    check(sweeps == 5 && roster.Due(995, 32, 18, false) && roster.Due(995, 33, 18, false) &&
          roster.Due(995, 33, 18, true), "Roster, retarget or paired scene checks lost their cadence");
    roster = {};
    check(roster.Due(997, 33, 18, true), "Reopened session skipped its first roster");
    auto held = agy_m3::RotZMat3(.45f);
    unsigned poseWrites = 0;
    auto current = agy_m3::Mat3::Identity();
    for (unsigned i = 0; i < 144; ++i) {
        if (i == 72) current = agy_m3::Mat3::Identity(); // Native animation replaced the cached bone.
        if (agy_m3::PoseRotationChanged(current, held)) { current = held; ++poseWrites; }
    }
    check(poseWrites == 2, "Repeated FaceGen visits rewrote the held pose or missed an animation replacement");
    std::cout << "Studio preview: 144 moving-origin frames; stable gaze writes=1/144;"
                 " manual-drag gaze writes=10/10; settled-turn gaze writes=0/144; stable roster scans=" << sweeps << "/144\n";

    struct Player {
        Model *body, *arms;
        Model* Get3D(bool first) { return first ? arms : body; }
    };
    enum class View { first, third, free, foreign };
    struct Camera {
        View view, previous;
        int thirdPersonCalls=0;
        unsigned updates=0;
        std::function<void()> onUpdate;
        bool IsInFreeCameraMode() const { return view==View::free; }
        bool IsInFirstPerson() const { return view==View::first; }
        bool available=true;
        bool Available() const { return available; }
        bool Restorable(View state) const { return available && metahead::MayRestoreView(state,View::first,View::third,View::free); }
        View Current() const { return view; }
        View Third() const { return View::third; }
        View Free() const { return View::free; }
        void Select(View next) { if(next==View::third) ++thirdPersonCalls; view=next; }
        void Update() { ++updates; if (onUpdate) onUpdate(); }
    };
    for (const auto original:{View::first,View::third,View::free}) {
        for (const bool openOnPlayer:{false,true}) {
            Model body{original==View::first}, arms{original!=View::first}, rebuilt{false};
            Player pc{&body,&arms};
            Camera cam{original,original};
            metahead::StudioPreviewCamera<TestHandle,View> preview;
            preview.Open(cam);
            auto frame=[&](bool viewPlayer) {
                // The game owns the normal camera update. A POV mod can write visibility there.
                cam.Update();
                preview.StartFrame(cam,&pc,viewPlayer);
                return preview.FinishFrame(&pc,viewPlayer);
            };
            frame(openOnPlayer);
            if (!openOnPlayer) check(cam.IsInFreeCameraMode() && cam.thirdPersonCalls==0 && body.hidden && arms.hidden,
                "NPC opens directly in free camera with both player roots hidden");
            frame(true); frame(true);
            check(cam.IsInFreeCameraMode() && !body.hidden && arms.hidden &&
                cam.thirdPersonCalls==(original==View::first?1:0),"Switch to player initializes third-person preview once");
            frame(false);
            cam.onUpdate=[&] { pc.body=&rebuilt; rebuilt.hidden=false; arms.hidden=false; };
            check(frame(false) && rebuilt.hidden && arms.hidden && body.hidden==(original==View::first),
                "Camera update cannot reveal arms or replacement body over the NPC");
            check(frame(false) && rebuilt.hidden && arms.hidden,"Camera mod repeats its writes every frame");
            const unsigned before = cam.updates;
            for (unsigned i = 0; i < 144; ++i) frame(false);
            check(cam.updates == before + 144, "Studio ran a second engine camera update during steady preview");
            cam.onUpdate={};
            pc.body=&arms; pc.arms=&rebuilt;
            frame(false);
            pc.arms=pc.body;
            frame(false);
            check(arms.hidden && !rebuilt.hidden,"Aliased roots release the old independent arm lease");
            preview.Close(&cam);
            check(cam.view==original && arms.hidden==(original!=View::first) && !rebuilt.hidden,
                "Close restores original camera and individually held roots after swaps");
            pc={&body,nullptr};
            preview.Open(cam);
            frame(false);
            pc.body=nullptr; frame(false);
            preview.Close(static_cast<Camera*>(nullptr));
            check(body.hidden==(original==View::first) && !preview.models.body.node && !preview.models.arms.node,
                "Load cleanup with missing roots and camera releases old models");

            // A POV transition can interrupt a paused frame before the close request runs.
            pc={&body,&arms};
            cam={original,original};
            preview.Open(cam);
            check(preview.StartFrame(cam,&pc,false),"NPC preview setup");
            preview.FinishFrame(&pc,false);
            cam.view=View::foreign;
            check(!preview.StartFrame(cam,&pc,false) && body.hidden==(original==View::first) &&
                arms.hidden==(original!=View::first),"Camera takeover leaked hidden roots into gameplay");
            preview.Close(&cam);
            check(cam.view==View::foreign,"Took over another camera on abort");
            cam={original,original};
            preview.Open(cam);
            check(preview.StartFrame(cam,&pc,true) && cam.updates==0,"Re-entrant camera update during warmup");
            pc.body=nullptr;
            check(!preview.StartFrame(cam,&pc,true) && !preview.models.body.node && !preview.models.arms.node,
                "Unloaded player retained visibility changes");
            cam.available=false;
            auto priorView=cam.view;
            preview.Close(&cam);
            check(cam.view==priorView,"Close reselected a removed camera state");

            // Pre-load may interrupt the first frame before player warmup finishes.
            // The next game's first F2 opens on its own models and incoming camera.
            cam={View::first,View::first};
            Model beforeLoadBody{true}, beforeLoadArms{false};
            pc={&beforeLoadBody,&beforeLoadArms};
            preview.Open(cam);
            frame(false);
            frame(true);
            preview.Close(&cam);
            check(cam.IsInFirstPerson() && beforeLoadBody.hidden && !beforeLoadArms.hidden,
                "Interrupted first-person player preview releases both old roots during load");
            Model nextBody{false}, nextArms{true};
            pc={&nextBody,&nextArms};
            cam={View::third,View::third};
            preview.Open(cam);
            frame(false);
            check(nextBody.hidden && nextArms.hidden && cam.IsInFreeCameraMode(),
                "New session immediately frames NPC after loading another save");
            frame(true);
            check(!nextBody.hidden && nextArms.hidden && beforeLoadBody.hidden && !beforeLoadArms.hidden,
                "New save's player preview does not touch previous save's models");
            frame(false);
            preview.Close(&cam);
            check(cam.view==View::third && !nextBody.hidden && nextArms.hidden,
                "New save restores its own point of view after NPC-player-NPC");
            for (auto entry : {View::first, View::third, View::free}) {
                cam.view=entry;
                preview.Open(cam);
                check(preview.StartFrame(cam,&pc,true),"First preview frame failed");
                preview.Close(&cam);
                check(cam.view==entry,"Immediate close did not restore exact entry view");
                preview.Open(cam);
                check(preview.StartFrame(cam,&pc,false),"Reopen failed");
                cam.view=View::foreign;
                check(!preview.StartFrame(cam,&pc,false),"Studio stole an external camera");
                preview.Close(&cam);
                check(cam.view==View::foreign,"Close overwrote menu camera");
            }
        }
    }
}
void checkGameplayPortraitFollow() {
    struct V {float x,y,z;};
    using metahead::portrait::GameplayLightFollow;
    using metahead::portrait::OrientedLampPositions;
    using metahead::portrait::SceneLampPositions;
    auto distance=[](V a,V b) {return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z);};
    metahead_fw::StudioLightConfig cfg;
    cfg.ApplyPreset(1);
    const auto lamps=metahead_fw::EvaluatePortraitLights(cfg);
    int playerBody=1,npcBody=2,replacement=3;
    for (bool first:{true,false}) {
        GameplayLightFollow<V> owner;
        const V head{0,0,119};
        owner.Preview({},0,1,head,{0,70,119},0,&playerBody);
        V oldStart{},newStart{};
        float oldDrift=0,newDrift=0;
        for (int frame=0;frame<=240;++frame) {
            const float t=frame/60.f,bob=std::sin(15*t),sway=std::sin(7.5f*t);
            const V at{160*t,45*t,0},movingHead{at.x+1.5f*sway,at.y+bob,119+3*bob};
            const V camera=first ? V{movingHead.x+1.6f*bob,movingHead.y+.3f,movingHead.z+3} :
                V{at.x+2.7f*sway,at.y-90+1.3f*bob,145+3.1f*bob};
            const auto v=SceneLampPositions(movingHead,camera,lamps)[0];
            const auto n=owner.Positions(at,0,1,first ? nullptr : &playerBody,0,std::llround(1000.*frame/60),lamps,
                [](V&){throw std::runtime_error("steady gait queried head animation");return false;})[0];
            const V ov{v.x-at.x,v.y-at.y,v.z-at.z},nv{n.x-at.x,n.y-at.y,n.z-at.z};
            if (frame==0) { oldStart=ov; newStart=nv; }
            oldDrift=std::max(oldDrift,distance(ov,oldStart));
            newDrift=std::max(newDrift,distance(nv,newStart));
        }
        check(newDrift<.001f && oldDrift>(first ? 50.f : 2.f),"constant-heading run carried camera bob into gameplay");
        std::cout<<"portrait_gait view="<<(first ? "first" : "third")<<" old_owner_relative_drift="<<oldDrift
                 <<" current_owner_relative_drift="<<newDrift<<"\n";
    }
    for (const int fps:{24,30,60,144,240}) {
        GameplayLightFollow<V> player,npc;
        const V origin{},head{0,0,119};
        player.Preview(origin,0,1,head,{0,70,119},0,&playerBody);
        float currentError=0,oldError=0,handoffError=0;
        unsigned playerSamples=0,npcSamples=0;
        for (int frame=0;frame<=fps*4;++frame) {
            const float t=static_cast<float>(frame)/fps;
            const auto ms=static_cast<std::uint64_t>(std::llround(1000.*frame/fps));
            const float yaw=1.8f*t,dx=std::sin(yaw),dy=std::cos(yaw);
            // Same running reference, two opposite arm swings per stride; then
            // move the camera from the player's eye to a trailing third-person view.
            const V pos{175*t,-110*t,2*t};
            const V stable{pos.x,pos.y,pos.z+119};
            const float step=std::sin(15*t);
            const V animated{stable.x+2*step,stable.y+std::sin(7.5f*t),stable.z+3*step};
            const bool firstPerson=(frame/(fps/2))%2==0;
            const V eye=firstPerson ? V{animated.x+1.6f*step,animated.y+.3f,animated.z+3} :
                V{pos.x-90*dx,pos.y-90*dy,stable.z+32};
            const auto old=SceneLampPositions(animated,eye,lamps);
            const auto expected=OrientedLampPositions(stable,dx,dy,lamps);
            const auto live=player.Positions(pos,yaw,1,firstPerson ? nullptr : &playerBody,0,ms,lamps,[&](V& v) {
                ++playerSamples; v=animated; return true;
            });
            for (size_t i=0;i<live.size();++i) {
                currentError=std::max(currentError,distance(live[i],expected[i]));
                oldError=std::max(oldError,distance(old[i],expected[i]));
            }
            const V npcOrigin{1200-22*t,-800+19*t,41};
            const V npcHead{npcOrigin.x,npcOrigin.y,npcOrigin.z+136};
            const auto npcLive=npc.Positions(npcOrigin,-yaw,1.3f,&npcBody,0,ms,lamps,[&](V& h) {
                ++npcSamples; h=npcHead; return true;
            });
            const auto npcExpected=OrientedLampPositions(npcHead,-dx,dy,lamps);
            handoffError=std::max(handoffError,distance(npcLive[0],npcExpected[0]));
        }
        check(currentError<.005f && handoffError<.005f && oldError>100 && !playerSamples && npcSamples==1,
              "pinned gameplay rig changed with camera bob, viewpoint, stride or another character");
        std::cout<<"portrait_motion fps="<<fps<<" duration=4s owner_error="<<currentError
                 <<" old_camera_error="<<oldError<<" independent_npc_error="<<handoffError
                 <<" head_samples="<<playerSamples<<"+"<<npcSamples<<"\n";
    }

    // At a sideways Studio view the first pinned frame is identical, and the
    // handoff to character-forward lighting takes the same wall time at every FPS.
    const V origin{},head{0,0,120},camera{90,0,120};
    const auto pre=SceneLampPositions(head,camera,lamps);
    GameplayLightFollow<V> firstPersonLoad;
    const auto cold=firstPersonLoad.Positions(origin,0,1.25f,nullptr,0,10,lamps,
        [](V&){throw std::runtime_error("first-person arms sampled as a face");return false;});
    check(std::abs(cold[0].z-lamps[0].offset[2]-116.f*1.25f)<.001f,
          "stored player light needs the hidden third-person head to work in first person");
    V atHalfSecond{};
    for (int fps:{30,60,144}) {
        GameplayLightFollow<V> follow;
        follow.Preview(origin,0,1,head,camera,1000,&playerBody);
        auto never=[](V&){throw std::runtime_error("valid body was remeasured on a camera change");return false;};
        check(distance(follow.Positions(origin,0,1,nullptr,0,1000,lamps,never)[0],pre[0])<.001f,
              "sideways Studio exit snapped lights on close");
        for (int f=1;f<=fps/2;++f) {
            const auto q=follow.Positions(origin,0,1,&playerBody,0,1000+std::llround(1000.*f/fps),lamps,never);
            if (f==fps/2) {
                if (fps==30) atHalfSecond=q[0];
                check(distance(q[0],atHalfSecond)<.004f,"light handoff duration changed with FPS");
            }
        }
    }
    GameplayLightFollow<V> follow;
    unsigned reads=0;
    auto measured=[&](V& v){++reads;v=head;return true;};
    const auto standing=follow.Positions(origin,0,1,&playerBody,0,100,lamps,measured)[0];
    auto seated=[&](V& v){++reads;v={0,0,78};return true;};
    follow.Positions(origin,0,1,&playerBody,1,300,lamps,seated);
    check(reads==1,"sampled old standing keyframe before the sitting animation settled");
    follow.Positions(origin,0,1,&playerBody,1,700,lamps,seated);
    const auto sit=follow.Positions(origin,0,1,&playerBody,1,1700,lamps,seated)[0];
    check(reads==2 && std::abs((standing.z-sit.z)-42.f)<.1f,"new posture height did not settle");
    const V port{40000,-50000,7000};
    auto stale=[&](V& v){++reads;v={0,0,78};return true;};
    const auto after=follow.Positions(port,0,1,&replacement,1,1716,lamps,stale)[0];
    check(std::abs(after.x-port.x-sit.x)<.01f && std::abs(after.y-port.y-sit.y)<.01f &&
          std::abs(after.z-port.z-sit.z)<.1f,"teleport swept lights through world space or accepted a stale bone");
    auto repaired=[&](V& v){++reads;v={port.x,port.y,port.z+97};return true;};
    follow.Positions(port,0,1,&replacement,1,1720,lamps,repaired);
    check(reads==3,"missing measurements queried every frame");
    follow.Positions(port,0,1,&replacement,1,2100,lamps,repaired);
    auto repairedLamp=follow.Positions(port,0,1,&replacement,1,3100,lamps,repaired)[0];
    check(reads==4 && std::abs(repairedLamp.z-port.z-97-lamps[0].offset[2])<.1f,
          "rebuilt owner body did not calibrate its new head height");
}

#include "portrait_light_regressions.h"
void checkPortraitRig() {
    checkPortraitLightEditsAndStairs();
    checkGameplayPortraitFollow();
    struct Cell {
        bool interior;
        const void* worldSpace;
        bool IsInteriorCell() const { return interior; }
        const Cell& GetRuntimeData() const { return *this; }
    };
    struct Point {
        bool hidden=true;
        struct Runtime {float fade=1; std::array<float,3> diffuse{1,1,1};} rt;
        void SetAppCulled(bool value) { hidden=value; }
        Runtime& GetLightRuntimeData() { return rt; }
    };
    struct Handle {Point* point;};
    struct Scene {
        struct LIGHT_CREATE_PARAMS {
            bool dynamic=false,portalStrict=false,neverFades=false,shadowLight=false;
            void* restrictedNode=nullptr;
        };
        bool available=true;
        unsigned creates=0, removals=0;
        Handle* AddLight(Point* point,const LIGHT_CREATE_PARAMS& params) {
            ++creates;
            check(!point->hidden && !params.restrictedNode && params.dynamic && !params.shadowLight &&
                  !params.portalStrict && params.neverFades,"restore authored world-light creation parameters");
            return available ? new Handle{point} : nullptr;
        }
        void RemoveLight(const std::unique_ptr<Handle>& light) {
            check(light->point->hidden && light->point->rt.fade==0 && light->point->rt.diffuse==std::array<float,3>{},
                  "pending removal still emits light");
            ++removals;
        }
    } scene;
    Point a,b;
    std::unique_ptr<Handle> first,neighbor;
    check(metahead::portrait::RegisterSceneLamp(scene,a,first) &&
          !metahead::portrait::RegisterSceneLamp(scene,a,first) && scene.creates==1,"duplicate scene lamp");
    check(metahead::portrait::RegisterSceneLamp(scene,b,neighbor) && first->point!=neighbor->point,"separate actor rigs");
    metahead::portrait::RemoveSceneLamp(&scene,&a,first);
    check(!first && neighbor && !b.hidden && scene.removals==1,"turning off A removed B's rig");
    scene.available=false;
    check(!metahead::portrait::RegisterSceneLamp(scene,a,first) && !first,"failed registration kept a handle");
    scene.available=true;
    check(metahead::portrait::RegisterSceneLamp(scene,a,first),"lamp did not retry after scene became available");
    using metahead::portrait::LightRigAction;
    using metahead::portrait::LightRigForFrame;
    Point ownerLamps[3];
    std::array<std::unique_ptr<Handle>,3> rig{};
    const auto before=scene.creates;
    auto apply=[&](LightRigAction action) {
        for (unsigned i=0;i<rig.size();++i) {
            if (action==LightRigAction::Remove) metahead::portrait::RemoveSceneLamp(&scene,&ownerLamps[i],rig[i]);
            if (action==LightRigAction::Create) metahead::portrait::RegisterSceneLamp(scene,ownerLamps[i],rig[i]);
        }
    };
    apply(LightRigForFrame(true,false,true,true,0));
    for (unsigned t=0;t<20000;t+=8) {
        const bool available=t%1000>100;
        apply(LightRigForFrame(true,true,available,true,available ? 0 : t%1000));
    }
    check(scene.creates==before+3 && rig[0] && rig[1] && rig[2],
          "short model gaps recreated gameplay lamps");
    check(LightRigForFrame(true,true,false,true,201)==LightRigAction::Remove &&
          LightRigForFrame(true,false,false,true,1)==LightRigAction::Remove &&
          LightRigForFrame(false,true,true,true,1)==LightRigAction::Remove,
          "unloaded actor, changed world or disabled owner retained a scene light");
    apply(LightRigForFrame(false,true,true,true,1));
    check(!rig[0] && !rig[1] && !rig[2] && neighbor,"owner unloading disturbed another actor's light");
    const Cell indoor{true,nullptr},otherRoom{true,nullptr},field{false,&a},nextField{false,&a},otherWorld{false,&b};
    using metahead::portrait::SameLightingSpace;
    check(SameLightingSpace(&indoor,&indoor) && SameLightingSpace(&field,&nextField),"loaded lighting space rejected");
    check(!SameLightingSpace(&indoor,&otherRoom) && !SameLightingSpace(&field,&otherWorld) &&
          !SameLightingSpace(&indoor,&field) && !SameLightingSpace(&field,static_cast<const Cell*>(nullptr)),
          "persistent scene lamp leaked into another interior or world");
    metahead_fw::StudioLightConfig cfg;
    check(!cfg.enabled && cfg.presetIndex==cfg.kPresetOff,"Studio starts with scene lighting");
    cfg.ApplyPreset(0);
    check(cfg.EmitsLight() && cfg.intensity == 0.60f && cfg.fillIntensity == 0.45f && cfg.rimIntensity == 0.55f,
          "Explicit standard portrait lighting restores the authored comfortable intensities");
    cfg.keepInGame=true;
    auto saved=metahead_fw::SavedPortraitLight::Pack(0x1234,cfg);
    metahead_fw::StudioLightConfig second;
    check(saved.Read(second) && second.keepInGame && second.intensity==cfg.intensity,"per-reference saved portrait light");
    saved.keep=2; check(!saved.Read(second),"invalid saved light flags");
    saved.keep=1; saved.v[0]=std::numeric_limits<float>::quiet_NaN(); check(!saved.Read(second),"invalid light intensity");
    second.ApplyPreset(second.kPresetOff);
    check(!second.keepInGame && cfg.keepInGame,"releasing a second face does not affect the first");
    cfg.keyAzimuthDeg=180; cfg.keyElevation=0; cfg.intensity=0;
    auto lamps=metahead_fw::EvaluatePortraitLights(cfg);
    check(lamps[0].offset[1]<-67 && lamps[0].radiance[0]==0,"Rear key and zero radiance");
    cfg.keyAzimuthDeg=-90; cfg.keyElevation=82; cfg.intensity=2.8f; cfg.fillIntensity=0; cfg.rimIntensity=0;
    lamps=metahead_fw::EvaluatePortraitLights(cfg);
    check(lamps[0].offset[0]<-8 && lamps[0].offset[2]>66 && lamps[0].radiance[0]>2.79f &&
          lamps[1].radiance[0]==0 && lamps[2].radiance[0]==0,"Independent lamp energy and elevation");
    cfg.keyElevation=-82;
    check(metahead_fw::EvaluatePortraitLights(cfg)[0].offset[2]<-66,"Underlighting");
    struct Vec {float x,y,z;};
    using metahead::portrait::InPersistentLightRange;
    const Vec eye{0,0,100};
    check(metahead::portrait::FiniteLightPosition(eye) &&
          !metahead::portrait::FiniteLightPosition(Vec{0,std::numeric_limits<float>::quiet_NaN(),0}),
          "invalid tracking position would reach scene-light registration");
    check(InPersistentLightRange(Vec{4000,0,100},eye,false) &&
          !InPersistentLightRange(Vec{4500,0,100},eye,false) && InPersistentLightRange(Vec{4500,0,100},eye,true) &&
          !InPersistentLightRange(Vec{5200,0,100},eye,true),"distant pinned actor lifecycle or range hysteresis");
    struct Actor {
        Vec position; const Cell* cell; int* mesh; bool disabled=false,deleted=false; int* arms=nullptr;
        bool IsDisabled() const { return disabled; }
        bool IsDeleted() const { return deleted; }
        const Cell* GetParentCell() const { return cell; }
        Vec GetPosition() const { return position; }
        int* Get3D(bool firstPerson) const { return firstPerson ? arms : mesh; }
    };
    int meshA=1,meshB=2;
    Actor pinned{{0,0,100},&indoor,&meshA},player{{0,0,100},&indoor,&meshB};
    auto active=[&](Actor& actor,bool selected) {
        return metahead::portrait::LightOwnerInScene(&actor,player.cell,eye,selected,&actor==&player,true)
            ? metahead::portrait::LightOwnerModel(actor,actor.Get3D(false),selected,&actor==&player) : nullptr;
    };
    check(active(pinned,false)==&meshA && active(player,true)==&meshB,"separate active actor roots");
    int playerArms=3;
    player.mesh=nullptr; player.arms=&playerArms;
    check(active(player,false)==&playerArms && !active(player,true),"1st-person player gameplay or studio root");
    pinned.mesh=nullptr; pinned.arms=&playerArms;
    check(!active(pinned,false),"NPC light used player first-person mesh");
    player.mesh=&meshB; pinned.mesh=&meshA;
    pinned.cell=&otherRoom;
    check(!active(pinned,false) && !active(pinned,true) && active(player,true)==&meshB,"hidden indoor 3D still emits");
    pinned.cell=&field; player.cell=&nextField; pinned.position={6000,0,100};
    check(!active(pinned,false) && active(pinned,true)==&meshA,"far owner release or intentional photo target");
    pinned.position=eye; pinned.cell=&otherWorld;
    check(!active(pinned,false),"other world lights same actor-space coordinates");
    pinned.cell=&field;
    check(active(pinned,false)==&meshA,"returning owner did not recover");
    pinned.mesh=nullptr;
    check(!active(pinned,false),"unloaded target substituted a player lamp");
    pinned.mesh=&meshA; pinned.deleted=true;
    check(!active(pinned,false) && active(player,false)==&meshB,"deleted NPC retained lamps or affected the player");
    const Vec head{10,20,50};
    const auto atFront=metahead::portrait::SceneLampPositions(head,Vec{10,-20,50},lamps);
    const auto overhead=metahead::portrait::SceneLampPositions(head,Vec{10,20,150},lamps);
    const auto atSide=metahead::portrait::SceneLampPositions(head,Vec{80,20,100},lamps);
    check(std::abs(atFront[0].x-head.x-lamps[0].offset[0])<.001f &&
          std::abs(atFront[0].y-head.y+lamps[0].offset[1])<.001f && overhead[0].x==atFront[0].x &&
          std::abs(atSide[0].x-head.x-lamps[0].offset[1])<.001f,"historical camera-relative rig placement");
    cfg.intensity=cfg.fillIntensity=cfg.rimIntensity=0;
    check(!cfg.EmitsLight(),"zero gains should not report missing scene lights");
}
void checkStagePhoto(ID3D11Device* device,ID3D11DeviceContext* context) {
    // Native-sized checkerboard catches accidental blurred-source substitution or a darkened frame edge.
    D3D11_TEXTURE2D_DESC d{};
    d.Width=1600; d.Height=1200; d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    d.MipLevels=1; d.ArraySize=1; d.SampleDesc.Count=1; d.Usage=D3D11_USAGE_DEFAULT;
    std::vector<uint32_t> pixels(d.Width*d.Height);
    for (unsigned y=0;y<d.Height;++y) for (unsigned x=0;x<d.Width;++x)
        pixels[y*d.Width+x]=(x+y)%2 ? 0xFFDDDDDDu : 0xFF161616u;
    D3D11_SUBRESOURCE_DATA data{pixels.data(),d.Width*4,0};
    ComPtr<ID3D11Texture2D> src;
    check(SUCCEEDED(device->CreateTexture2D(&d,&data,&src)),"Sharp scene fixture");
    metahead_fw::StagePortrait photo;
    check(metahead_fw::ReadStagePortrait(device,context,src.Get(),.5f,photo) && photo.dimension==672,"Capture at native crop size");
    for (size_t i=0;i<photo.pixels.size();i+=4) {
        auto x=(i/4)%photo.dimension, y=(i/4)/photo.dimension;
        check(photo.pixels[i]==((x+y)%2 ? 0xDD : 0x16) && photo.pixels[i+3]==255,"Photo vignette or checker blur");
    }
    std::fill(pixels.begin(),pixels.end(),0u);
    context->UpdateSubresource(src.Get(),0,nullptr,pixels.data(),d.Width*4,0);
    check(!metahead_fw::ReadStagePortrait(device,context,src.Get(),.5f,photo),"Reject black UI render layer");
    std::cout<<"portrait_native_crop=672x672 checker=exact black_layer=rejected\n";
}

void checkExtensionCatalog(const metahead_fw::MultiPackRegistry& registry) {
    std::vector<std::function<void()>> tasks;
    std::vector<MHS_Result> receipts;
    std::atomic<unsigned> pending=0;
    MHS_Request async{}; async.size=sizeof(async); async.operation=MHS_LIST_PACK;
    auto complete=[](const MHS_Result* r,void* ctx){static_cast<std::vector<MHS_Result>*>(ctx)->push_back(*r);};
    bool current=true;
    auto submit=[&](){
        return metahead_sdk::Submit(&async,complete,&receipts,true,pending,
            [&](auto task){tasks.emplace_back(std::move(task));},
            [&](const auto& query,auto& result){
                if (!current) result.status=MHS_SAVE_CHANGED;
                else metahead_sdk::QueryCatalog(registry,query,result);
            });
    };
    for (int i=0;i<64;++i) check(submit()==MHS_OK,"SDK queue admission");
    check(submit()==MHS_BUSY && receipts.empty(),"SDK saturation and deferred callbacks");
    async.index=0xffffffffu; tasks.front()();
    check(receipts.size()==1 && receipts.back().total==registry.entries.size() &&
        receipts.back().status==(registry.entries.empty()?MHS_NOT_FOUND:MHS_OK),"SDK owns its queued arguments");
    current=false;
    for (size_t i=1;i<tasks.size();++i) tasks[i]();
    check(receipts.size()==64 && receipts.back().status==MHS_SAVE_CHANGED && pending.load()==0,"SDK cancellation on a new save");
    MHS_Request q{}; q.size=sizeof(q); q.operation=MHS_LIST_PACK;
    for (const auto& pack:registry.entries) {
        MHS_Result result{}; metahead_sdk::QueryCatalog(registry,q,result);
        check(result.pack==pack.packId && result.total==registry.entries.size(),"SDK pack enumeration");
        MHS_Request part{}; part.operation=MHS_LIST_PART; metahead_sdk::CopySdkText(part.pack,pack.packId);
        for (unsigned k=0;k<=MHS_BEARD;++k) {
            part.part=k; part.index=0;
            MHS_Result item{}; metahead_sdk::QueryCatalog(registry,part,item);
            metahead_fw::ActorCustomizationState state{}; state.ApplyPackDefaults(pack,true); state.metaHeadEnabled=true;
            if (item.total) {
                metahead_sdk::CopySdkText(part.key,item.key);
                check(metahead_sdk::SelectPart(registry,part,state),"SDK stable-key selection");
            }
            part.index=item.total; metahead_sdk::QueryCatalog(registry,part,item);
            check(item.status==MHS_NOT_FOUND,"SDK end of part list");
            part.key[0]=0; check(metahead_sdk::SelectPart(registry,part,state),"SDK explicit remove");
            metahead_sdk::CopySdkText(part.key,std::string("unknown:groom"));
            check(!metahead_sdk::SelectPart(registry,part,state),"SDK reject missing groom");
        }
        ++q.index;
    }
    MHS_Result end{};metahead_sdk::QueryCatalog(registry,q,end);
    check(end.status==MHS_NOT_FOUND && end.total==registry.entries.size(),"SDK end of catalog");
}
struct FakeGraph {
    using Handle=int;
    std::vector<int> children;
    auto nodes() const { return children; }
    void removeIfAttached(int n) { std::erase(children,n); }
    void restoreIfVacant(int n) {
        if (std::find(children.begin(),children.end(),n)==children.end()) children.push_back(n);
    }
};
static size_t privateBytes() {
    PROCESS_MEMORY_COUNTERS_EX mem{};
    GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem),sizeof(mem));
    return mem.PrivateUsage;
}
void replay() {
    using namespace metahead_fw;
    ActorCustomizationState original{}, first{}, second{};
    original.metaHeadEnabled=false;
    first.packId="A";
    second.packId="B";
    StudioUiStateBridge bridge;
    bridge.PushStateEditFromRender(20,first,false,7);
    const auto request=bridge.PushPackCheckboxFromRender(20,"B",true,second,7);
    bridge.PushStateEditFromRender(20,first,true,7);
    check(request && !bridge.PushPackCheckboxFromRender(20,"A",true,first,7),"Pending head request cannot be overwritten");
    auto batch=bridge.DrainCommandsOnMain();
    check(batch.hasPackCheckboxCmd && !batch.hasStateEdit && batch.packCheckboxRequest==request,
        "Earlier and later stale same-reference edits cannot overwrite a head request");
    bridge.PushPackCheckboxFromRender(20,"B",true,second,7);
    bridge.PushStateEditFromRender(21,first,false,7);
    batch=bridge.DrainCommandsOnMain();
    check(batch.CanCommitEdit(7,first) && !batch.CanCommitEdit(8,first) && !batch.CanCommitEdit(7,second),
        "Independent edit preserved; reject stale receipts and unmatched pack selection");
    auto otherGroom=first;
    otherGroom.externalHairEditorID="anotherMesh";
    check(!batch.CanCommitEdit(7,otherGroom),"Groom selector differences must use the scene transaction");
    StudioUiSnapshot published{};
    published.headActionRequest=request;
    bridge.PublishSnapshotFromMain(published);
    auto snapshot=bridge.ReadSnapshotPtrForRender();
    struct TestButton {
        enum class Device { Keyboard, Gamepad, Mouse };
        Device device;
        std::uint32_t code;
        bool down;
        Device GetDevice() const { return device; }
        std::uint32_t GetIDCode() const { return code; }
        bool IsDown() const { return down; }
    };
    using Device=TestButton::Device;
    using Action=FrameworkConfig::GameplayShortcut;
    FrameworkConfig config;
    auto shortcut=[&](Device dev,std::uint32_t code,bool down=true,bool ctrl=false) {
        return config.GameplayButton(TestButton{dev,code,down},Device::Keyboard,ctrl,false,false);
    };
    for (const auto code : {0x0020u,0x0080u,0x003Cu,0x0044u,0x0057u,0x0080u,0x0020u}) {
        check(shortcut(Device::Gamepad,code)==Action::None && shortcut(Device::Gamepad,code,false)==Action::None,
              "controller presses and releases go to gameplay");
    }
    check(shortcut(Device::Keyboard,0x3c)==Action::OpenStudio && shortcut(Device::Keyboard,0x3c,false)==Action::None &&
          shortcut(Device::Keyboard,0x3c,true,true)==Action::None && shortcut(Device::Mouse,0x3c)==Action::None,
          "default Studio key is keyboard-only on press with matching modifiers");
    for (auto code:{0x2au,0x36u}) for (bool down:{false,true}) for (bool shift:{false,true})
        check(config.GameplayButton(TestButton{Device::Keyboard,code,down},Device::Keyboard,false,false,shift)==Action::None,
            "Shift alone must pass to the game");
    check(shortcut(Device::Keyboard,0x57)==Action::None,"Missing INI must not capture F11");
    config.enableQuickFunctionKeys=true;
    config.studioHotkeyDIK=0x20;
    config.studioHotkeyCtrl=true;
    check(shortcut(Device::Gamepad,0x20,true,true)==Action::None && shortcut(Device::Keyboard,0x20,true,true)==Action::OpenStudio &&
          shortcut(Device::Keyboard,0x44)==Action::None && shortcut(Device::Keyboard,0x57)==Action::RefreshSkin,
          "saved keyboard binding remains usable with colliding controller codes");
    config.diagnosticKey={.dik=0x44u,.vk=0x79u,.ctrl=true};
    check(shortcut(Device::Keyboard,0x44,true,true)==Action::Capture &&
          shortcut(Device::Keyboard,0x44)==Action::None && shortcut(Device::Keyboard,0x44,false,true)==Action::None &&
          shortcut(Device::Gamepad,0x44,true,true)==Action::None,"opt-in diagnostic shortcut honours device, edge and modifiers");
    bridge.PushHotkeyChangeFromRender({0x3Bu,0x70u,false,false,false});
    check(bridge.ReadSnapshotPtrForRender()==snapshot && bridge.DrainCommandsOnMain().hasHotkeyChange,
        "Recording a hotkey leaves the main-thread acknowledgement intact");
    {
        ActorCustomizationState brows,untouched,restored;
        const auto initial=brows.ComputeGeometryHash();
        brows.browFit.z=.45f; brows.browFit.scale=1.15f; brows.browFit.roll=12.f;
        const auto before=untouched.browFit;
        std::vector<agy_m3::Vec3> pts{{-2,0,0},{2,0,0}};
        brows.browFit.apply(pts,{0,0,0});
        check(std::abs((pts[0].z+pts[1].z)*.5f-.45f)<1e-5f && pts[0].z>pts[1].z && brows.ComputeGeometryHash()!=initial,
            "brow scaling, translation and rotation reach both sides");
        std::string err;
        check(DeserializeActorStateFromJson(SerializeActorStateToJson(brows),restored,err) && restored.browFit==brows.browFit &&
            untouched.browFit==before,"brow co-save data isolated by reference");
        check(DeserializeActorStateFromJson("{}",restored,err) && restored.browFit==before,"pre-fit save restores identity brow frame");
    }
    StudioEditHistory history;
    history.WaitForHead(request,StudioHistoryAction::edit,original);
    check(!history.FinishHead(request+1,true) && history.undoStack.empty(),"Ignore uncorrelated head acknowledgement");
    check(history.FinishHead(request,false) && history.undoStack.empty(),"Rejected initial equip leaves history unchanged");
    history.WaitForHead(request+1,StudioHistoryAction::edit,original);
    history.FinishHead(request+1,true);
    history.WaitForHead(request+2,StudioHistoryAction::edit,first);
    history.FinishHead(request+2,false);
    check(history.undoStack.size()==1 && !history.undoStack.back().metaHeadEnabled && history.redoStack.empty(),
        "Failed A-to-B replacement retains A's prior undo history");
    history.WaitForHead(request+3,StudioHistoryAction::undo,first);
    history.FinishHead(request+3,false);
    check(history.undoStack.size()==1 && history.redoStack.empty(),"Failed undo preserves both stacks");
    history.WaitForHead(request+4,StudioHistoryAction::undo,first);
    history.FinishHead(request+4,true);
    check(history.undoStack.empty() && history.redoStack.back().packId=="A","Successful restore records redo");
    history.WaitForHead(request+5,StudioHistoryAction::redo,original);
    history.FinishHead(request+5,true);
    check(history.undoStack.size()==1 && history.redoStack.empty(),"Redo moves history only after native acceptance");
    FakeGraph a{{11,12,13}}, b{{21,22,23}};
    // Two references share the same immutable NPC record and have distinct overhaul geometries.
    metahead::SceneReceipt<int> lease,other;
    auto equip=[](FakeGraph& graph,auto& receipt,int first,bool success) {
        return metahead::editReference(graph,receipt,[&]{
            graph.children={first,first+1}; return success;
        },[&]{return graph.children.size()==2;});
    };
    check(equip(a,lease,31,true) && b.children==std::vector<int>{21,22,23},"Shared-base isolation");
    check(!equip(a,lease,41,false) && a.children==std::vector<int>{31,32},"Partial graft rollback");
    metahead::HairMotionInterval motion;
    motion.observe(.08f,.05f,.01f,2.f,.12f);    // stationary receiver, tip moved
    motion.observe(.08f,.04f,.01f,.05f,.001f);  // stationary receiver and tip
    motion.observe(.08f,1.0f,0.f,8.f,.6f);     // running the joint during a turn
    motion.observe(1.3f,.04f,0.f,40.f,7.f);    // loading gap
    motion.observe(.08f,0.f,150.f,30.f,6.f);   // teleport
    check(motion.quietSamples==2 && motion.quietSteps==1 && motion.drivenSamples==1 && motion.responseSamples==1 &&
          motion.quietMaxDegrees==2.f && motion.quietMaxTravel==.12f,"same-interval idle hair observation");
    metahead::HairRecoveryHistory movingHair,stuckHair;
    metahead::HairMotionInterval rest;
    for (int i=0;i<7;++i) rest.observe(.25f,0.f,0.f,3.f,.15f);
    check(!rest.settledSamples,"Do not count a freshly stopped tip as steady-state jitter");
    rest.observe(.25f,0.f,0.f,.01f,.001f);
    rest.observe(.25f,.01f,0.f,2.f,.1f);
    rest.observe(.5f,0.f,0.f,5.f,1.f);
    rest.observe(.25f,0.f,0.f,3.f,.2f);
    check(rest.settledSamples==2 && rest.settledSteps==1 && rest.settledMaxDegrees==2.f &&
          rest.settledMaxTravel==.1f,"Continuous two-second quiet gate resets across gaps");
    auto rigidWindow=motion;
    rigidWindow.drivenSamples=3;
    rigidWindow.responseSamples=0;
    auto responding=rigidWindow;
    responding.responseSamples=2;
    check(!movingHair.request(responding,true,false,false,91,105.f,5.f,.6f) &&
          !movingHair.request(rigidWindow,true,false,false,91,105.f,.05f,.025f),
          "Reopening the menu on an already driven hairstyle cannot reset its simulation");
    check(!stuckHair.request(motion,true,false,false,91,105.f,.05f,.025f) &&
          !stuckHair.request(rigidWindow,false,false,false,91,105.f,.05f,.025f) &&
          stuckHair.request(rigidWindow,true,false,false,91,105.f,.05f,.025f) &&
          !stuckHair.request(rigidWindow,true,false,false,91,105.f,.05f,.025f),
          "The independent hairstyle can recover only once after a continuous moving trial");
    check(metahead::retryRigidHair(false,false,false,91,105.50f,.05f,.025f) &&
          metahead::retryRigidHair(false,false,false,100,88.15f,.05f,.027f),
          "Both recorded Ashley samples must enter the single reskin recovery");
    check(!metahead::retryRigidHair(false,false,false,12,29.39f,36.60f,10.898f),
          "Running BDOR simulation must stay active");
    check(metahead::retryRigidHair(false,false,false,12,8.f,.5f,.04f) &&
          !metahead::retryRigidHair(false,false,false,12,8.f,.501f,.04f) &&
          !metahead::retryRigidHair(false,false,false,12,8.f,.5f,.041f),
          "Identical joint-space thresholds at capture and recovery");
    check(!metahead::retryRigidHair(true,false,false,12,8.f,.05f,.027f) &&
          !metahead::retryRigidHair(false,true,false,12,8.f,.05f,.027f) &&
          !metahead::retryRigidHair(false,false,true,12,8.f,.05f,.027f) &&
          !metahead::retryRigidHair(false,false,false,11,8.f,.05f,.027f) &&
          !metahead::retryRigidHair(false,false,false,12,7.9f,.05f,.027f),
          "No rescan after retry, in first person, with occupied hair slots or insufficient motion");
    for (int failAt=0;failAt<3;++failAt) {
        const bool committed=metahead::editReference(a,lease,[&]{
            // Model an AE skin callback failing after reattaching one pending
            // part. Detached siblings are invisible to provider mesh lookup.
            a.children.clear();
            for (int i=0;i<3;++i) {
                a.children.push_back(70+i);
                if (i==failAt) return false;
            }
            return true;
        },[]{return true;});
        check(!committed && a.children==std::vector<int>{31,32} && b.children==std::vector<int>{21,22,23},
              "Single-part physics failure preserves both actors");
    }
    check(equip(b,other,51,true),"Second instance equip");
    a.children.push_back(199); lease.restore(a);lease={};
    std::sort(a.children.begin(),a.children.end());
    check(a.children==std::vector<int>{11,12,13,199} && b.children==std::vector<int>{51,52},"Restore preserves foreign changes");
    other.restore(b);other={};
    check(b.children==std::vector<int>{21,22,23},"Independent restore");
    a.children={11,12,13};
    std::vector<double> us;us.reserve(5000);
    const auto mem=privateBytes();
    for(int i=0;i<5000;++i){
        auto t=Clock::now();
        check(equip(a,lease,31,true),"Stress equip");
        lease.restore(a);lease={};
        check(a.children==std::vector<int>{11,12,13} && lease.installed.empty(),"Retained reference");
        us.push_back(std::chrono::duration<double,std::micro>(Clock::now()-t).count());
    }
    std::sort(us.begin(),us.end());
    std::cout<<"reference_replay cycles=5000 p95_us="<<us[4750]<<" private_bytes_before="<<mem
             <<" private_bytes_after="<<privateBytes()<<" owned_nodes_after=0\n";
}
std::vector<std::uint8_t> readFile(const fs::path& f) {
    std::ifstream in(f,std::ios::binary|std::ios::ate);
    if(!in)return {};
    auto n=in.tellg();if(n<=0 || n>256*1024*1024)return {};
    std::vector<std::uint8_t> bytes(static_cast<size_t>(n));
    in.seekg(0);in.read(reinterpret_cast<char*>(bytes.data()),n);
    return in?bytes:std::vector<std::uint8_t>{};
}
auto pixels(ID3D11Device* dev,ID3D11DeviceContext* ctx,ID3D11Texture2D* texture) {
    D3D11_TEXTURE2D_DESC d{};texture->GetDesc(&d);
    d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.BindFlags=0;d.MiscFlags=0;d.MipLevels=1;
    ComPtr<ID3D11Texture2D> staging;
    check(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&staging)),"GPU staging");
    ctx->CopySubresourceRegion(staging.Get(),0,0,0,0,texture,0,nullptr);
    D3D11_MAPPED_SUBRESOURCE m{};check(SUCCEEDED(ctx->Map(staging.Get(),0,D3D11_MAP_READ,0,&m)),"GPU readback");
    const bool rgba=d.Format==DXGI_FORMAT_R8G8B8A8_UNORM || d.Format==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || d.Format==DXGI_FORMAT_R8G8B8A8_TYPELESS;
    size_t row=rgba ? size_t(d.Width)*4 : ((size_t(d.Width)+3)/4)*16;
    size_t rows=rgba ? d.Height : (size_t(d.Height)+3)/4;
    std::vector<std::uint8_t> bytes(row*rows);
    for(size_t y=0;y<rows;++y)std::memcpy(bytes.data()+row*y,static_cast<const char*>(m.pData)+m.RowPitch*y,row);
    ctx->Unmap(staging.Get(),0);return bytes;
}
#include "actor_skin_capture.h"
#include "../src/metahead-framework/headwear_fit.h"
static void neckProfiles(const agy_m3::CanonicalGeometryPack& pack,const fs::path& dir,const std::string& gender) {
    int tested=0;
    for(const auto& f:fs::directory_iterator(dir)){
        const auto name=f.path().filename().string();
        if(f.path().extension()!=".ring" || !name.starts_with(gender+"-")) continue;
        auto buffer=readFile(f.path());
        std::array<agy_m3::Vec3,26> ring{},inward{};
        static_assert(sizeof(ring)==26*3*sizeof(float));
        check(buffer.size()==2*sizeof(ring),"Invalid body profile");
        std::memcpy(ring.data(),buffer.data(),sizeof(ring));
        std::memcpy(inward.data(),buffer.data()+sizeof(ring),sizeof(inward));
        std::vector<agy_m3::Vec3> loop(ring.begin(),ring.end());
        check(metahead_fw::IsAnatomicalCollarRingValid(loop,pack.collarHeadRest),"Rejected real anatomical collar");
        auto kink=loop;
        kink[0].z+=3.5f;
        kink[1].z-=3.5f;
        const bool usable=metahead_fw::IsAnatomicalCollarRingValid(kink,pack.collarHeadRest);
        check(!usable,"Counterbalanced local collar spikes reached the head weld");
        metahead_fw::LiveCollarHistory history;
        using Source=metahead_fw::CollarSource;
        const auto measured=history.Measure(loop);
        check(history.Choose(true,false,name,0,measured,{})==Source::Live,"Healthy source unavailable");
        history.lastMesh=name;
        check(history.Choose(usable,true,name,100,{},measured)==Source::CachedLive,"Discarded verified same-body collar");
        check(history.Choose(usable,false,name,200,{},{})==Source::Fallback,"Reused an unrelated cached collar");
        for(auto& p:loop)p.z+=10.f;
        check(!metahead_fw::IsAnatomicalCollarRingValid(loop,pack.collarHeadRest),"High armor cutout selected as neck skin");
        for(auto& p:loop)p.z-=20.f;
        check(!metahead_fw::IsAnatomicalCollarRingValid(loop,pack.collarHeadRest),"Low neckline selected as neck skin");
        float gap=0,protectedDrift=0,shellMotion=0;
        float travel=0.f;
        std::array<bool,26> visited{};
        for(float sign:{-1.f,0.f,1.f}){
            std::array<float,24> weights{};weights[1]=sign;weights[2]=sign;
            std::vector<std::vector<agy_m3::Vec3>> result;
            agy_m3::EvaluateMultiPartGeometry(pack,&ring,&inward,weights,result);
            // A length change moves the entire cranium while the body owns
            // the collar. Use the rigid eye as an independent moving landmark.
            const auto headShift=result.at(1).at(0)-pack.parts[1].restPos.at(0);
            check(std::abs(headShift.x)<.00002f && std::abs(headShift.y)<.00002f,
                  "Neck slider moved the eyes sideways");
            if (sign!=0.f) {
                check(sign*headShift.z>.5f && sign*headShift.z<2.f,"Neck slider did not move the head in its chosen direction");
                travel+=sign*headShift.z;
            }
            const auto support=agy_m3::MakeNeckHairSupport(pack,ring,sign);
            agy_m3::Vec3 root{support.cx+2.f,support.cy,support.floor+15.f};
            const auto originalRoot=root;
            support.Apply(root);
            check(agy_m3::Length(root-originalRoot)<1e-6f,"Neck support moved a crown-level hair root");
            if(sign<0.f) {
                check(std::abs(support.shift-headShift.z)<.00002f,"Hair and eye moved by different neck lengths");
                agy_m3::Vec3 tip{support.cx+3.f,support.cy,support.floor+support.shift};
                support.Apply(tip);
                check(std::abs(tip.z-support.floor)<.00002f && tip.x>support.cx+3.f,
                      "Hair ends did not slide over the shortening neck's shoulders");
            }
            for(size_t i=0;i<pack.renderVertexClass.size();++i){
                auto cl=pack.renderVertexClass[i];
                if(cl>=1000 && cl<1026){
                    visited[cl-1000]=true;
                    gap=std::max(gap,agy_m3::Length(result[0][i]-ring[cl-1000]));
                }else{
                    const auto delta=result[0][i]-pack.parts[0].restPos[i];
                    if(cl<0)protectedDrift=std::max(protectedDrift,agy_m3::Length(delta-headShift));
                    else shellMotion=std::max(shellMotion,agy_m3::Length(delta));
                }
            }
        }
        std::cout<<"neck "<<name<<" seam_max="<<gap<<" protected_shape_error="<<protectedDrift<<" shell_motion="<<shellMotion<<" travel_minus1_plus1="<<travel<<"\n";
        check(std::all_of(visited.begin(),visited.end(),[](auto hit){return hit;}),"Incomplete collar cycle");
        check(gap<.0001f && protectedDrift<.00002f && shellMotion>.001f && shellMotion<4.f,"Body collar, cervical range or rigid face mismatch");
        ++tested;
    }
    check(tested>0,"No body profile tested");
}
static size_t videoBytes(ID3D11Device* dev){
    ComPtr<IDXGIDevice> dx;ComPtr<IDXGIAdapter> adapter;ComPtr<IDXGIAdapter3> stats;
    DXGI_QUERY_VIDEO_MEMORY_INFO mem{};
    if(FAILED(dev->QueryInterface(IID_PPV_ARGS(&dx))) || FAILED(dx->GetAdapter(&adapter)) ||
       FAILED(adapter.As(&stats)) || FAILED(stats->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&mem)))return 0;
    return static_cast<size_t>(mem.CurrentUsage);
}
#include "headwear_probe.h"
#include "actor_neck_probe.h"
#include "fitted_collar_replay.h"
#include "neck_pose_stream.h"
#include "groom_pigment.h"
#include "crowd_atlas.h"
#include "appearance_gpu.h"
#include "installed_makeup_layers.h"
#include "resource_slots.h"
#include "original_lifecycle.h"

// Text fixture in head-bone coordinates. Python independently evaluates the reference pose and skins both NIFs.
int replayStudioTurn(const fs::path& input, const fs::path& output) {
    std::ifstream in(input);
    std::ofstream out(output);
    check(in.good() && out.good(), "Could not open Studio turn fixture");
    out.precision(9);
    agy_m3::CanonicalGeometryPack pack;
    for (auto& bone : pack.restBones) bone = agy_m3::Mat4::Identity();
    // Yaw from the game's look target may arrive one frame after the drag.
    // Multiple draw passes must reuse the start pose until release or actor change.
    agy_m3::StudioTurnBasis basis;
    auto original = agy_m3::RotZMat3(.12f);
    auto neckBase = original, headBase = original;
    basis.Sample(true, neckBase, headBase);
    for (unsigned frame = 0; frame < 32; ++frame) {
        neckBase = headBase = agy_m3::RotZMat3(.5f);
        basis.Sample(true, neckBase, headBase);
        check(neckBase.m[0][0] == original.m[0][0] && headBase.m[0][1] == original.m[0][1], "Look tracking fed back into drag");
    }
    auto latest = agy_m3::RotZMat3(.25f);
    neckBase = headBase = latest;
    basis.Sample(false, neckBase, headBase);
    check(!basis.active && neckBase.m[0][0] == latest.m[0][0], "Release must return to animation");
    basis.Sample(true, neckBase, headBase);
    check(basis.head.m[0][1] == latest.m[0][1], "New drag must capture fresh pose");
    float yaw, pitch, heading;
    while (in >> yaw >> pitch >> heading) {
        agy_m3::Mat3 spine, neck, head;
        agy_m3::Vec3 pivot, top;
        for (auto matrix : {&spine, &neck, &head}) {
            for (auto& row : matrix->m) for (auto& value : row) in >> value;
        }
        in >> pivot.x >> pivot.y >> pivot.z >> top.x >> top.y >> top.z;
        check(!in.fail(), "Incomplete Studio turn fixture");
        auto old = agy_m3::SolveStudioHeadPose(pack, spine, neck, pivot, head, top, yaw, pitch, heading);
        auto pose = agy_m3::StudioTurnFromAnimation(neck, head, pivot, top, yaw, pitch, heading);
        for (const auto& result : {old, pose}) {
            for (auto matrix : {result.newNeckWorldRot, result.newHeadWorldRot}) {
                for (auto& row : matrix.m) for (auto value : row) out << value << ' ';
            }
            auto p = result.newHeadWorldPos;
            out << p.x << ' ' << p.y << ' ' << p.z << ' ';
        }
        out << '\n';
    }
    check(in.eof() && out.good(), "Could not finish Studio turn replay");
    return 0;
}

#include "gameplay_frame_window.h"
#include "face_detail_sampling.h"
#include "receiver_skin_recovery.h"
#include "receiver_material_replay.h"
#include "skin_flow_replay.h"

static int checkCosaveCapacity(const fs::path& fixture) {
    using namespace metahead_fw;
    using Map = std::unordered_map<std::uint32_t, ActorCustomizationState>;
    auto input = readFile(fixture);
    auto identity = [](std::uint32_t id, std::uint32_t& mapped) { mapped = id; return true; };
    Map one;
    check(DeserializeActorMapFromCosaveBlob(input.data(), input.size(), one, identity) && one.size() == 1,
          "Historical single-actor record missing");
    const auto& appearance = one.begin()->second;
    Map roster;
    for (std::uint32_t i = 1; i <= kMaxCosaveActors; ++i) roster.emplace(i, appearance);
    auto blob = SerializeActorMapToCosaveBlob(roster);
    check(blob.size() > 16u * 1024u * 1024u && blob.size() <= kMaxCosaveRecordBytes, "Large legal record needed");
    std::size_t offset = 0, available = blob.size();
    std::uint32_t maxRead = 0;
    auto stream = [&](void* dst, std::uint32_t bytes) {
        if (bytes > available - offset) return false;
        std::memcpy(dst, blob.data() + offset, bytes);
        offset += bytes;
        maxRead = std::max(maxRead, bytes);
        return true;
    };
    Map loaded;
    check(ReadActorMapFromCosaveRecord(blob.size(), stream, loaded, identity) && loaded.size() == roster.size() &&
          maxRead <= kMaxCosaveActorBytes && offset == blob.size(), "Bounded streaming did not restore all actors");
    check(SerializeActorStateToJson(loaded.at(1), "", true) == SerializeActorStateToJson(appearance, "", true),
          "Player appearance changed in large record");
    const auto marker = one.begin()->first;
    auto previous = one;
    offset = 0;
    available = blob.size() - 1;
    check(!ReadActorMapFromCosaveRecord(blob.size(), stream, previous, identity) && previous.size() == 1 &&
          previous.contains(marker), "Short final read partially replaced prior actors");
    offset = 0;
    check(!ReadActorMapFromCosaveRecord(kMaxCosaveRecordBytes + 1u, stream, previous, identity) && offset == 0,
          "Oversized record should be rejected before reading");
    for (auto magic : {kCosaveBlobMagicLegacyV6, kCosaveBlobMagicLegacyV7, kCosaveBlobMagicLegacyV8, kCosaveBlobMagic}) {
        std::memcpy(input.data(), &magic, sizeof(magic));
        check(DeserializeActorMapFromCosaveBlob(input.data(), input.size(), loaded, identity) && loaded.contains(marker),
              "Historical record version unreadable");
    }
    {
        auto unreadable=SerializeActorMapToCosaveBlob(one);
        // A structurally complete record can still contain invalid appearance JSON.
        unreadable[20]='!';
        auto existing=one;
        check(!DeserializeActorMapFromCosaveBlob(unreadable.data(),unreadable.size(),existing,identity)
              && existing.size()==one.size() && existing.contains(marker),"Unreadable actor JSON silently discarded saved state");
    }
    // Player FormID 0x14 must be serialized first so capping at kMaxCosaveActors never drops the player.
    {
        Map oversized;
        for (std::uint32_t i = 0x100; i < 0x100 + kMaxCosaveActors + 16; ++i) oversized.emplace(i, appearance);
        oversized.emplace(0x14u, appearance);
        auto capped = SerializeActorMapToCosaveBlob(oversized);
        Map restored;
        check(DeserializeActorMapFromCosaveBlob(capped.data(), capped.size(), restored, identity) &&
              restored.size() == kMaxCosaveActors && restored.contains(0x14u),
              "Player 0x14 must be prioritized when serializing more than kMaxCosaveActors actors");
    }
    // Future preset schema "/7" must NOT be downgraded as legacy v5.
    {
        ActorCustomizationState future{};
        future.browOpacity = 0.72f;
        future.builtinDecalSlot = 1u;
        future.builtinDecalAlpha = 0.65f;
        std::string js = SerializeActorStateToJson(future, "future", false);
        const auto pos = js.find("agy-metahead-preset/6");
        check(pos != std::string::npos, "Preset schema marker missing");
        js.replace(pos, std::strlen("agy-metahead-preset/6"), "agy-metahead-preset/7");
        ActorCustomizationState parsed{};
        std::string parsedName;
        check(DeserializeActorStateFromJson(js, parsed, parsedName, false) &&
              std::abs(parsed.browOpacity - 0.72f) < 1e-3f &&
              parsed.builtinDecalSlot == 1u && std::abs(parsed.builtinDecalAlpha - 0.65f) < 1e-3f,
              "Future preset schema /7 was downgraded as legacy v5");
    }
    std::cout << "actors=" << roster.size() << " record_bytes=" << blob.size() << " largest_read=" << maxRead
              << " truncated_rollback=PASS oversized_rejected=PASS ACT6_ACT7_ACT8_ACT9=PASS player_first=PASS future_preset=PASS\n";
    return 0;
}

#include "studio_stability.h"
#include "studio_draw_replay.h"

static void checkProtocolAndSafetyHardening() {
    using namespace metahead_fw;
    PackRegistryEntry parsed{};
    std::string why;
    const std::string embeddedZero("{}", 2);
    check(!ParseSinglePackJson(embeddedZero + '\0' + "trailing", parsed, "a", &why) &&
          why.find("zero byte") != std::string::npos, "Manifest terminator hid trailing data");
    check(!ParseSinglePackJson(std::string("{\"author\":\"") + char(0xff) + "\"}", parsed, "a", &why) &&
          why.find("syntax") != std::string::npos, "Invalid author text reached the registry");
    check(!ParseSinglePackJson(R"({"pack_id":"good\u0000bad"})",parsed,"a",&why) && why.find("zero byte")!=why.npos,
        "Escaped zero truncated pack id");
    check(!ParseSinglePackJson(R"({"a\u0000b":7})",parsed,"a",&why) && why.find("zero byte")!=why.npos,"Escaped zero in key");
    check(!ParseSinglePackJson("\xEF\xBB\xBF" R"({"schema":"metahead-pack/7","pack_id":"test","requires":{"future":true}})",
        parsed,"test",&why) && why.find("Unknown mandatory")!=why.npos,"Unknown mandatory requirement or BOM");
    ActorCustomizationState state{};
    state.browOpacity=.67f;
    for (const auto& corrupt:std::vector<std::string>{R"({"name":"a\u0000b"})","{\"a\":0,\"a\":1}",
            std::string("{}")+'\0'+"z",std::string("{\"a\":\"")+char(0xff)+"\"}"})
        check(!DeserializeActorStateFromJson(corrupt,state,why) && state.browOpacity==.67f,"Invalid preset changed actor");
    // Deeply nested JSON must fail cleanly without overflowing the stack.
    {
        std::string deep(120000, '[');
        deep.append(120000, ']');
        check(!ParseSinglePackJson(deep, parsed, "deep", &why) && !why.empty(),
              "Deeply nested JSON must be rejected cleanly");
    }
    // Duplicate JSON keys must be rejected so C++ and Python never pick different values.
    {
        const std::string dup = R"({"schema":"metahead-pack/7","pack_id":"a","pack_id":"b"})";
        check(!ParseSinglePackJson(dup, parsed, "a", &why) && why.find("repeats a key") != std::string::npos,
              "Duplicate JSON keys must be rejected");
    }
    // Windows reserved device names must be rejected for pack IDs and resource nodes.
    for (const char* bad : {"CON", "nul", "AUX", "com1", "LPT9"}) {
        check(!IsSafePackId(bad), "Windows reserved device name must be rejected");
    }
    // Strict hex form IDs: octal/negative/trailing garbage must be rejected.
    {
        rapidjson::Document d;
        d.Parse(R"({"ok":"0x800","ok_int":2048,"octal":"010","neg":"-4294965248","space":" 0x800"})");
        check(ParseJsonLocalFormID(d, "ok") == 0x800u && ParseJsonLocalFormID(d, "ok_int") == 0x800u &&
              ParseJsonLocalFormID(d, "octal") == 0u && ParseJsonLocalFormID(d, "neg") == 0u &&
              ParseJsonLocalFormID(d, "space") == 0u,
              "Form ID parser must accept strict 0x hex and uint only");
    }
    // Config toggle for scene lighting registration defaults true and respects false.
    {
        FrameworkConfig cfg{};
        check(cfg.uiLanguage == "zh", "New installs should start in Chinese");
        for (const char* lang : {"en", "auto", "Chinese", "EN", "zh"}) {
            cfg.LoadFromText(std::string("UILanguage=") + lang);
            const std::string expected = std::string(lang) == "Chinese" ? "zh" : std::string(lang) == "EN" ? "en" : lang;
            check(cfg.uiLanguage == expected, "Explicit Studio language was lost");
        }
        check(cfg.enableSceneLightRegistration, "Scene light registration must default to enabled");
        cfg.LoadFromText("EnableSceneLightRegistration=false\n");
        check(!cfg.enableSceneLightRegistration, "EnableSceneLightRegistration=false must parse");
        cfg.LoadFromText("EnableSceneLightRegistration=true\n");
        check(cfg.enableSceneLightRegistration, "EnableSceneLightRegistration=true must parse");
    }
    // Extension callback exceptions must be caught inside Submit rather than unwinding SKSE's task loop.
    {
        std::atomic<unsigned> pending{0};
        MHS_Request req{};
        req.size = sizeof(req);
        req.operation = MHS_LIST_PACK;
        bool ran = false;
        auto cb = [](const MHS_Result*, void* u) { *static_cast<bool*>(u) = true; throw std::runtime_error("client throw"); };
        const auto rc = metahead_sdk::Submit(
            &req, cb, &ran, true, pending,
            [](auto fn) { fn(); },
            [](const MHS_Request&, MHS_Result& r) { r.status = MHS_OK; });
        check(rc == MHS_OK && ran && pending.load() == 0u, "Extension Submit must catch callback exceptions");
    }
    // 3.5.8 Gender / Race / Weight anatomy provenance, collar gender key, and RaceMenu suspend gate.
    {
        MultiPackRegistry reg;
        PackRegistryEntry fem{}, mal{};
        fem.packId = "diao-chan"; fem.gender = "female"; fem.defaultEquippedHairKey = "diao-chan:hair";
        mal.packId = "default-male"; mal.gender = "male"; mal.defaultEquippedHairKey = "default-male:hair";
        reg.entries = { fem, mal };

        ActorCustomizationState st{};
        st.ApplyPackDefaults(fem, true);
        st.hasCapturedOrigHeadParts = true;
        st.origHeadPartRefs.push_back({"Skyrim.esm", 0x51623u, "FemaleHeadNord"});
        st.hasCapturedOrigHeadMetrics = true;
        st.origHeadMetrics = {11.829f, 16.251f, 3.448f, 112.011f, true, true, 3.192f, {}, 6.843f, {}, 0.f, 0.f, true, {}, 1, 0.0f, "NordRace"};
        // Round-trip provenance through cosave JSON and check legacy saves without provenance stay valid.
        const std::string js = SerializeActorStateToJson(st, "", true);
        ActorCustomizationState rt{};
        std::string err;
        check(DeserializeActorStateFromJson(js, rt, err, true) && rt.hasCapturedOrigHeadMetrics &&
              rt.origHeadMetrics.capturedSex == 1 && rt.origHeadMetrics.capturedRaceId == "NordRace" &&
              std::abs(rt.origHeadMetrics.capturedWeight - 0.0f) < 1e-3f,
              "orig_head_metrics provenance must round-trip through cosave JSON");
        check(OriginalAnatomyMatchesActor(rt.origHeadMetrics, false, "NordRace", 0.0f), "Same sex/race/weight must match");
        check(!OriginalAnatomyMatchesActor(rt.origHeadMetrics, true, "NordRace", 0.0f), "Opposite sex must invalidate anatomy");
        check(!OriginalAnatomyMatchesActor(rt.origHeadMetrics, false, "HighElfRace", 0.0f), "Different race must invalidate anatomy");
        check(!OriginalAnatomyMatchesActor(rt.origHeadMetrics, false, "NordRace", 0.5f), "Weight change must invalidate anatomy");
        HeadAnatomyMetrics legacy{11.8f, 16.2f, 3.45f, 112.0f, true, true, 3.19f, {}, 6.84f, {}, 0.f, 0.f, true};
        check(OriginalAnatomyMatchesActor(legacy, false, "NordRace", 0.5f), "Legacy unknown provenance must remain readable");
        HeadAnatomyMetrics maleFresh{12.414f, 15.686f, 5.383f, 111.916f, true, true, 3.783f, {}, 9.983f, {}, 0.f, 0.f, true, {}, 0, 0.0f, "NordRace"};
        check(CanAdoptOriginalAnatomy(&rt.origHeadMetrics, maleFresh, false), "Opposite-sex fresh measurement must replace stale anatomy");

        // Female -> Male -> Female reconciliation must clear stale anatomy and headpart refs each switch.
        ReconcileActorStateAgainstRegistry(reg, "male", st);
        check(st.packId == "default-male" && st.metaHeadEnabled && !st.hasCapturedOrigHeadMetrics &&
              !st.origHeadMetrics.valid && !st.hasCapturedOrigHeadParts && st.origHeadPartRefs.empty(),
              "Female->Male switch must invalidate female original anatomy and headparts");
        st.hasCapturedOrigHeadMetrics = true;
        st.origHeadMetrics = maleFresh;
        ReconcileActorStateAgainstRegistry(reg, "female", st);
        check(st.packId == "diao-chan" && st.metaHeadEnabled && !st.hasCapturedOrigHeadMetrics && !st.origHeadMetrics.valid,
              "Male->Female switch must invalidate male original anatomy");

        // CollarSourceIdentity must distinguish sex even when pack/outfit/race/skin/weight are identical.
        CollarSourceIdentity femCollar{"pack", 0x3C9FEu, 0x13746u, 0xD64u, 0.0f, false};
        CollarSourceIdentity malCollar{"pack", 0x3C9FEu, 0x13746u, 0xD64u, 0.0f, true};
        check(!(femCollar == malCollar), "CollarSourceIdentity must include actor sex");

        // RaceMenuSuspendGate lifecycle.
        RaceMenuSuspendGate gate;
        check(!gate.isPlayerSuspended(1000), "Gate starts unsuspended");
        check(!gate.onMenuEvent("InventoryMenu", true, 1000) && !gate.isPlayerSuspended(1000), "Unrelated menu must not suspend");
        check(gate.onMenuEvent("RaceSex Menu", true, 1000) && gate.isPlayerSuspended(1000) && gate.isPlayerSuspended(99999),
              "Opening RaceSex Menu must suspend player indefinitely until close");
        check(gate.onMenuEvent("RaceSex Menu", false, 2000, 250) && gate.isPlayerSuspended(2100) && gate.isPlayerSuspended(2249),
              "Closing RaceSex Menu must hold settle window");
        check(!gate.isPlayerSuspended(2250), "Gate must resume cleanly after settle window");
        gate.onMenuEvent("RaceMenu", true, 3000);
        check(gate.isPlayerSuspended(3000), "RaceMenu alias must suspend player");
        gate.clear();
        check(!gate.isPlayerSuspended(3000), "clear() must reset gate for load/main menu");

        // FSMP version decoding across legacy SE 1.5.97 decimal (200500+) and CommonLibSSE packed (2.5.0+).
        for(bool module:{false,true}) for(bool registered:{false,true})
            check(metahead::loadedFsmpProvider(module,registered)==(module && registered),"Require a loaded and registered physics provider");
        check(!metahead::hasFsmpExtendedPaletteSupport(0u), "Missing FSMP must return false");
        check(!metahead::hasFsmpExtendedPaletteSupport(100000u), "FSMP 1.0.0 decimal must return false");
        check(!metahead::hasFsmpExtendedPaletteSupport(200100u), "FSMP 2.1.0 decimal must return false");
        check(!metahead::hasFsmpExtendedPaletteSupport(200499u), "FSMP <2.5.0 decimal must return false");
        check(metahead::hasFsmpExtendedPaletteSupport(200500u), "FSMP 2.5.0 SE decimal (0x00030F34) must enable extended palette");
        check(metahead::hasFsmpExtendedPaletteSupport(200501u), "FSMP 2.5.1 SE decimal must enable extended palette");
        check(!metahead::hasFsmpExtendedPaletteSupport(0x02040090u), "FSMP 2.4.9 packed must return false");
        check(metahead::hasFsmpExtendedPaletteSupport(0x02050000u), "FSMP 2.5.0 packed must enable extended palette");
        check(metahead::hasFsmpExtendedPaletteSupport(0x02050010u), "FSMP 2.5.1 packed must enable extended palette");
        check(metahead::hasFsmpExtendedPaletteSupport(0x04010010u), "FSMP 4.1.1 packed must enable extended palette");

        // RaceMenu / NiOverride / SexLab overlay classification and placeholders.
        using Reg = metahead::SkinOverlayRegion;
        check(metahead::skinOverlayRegion("Face [Ovl0]") == Reg::face, "Face [Ovl0]");
        check(metahead::skinOverlayRegion("Face [SOvl2]") == Reg::face, "Face [SOvl2]");
        check(metahead::skinOverlayRegion("Face [Ovl0] :0") == Reg::face, "Face clone suffix");
        check(metahead::skinOverlayRegion("Head [Ovl0]") == Reg::face, "Head [Ovl0]");
        check(metahead::skinOverlayRegion("FemaleHead [Ovl1]") == Reg::face, "FemaleHead [Ovl1]");
        check(metahead::skinOverlayRegion("MaleHead [SOvl0]") == Reg::face, "MaleHead [SOvl0]");
        check(metahead::skinOverlayRegion("Mouth [Ovl0]") == Reg::face, "Mouth [Ovl0]");
        check(metahead::skinOverlayRegion("Body [Ovl0]") == Reg::body, "Body [Ovl0]");
        check(metahead::skinOverlayRegion("Body [SOvl3] (1)") == Reg::body, "Body clone suffix");
        check(metahead::skinOverlayRegion("Hands [Ovl0]") == Reg::other, "Hands stay non-face");
        check(metahead::isOverlayPlaceholder("textures\\actors\\character\\overlays\\empty.dds"), "empty.dds placeholder");
        check(metahead::isOverlayPlaceholder("textures\\none.dds") && metahead::isOverlayPlaceholder("invisible.dds"), "none/invisible placeholders");

        // Idempotent gameplay expression responsiveness: neutral untouched, mid-range lifted <= 1.0,
        // 100 repeated passes zero-drift, OStim/MfgFix modifiers preserved, clean zero recovery.
        {
            agy_m3::GameplayExpressionResponsivenessState resp{};
            std::array<float, 17> expr{};
            std::array<float, 17> mod{};
            expr[7] = 0.50f; // MoodNeutral
            auto r0 = agy_m3::EnhanceGameplayExpressionVisibility(resp, expr.data(), 17u, mod.data(), 17u);
            check(!r0.exprChanged && !r0.modChanged && !resp.active && expr[7] == 0.50f,
                  "MoodNeutral must never be boosted");

            expr[2] = 0.45f; // DialogueHappy
            auto r1 = agy_m3::EnhanceGameplayExpressionVisibility(resp, expr.data(), 17u, mod.data(), 17u);
            const float boostedHappy = expr[2];
            const float coupledSquint = mod[12];
            check(r1.exprChanged && r1.modChanged && resp.active &&
                  boostedHappy > 0.58f && boostedHappy <= 1.0f &&
                  coupledSquint > 0.08f && coupledSquint <= 0.32f &&
                  std::abs(mod[12] - mod[13]) < 1e-6f,
                  "DialogueHappy must receive bounded visibility lift and symmetric Duchenne squint");

            // 100 repeated frames with unchanged Skyrim buffers must be 100% idempotent (zero ratchet!).
            for (int f = 0; f < 100; ++f) {
                auto rf = agy_m3::EnhanceGameplayExpressionVisibility(resp, expr.data(), 17u, mod.data(), 17u);
                check(!rf.exprChanged && !rf.modChanged &&
                      std::abs(expr[2] - boostedHappy) < 1e-6f &&
                      std::abs(mod[12] - coupledSquint) < 1e-6f,
                      "Repeated passes must not feedback-ratchet expression or modifier weights");
            }

            // OStim/MfgFix higher modifier must be preserved untouched.
            mod[12] = 0.72f;
            agy_m3::EnhanceGameplayExpressionVisibility(resp, expr.data(), 17u, mod.data(), 17u);
            check(std::abs(mod[12] - 0.72f) < 1e-5f, "External OStim/MfgFix modifier must not be downgraded");

            // Fade back to 0 must cleanly release our coupled delta without leaving negative or sticky residue.
            expr[2] = 0.0f;
            mod[12] = 0.0f;
            agy_m3::EnhanceGameplayExpressionVisibility(resp, expr.data(), 17u, mod.data(), 17u);
            check(expr[2] == 0.0f && mod[12] == 0.0f && mod[13] == 0.0f && !resp.active,
                  "Neutral return must cleanly release coupled modifiers");

            // Out-of-range / NaN weights must clamp strictly into [0, 1] (Skyrim skips > 1.0f!).
            expr[0] = 1.50f;
            expr[1] = std::numeric_limits<float>::quiet_NaN();
            agy_m3::EnhanceGameplayExpressionVisibility(resp, expr.data(), 17u, mod.data(), 17u);
            check(expr[0] == 1.0f && expr[1] == 0.0f, "Weights must stay strictly inside [0, 1]");
        }

        // FaceVertexGuard: simulate OStim/external SKSE plugin overwriting partition-local 0..17563
        // directly into a 22643-vertex multi-partition NiSkinPartition vertex buffer while neck PSD
        // vertices (21632..22642) carry live rotated normals.
        {
            constexpr std::uint32_t kVerts = 22643u;
            constexpr std::uint32_t kStride = 24u;
            metahead_fw::CleanFaceVertexSnapshot clean{};
            clean.vertexCount = kVerts;
            clean.stride = kStride;
            clean.normalOffset = 4u;
            clean.tangentOffset = 8u;
            clean.bytes.assign(static_cast<std::size_t>(kVerts) * kStride, 0x00u);
            clean.tangentX.assign(kVerts, 1.0f);
            for (std::uint32_t i = 0; i < kVerts; ++i) {
                std::uint8_t* v = clean.bytes.data() + static_cast<std::size_t>(i) * kStride;
                v[4] = 128u; v[5] = 255u; v[6] = 128u; v[7] = 128u; // unit +Y normal
                v[8] = 255u; v[9] = 128u; v[10] = 128u; v[11] = 128u;
            }
            check(metahead_fw::ValidateFaceVertexSnapshotNormals(clean.bytes, kVerts, kStride, 4u),
                  "Clean unit-normal snapshot must validate");
            clean.descriptor=0x183002106ull;
            const metahead_fw::FaceStreamLayout layout{clean.descriptor,kVerts,kStride,4u,8u,
                                                       static_cast<std::uint32_t>(clean.bytes.size())};
            const auto* owned=clean.bytes.data();
            const auto size=clean.bytes.size();
            check(layout.knownCpuBytes(clean,owned,owned,size).size()==size,"Known assembled CPU stream must pass");
            std::uint8_t replacement=0;
            check(layout.knownCpuBytes(clean,&replacement,owned,size).empty() &&
                  layout.knownCpuBytes(clean,owned,owned,size-1).empty() &&
                  layout.knownCpuBytes(clean,nullptr,nullptr,size).empty(),"Unowned or short CPU stream must be skipped");
            for (int mutation=0;mutation<7;++mutation) {
                auto swapped=layout;
                switch(mutation) {
                case 0: swapped.descriptor^=0x10000u; break;
                case 1: --swapped.vertices; break;
                case 2: swapped.stride-=4; break;
                case 3: swapped.normal+=4; break;
                case 4: swapped.tangent+=4; break;
                case 5: --swapped.gpuBytes; break;
                case 6: swapped.tangent=UINT32_MAX; break;
                }
                check(swapped.knownCpuBytes(clean,owned,owned,size).empty(),"Foreign face-stream layout must be skipped");
            }
            std::cout << "face_stream_layout matching=PASS unknown_cpu=PASS short_cpu=PASS null_cpu=PASS incompatible_cases=7\n";

            std::vector<std::uint16_t> neckIds;
            std::vector<std::uint8_t> neckMask;
            for (std::uint32_t vi = 21632u; vi < kVerts; ++vi) {
                neckIds.push_back(static_cast<std::uint16_t>(vi));
                neckMask.push_back(vi >= 21800u ? 1u : 0u);
            }

            std::vector<std::uint8_t> live = clean.bytes;
            // Live neck PSD modifies writable neck vertices (>=21800) — must NOT trigger false positive.
            live[static_cast<std::size_t>(22000u) * kStride + 4u] = 200u;
            check(metahead_fw::CountMutatedNonNeckFaceVertices(live, clean, neckIds, neckMask) == 0u,
                  "Live neck PSD normal edits must not trip FaceVertexGuard");

            // External plugin scrambles vertices 0..17563 (exact part[1].verts boundary!).
            for (std::uint32_t i = 0; i < 17564u; ++i) {
                live[static_cast<std::size_t>(i) * kStride + 4u] = static_cast<std::uint8_t>((i * 37u) & 0xFFu);
            }
            const auto mutated = metahead_fw::CountMutatedNonNeckFaceVertices(live, clean, neckIds, neckMask);
            check(mutated > 17000u && mutated <= 17564u, "Must detect 0..17563 multi-partition normal overwrite");
            const auto restored = metahead_fw::RestoreNonNeckFaceVertices(live, clean, neckIds, neckMask);
            check(restored == mutated, "Must restore every mutated non-neck vertex");
            check(metahead_fw::CountMutatedNonNeckFaceVertices(live, clean, neckIds, neckMask) == 0u,
                  "Zero non-neck mismatches after restore");
            check(live[static_cast<std::size_t>(22000u) * kStride + 4u] == 200u,
                  "Live neck PSD vertex must remain untouched after FaceVertexGuard restore");

            std::vector<float> dynF4(static_cast<std::size_t>(kVerts) * 4u, 0.0f);
            for (std::uint32_t i = 0; i < kVerts; ++i) {
                dynF4[4u * i + 0u] = 1.25f;
                dynF4[4u * i + 3u] = 1.0f;
            }
            dynF4[4u * 100u + 3u] = -0.8f;       // corrupted non-neck tangentX
            dynF4[4u * 22000u + 3u] = -0.4f;     // live neck PSD tangentX
            const auto restoredTx = metahead_fw::RestoreNonNeckTangentX(dynF4.data(), kVerts, clean.tangentX, neckIds, neckMask);
            check(restoredTx == 1u && dynF4[4u * 100u + 3u] == 1.0f && dynF4[4u * 100u + 0u] == 1.25f &&
                  dynF4[4u * 22000u + 3u] == -0.4f, "RestoreNonNeckTangentX must heal non-neck tangentX only");
        }

        // Precompiled DXBC compute shaders + canonical COM D3D11 device identity check.
        {
            ComPtr<ID3D11Device> devA, devB;
            ComPtr<ID3D11DeviceContext> ctxA, ctxB;
            D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
            const HRESULT hrA = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &fl, 1,
                                                  D3D11_SDK_VERSION, &devA, nullptr, &ctxA);
            const HRESULT hrB = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &fl, 1,
                                                  D3D11_SDK_VERSION, &devB, nullptr, &ctxB);
            check(SUCCEEDED(hrA) && devA && SUCCEEDED(hrB) && devB, "WARP D3D11 devices must create");
            check(agy_m2::IsSameD3D11Device(devA.Get(), devA.Get()), "Same COM device must match");
            check(!agy_m2::IsSameD3D11Device(devA.Get(), devB.Get()), "Distinct COM devices must not match");
            agy_m2::MetaHeadGpuComposerEngine gpu;
            std::string gpuErr;
            const auto t0 = std::chrono::steady_clock::now();
            check(gpu.EnsureInitialized(devA.Get(), gpuErr), gpuErr.c_str());
            const double initMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            check(gpu.UsedPrecompiledShaders(), "Build-time precompiled DXBC shaders must be active");
            check(initMs < 2000.0, "Precompiled GPU shader initialization must not stall");
            std::cout << "precompiled_dxbc initMs=" << initMs << " PASS\n";
        }
    }
    std::cout << "protocol_hardening deep_json=PASS dup_keys=PASS reserved_names=PASS strict_hex=PASS config=PASS abi_catch=PASS racemenu_gender=PASS fsmp_v250=PASS overlays=PASS gameplay_expr=PASS face_vertex_guard=PASS\n";
}

int wmain(int argc,wchar_t** argv) try {
    if (argc==5 && std::wstring_view(argv[1])==L"--studio-bindings")
        return replayStudioShortcuts(fs::absolute(argv[2]),fs::absolute(argv[3]),argv[4]);
    if (argc==2 && std::wstring_view(argv[1])==L"--head-shadow") {
        struct Part {
            bool parent{}, hidden{};
            bool GetAppCulled() const { return hidden; }
            void SetAppCulled(bool value) { hidden=value; }
        } skin, alreadyHidden{false,true}, otherActor{true,false};
        metahead::RetiredPartVisibility<Part*> retired;
        retired.reconcile({&skin,&alreadyHidden,&otherActor});
        check(skin.hidden && alreadyHidden.hidden && !otherActor.hidden && retired.hidden.size()==1,"Retired caster isolation");
        retired.reconcile({&skin,&alreadyHidden});
        check(retired.hidden.size()==1 && skin.hidden,"Repeat selection changed retired visibility");
        skin.parent=true;
        retired.reconcile({&skin});
        check(!skin.hidden && retired.hidden.empty() && alreadyHidden.hidden,"Rollback lost original visibility");
        skin.parent=false;
        retired.reconcile({&skin});
        retired.reconcile({});
        check(!skin.hidden,"Load or restore left the original invisible");
        using Role=metahead::ShadowSurface;
        constexpr auto raw=~std::uint64_t{0};
        check(metahead::headPassFlags(raw,Role::face)==raw && metahead::headPassFlags(0,Role::cards)==0,"Overrode authored caster");
        check(!(metahead::headPassFlags(raw,Role::scalp)&((1ull<<9)|(1ull<<32))) &&
              !(metahead::headPassFlags(raw,Role::collision)&((1ull<<9)|(1ull<<8)|(1ull<<32))),"Helper altered shadow depth");
        metahead_fw::NeckNormalUpload pending;
        pending.queue();
        const auto posed=pending.requested;
        pending.queue(); // neutral arrived before the displaced normal buffer was published
        pending.finish(posed);
        check(pending.pending() && pending.needsPinnedRest(false,true,true) &&
              !pending.needsPinnedRest(true,true,true) && !pending.needsPinnedRest(false,false,true) &&
              !pending.needsPinnedRest(false,true,false),"Dropped or duplicated deferred neutral basis");
        std::array<float,2> source{.75f,-.875f};
        check(metahead_fw::neckRestTangentX(source,1,1)==source[1] &&
              metahead_fw::neckRestTangentX({},8,.25f)==.25f &&
              metahead_fw::neckRestTangentX({},8,std::numeric_limits<float>::quiet_NaN())==0,"Neck basis source or fallback");
        std::cout<<"head_shadow_roles=PASS swap_hide_repeat_rollback_restore=PASS neck_dynamic_w=PASS\n";
        return 0;
    }
    if(argc==4 && std::wstring_view(argv[1])==L"--studio-state-roundtrip"){
        std::ifstream in{fs::path(argv[2])};
        std::ofstream out{fs::path(argv[3]),std::ios::binary};check(in.good()&&out.good(),"matrix input/output");
        std::string line,error;size_t count=0;
        while(std::getline(in,line)){
            metahead_fw::ActorCustomizationState state;
            check(metahead_fw::DeserializeActorStateFromJson(line,state,error,true),error);
            rapidjson::Document obj;obj.Parse(metahead_fw::SerializeActorStateToJson(state,"audit",true).c_str());
            rapidjson::StringBuffer buf;rapidjson::Writer<rapidjson::StringBuffer> writer(buf);obj.Accept(writer);
            out<<buf.GetString()<<'\n';++count;
        }
        check(count>0 && out.good(),"empty matrix");return 0;
    }
    if (argc>=3 && argc<=5 && std::wstring_view(argv[1])==L"--install-options") {
        std::ifstream options(std::filesystem::path(argv[2]),std::ios::binary);
        if (!options) return 2;
        metahead_fw::FrameworkConfig cfg;
        cfg.ApplyInstallOptions(std::string(std::istreambuf_iterator<char>(options),{}));
        if (argc>=4) {
            const auto settings=std::filesystem::path(argv[3])/"StudioSettings.ini";
            if (!cfg.ResolveUserHotkey(settings)) return 3;
            if (argc==5) {
                if (std::wstring_view(argv[4])!=L"rebind-F8") return 2;
                metahead_fw::StudioHotkeyBinding rebound{};
                rebound.dik=0x42; rebound.vk=0x77;
                if (!metahead_fw::SaveUserStudioSettings(settings,rebound,cfg.InstallPresetName())) return 3;
                cfg.ApplyHotkeyBinding(rebound);
            }
        }
        std::cout << cfg.uiLanguage << " " << metahead_fw::FormatStudioHotkeyLabel(cfg.ToHotkeyBinding())
                  << " StudioSettings.ini\n";
        return 0;
    }
    if (argc==3 && std::wstring_view(argv[1])==L"--skin-flow-replay")
        return skin_flow_replay::run(argv[2]);
    if (argc==15 && std::wstring_view(argv[1])==L"--native-skin-dump")
        return dumpSkinMaterials(argv,false,{},false,true);
    if (argc==6 && std::wstring_view(argv[1])==L"--receiver-material-replay")
        return receiver_replay::run(argv[2],argv[3],argv[4],argv[5]);
    if (argc==2 && std::wstring_view(argv[1])==L"--startup-replay") return startup_replay::run();
    if (argc==3 && std::wstring_view(argv[1])==L"--cosave-capacity") return checkCosaveCapacity(argv[2]);
    if (argc==2 && std::wstring_view(argv[1])==L"--face-detail") return checkFaceDetailSampling();
    if (argc==3 && std::wstring_view(argv[1])==L"--receiver-recovery") return checkReceiverRecovery(argv[2]);
    if (argc==4 && std::wstring_view(argv[1])==L"--receiver-transfer")
        return checkReceiverTransfer(argv[2],fs::path(argv[3]).string());
    if (argc==2 && std::wstring_view(argv[1])==L"--flight-probes") {
        checkFlightSamplePlan();
        std::cout << "PASS: foreign neck/collar topology, split seam, missing shape and neutral landmarks\n";
        return 0;
    }
    if (argc==5 && std::wstring_view(argv[1])==L"--head-scale") {
        const auto limit=std::wstring_view(argv[4])==L"eager" ? std::numeric_limits<std::size_t>::max()
            : metahead_fw::MultiPackRegistry::initialResidentHeadCount;
        return checkHeadPackScale(argv[2],argv[3],limit);
    }
    if (argc==2 && std::wstring_view(argv[1])==L"--crowd-queue-scale") return checkCrowdQueueScale();
    if (argc==3 && std::wstring_view(argv[1])==L"--registry-io") return checkRegistryIo(argv[2]);
    if (argc==2 && std::wstring_view(argv[1])==L"--vfs-reads") {
        checkAssetStreamReads();
        std::cout << "PASS: VFS full and header reads, fragmented EOF, late errors, bounds and SHA-256 equivalence.\n";
        return 0;
    }
    if (argc==3 && std::wstring_view(argv[1])==L"--diagnostic-privacy") {
        const fs::path directory=argv[2];
        fs::create_directories(directory);
        const auto path=directory/"user-recording.log";
        check(!fs::exists(path),"test recording path in use");
        metahead::DiagnosticLog log;
        log->warn("idle-start");
        check(!log && !fs::exists(path),"unexpected diagnostic output at startup");
        log.start(path);
        auto inFlight=log.operator->();
        for (int i=0;i<257;++i) log->info("sample {}",i);
        log.stop();
        auto length=fs::file_size(path);
        inFlight->warn("late");
        log->warn("stopped");
        metahead::DiagnosticLog nextSession;
        nextSession->warn("restarted");
        check(!log && !nextSession && fs::file_size(path)==length,"stopped logger still wrote");
        auto bytes=readFile(path);
        std::string data(bytes.begin(),bytes.end());
        check(data.find("sample 256")!=data.npos && data.find("idle-start")==data.npos,"manual log interval");
        std::cout<<"PASS: default off, 257 opted-in writes, stop, stale writer, restart without recording.\n";
        return 0;
    }
    if (argc==2 && std::wstring_view(argv[1])==L"--expression-sequence") {
        checkExpressionSequence();
        std::cout << "PASS: 1001 compound jaw, brow and squint steps, 101 vowel/BMP crossfades, 144 held frames and neutral recovery.\n";
        return 0;
    }
    if (argc==2 && std::wstring_view(argv[1])==L"--studio-visibility") {
        checkStudioVisibility();
        std::cout << "PASS: Studio player visibility, three initial camera states, NPC/player targets, "
                     "per-frame reveals, root replacement, aliasing, teardown, stable portrait pivot and single engine camera update.\n";
        return 0;
    }
    if (argc==2 && std::wstring_view(argv[1])==L"--gameplay-frames") return checkGameplayFrameWindow();
    if (argc>=2 && std::wstring_view(argv[1])==L"--neck-vertex-upload") return replayNeckUpload(argc,argv);
    if (argc==4 && std::wstring_view(argv[1])==L"--neck-collar-replay") return replayFittedCollar(argv[2],argv[3]);
    if (argc==2 && std::wstring_view(argv[1])==L"--crowd-sync") return checkActorSyncSchedule();
    if (argc==2 && std::wstring_view(argv[1])==L"--torso-skin-source") return checkTorsoSkinSource();
    if (argc==2 && std::wstring_view(argv[1])==L"--naked-torso-lighting") return replayNakedTorsoLighting(std::cin);
    if (argc==4 && std::wstring_view(argv[1])==L"--studio-turn") return replayStudioTurn(argv[2],argv[3]);
    if (argc==4 && std::wstring_view(argv[1])==L"--actor-neck") return checkActorNecks(argv[2],argv[3]);
    if (argc==4 && std::wstring_view(argv[1])==L"--ear-aperture") { ReplayEarAperture(argv[2],argv[3]); return 0; }
    if (argc==4 && std::wstring_view(argv[1])==L"--neck-stream") return checkNeckPoseStream(argv[2],argv[3]);
    if (argc==2 && std::wstring_view(argv[1])==L"--studio-render-recovery") {
        checkStudioDrawDelivery();
        return 0;
    }
    if (argc==2 && std::wstring_view(argv[1])==L"--studio-shader-stages") {
        verifyStudioShaderStages();
        return 0;
    }
    if (argc==2 && std::wstring_view(argv[1])==L"--portrait-scene-lights") {
        checkPortraitRig();
        std::cout<<"Scene lights passed: historical presets and registration, camera orientation, per-actor handles, immediate release, distant and unloaded owners, cell/world return and save settings.\n";
        return 0;
    }
    if ((argc==2 || argc==3) && (std::wstring_view(argv[1])==L"--studio-clicks" || std::wstring_view(argv[1])==L"--studio-controls-extra")) {
        using metahead_fw::helgenIntroBlocksStudio;
        check(helgenIntroBlocksStudio(0,false,true,false,false), "Cart quest scene");
        check(helgenIntroBlocksStudio(0,false,false,true,true), "Seated cart before cuffs");
        check(helgenIntroBlocksStudio(10,false,false,true,false), "Scripted Helgen controls");
        check(helgenIntroBlocksStudio(239,true,false,false,false), "Keep before untying");
        check(helgenIntroBlocksStudio(240,true,false,false,false), "Stage set before cuffs removed");
        check(!helgenIntroBlocksStudio(240,false,true,true,false), "Either keep route after untying");
        check(!helgenIntroBlocksStudio(0,false,false,false,false), "Alternate start");
        check(!helgenIntroBlocksStudio(20,false,false,false,false), "Alternate start with MQ101 running");
        verifyStudioClicks(argc==3 ? std::filesystem::path(argv[2]) : std::filesystem::path{}, std::wstring_view(argv[1])==L"--studio-controls-extra");
        return 0;
    }
    if (argc==6 && std::wstring_view(argv[1])==L"--original-lifecycle") return checkOriginalLifecycle(argv[2],argv[3],argv[4],argv[5]);
    if((argc==4 || argc==5) && std::wstring_view(argv[1])==L"--headwear")
        return checkHeadwear(argv[2],argv[3],argc==5 ? fs::path(argv[4]) : fs::path{});
    if(argc==4 && std::wstring_view(argv[1])==L"--makeup-library")
        return checkInstalledMakeupLibrary(argv[2],fs::path(argv[3]).string());
    if(argc==5 && std::wstring_view(argv[1])==L"--appearance" && std::wstring_view(argv[3])==L"--capture")
        return checkAppearance(argv[2],{},fs::path(argv[4]));
    if((argc==3 || argc==4) && std::wstring_view(argv[1])==L"--appearance")
        return checkAppearance(argv[2],argc==4 ? fs::path(argv[3]) : fs::path{});
    if(argc>1 && (std::wstring_view(argv[1])==L"--hair-pigment" || std::wstring_view(argv[1])==L"--groom-pigment" || std::wstring_view(argv[1])==L"--brow-pigment"))
        return checkGroomPigment(argc,argv);
    if(argc==3 && std::wstring_view(argv[1])==L"--crowd-atlas")return checkCrowdAtlases(argv[2]);
    if (argc==10 && std::wstring_view(argv[1])==L"--skin-replay")
        return replaySkinMaterial(argv);
    if (argc==12 && (std::wstring_view(argv[1])==L"--receiver-rain-dump" || std::wstring_view(argv[1])==L"--receiver-rain-dump-low"))
        return dumpSkinMaterials(argv,false,{},true);
    if (argc==12 && std::wstring_view(argv[1])==L"--skin-material-dump")
        return dumpSkinMaterials(argv);
    if ((argc==12 || argc==13) && std::wstring_view(argv[1])==L"--author-materials")
        return dumpSkinMaterials(argv,true,argc==13 ? std::wstring_view(argv[12]) : std::wstring_view{});
    check(argc>=4,"runtime_acceptance <Data dir> <expected pack count> <expected rejects> [gpu output directory]");
    checkStabilityAndEvents();
    checkProtocolAndSafetyHardening();
    checkAssetStreamReads();
    replay();
    checkHairFitProfiles();
    verifyStudioClicks();
    checkExpressionSequence();
    checkStudioVisibility();
    checkPortraitRig();
    for(bool show:{false,true})for(bool equipped:{false,true})for(unsigned policy:{0u,1u,2u})
        for(bool autoHide:{false,true})for(unsigned mode:{0u,2u}){
            bool expected=!show || mode==2u || policy==2u || (autoHide && equipped && policy==0u);
            check(metahead_fw::ShouldHideStudioHair(show,mode,policy,autoHide,equipped)==expected,"Headgear visibility policy");
        }
    std::cout<<"headgear_visibility combinations=48 PASS\n";
    const fs::path root=argv[1];
    auto reader=[&](const std::string& key,std::vector<std::uint8_t>& buf){buf=readFile(root/fs::path(key));return !buf.empty();};
    metahead_fw::MultiPackRegistry reg;std::string err;
    RegistryIoProbe io{root};
    check(reg.InitializeFromVFS(reader,err,root/L"SKSE/Plugins/MetaHeadPacks",
        [&](auto& path, auto& info){ return io.inspect(path, info); }),err);
    for(auto& rejection:reg.rejectedPackWarnings)std::cout<<"rejected "<<rejection<<"\n";
    checkResourceSlots(reg,root);
    for (const auto& pack : reg.entries) {
        using Registry = metahead_fw::MultiPackRegistry;
        using Receiver = Registry::HeadSurface;
        for (const auto& name : pack.coreGeometryNodes) {
            const auto expected = name == pack.faceGeometryNodeName ? Receiver::face :
                                  name == pack.eyesGeometryNodeName ? Receiver::eyes : Receiver::other;
            check(Registry::HeadSurfaceFor(pack, name) == expected, "Core binding disagrees with active head manifest");
        }
        for (const auto& other : reg.entries) if (pack.packId != other.packId)
            check(Registry::HeadSurfaceFor(pack, other.eyesGeometryNodeName) == Receiver::other, "Foreign head claimed the eye receiver");
        std::cout << pack.packId << " face_receiver=" << pack.faceGeometryNodeName
                  << " eye_receiver=" << pack.eyesGeometryNodeName << " PASS\n";
    }
    using Role = metahead::HairNodeRole;
    const std::string_view bones[]{"NPC Head [Head]","NPC Spine2 [Spn2]","Author braid 2"};
    const auto nameOf=[&](std::size_t i){return bones[i];};
    check(metahead::bodyHairCollider(Role::helper,false,2,nameOf) &&
          !metahead::bodyHairCollider(Role::surface,true,2,nameOf) &&
          !metahead::bodyHairCollider(Role::helper,false,3,nameOf),
          "body collision proxies, visible cards and strand-driven helpers use different mount rules");
    for (auto name : {"Seashell_CollisionFibre", "VirtualGround_Fringe", "colHead_Brow"})
        check(metahead::hairNodeRole(name, true) == Role::surface, "A declared drawable was treated as a helper");
    check(metahead::hairNodeRole("Vendor_colHead", false) == Role::anatomicalCollider &&
          metahead::hairNodeRole("Vendor_Collision", false) == Role::helper, "Undeclared physics helper lost its role");
    check(!metahead::isScalpOverlayMesh("Cards", "Roots", "Textures/ScalpDiffuse.dds") &&
          metahead::isScalpOverlayMesh("Roots", "Roots", "Textures/Pigment.dds") &&
          metahead::isScalpOverlayMesh("Legacy", "", "Textures/ScalpDiffuse.dds"), "Scalp lookup disagrees with manifest");
    check(reg.entries.size()==static_cast<size_t>(std::stoi(argv[2])),"Unexpected accepted pack count");
    check(reg.rejectedPackWarnings.size()==static_cast<size_t>(std::stoi(argv[3])),"Unexpected rejects");
    const auto lodRange = metahead_fw::GroomDetailDistance;
    check(std::abs(lodRange(460,80,1,1080)-460)<.01f && lodRange(460,40,1,1080)<230 &&
          lodRange(460,80,2,1080)==230 && lodRange(460,80,1,1440)==345 &&
          lodRange(460,80,1,720)>680 && lodRange(460,0,1,1080)==0 &&
          lodRange(460,80,0,1080)==0 && lodRange(460,80,1,0)==0,
          "Groom LOD screen scale, camera zoom or invalid-camera near fallback");
    for(const auto& hair:reg.modularHairs){
        for(const auto& [node,cutoff]:hair.distanceLOD) {
            check(!hair.CullDetailAt(node,cutoff,false) && hair.CullDetailAt(node,cutoff*1.06f,false) &&
                  hair.CullDetailAt(node,cutoff,true) && !hair.CullDetailAt(node,cutoff*.94f,true),
                  "Strand distance bands flicker or fail to restore on approach");
            check(!hair.CullDetailAt(hair.scalpNode,cutoff*4.f,false),
                  "Distance hiding affected the visible scalp");
        }
        for (const auto& oldKey : hair.previousHairKeys) {
            const auto* owner = reg.FindEntry(hair.ownerPackId);
            check(owner != nullptr, "Missing hair owner");
            metahead_fw::ActorCustomizationState saved;
            saved.packId = hair.ownerPackId;
            saved.metaHeadEnabled = true;
            saved.hairMode = 0u;
            saved.selectedModularHairKey = oldKey;
            metahead_fw::SanitizeModularGroomSelectionsAgainstRegistry(reg, *owner, saved);
            check(saved.selectedModularHairKey == hair.groomKey && saved.hairMode == 0u,
                  "Restore retired hair selection to the same author's card style");
        }
        for(bool fsmp:{false,true}){
            const auto& nodes=hair.NodesForPhysics(fsmp);
            check(!nodes.empty() && hair.FormForPhysics(fsmp)!=0,"Equipped hair requires a root form and nodes");
            for(const auto& name:nodes){
                const auto* mapped=reg.FindModularGroomByGeometryNode(name);
                check(mapped && mapped->category==metahead_fw::GroomCategory::kHair,
                      "Equipped groom is missing from the tint and headgear classification");
            }
        }
        if(hair.staticFallbackLocalFormID){
            check(hair.FormForPhysics(false)!=hair.FormForPhysics(true) &&
                  hair.NodesForPhysics(false)==hair.staticFallbackGeometryNodes &&
                  hair.NodesForPhysics(true)==hair.geometryNodes,"Static and dynamic groom selection");
            std::cout<<hair.groomKey<<" static_nodes="<<hair.NodesForPhysics(false).size()
                     <<" dynamic_nodes="<<hair.NodesForPhysics(true).size()<<" tint_and_headgear_map=PASS\n";
        }
    }
    for(auto gender:{"female","male"}){
        const bool available=std::any_of(reg.entries.begin(),reg.entries.end(),[&](const auto& e){return e.gender==gender;});
        for(auto name:{"NordRace","DarkElfRace","OrcRace","BretonRaceVampire","CustomHumanoid"}){
            check(metahead_fw::CanSelectHead(reg,true,false,metahead_fw::IsBeastHeadShape(0,name),gender)==available,"Adult human/elf/orc policy");
        }
        check(!metahead_fw::CanSelectHead(reg,false,false,false,gender) && !metahead_fw::CanSelectHead(reg,true,true,false,gender),"Age and creature policy");
        check(!metahead_fw::CanSelectHead(reg,true,false,metahead_fw::IsBeastHeadShape(0,"CustomKhajiitVampire"),gender) &&
              !metahead_fw::CanSelectHead(reg,true,false,metahead_fw::IsBeastHeadShape(0x13740,""),gender),"Beast policy");
    }
    std::cout<<"actor_policy adult_human_elf_orc_sexes_matching child_creature_khajiit_argonian_excluded PASS\n";
    std::unordered_map<std::uint32_t,metahead_fw::ActorCustomizationState> states,out;
    auto& st=states[0x100123];st.packId="removed-pack";st.metaHeadEnabled=true;
    auto bytes=metahead_fw::SerializeActorMapToCosaveBlob(states);
    const auto resolver=[](uint32_t old,uint32_t& id){id=old+1;return true;};
    check(metahead_fw::DeserializeActorMapFromCosaveBlob(bytes.data(),bytes.size(),out,resolver),"Cosave read");
    auto& saved=out.at(0x100124);metahead_fw::ReconcileActorStateAgainstRegistry(reg,"female",saved);
    check(!saved.metaHeadEnabled && saved.packId=="removed-pack","Removed pack fallback and saved identity");
    std::unordered_map<std::uint32_t,metahead_fw::ActorCustomizationState> slotB;
    auto& alt=slotB[0x100124];alt.packId="other-save";alt.metaHeadEnabled=false;
    auto blobB=metahead_fw::SerializeActorMapToCosaveBlob(slotB);
    auto identity=[](uint32_t old,uint32_t& id){id=old;return true;};
    check(metahead_fw::DeserializeActorMapFromCosaveBlob(blobB.data(),blobB.size(),out,identity) &&
          out.size()==1 && out.at(0x100124).packId=="other-save","Save B contains stale actor state");
    check(metahead_fw::DeserializeActorMapFromCosaveBlob(bytes.data(),bytes.size(),out,resolver) &&
          out.size()==1 && out.at(0x100124).packId=="removed-pack","Reloaded save A contains B state");
    check(!metahead_fw::DeserializeActorMapFromCosaveBlob(bytes.data(),5,out,resolver),"Truncated cosave accepted");
    {
        auto original=states;
        original.at(0x100123).selectedModularHairKey="example:groom-full";
        original[0x14].selectedModularHairKey="other:physical-hair";
        original.at(0x14).packId="other";
        original.at(0x14).metaHeadEnabled=true;
        const auto disk=metahead_fw::SerializeActorMapToCosaveBlob(original);
        std::size_t off=0;
        auto read=[&](void* dst,std::uint32_t n){
            if(n>disk.size()-off) return false;
            std::memcpy(dst,disk.data()+off,n);off+=n;return true;
        };
        decltype(original) inactive,restored;
        auto remap=[](std::uint32_t old,std::uint32_t& id){id=old==0x14?old:old+1;return true;};
        check(metahead_fw::ReadActorMapFromCosaveRecord(disk.size(),read,inactive,remap),"Read before FSMP activation");
        const auto resaved=metahead_fw::SerializeActorMapToCosaveBlob(inactive);
        check(metahead_fw::DeserializeActorMapFromCosaveBlob(resaved.data(),resaved.size(),restored,identity) && restored.size()==2,
              "Inactive save must retain both actors");
        for(const auto& [fid,custom]:original){
            std::uint32_t mapped=0;remap(fid,mapped);
            check(metahead_fw::SerializeActorStateToJson(restored.at(mapped),"",true)==metahead_fw::SerializeActorStateToJson(custom,"",true),
                  "Missing physics dependency changed the persisted appearance");
        }
        std::cout<<"inactive_dependency_cosave player_and_remapped_NPC=PASS\n";
    }
    ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;
    agy_m2::MetaHeadGpuComposerEngine engine;
    if(argc>4){
        auto hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx);
        const bool hardware=SUCCEEDED(hr);
        if(!hardware) hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx);
        check(SUCCEEDED(hr),"D3D11 hardware and WARP unavailable");
        size_t galleryBytes=0;
        unsigned galleryReads=0;
        const auto galleryReader=[&](const std::string& key,std::vector<uint8_t>& data) {
            check(fs::path(key).filename()=="preview_thumb.dds","gallery opened a full material asset");
            ++galleryReads;
            const bool ok=reader(key,data);
            galleryBytes+=data.size();
            return ok;
        };
        size_t galleryIndex=0;
        reg.AdvanceGalleryThumbnail(galleryIndex,nullptr,galleryReader);
        check(!galleryIndex && !galleryReads,"missing device should leave the gallery pending");
        for (const auto& entry : reg.entries) {
            const auto before=galleryReads;
            reg.AdvanceGalleryThumbnail(galleryIndex,dev.Get(),galleryReader);
            const auto* pack=reg.FindLoadedExact(entry.packId);
            check(galleryReads==before+1 && pack && pack->previewThumbSrv,"single gallery step must load one preview");
        }
        const auto coldGalleryReads=galleryReads;
        galleryIndex=0;
        while(galleryIndex<reg.entries.size()) reg.AdvanceGalleryThumbnail(galleryIndex,dev.Get(),galleryReader);
        check(galleryReads==coldGalleryReads,"reopening the gallery should reuse loaded thumbnails");
        for (const auto& entry : reg.entries) {
            const auto* pack=reg.FindLoadedExact(entry.packId);
            check(pack && !pack->gpuLoaded && !pack->eyeColorSrv,"opening gallery eagerly populated unused materials");
        }
        std::cout<<"studio_gallery packs="<<reg.entries.size()<<" texture_bytes="<<galleryBytes<<" full_material_packs=0\n";
        checkStagePhoto(dev.Get(),ctx.Get());
        checkNeckUploadCases(dev.Get(),ctx.Get());
        check(engine.EnsureInitialized(dev.Get(),err),err);
        std::cout<<"d3d11="<<(hardware?"hardware":"WARP")<<"\n";fs::create_directories(argv[4]);
    }
    checkExtensionCatalog(reg);
    for(auto& e:reg.entries){
        check(reg.EnsureGeometryLoaded(e.packId,reader,err),err);
        auto* pack=reg.FindLoaded(e.packId);check(pack && pack->geomPack.parts.size()>=7,"Geometry contract");
        std::cout<<e.packId<<" geometry_parts="<<pack->geomPack.parts.size()<<"\n";
        if(!dev)continue;
        size_t materialBytes=0;
        check(reg.EnsureGpuPackLoaded(e.packId,dev.Get(),[&](const std::string& key,std::vector<uint8_t>& data) {
            const bool ok=reader(key,data);
            if(ok) materialBytes+=data.size();
            return ok;
        },err),err);
        std::cout<<"studio_selected_materials pack="<<e.packId<<" texture_bytes="<<materialBytes<<"\n";
        auto color=readFile(root/e.staticFaceDiffuse),normal=readFile(root/e.staticFaceNormal);
        if(argc>5){
            const fs::path profiles=argv[5];
            neckProfiles(pack->geomPack,profiles,e.gender);
            color=readFile(profiles/(e.gender+"-skin.dds"));normal=readFile(profiles/(e.gender+"-msn.dds"));
        }
        ComPtr<ID3D11ShaderResourceView> cd,cn;
        check(agy_m2::CreateSrvFromDdsBytes(dev.Get(),color.data(),color.size(),cd,err),err);
        check(agy_m2::CreateSrvFromDdsBytes(dev.Get(),normal.data(),normal.size(),cn,err),err);
        agy_m2::ComposeParams cp{};cp.bodyDiffSrv=cd.Get();cp.bodyNormSrv=cn.Get();cp.bodyIsMSN=argc>5;cp.builtinDecalAlpha=0;
        metahead_fw::ActorCustomizationState preset{};preset.ApplyPackDefaults(e,true);
        agy_m2::ComposedActorTexturesGPU gpu;
        if(argc>5) {
            auto actorParams=cp;
            agy_m2::ComposedActorTexturesGPU second;
            std::vector<unsigned char> first;
            for(const bool cold : {false,true}) {
                const std::array<unsigned,3> tint=cold?std::array<unsigned,3>{47,65,98}:std::array<unsigned,3>{81,61,53};
                for(size_t i=0;i<tint.size();++i) actorParams.actorTintRGB[i]=tint[i]/255.f;
                auto& slot=cold?second:gpu;
                check(engine.ComposeActorOnGPU(ctx.Get(),pack->gpuPack,actorParams,slot,err),err);
                const auto rendered=captureActorSkin(dev.Get(),ctx.Get(),pack->gpuPack,slot,actorParams);
                const auto suffix=cold?"-skin-cool.rgba":"-skin-warm.rgba";
                std::ofstream file(fs::path(argv[4])/(e.packId+suffix),std::ios::binary);
                file.write(reinterpret_cast<const char*>(rendered.data()),rendered.size());
                check(bool(file),"Actor material reference file");
                if(!cold) first=rendered;
            }
            actorParams.actorTintRGB[0]=81.f/255; actorParams.actorTintRGB[1]=61.f/255; actorParams.actorTintRGB[2]=53.f/255;
            check(first==captureActorSkin(dev.Get(),ctx.Get(),pack->gpuPack,gpu,actorParams),
                  "Second actor overwrote the first actor's rendered skin or tint");
        }
        std::vector<std::uint8_t> previous;
        for(bool makeup:{false,true}){
            if(makeup){
                std::copy_n(preset.lipTintRGB,3,cp.lipTintRGB);std::copy_n(preset.eyeshadowRGB,3,cp.eyeshadowRGB);
                std::copy_n(preset.eyelinerRGB,3,cp.eyelinerRGB);std::copy_n(preset.blushRGB,3,cp.blushRGB);
                cp.lipStyle=preset.lipStyle;
                cp.blushStyle=preset.blushStyle;
                cp.eyeshadowStyle=preset.eyeshadowStyle;
                cp.eyelinerStyle=preset.eyelinerStyle;
                cp.lowerLinerWeight=preset.lowerLinerWeight;
                cp.lipTintStrength=preset.lipTintStrength;cp.eyeshadowStrength=preset.eyeshadowStrength;
                cp.eyelinerStrength=preset.eyelinerStrength;cp.blushStrength=preset.blushStrength;cp.lipGlossBoost=preset.lipGlossBoost;
            }
            auto t=Clock::now();
            check(engine.ComposeActorOnGPU(ctx.Get(),pack->gpuPack,cp,gpu,err),err);
            auto result=pixels(dev.Get(),ctx.Get(),gpu.basecolorBC7Tex.Get());
            if (makeup) {
                const bool usesPigment = std::max({cp.lipTintStrength, cp.eyeshadowStrength,
                    cp.eyelinerStrength, cp.blushStrength}) > 1e-3f;
                if (usesPigment) {
                    check(result != previous, "Active pack makeup did not change face colour");
                } else {
                    check(result == previous, "Neutral pack makeup changed face colour");
                }
            }
            std::cout<<e.packId<<" makeup="<<makeup<<" gpu_and_readback_ms="<<std::chrono::duration<double,std::milli>(Clock::now()-t).count()<<"\n";
            auto hdr=readFile(root/e.staticFaceDiffuse);check(hdr.size()>=148,"Missing DX10 DDS header");
            hdr.resize(148);std::uint32_t one=1;std::memcpy(hdr.data()+28,&one,4);
            std::ofstream file(fs::path(argv[4])/(e.packId+(makeup?"-natural.dds":"-bare.dds")),std::ios::binary);
            file.write(reinterpret_cast<char*>(hdr.data()),hdr.size());file.write(reinterpret_cast<char*>(result.data()),result.size());
            check(bool(file),"GPU artifact write");
            if(makeup){
                auto normals=pixels(dev.Get(),ctx.Get(),gpu.normalGlossBC7Tex.Get());
                std::ofstream nfile(fs::path(argv[4])/(e.packId+"-normal.dds"),std::ios::binary);
                nfile.write(reinterpret_cast<char*>(hdr.data()),hdr.size());nfile.write(reinterpret_cast<char*>(normals.data()),normals.size());
                check(bool(nfile),"GPU normal artifact write");
                D3D11_TEXTURE2D_DESC softDesc{};
                gpu.softBC7Tex->GetDesc(&softDesc);
                auto softPixels=pixels(dev.Get(),ctx.Get(),gpu.softBC7Tex.Get());
                auto softHeader=hdr;
                const auto linearBytes=static_cast<std::uint32_t>(softPixels.size());
                std::memcpy(softHeader.data()+12,&softDesc.Height,4);
                std::memcpy(softHeader.data()+16,&softDesc.Width,4);
                std::memcpy(softHeader.data()+20,&linearBytes,4);
                std::ofstream softFile(fs::path(argv[4])/(e.packId+"-soft.dds"),std::ios::binary);
                softFile.write(reinterpret_cast<char*>(softHeader.data()),softHeader.size());
                softFile.write(reinterpret_cast<char*>(softPixels.data()),softPixels.size());
                check(bool(softFile),"GPU subsurface artifact write");
            }
            previous=std::move(result);
        }
        // Project a known pigment through the real face UV map, compose and read the BC7 texture
        // back for skin_materials.py to apply the game's FaceGen shader to each cheek pixel.
        D3D11_TEXTURE2D_DESC overlayDesc{};
        overlayDesc.Width=overlayDesc.Height=overlayDesc.ArraySize=overlayDesc.MipLevels=1;
        overlayDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;overlayDesc.SampleDesc.Count=1;
        overlayDesc.Usage=D3D11_USAGE_IMMUTABLE;overlayDesc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        const std::uint8_t pigment[]{92,65,48,255};D3D11_SUBRESOURCE_DATA rgba{pigment,4,4};
        ComPtr<ID3D11Texture2D> overlay;ComPtr<ID3D11ShaderResourceView> overlayView;
        check(SUCCEEDED(dev->CreateTexture2D(&overlayDesc,&rgba,&overlay)),"Skin overlay texture");
        check(SUCCEEDED(dev->CreateShaderResourceView(overlay.Get(),nullptr,&overlayView)),"Skin overlay view");
        auto overlayParams=cp;overlayParams.numFaceOverlays=1;overlayParams.faceOverlays[0].opacity=1.f;
        overlayParams.faceOverlays[0].srv=overlayView.Get();
        for (const unsigned tint : {0u,128u,255u}) {
            std::fill_n(overlayParams.actorTintRGB,3,tint/255.f);
            check(engine.ComposeActorOnGPU(ctx.Get(),pack->gpuPack,overlayParams,gpu,err),err);
            const auto data=pixels(dev.Get(),ctx.Get(),gpu.basecolorBC7Tex.Get());
            auto header=readFile(root/e.staticFaceDiffuse);check(header.size()>=148,"Face DDS header");
            header.resize(148);const std::uint32_t one=1;std::memcpy(header.data()+28,&one,4);
            std::ofstream file(fs::path(argv[4])/(e.packId+"-overlay-"+std::to_string(tint)+".dds"),std::ios::binary);
            file.write(reinterpret_cast<const char*>(header.data()),header.size());
            file.write(reinterpret_cast<const char*>(data.data()),data.size());check(bool(file),"Skin overlay readback");
        }
        auto before=privateBytes(),vbefore=videoBytes(dev.Get());
        // Verify scalp overlay GPU veil (`isScalpCap=true`) never crushes pre-darkened ScalpDiffuse.dds
        // into a near-black cap on male, female, or jet-black hair, and keeps alpha sheer (<=0.36).
        {
            const std::uint64_t rawScalpFlags = (std::uint64_t{0x000080A1u} << 32) | 0x8E440303u;
            const std::uint64_t cleanScalpFlags = metahead::ScalpOverlayShaderPolicy::clearedFlags(rawScalpFlags);
            check(metahead::isScalpOverlayMesh("MH_DC_Scalp", "MH_DC_Scalp", ""), "Scalp node match failed");
            check(metahead::isScalpOverlayMesh("AnyScalp", "", "textures\\MetaHeadPacks\\x\\ScalpDiffuse.dds"), "ScalpDiffuse path match failed");
            check(!metahead::isScalpOverlayMesh("MH_DC_Groom0", "MH_DC_Scalp", "textures\\MetaHeadPacks\\diao-chan\\GroomColor.dds"), "Hair strand misclassified as scalp");
            check((cleanScalpFlags & (std::uint64_t{1} << 9u)) == 0u, "Scalp kCastShadows not cleared");
            check((cleanScalpFlags & (std::uint64_t{1} << 18u)) == 0u, "Scalp kHairTint not cleared");
            check((cleanScalpFlags & (std::uint64_t{1} << 32u)) == 0u, "Scalp kZBufferWrite not cleared");
            check((cleanScalpFlags & (std::uint64_t{1} << 26u)) != 0u && (cleanScalpFlags & (std::uint64_t{1} << 27u)) != 0u,
                  "Scalp kDecal/kDynamicDecal anti-z-fighting flags lost");
            check(metahead::ScalpOverlayShaderPolicy::clampSpecularScale(0.35f) <= 0.08f, "Scalp specular cap exceeded");

            std::vector<std::uint8_t> scalpBytes;
            const std::string scalpKey = "textures/MetaHeadPacks/" + e.packId + "/ScalpDiffuse.dds";
            if (reader(scalpKey, scalpBytes)) {
                ComPtr<ID3D11ShaderResourceView> scalpSrv;
                check(agy_m2::CreateSrvFromDdsBytes(dev.Get(), scalpBytes.data(), scalpBytes.size(), scalpSrv, err), err);
                auto verifyScalpColor = [&](const float tint[3], const char* label) {
                    agy_m2::AssetAtlasRef scalpAtlas, strandAtlas;
                    check(engine.AcquireGroomAtlas(ctx.Get(), scalpSrv.Get(), nullptr, tint, 0.36f, 0.44f, 0.0f,
                                                   scalpAtlas, err, true, 1.0f, true), err);
                    check(engine.AcquireGroomAtlas(ctx.Get(), scalpSrv.Get(), nullptr, tint, 0.36f, 0.44f, 0.0f,
                                                   strandAtlas, err, true, 1.0f, false), err);
                    check(scalpAtlas.get() != strandAtlas.get() && scalpAtlas->pass == agy_m2::AssetAtlasGPU::Pass::scalp,
                          "Scalp atlas collided with softHair pass cache");
                    const auto rgba = pixels(dev.Get(), ctx.Get(), scalpAtlas->image.tex.Get());
                    check(rgba.size() >= 4u, "Empty scalp GPU readback");
                    double lumaSum = 0.0;
                    std::size_t opaqueCount = 0u, zeroAlphaCount = 0u;
                    std::uint8_t maxAlpha = 0u;
                    for (std::size_t idx = 0; idx + 3u < rgba.size(); idx += 4u) {
                        const std::uint8_t a = rgba[idx + 3u];
                        if (a > maxAlpha) maxAlpha = a;
                        if (a == 0u) ++zeroAlphaCount;
                        if (a >= 40u) {
                            const double l = (0.299 * rgba[idx] + 0.587 * rgba[idx + 1u] + 0.114 * rgba[idx + 2u]) / 255.0;
                            lumaSum += l;
                            ++opaqueCount;
                        }
                    }
                    check(zeroAlphaCount > 0u, "Scalp hairline lost transparent edge");
                    check(opaqueCount > 0u, "Scalp interior became fully invisible");
                    check(maxAlpha <= 93u, "Scalp max alpha exceeded sheer veil ceiling (<=0.36)");
                    const double meanLuma = lumaSum / static_cast<double>(opaqueCount);
                    check(meanLuma >= 0.28, std::string("Scalp veil crushed too dark for ") + label);
                    std::cout << "scalp_veil_gpu pack=" << e.packId << " case=" << label
                              << " maxA=" << static_cast<unsigned>(maxAlpha)
                              << " meanLuma=" << meanLuma << "\n";
                };
                verifyScalpColor(e.defaultHairTintRGB, "pack-default");
                const float jetBlack[3] = { 0.04f, 0.04f, 0.04f };
                verifyScalpColor(jetBlack, "jet-black");
            }
        }
        std::vector<double> times;
        for(int i=0;i<24;++i){
            cp.blushStrength=i%2?preset.blushStrength:0.f;
            auto t=Clock::now();
            check(engine.ComposeActorOnGPU(ctx.Get(),pack->gpuPack,cp,gpu,err),err);
            auto result=pixels(dev.Get(),ctx.Get(),gpu.basecolorBC7Tex.Get());
            check(result.size()==previous.size(),"GPU readback size changed");
            times.push_back(std::chrono::duration<double,std::milli>(Clock::now()-t).count());
        }
        std::sort(times.begin(),times.end());
        std::cout<<"gpu_recompose "<<e.packId<<" cycles=24 p95_ms="<<times[22]<<" private_before="<<before
                 <<" private_after="<<privateBytes()<<" video_before="<<vbefore<<" video_after="<<videoBytes(dev.Get())<<"\n";

        // v3.5.16 GPU verification: 1024^2 compact skin compose (4 GB VRAM / 8 GB RAM budget),
        // idle ~68 MiB scratch reclamation + exact re-compose equivalence, and multi-chart live collar UV override!
        {
            agy_m2::ComposedActorTexturesGPU gpu1k{};
            gpu1k.baseDim = 1024u;
            cp.blushStrength = 0.0f;
            check(engine.ComposeActorOnGPU(ctx.Get(), pack->gpuPack, cp, gpu1k, err), "1K compose: " + err);
            check(gpu1k.baseDim == 1024u && gpu1k.baseMips == 11u && gpu1k.softDim == 512u && gpu1k.softMips == 10u,
                  "1K composed texture descriptors mismatch");
            D3D11_TEXTURE2D_DESC d1k{};
            gpu1k.basecolorBC7Tex->GetDesc(&d1k);
            check(d1k.Width == 1024u && d1k.Height == 1024u && d1k.MipLevels == 11u, "1K BC7 tex dimensions mismatch");

            // Release idle ~68 MiB scratch and confirm lazy re-allocation yields bit-identical BC7 pixels!
            agy_m2::ComposedActorTexturesGPU gpuBeforeIdle{};
            check(engine.ComposeActorOnGPU(ctx.Get(), pack->gpuPack, cp, gpuBeforeIdle, err), "pre-idle compose: " + err);
            const auto beforeIdlePx = pixels(dev.Get(), ctx.Get(), gpuBeforeIdle.basecolorBC7Tex.Get());
            check(engine.HasAllocatedScratch(), "Scratch should be allocated after compose");
            check(engine.ReleaseIdleScratch(), "ReleaseIdleScratch should report freed scratch");
            check(!engine.HasAllocatedScratch(), "Scratch should be released after ReleaseIdleScratch");
            agy_m2::ComposedActorTexturesGPU gpuAfterIdle{};
            check(engine.ComposeActorOnGPU(ctx.Get(), pack->gpuPack, cp, gpuAfterIdle, err), "post-idle compose: " + err);
            check(engine.HasAllocatedScratch(), "Scratch must re-allocate lazily on compose");
            const auto afterIdlePx = pixels(dev.Get(), ctx.Get(), gpuAfterIdle.basecolorBC7Tex.Get());
            check(afterIdlePx == beforeIdlePx, "Post-idle scratch re-allocation must stay bit-identical");

            // Custom multi-chart live collar UV table GPU compose (simulates UBE 2.0 3-chart tangent-space body!)
            std::vector<std::array<float, 2>> cBot(2048u), cTop(2048u);
            for (std::uint32_t col = 0u; col < 2048u; ++col) {
                const float f = static_cast<float>(col) / 2048.0f;
                const float bu = (col < 512u) ? (0.075f + 0.04f * (f * 4.0f))
                    : (col < 1536u ? (0.31f + 0.085f * ((f - 0.25f) * 2.0f)) : (0.59f + 0.04f * ((f - 0.75f) * 4.0f)));
                cBot[col] = { bu, 0.485f };
                cTop[col] = { bu, 0.515f };
            }
            auto cpMulti = cp;
            cpMulti.bodyIsMSN = false;
            cpMulti.customBotBodyUV = reinterpret_cast<const float (*)[2]>(cBot.data());
            cpMulti.customTopBodyUV = reinterpret_cast<const float (*)[2]>(cTop.data());
            cpMulti.customCollarUvCount = 2048u;
            agy_m2::ComposedActorTexturesGPU gpuMulti{};
            check(engine.ComposeActorOnGPU(ctx.Get(), pack->gpuPack, cpMulti, gpuMulti, err), "multi-chart UV compose: " + err);
            const auto multiPx = pixels(dev.Get(), ctx.Get(), gpuMulti.basecolorBC7Tex.Get());
            check(multiPx.size() == beforeIdlePx.size(), "Multi-chart UV output readback mismatch");
            std::cout << "v3516_gpu_budget pack=" << e.packId << " dim1k=1024 scratch_reclaim=bit_exact multi_chart_uv=PASS\n";
        }
    }

    // v3.5.16 Universal 6-Body-Family Recognition, UV-Seam-Split Collar Extraction, Multi-Chart UV Builder,
    // Hardware Memory Budget Policy, and Idle Pack GPU Eviction regression suite:
    {
        // 1. All 6 body families (Vanilla F/M, CBBE/3BA, BHUNP 3.34, UBE 2.0, HIMBO, TNG 4.2.7)
        check(metahead_fw::IsGenuineTorsoSkinGeometry("FemaleUnderwearBody:0", "textures\\actors\\character\\female\\FemaleBody_1.dds"),
              "Vanilla FemaleUnderwearBody:0 must be accepted as genuine torso skin");
        check(metahead_fw::IsGenuineTorsoSkinGeometry("MaleUnderwearBody:0", "Textures\\Actors\\Character\\Male\\MaleBody_1.dds"),
              "Vanilla / TNG 4.2.7 MaleUnderwearBody:0 must be accepted as genuine torso skin");
        check(metahead_fw::TorsoSkinMaterialScore("FemaleUnderwearBody:0", "textures\\actors\\character\\female\\FemaleBody_1.dds", 1353u) >= 1850,
              "Vanilla female torso (1353 verts) must receive full torso score");
        check(metahead_fw::TorsoSkinMaterialScore("MaleUnderwearBody:0", "Textures\\Actors\\Character\\Male\\MaleBody_1.dds", 1385u) >= 1850,
              "Vanilla male torso (1385 verts) must receive full torso score");
        check(!metahead_fw::IsGenuineTorsoSkinGeometry("FemaleUnderwear", "textures\\actors\\character\\female\\FemaleUnderwear.dds"),
              "Vanilla FemaleUnderwear cloth mesh must stay rejected");
        check(!metahead_fw::IsGenuineTorsoSkinGeometry("MaleUnderwear_1", "textures\\actors\\character\\male\\MaleUnderwear.dds"),
              "Vanilla MaleUnderwear_1 cloth mesh must stay rejected");
        check(!metahead_fw::IsGenuineTorsoSkinGeometry("HIMBO - Boxers", "textures\\clothes\\prisoner\\m\\clothes.dds"),
              "HIMBO Boxers must stay rejected");
        check(metahead_fw::IsGenuineTorsoSkinGeometry("HIMBO - Body HP", "textures\\actors\\character\\male\\MaleBody_1.dds"),
              "HIMBO Body HP must be accepted");
        check(metahead_fw::IsGenuineTorsoSkinGeometry("BaseShape", "textures\\actors\\character\\female\\FemaleBody_1.dds"),
              "BHUNP BaseShape must be accepted");
        check(metahead_fw::IsGenuineTorsoSkinGeometry("BaseShape", "Textures\\!UBE\\Body\\femalebody_1_d.dds"),
              "UBE 2.0 BaseShape must be accepted");
        check(!metahead_fw::IsGenuineTorsoSkinGeometry("BaseShapeAnus", "textures\\actors\\character\\female\\BakaUNP\\VaginalAnalCanal.dds"),
              "BHUNP BaseShapeAnus must stay rejected");
        check(!metahead_fw::IsGenuineTorsoSkinGeometry("BaseShapeCanal", "textures\\actors\\character\\female\\BakaUNP\\VaginalAnalCanal.dds"),
              "BHUNP BaseShapeCanal must stay rejected");
        check(!metahead_fw::IsGenuineTorsoSkinGeometry("BaseShapeVagina", "textures\\actors\\character\\female\\BakaUNP\\VaginalAnalCanal2.dds"),
              "BHUNP BaseShapeVagina must stay rejected");
        check(!metahead_fw::IsGenuineTorsoSkinGeometry("MaleGenitals", "Textures\\Actors\\Character\\SOS\\VectorPlexus Regular\\MaleGenitals_1.dds"),
              "TNG MaleGenitals must stay rejected");

        // 2. UV-seam-split 3D-welded ExtractCollarTopology + IsSingleChartCollarUV + BuildMultiChartCollarUvTables
        //    Constructs a 3-chart 40-segment collar + 2 lower torso rings with 3 UV seam splits (mirrors UBE 2.0!)
        constexpr std::uint32_t kSegs = 40u;
        std::vector<agy_m3::Vec3> sPos;
        std::vector<std::pair<float, float>> sUv;
        std::vector<std::uint16_t> sTris;
        // 3 charts spanning angular intervals [0..10], [10..30], [30..40] with distinct UV islands
        const std::array<std::pair<std::uint32_t, std::uint32_t>, 3> charts = {{{0u, 10u}, {10u, 30u}, {30u, 40u}}};
        const std::array<float, 3> chartU0 = { 0.075f, 0.310f, 0.590f };
        const std::array<float, 3> chartU1 = { 0.115f, 0.395f, 0.630f };
        for (std::size_t c = 0; c < 3u; ++c) {
            const std::uint32_t s0 = charts[c].first, s1 = charts[c].second;
            const std::uint32_t cols = s1 - s0 + 1u;
            const std::uint16_t baseV = static_cast<std::uint16_t>(sPos.size());
            for (std::uint32_t row = 0; row < 3u; ++row) {
                const float z = 112.1f - static_cast<float>(row) * 1.8f;
                const float r = 3.5f + static_cast<float>(row) * 0.45f;
                const float vTex = 0.485f + static_cast<float>(row) * 0.014f;
                for (std::uint32_t k = 0; k < cols; ++k) {
                    const float ang = static_cast<float>(s0 + k) / static_cast<float>(kSegs) * 2.0f * 3.14159265f;
                    const float x = r * std::sin(ang);
                    const float y = -1.5f - r * std::cos(ang);
                    sPos.push_back({ x, y, z });
                    const float frac = static_cast<float>(k) / static_cast<float>(cols - 1u);
                    sUv.push_back({ chartU0[c] + (chartU1[c] - chartU0[c]) * frac, vTex });
                }
            }
            for (std::uint32_t row = 0; row < 2u; ++row) {
                for (std::uint32_t k = 0; k + 1u < cols; ++k) {
                    const std::uint16_t a = static_cast<std::uint16_t>(baseV + row * cols + k);
                    const std::uint16_t b = static_cast<std::uint16_t>(a + 1u);
                    const std::uint16_t d = static_cast<std::uint16_t>(baseV + (row + 1u) * cols + k);
                    const std::uint16_t eV = static_cast<std::uint16_t>(d + 1u);
                    sTris.insert(sTris.end(), { a, d, b, b, d, eV });
                }
            }
        }
        agy_m3::CachedCollarTopology weldedTopo{};
        check(agy_m3::ExtractCollarTopology(sPos.data(), static_cast<std::uint32_t>(sPos.size()), sTris.data(), sTris.size() / 3u, weldedTopo),
              "3D-welded ExtractCollarTopology must extract closed collar across 3 UV seam splits");
        check(weldedTopo.valid && weldedTopo.cycleVertices.size() == kSegs,
              "Welded collar loop must contain exact 40 unique collar vertices");
        std::vector<std::pair<float, float>> splitRingUvs;
        for (std::uint16_t vi : weldedTopo.cycleVertices) splitRingUvs.push_back(sUv[vi]);
        check(!metahead_fw::IsSingleChartCollarUV(splitRingUvs), "3-chart UBE-style collar must be classified as multi-chart");
        std::vector<std::pair<float, float>> singleRingUvs;
        for (std::uint32_t i = 0; i < 26u; ++i) {
            const float a = static_cast<float>(i) / 26.0f * 2.0f * 3.14159265f;
            singleRingUvs.push_back({ 0.500f + 0.040f * std::sin(a), 0.549f - 0.034f * std::cos(a) });
        }
        check(metahead_fw::IsSingleChartCollarUV(singleRingUvs), "Vanilla/CBBE/BHUNP collar must stay single-chart");

        std::vector<std::array<float, 2>> outBot, outTop;
        std::uint64_t uvTableHash = 0u;
        const bool builtMulti = metahead_fw::BuildMultiChartCollarUvTables(
            static_cast<std::uint32_t>(sPos.size()),
            weldedTopo.cycleVertices,
            [&](std::uint32_t vi) { return sPos[vi]; },
            [&](std::uint32_t vi) { return sUv[vi]; },
            [&](auto&& emit) {
                for (std::size_t t = 0; t + 2u < sTris.size(); t += 3u) emit(sTris[t], sTris[t + 1u], sTris[t + 2u]);
            },
            outBot, outTop, uvTableHash, 2048u);
        check(builtMulti && outBot.size() == 2048u && outTop.size() == 2048u && uvTableHash != 0u,
              "BuildMultiChartCollarUvTables must produce valid 2048-column tables");
        for (std::size_t col = 0; col < 2048u; ++col) {
            const float bu = outBot[col][0];
            const bool inChart = (bu >= 0.074f && bu <= 0.116f) || (bu >= 0.309f && bu <= 0.396f) || (bu >= 0.589f && bu <= 0.631f);
            check(inChart, "Multi-chart collar UV leaked into empty inter-chart gutter!");
            check(outTop[col][1] > outBot[col][1] + 0.005f, "Multi-chart inward UV must point strictly into torso skin!");
        }

        // 3. Hardware-aware SkinComposeResolution budget & INI round-trip
        check(metahead_fw::FrameworkConfig::ChooseSkinComposeDimension(0u, 16384u, 8192u) == 2048u, "16GB/8GB Auto -> 2048");
        check(metahead_fw::FrameworkConfig::ChooseSkinComposeDimension(0u, 8192u, 6144u) == 1024u, "8GB RAM Auto -> 1024");
        check(metahead_fw::FrameworkConfig::ChooseSkinComposeDimension(0u, 4096u, 2048u) == 1024u, "4GB RAM Auto -> 1024");
        check(metahead_fw::FrameworkConfig::ChooseSkinComposeDimension(0u, 16384u, 4096u) == 1024u, "4GB VRAM Auto -> 1024");
        check(metahead_fw::FrameworkConfig::ChooseSkinComposeDimension(2048u, 4096u, 2048u) == 2048u, "Explicit 2048 override");
        check(metahead_fw::FrameworkConfig::ChooseSkinComposeDimension(1024u, 32768u, 24576u) == 1024u, "Explicit 1024 override");
        metahead_fw::FrameworkConfig cfgCheck{};
        cfgCheck.LoadFromText("SkinComposeResolution=1024\n");
        check(cfgCheck.skinComposeResolution == 1024u, "INI SkinComposeResolution=1024 parse");
        cfgCheck.LoadFromText("SkinComposeResolution=2048\n");
        check(cfgCheck.skinComposeResolution == 2048u, "INI SkinComposeResolution=2048 parse");
        cfgCheck.LoadFromText("SkinComposeResolution=Auto\n");
        check(cfgCheck.skinComposeResolution == 0u, "INI SkinComposeResolution=Auto parse");

        // 4. Unused head-pack GPU eviction safety (when GPU packs were loaded in this run)
        std::string firstGpuLoadedId;
        std::size_t gpuLoadedCount = 0u;
        for (const auto& [pid, pdata] : reg.loadedPacks) {
            if (pdata.gpuPack.loaded) {
                if (firstGpuLoadedId.empty()) firstGpuLoadedId = pid;
                ++gpuLoadedCount;
            }
        }
        if (gpuLoadedCount >= 2u) {
            std::unordered_set<std::string> keepOne{ firstGpuLoadedId };
            check(reg.HasUnusedGpuPack(keepOne), "Expected unused loaded GPU pack before eviction");
            const std::size_t ev = reg.ReleaseUnusedGpuPacks(keepOne);
            check(ev == gpuLoadedCount - 1u && !reg.HasUnusedGpuPack(keepOne), "ReleaseUnusedGpuPacks must evict all unreferenced packs");
            check(reg.loadedPacks.at(firstGpuLoadedId).gpuPack.loaded, "Active pack GPU must remain loaded");
        }
        std::cout << "v3516_universal_body_and_budget=PASS\n";
    }

    // v3.5.17 Universal Dynamic Hair-Bone Ownership Safety & Engine-Faithful Child-Span Regression Suite:
    // Reproduces the exact Faster HDT-SMP 2.5.0 `cleanHead()` double-DecRef + 0x128-byte LIFO pool reuse
    // interaction discovered during eyebrow-swap-and-back testing after HairFit, and verifies:
    //   1. `activeChildSpanBound` / `forEachActiveChild` match Skyrim's `free_idx()` bound and never walk
    //      stale/poisoned slots in `[free_idx(), capacity())`.
    //   2. `collectActiveSubtreeObjects` / `isAttachedInActiveSubtree` safely verify nested live bones,
    //      reject detached/stale pointers without dereferencing them, and remain bounded on synthetic cycles.
    //   3. Non-owning dynamic bone tracking leaves newly reallocated FSMP bones intact (`refcount == 1`,
    //      still attached under `NPC Head [Head]`), whereas an owning `NiPointer` reproduces the exact
    //      premature-free corruption of the live child slot.
    {
        struct MockNode;
        struct MockPtr {
            MockNode* p = nullptr;
            MockNode* get() const noexcept { return p; }
        };
        struct MockChildren {
            std::vector<MockPtr> storage;
            std::uint16_t freeIdx = 0u;
            std::uint16_t cap = 0u;
            MockPtr* begin() noexcept { return storage.empty() ? nullptr : storage.data(); }
            const MockPtr* begin() const noexcept { return storage.empty() ? nullptr : storage.data(); }
            std::uint16_t free_idx() const noexcept { return freeIdx; }
            std::uint16_t capacity() const noexcept { return cap; }
        };
        struct MockNode {
            std::int32_t refCount = 0;
            bool alive = true;
            bool isNode = true;
            MockNode* parent = nullptr;
            MockChildren children;
            MockChildren& GetChildren() noexcept { return children; }
            const MockChildren& GetChildren() const noexcept { return children; }
            MockNode* AsNode() noexcept { return isNode ? this : nullptr; }
            void IncRef() noexcept { ++refCount; }
            void DecRef(std::vector<MockNode*>& freePool) noexcept {
                if (--refCount == 0) {
                    alive = false;
                    parent = nullptr;
                    children.storage.clear();
                    children.freeIdx = 0u;
                    children.cap = 0u;
                    freePool.push_back(this);
                }
            }
            void AttachChild(MockNode* child) {
                child->IncRef();
                child->parent = this;
                if (children.freeIdx >= children.storage.size()) {
                    children.storage.resize(static_cast<std::size_t>(children.freeIdx) + 4u);
                    children.cap = static_cast<std::uint16_t>(children.storage.size());
                }
                children.storage[children.freeIdx++].p = child;
            }
            void DetachChild2(MockNode* child, std::vector<MockNode*>& freePool) {
                const std::size_t bound = metahead::activeChildSpanBound(children);
                for (std::size_t i = 0; i < bound; ++i) {
                    if (children.storage[i].p == child) {
                        children.storage[i].p = nullptr;
                        child->parent = nullptr;
                        child->DecRef(freePool);
                        return;
                    }
                }
            }
        };

        // 1. Engine-faithful active child span bound (`free_idx()` vs `capacity()`)
        MockNode parentNode{}, liveChildA{}, liveChildB{}, staleTailPoison{};
        staleTailPoison.alive = false;
        parentNode.children.storage = { {&liveChildA}, {nullptr}, {&liveChildB}, {&staleTailPoison}, {&staleTailPoison} };
        parentNode.children.freeIdx = 3u;
        parentNode.children.cap = 5u;
        check(metahead::activeChildSpanBound(parentNode.children) == 3u, "activeChildSpanBound must stop at free_idx");
        std::vector<const MockNode*> visitedChildren;
        metahead::forEachActiveChild(&parentNode, [&](MockNode* c) { visitedChildren.push_back(c); });
        check(visitedChildren.size() == 2u && visitedChildren[0] == &liveChildA && visitedChildren[1] == &liveChildB,
              "forEachActiveChild must skip nulls and never read past free_idx into poisoned capacity tail");
        // Clamp safety when free_idx > capacity or storage is empty
        MockChildren emptyChildren{};
        emptyChildren.freeIdx = 7u;
        emptyChildren.cap = 4u;
        check(metahead::activeChildSpanBound(emptyChildren) == 0u, "null data pointer must yield 0 active children");
        parentNode.children.freeIdx = 99u;
        check(metahead::activeChildSpanBound(parentNode.children) == 5u, "free_idx > capacity must clamp to capacity");
        parentNode.children.freeIdx = 3u;

        // 2. Bounded subtree collection & cycle resistance
        MockNode headBone{}, faceNode{}, hairBoneA{}, hairBoneB{}, detachedBone{};
        std::vector<MockNode*> dummyPool;
        headBone.AttachChild(&faceNode);
        headBone.AttachChild(&hairBoneA);
        hairBoneA.AttachChild(&hairBoneB);
        std::vector<const MockNode*> liveHeadSet;
        metahead::collectActiveSubtreeObjects<MockNode>(&headBone, liveHeadSet, [](MockNode* n) { return n ? n->AsNode() : nullptr; });
        check(metahead::containsLiveSceneObject(liveHeadSet, &hairBoneA) &&
              metahead::containsLiveSceneObject(liveHeadSet, &hairBoneB) &&
              metahead::isAttachedInActiveSubtree<MockNode>(&headBone, &hairBoneB, [](MockNode* n) { return n ? n->AsNode() : nullptr; }) &&
              !metahead::containsLiveSceneObject(liveHeadSet, &detachedBone) &&
              !metahead::isAttachedInActiveSubtree<MockNode>(&headBone, &detachedBone, [](MockNode* n) { return n ? n->AsNode() : nullptr; }),
              "Active subtree verification must accept attached hair bones and reject detached pointers");
        // Synthetic cycle must terminate cleanly within bounds
        MockNode cycA{}, cycB{};
        cycA.children.storage = { {&cycB} }; cycA.children.freeIdx = 1u; cycA.children.cap = 1u;
        cycB.children.storage = { {&cycA} }; cycB.children.freeIdx = 1u; cycB.children.cap = 1u;
        std::vector<const MockNode*> cycOut;
        metahead::collectActiveSubtreeObjects<MockNode>(&cycA, cycOut, [](MockNode* n) { return n ? n->AsNode() : nullptr; }, 8u, 32u);
        check(cycOut.size() <= 32u && !cycOut.empty(), "Subtree walk must remain strictly bounded on cyclic graphs");

        // 3. Exact FSMP 2.5.0 cleanHead() double-DecRef + LIFO fixed-pool reuse simulation
        auto runFsmpSwapCycle = [](bool holdOwningRefOnDynamicBone, bool& outNewBoneAlive, std::int32_t& outNewBoneRefCount,
                                   bool& outDetachedBoneSafelyRejected) {
            MockNode arena[2]{};
            std::vector<MockNode*> lifoPool{ &arena[1], &arena[0] };
            auto allocFromPool = [&]() -> MockNode* {
                MockNode* n = lifoPool.back();
                lifoPool.pop_back();
                *n = MockNode{};
                n->alive = true;
                return n;
            };

            MockNode npcHead{};
            // Step A: Initial FSMP doSkeletonMerge attaches hair bone (`refcount = 1`)
            MockNode* boneOld = allocFromPool();
            npcHead.AttachChild(boneOld);
            check(boneOld->refCount == 1 && boneOld->alive, "Initial FSMP bone must start at refcount=1");

            // Step B: HairDrawPose / HairMotionWatch observes `boneOld`
            const MockNode* tracked = boneOld;
            if (holdOwningRefOnDynamicBone) boneOld->IncRef(); // Legacy bug: refcount becomes 2

            // Step C: Eyebrow swap triggers FixSkinInstances -> FSMP cleanHead(boneOld):
            //   parent->DetachChild2(boneOld);  // decrements refcount by 1
            //   boneOld->DecRef();              // FSMP 2.5.0 extra DecRef bug!
            npcHead.DetachChild2(boneOld, lifoPool);
            boneOld->DecRef(lifoPool);

            // Step D: Immediately inside the same FixSkinInstances, FSMP doSkeletonMerge clones new hair bone:
            // Skyrim's 0x128-byte LIFO pool reuses the EXACT freed address `boneOld`!
            MockNode* boneNew = allocFromPool();
            check(boneNew == boneOld, "LIFO pool must reuse exact freed bone slot (reproducing 0x2605AF86378)");
            npcHead.AttachChild(boneNew);
            check(boneNew->alive && boneNew->refCount == 1, "Rebuilt FSMP bone starts alive with refcount=1");

            // Step E: Stale HairDrawPose / HairMotionWatch is torn down after FixSkinInstances
            if (holdOwningRefOnDynamicBone) {
                const_cast<MockNode*>(tracked)->DecRef(lifoPool);
            }
            tracked = nullptr;

            // Inspect the live child slot inside `npcHead->children`!
            outNewBoneAlive = boneNew->alive;
            outNewBoneRefCount = boneNew->refCount;

            // Step F: Also verify asynchronous detachment without reallocation is safely rejected without dereference
            const MockNode* watchedDetached = boneNew;
            npcHead.DetachChild2(boneNew, lifoPool);
            boneNew->DecRef(lifoPool);
            std::vector<const MockNode*> postDetachLive;
            metahead::collectActiveSubtreeObjects<MockNode>(&npcHead, postDetachLive, [](MockNode* n) { return n ? n->AsNode() : nullptr; });
            outDetachedBoneSafelyRejected = !metahead::containsLiveSceneObject(postDetachLive, watchedDetached);
        };

        bool legacyAlive = true, fixedAlive = false, legacyDetachedOk = false, fixedDetachedOk = false;
        std::int32_t legacyRef = 0, fixedRef = 0;
        runFsmpSwapCycle(true, legacyAlive, legacyRef, legacyDetachedOk);
        check(!legacyAlive && legacyRef == 0,
              "Owning NiPointer on FSMP bone must reproduce premature-free corruption of reused live bone");
        runFsmpSwapCycle(false, fixedAlive, fixedRef, fixedDetachedOk);
        check(fixedAlive && fixedRef == 1 && fixedDetachedOk,
              "v3.5.17 non-owning verified tracking must keep rebuilt FSMP bone alive (refcount=1) and safely reject detached bones");
        std::cout << "v3517_fsmp_dynamic_bone_safety=PASS legacy_bug_reproduced=true fixed_reused_bone_alive=true\n";
    }
    for (const auto& [targetId,target] : reg.loadedPacks) {
        if (!target.geomLoaded || target.geomPack.parts.empty()) continue;
        const auto& dst=target.geomPack.parts.front().restPos;
        checkHairFitControls(dst,targetId);
        for (const auto& [donorId,donor] : reg.loadedPacks) {
            if (targetId==donorId || !donor.geomLoaded || donor.geomPack.parts.empty() || donor.meta.hairs.empty()) continue;
            const auto& src=donor.geomPack.parts.front().restPos;
            metahead_fw::CanonicalHairSurface fit;
            const bool mixedTopology=src.size()!=dst.size();
            const auto& ownerScalp=donor.geomPack.scalpToHeadRender;
            const auto& receiverScalp=target.geomPack.scalpToHeadRender;
            check(fit.build(src,dst,ownerScalp,receiverScalp,donor.hairFaceAnchors,target.hairFaceAnchors),
                  "Cross-head face or scalp correspondence");
            const std::size_t landmarks=mixedTopology ? ownerScalp.size() : src.size();
            double before=0.,after=0.;
            for (std::size_t i=0; i<landmarks; ++i) {
                const auto p=mixedTopology ? src[ownerScalp[i]] : src[i];
                const auto q=mixedTopology ? dst[receiverScalp[i]] : dst[i];
                const auto a=p-q, b=fit.fit(p)-q;
                before+=agy_m3::Dot(a,a);after+=agy_m3::Dot(b,b);
            }
            check(std::isfinite(after) && after<=before+1.e-6*landmarks,"Measured surface follows the receiver");
            if (mixedTopology) {
                std::size_t samples=0;
                double travel=0.;
                for (const auto& part:donor.geomPack.parts) {
                    const auto& names=donor.meta.hairs.front().geometryNodes;
                    if (std::find(names.begin(),names.end(),part.name)==names.end() || part.name==donor.meta.hairs.front().scalpNode) continue;
                    for (const auto& p:part.restPos) {
                        const auto d=fit.fit(p)-p;
                        travel+=agy_m3::Dot(d,d);
                        ++samples;
                    }
                }
                check(std::isfinite(travel),"Finite mixed-topology hair displacement");
                std::cout<<"mixed hair donor="<<donorId<<" receiver="<<targetId<<" correspondences="<<landmarks
                         <<" landmarks_rms_before="<<std::sqrt(before/landmarks)<<" after="<<std::sqrt(after/landmarks)
                         <<" measured_hair_vertices="<<samples<<" hair_rms_motion="<<(samples ? std::sqrt(travel/samples) : 0.)<<"\n";
            }
            for (const auto& groom : donor.meta.hairs) {
                check(!metahead_fw::HasPrefittedHairSurface(&groom,"",target.meta.faceNifSha256),"Only declared receivers bypass the surface fit");
                if (groom.prefitFaceSha256.contains(targetId)) {
                    check(target.meta.faceNifSha256.size()==64 &&
                          !metahead_fw::HasPrefittedHairSurface(&groom,targetId,""),"Unknown receiver face must use automatic fit");
                }
                if (!metahead_fw::HasPrefittedHairSurface(&groom,targetId,target.meta.faceNifSha256,!mixedTopology)) continue;
                agy_m3::Vec3 pivot{},offset{};
                float scale=1.f;
                metahead_fw::EvaluateCrossPackHairTransform(dst,dst,1,0,0,pivot,scale,offset,true);
                check(std::abs(scale-1.f)<1e-6f && agy_m3::Length(offset)<1e-6f,"Exact authored default placement");
                metahead_fw::EvaluateCrossPackHairTransform(dst,dst,1.06f,-.35f,1.25f,pivot,scale,offset,true);
                check(std::abs(scale-1.06f)<1e-6f && std::abs(offset.y+.35f)<1e-6f && std::abs(offset.z-1.25f)<1e-6f,
                    "Manual edits retained after prefit");
                std::cout<<"prefit donor="<<donorId<<" target="<<targetId<<" manual=PASS\n";
            }
        }
    }
    const auto legacyCount=std::count_if(reg.entries.begin(),reg.entries.end(),[](const auto& e){return e.resourceParts.empty();});
    auto priorRejections=reg.rejectedPackWarnings.size();
    auto resources=reg.entries.size()-legacyCount;
    reg.RemoveHeadsWithMissingCarrier();
    check(reg.entries.size()==legacyCount && reg.loadedPacks.size()==legacyCount &&
          reg.rejectedPackWarnings.size()==priorRejections+resources,"Disabled shared carrier must isolate exactly resource heads");
    check(reg.defaultPackId==(reg.entries.empty() ? "" : reg.entries.front().packId),"Default selection follows registered surviving heads");
    for (auto kind:{metahead_fw::GroomCategory::kHair,metahead_fw::GroomCategory::kEyelash,
                    metahead_fw::GroomCategory::kEyebrow,metahead_fw::GroomCategory::kBeard})
        for (const auto& g:reg.GetModularGrooms(kind)) check(reg.FindEntry(g.ownerPackId),"Orphan groom after disabling the carrier");
    std::cout<<"missing_shared_carrier=isolated resources="<<resources<<" surviving_legacy_heads="<<legacyCount<<"\n";
    std::cout<<"PASS registry_and_reference_replay\n";return 0;
} catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<"\n";return 1;}
