#include <map>

inline void checkPortraitLightEditsAndStairs() {
    using namespace metahead_fw;
    StudioUiStateBridge bridge;
    StudioUiSnapshot a,b;
    a.activeFid=20; a.activeHandle=100; a.studioSession=1;
    b.activeFid=75; b.activeHandle=200; b.studioSession=1;
    StudioLightConfig warm,cool;
    warm.ApplyPreset(1); warm.keepInGame=true; warm.colorRGB[0]=.72f;
    cool.ApplyPreset(2); cool.fillColorRGB[1]=.31f;
    bridge.PublishSnapshotFromMain(a);
    check(bridge.PushLightConfigFromRender(warm,a)>0,"Queue A's warm light");
    StudioActorSummary target{};target.formID=b.activeFid;target.runtimeHandle=b.activeHandle;
    bridge.PushSelectTargetFromRender(target,a);
    bridge.PublishSnapshotFromMain(b);
    check(bridge.PushLightConfigFromRender(cool,a)==0,"Stale A draw accepted on B");
    check(bridge.PushLightConfigFromRender(cool,b)>0,"Queue B's cool light");
    std::map<unsigned,SavedPortraitLight> saved;
    auto apply=[&](const StudioLightEdit& edit){
        const auto& view=edit.lightActor==a.activeFid ? a : b;
        StudioLightConfig cfg;
        check(!edit.ReadForReference(2,view.activeFid,view.activeHandle,cfg) &&
              !edit.ReadForReference(1,view.activeFid,view.activeHandle+1,cfg),"Stale session or recycled handle");
        check(edit.ReadForReference(1,view.activeFid,view.activeHandle,cfg),"Lost outgoing character edit");
        saved[view.activeFid]=SavedPortraitLight::Pack(view.activeFid,cfg);
    };
    auto pending=bridge.TakeLightsForSave();
    pending.ForEachLight(apply);
    auto commands=bridge.DrainCommandsOnMain();
    check(!commands.hasLightChange && commands.selectTargetFid==b.activeFid,"Saving swallowed the roster change");
    StudioLightConfig ca,cb;
    check(saved.size()==2 && saved.at(a.activeFid).Read(ca) && saved.at(b.activeFid).Read(cb) &&
          ca.keepInGame && !cb.keepInGame && ca.presetIndex==1 && cb.presetIndex==2 &&
          ca.colorRGB[0]==.72f && cb.fillColorRGB[1]==.31f,"Saved owner settings crossed");
    cool.ApplyPreset(cool.kPresetOff);
    bridge.PushLightConfigFromRender(cool,b);
    bridge.DrainCommandsOnMain(true).ForEachLight(apply);
    check(!bridge.PushLightConfigFromRender(warm,b),"Late draw reopened a closed lighting session");
    b.studioSession=2; bridge.PublishSnapshotFromMain(b);
    check(saved.at(b.activeFid).Read(cb) && !cb.keepInGame && !cb.enabled && cb.fillColorRGB[1]==.31f &&
          saved.at(a.activeFid).Read(ca) && ca.keepInGame && ca.colorRGB[0]==.72f &&
          bridge.PushLightConfigFromRender(ca,b)>0,"Reopen, ambient colour or owner isolation failed");

    cb.ResumeLighting();
    check(cb.enabled && cb.presetIndex==-1 && cb.fillColorRGB[1]==.31f,"Resuming lost the owner's custom palette");
    StudioLightConfig flat;
    flat.ApplyPreset(4); flat.ApplyPreset(flat.kPresetOff); flat.ResumeLighting();
    check(flat.presetIndex==4 && flat.radius==260.f,"Resuming ambient did not restore the selected preset");

    struct P { float x=0,y=0,z=0; };
    auto lamps=EvaluatePortraitLights(warm);
    float maxVisibleError=0,maxFirstPersonLag=0;
    for (unsigned hz:{30u,60u,120u}) for (bool visible:{false,true}) {
        std::vector<float> original;
        for (unsigned presentations:{1u,2u,4u}) {
            std::optional<uint32_t> previous;
            metahead::portrait::GameplayLightFollow<P> follow;
            P origin{480,-260,1800},head=origin;head.z+=116.f;
            follow.Preview(origin,0,1,head,P{480,-160,head.z},0,&head,&origin);
            unsigned ticks=0;
            for (unsigned frame=0;frame<4*hz;++frame) {
                const float t=static_cast<float>(frame)/hz;
                const float rise=(t<2.f ? t : 4.f-t)*72.f;
                P root=origin;root.z=1800+rise;
                origin.z=1800+std::floor(rise/12.f)*12.f;
                head.z=root.z+116;
                const auto now=static_cast<uint64_t>(std::lround(1000*t));
                for (unsigned repeat=0;repeat<presentations;++repeat) {
                    if (!metahead::portrait::NextGameplayLightFrame(previous,frame)) continue;
                    ++ticks;
                    auto pos=follow.Positions(origin,0,1,visible?&head:nullptr,0,now,lamps,
                        [&](P& p){p=head;return true;},visible?&root:nullptr);
                    const float z=pos[0].z-116-lamps[0].offset[2];
                    if (visible) maxVisibleError=std::max(maxVisibleError,std::abs(z-root.z));
                    else maxFirstPersonLag=std::max(maxFirstPersonLag,std::abs(z-origin.z));
                    if (presentations==1) original.push_back(z);
                    else check(original.at(frame)==z,"Extra display frames changed a scene lamp");
                }
            }
            check(ticks==4*hz,"Incorrect game update count under repeated presentations");
            origin.z=15000;
            auto tele=follow.Positions(origin,0,1,nullptr,0,4100,lamps,[](P&){return false;});
            check(std::abs(tele[0].z-origin.z-116-lamps[0].offset[2])<.002f,"Lamp lagged after a teleport");
        }
    }
    check(maxVisibleError<.002f && maxFirstPersonLag>0 && maxFirstPersonLag<8.002f,"Stair altitude error");
    std::cout<<"portrait_edit save_before_drain, switch, close, reopen, old handle and independent off colour PASS\n"
             <<"stairs 30/60/120 native Hz, x1/x2/x4 presentation, up/down/teleport, visible_root_error="
             <<maxVisibleError<<" first_person_max_lag="<<maxFirstPersonLag<<" game_units PASS\n";
}
