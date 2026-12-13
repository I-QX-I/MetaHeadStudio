#include "../src/metahead-framework/studio_luxury_ui.h"
#include "../src/metahead-framework/studio_pointer.h"
#include "../src/metahead-framework/extension_catalog.h"
#include "../src/metahead-framework/reference_scene.h"
#include "../src/agy-m3-geometry-sculpt/geometry_sculpt_core.h"
#include <imgui_internal.h>
#include <iostream>
#include <stdexcept>

static void verifyInstalledMuscleResponse(const std::filesystem::path& data,const std::array<float,3>& strengths) {
    auto read=[](const std::filesystem::path& path) {
        std::ifstream stream(path,std::ios::binary);
        if (!stream) throw std::runtime_error("Missing installed muscle test input: "+path.filename().string());
        return std::vector<std::uint8_t>{std::istreambuf_iterator<char>(stream),{}};
    };
    const auto catalog=data/"SKSE/Plugins/MetaHeadPacks";
    if (!std::filesystem::is_directory(catalog)) return;
    for (const auto& directory : std::filesystem::directory_iterator(catalog)) {
        const auto dir=directory.path();
        if (!std::filesystem::is_regular_file(dir/"pack.json") ||
            !std::filesystem::is_regular_file(dir/"NeckMusclePSD.bin")) continue;
        const auto id=dir.filename().string();
        auto neck=read(dir/"NeckBasis_G.bin"),sculpt=read(dir/"SculptBasis.bin"),raw=read(dir/"NeckMusclePSD.bin");
        agy_m3::CanonicalGeometryPack pack; agy_m3::NeckMusclePsdPack psd; std::string error;
        if(!pack.LoadFromMemory(neck.data(),neck.size(),sculpt.data(),sculpt.size(),error) ||
           !psd.LoadForGeometry(raw.data(),raw.size(),pack,error)) throw std::runtime_error(error);
        std::vector<agy_m3::Vec3> neutral,deltas;
        std::vector<agy_m3::NeckNormalDeltaQuat> normals;
        for (auto vertex:psd.neckVertIndices) neutral.push_back(pack.parts.front().restPos.at(vertex));
        const auto spine=pack.restBones[0].Upper3x3(),head=pack.restBones[2].Upper3x3();
        for(float degrees:{-30.f,30.f,0.f}) {
            const auto turned=agy_m3::RotZMat3(degrees*std::numbers::pi_v<float>/180.f)*head;
            std::array<float,3> peak{};
            for(std::size_t n=0;n<strengths.size();++n) {
                auto weights=agy_m3::EvaluateNeckMusclePoseWeights(pack,spine,turned,strengths[n]);
                agy_m3::EvaluateNeckMuscleDeltasAndDeltaQuats(psd,weights.w,neutral.data(),deltas,normals);
                for(std::size_t i=0;i<deltas.size();++i) {
                    const float d=agy_m3::Length(deltas[i]);
                    if(!std::isfinite(d) || (!psd.neckFreeMask[i] && d>1e-5f)) throw std::runtime_error("Muscle moved a locked vertex");
                    peak[n]=std::max(peak[n],d);
                }
            }
            if(peak[0]!=0 || (degrees==0 ? peak[2]!=0 : (peak[1]<.01f || std::abs(peak[2]-4*peak[1])>.0001f)))
                throw std::runtime_error("UI strength did not reach the installed head's vertex response");
            std::cout<<"studio_muscle "<<id<<" turn="<<degrees<<" peak="<<peak[0]<<","<<peak[1]<<","<<peak[2]<<"\n";
        }
    }
}

void verifyStudioClicks(const std::filesystem::path& installed, bool extended) {
    using namespace metahead_fw;
    struct Context {
        Context() { ImGui::CreateContext(); }
        ~Context() { ImGui::DestroyContext(); }
    } context;
    auto expect=[](bool yes,const char* check) {
        if (!yes) throw std::runtime_error(std::string("Studio click: ")+check);
    };
    auto& io=ImGui::GetIO();
    {
        auto catalog = std::make_shared<StudioStaticCatalog>();
        for (uint32_t i=0; i<535; ++i) {
            catalog->externalHairs.push_back({"Example.esp", i, "hair"+std::to_string(i),
                                              "External hair", i%2==0, i%2!=0});
        }
        metahead_ui::ExternalGroomRows rows;
        unsigned rescans=0;
        for (unsigned frame=0; frame<144; ++frame)
            rescans += rows.update(catalog,catalog->externalHairs,"example",true,false);
        expect(rescans==1 && rows.indices.size()==267 && rows.genderTotal==267,"unchanged external browser rescanned");
        expect(rows.update(catalog,catalog->externalHairs,"HAIR534",true,true) && rows.indices==std::vector<std::size_t>{534},
               "updated query and target gender");
        expect(rows.update(catalog,catalog->externalEyebrows,"",false,false) && rows.indices.empty(),"pool changed");
        auto replacement=std::make_shared<StudioStaticCatalog>();
        replacement->externalEyebrows.push_back({"New.esp",5,"Brow","New",true,false});
        expect(rows.update(replacement,replacement->externalEyebrows,"",false,false) && rows.indices.size()==1,
               "replacement catalog");
        expect(rows.update({},replacement->externalEyebrows,"",false,false),"mutable inline catalog");
        replacement->externalEyebrows.clear();
        expect(rows.update({},replacement->externalEyebrows,"",false,false) && rows.indices.empty(),"inline rows stale");
        std::cout<<"studio_catalog 535 entries x 144 frames: "<<rescans<<" filter pass; query, gender, category, replacement PASS\n";
    }
    {
        metahead_ui::StudioPointer p;
        const ImVec2 display{2560,1440}, centre{1280,720};
        for (const double hz : {20., 60., 144.}) {
            p.open(display, true, centre);
            for (int i=0; i<80; ++i) {
                const ImVec2 os = i % 2 ? centre : ImVec2{1290,730};
                p.begin(display, true, true, os, 1./hz, {1.25f,-.5f});
                p.mouse({1.25f,-.5f},true,os);
                expect(p.pos.x==1280.f+(i+1)*1.25f && p.pos.y==720.f-(i+1)*.5f,"relative drag with OS recentres");
            }
            p.begin(display,false,true,{0,0},1./hz);
            p.mouse({},true,{0,0});
            expect(p.pos.x==1380.f,"idle OS warp after drag");
            for (int i=1; i<=12; ++i) {
                p.begin(display,false,true,{float(i),1},1./hz);
                p.mouse({},true,{float(i),1});
            }
            expect(!p.relative && p.pos.x==12.f,"OS-only device reacquires pointer");
            p.travel(9,0);
            p.begin(display,false,true,{12,1},1./hz);
            p.mouse({},true,{12,1});
            expect(p.pos.x==21.f,"stationary OS mouse leaves pad cursor alone");
            p.begin({1280,720},true,true,{6,.5f},1./hz);
            p.mouse({.5f,0},true,{6,.5f});
            expect(p.pos.x==11.f,"resized surface preserves relative position");
        }
        std::cout<<"studio_pointer relative/absolute/pad/resize at 20/60/144 Hz PASS\n";
    }
    io.IniFilename=nullptr;
    io.DisplaySize={1920,1080};
    io.DeltaTime=1.f/60.f;
    unsigned char* pixels=nullptr;
    int width=0,height=0;
    io.Fonts->GetTexDataAsRGBA32(&pixels,&width,&height);
    StudioUiStateBridge bridge;
    StudioUiSnapshot snap;
    snap.activeFid=20;
    snap.activeHandle=0x100014u;
    snap.studioSession=1;
    snap.playerActor.formID=snap.activeFid;
    snap.playerActor.runtimeHandle=snap.activeHandle;
    snap.playerActor.isPlayer=true;
    snap.playerActor.canEquipMetaHead=true;
    snap.playerActor.canEditOriginalParts=true;
    snap.playerActor.displayName="Player";
    snap.roster.push_back(snap.playerActor);
    for (const char* pack:{"head-A","head-B"}) {
        auto& card=snap.packCards.emplace_back();
        card.hasMakeupStyles=true;
        card.hasBrowPowder=true;
        auto& meta=card.meta;
        meta.packId=pack;
        meta.displayNameEn=pack;
        meta.gender="female";
    }
    snap.activeState.ApplyPackDefaults(snap.packCards[0].meta,true);
    snap.activeState.metaHeadEnabled=false;
    bridge.PublishSnapshotFromMain(snap);
    metahead_ui::LuxuryUiSession session;
    session.recordTestBounds=true;
    session.langEn=true;
    const ImVec2 idle{680,70};
    auto frame=[&](ImVec2 pos,bool down,int button=0) {
        io.AddMousePosEvent(pos.x,pos.y);
        io.AddMouseButtonEvent(button,down);
        ImGui::NewFrame();
        metahead_ui::DrawLuxuryStudioAtelier(1920,1080,session,bridge,{});
        ImGui::Render();
    };
    auto click=[&](const char* control) {
        session.lastHeavyActionTime=-100;
        frame(idle,false);
        auto* rect=session.testHooks.Find(control);
        expect(rect && rect->valid,control);
        auto center=rect->Center();
        frame(center,false);
        frame(center,true);
        frame(center,false);
        frame(idle,false);
        std::cout<<"studio_input "<<control<<"\n";
        return bridge.DrainCommandsOnMain();
    };
    auto ack=[&](const StudioUiCommandBatch& command,int result) {
        snap.headActionActor=command.packCheckboxFid;
        snap.headActionRequest=command.packCheckboxRequest;
        snap.headActionResult=result;
        snap.activeMaterialPending=result==4;
        snap.headActionDetailEn=result==3 ? "Cannot bind test mesh" : "";
        ++snap.headActionSerial;
        ++snap.stateRevision;
        if (result!=3) snap.activeState=command.packCheckboxNextState;
        bridge.PublishSnapshotFromMain(snap);
        frame(idle,false);
    };
    // F2 on a selected reference publishes that NPC as the first active target.
    // Use the actual target bar hit boxes and main-thread command queue.
    auto& front=snap.frontNpcActor;
    front.formID=0x0001A69C;
    front.runtimeHandle=0x20001u;
    front.displayName="NPC";
    front.isFrontSelected=true;
    front.canEquipMetaHead=true;
    snap.roster.push_back(front);
    auto publishTarget=[&](std::uint32_t actor) {
        snap.activeFid=actor;
        snap.activeHandle=actor==snap.playerActor.formID ? snap.playerActor.runtimeHandle : front.runtimeHandle;
        ++snap.stateRevision;
        bridge.PublishSnapshotFromMain(snap);
        frame(idle,false);
    };
    publishTarget(front.formID);
    for (bool english : {false,true}) {
        session.langEn=english;
        frame(idle,false);
        expect(session.testHooks.Find("##camRst"),"camera remains available");
        for (unsigned i=0;i<7;++i) {
            const std::string id="##ex"+std::to_string(i);
            expect(!session.testHooks.Find(id.c_str()),"expression preview must be absent");
        }
    }
    snap.poseLocked=true;
    bridge.PublishSnapshotFromMain(snap); frame(idle,false);
    expect(session.testHooks.Find("##poseLockedRightOrbit"),"restricted character has in-panel right-orbit hint");
    snap.leftDragTurnsHead=false;
    bridge.PublishSnapshotFromMain(snap); frame(idle,false);
    expect(session.testHooks.Find("##poseLockedLeftOrbit"),"reversed bindings have in-panel left-orbit hint");
    snap.preserveCamera=true;
    bridge.PublishSnapshotFromMain(snap); frame(idle,false);
    expect(session.testHooks.Find("##preserveCamera") && !session.testHooks.Find("##camRst") &&
           !session.testHooks.Find("##poseLockedLeftOrbit"),"compatibility mode must not promise a portrait camera");
    snap.preserveCamera=false;
    snap.poseLocked=false; snap.leftDragTurnsHead=true;
    bridge.PublishSnapshotFromMain(snap); frame(idle,false);
    expect(!session.testHooks.Find("##poseLockedRightOrbit") && !session.testHooks.Find("##poseLockedLeftOrbit"),
        "pose hint cleared when free");
    std::cout<<"pose restriction inside Studio, both orbit bindings and release PASS\n";

    auto stageDrag=[&](int button, bool expectTurn) {
        const ImVec2 start{550,430}, end{635,385};
        frame(start,false,button);
        frame(start,true,button);
        bridge.DrainCommandsOnMain();
        frame(end,true,button);
        const auto moved=bridge.DrainCommandsOnMain();
        if (expectTurn) {
            expect(moved.headDeltaYawRad>0 && moved.headDeltaPitchRad>0 &&
                   moved.orbitDeltaYawRad==0 && moved.orbitDeltaPitchRad==0,"viewport drag did not turn the head");
            // Route the real frame's command through the eligibility, bone and gaze
            // routines for an NPC using an ordinary movement animation.
            const auto mode=metahead::ClassifyStudioPose(false,false,false,false,true);
            const agy_m3::Vec3 head{0,0,10};
            const auto pose=agy_m3::StudioTurnFromAnimation({}, {}, {}, head,
                moved.headDeltaYawRad,moved.headDeltaPitchRad,0.f);
            const auto facing=pose.newHeadWorldRot.Mul({0,1,0});
            const auto gaze=metahead::StudioGazeTarget(head,0.f,moved.headDeltaYawRad,moved.headDeltaPitchRad);
            expect(metahead::StudioCanTurn(mode) && metahead::StudioCanGuideGaze(mode,true) &&
                   facing.x<-.01f && facing.z>.01f && gaze.x<head.x && gaze.z>head.z+4.f,
                   "viewport movement did not reach the expected bone and native gaze direction");
        } else {
            expect(moved.orbitDeltaYawRad>0 && moved.orbitDeltaPitchRad<0 &&
                   moved.headDeltaYawRad==0 && moved.headDeltaPitchRad==0,"viewport orbit also turned the head");
        }
        frame(end,true,button);
        const auto held=bridge.DrainCommandsOnMain();
        expect(held.headDeltaYawRad==0 && held.orbitDeltaYawRad==0,"stationary drag drifted");
        frame(start,true,button);
        const auto returned=bridge.DrainCommandsOnMain();
        expect(std::abs(returned.headDeltaYawRad+moved.headDeltaYawRad)<1e-5f &&
               std::abs(returned.orbitDeltaYawRad+moved.orbitDeltaYawRad)<1e-5f,"reverse drag lost travel");
        frame(start,false,button);
        frame(end,false,button);
        const auto released=bridge.DrainCommandsOnMain();
        expect(released.headDeltaYawRad==0 && released.orbitDeltaYawRad==0,"released pointer kept turning");
    };
    for (auto actor : {front.formID, snap.playerActor.formID}) {
        publishTarget(actor);
        for (bool leftTurns : {true,false}) {
            snap.leftDragTurnsHead=leftTurns;
            bridge.PublishSnapshotFromMain(snap);
            stageDrag(0,leftTurns);
            stageDrag(1,!leftTurns);
        }
    }
    snap.leftDragTurnsHead=true;
    publishTarget(front.formID);
    std::cout<<"studio_viewport_drag player+NPC left/right reversed held release PASS\n";
    const auto selectPlayer=click("##tPc");
    expect(selectPlayer.selectTargetFid==snap.playerActor.formID,"NPC to player from target bar");
    publishTarget(selectPlayer.selectTargetFid);
    const auto selectNpc=click("##tNpc");
    expect(selectNpc.selectTargetFid==front.formID,"player to same NPC from target bar");
    {
        struct Ref {
            std::uint32_t handle;
            bool loaded=true,disabled=false,deleted=false,dead=false,busy=false;
            bool IsDisabled() const { return disabled; }
            bool IsDeleted() const { return deleted; }
            bool IsDead() const { return dead; }
            bool Get3D(bool) const { return loaded; }
            const Ref& GetHandle() const { return *this; }
            std::uint32_t native_handle() const { return handle; }
        };
        Ref player{snap.playerActor.runtimeHandle},npc{front.runtimeHandle};
        auto resolve=[&](const StudioUiCommandBatch& batch,Ref* current,std::uint64_t session) {
            return batch.ResolveTarget(current,&player,session,
                [&](std::uint32_t id){ return id==front.formID ? &npc : &player; },
                [](Ref* actor){ return actor->busy; });
        };
        expect(resolve(selectNpc,&player,snap.studioSession)==&npc,"live target click reaches the requested reference");
        for (auto member:{&Ref::disabled,&Ref::deleted,&Ref::dead,&Ref::busy}) {
            npc.*member=true;
            expect(resolve(selectNpc,&player,snap.studioSession)==&player,"unavailable roster reference stays unselected");
            npc.*member=false;
        }
        npc.loaded=false;
        expect(resolve(selectNpc,&player,snap.studioSession)==&player &&
               resolve({},&npc,snap.studioSession)==&player,"unloaded target rejected; unloaded editor returns to player");
        player.loaded=false;
        expect(!resolve({},&npc,snap.studioSession),"neither actor available closes the editor");
        player.loaded=npc.loaded=true;
        ++npc.handle;
        expect(resolve(selectNpc,&player,snap.studioSession)==&player,"reused destination form ID cannot retarget");
        --npc.handle;
        ++player.handle;
        expect(resolve(selectNpc,&player,snap.studioSession)==&player,"reused source form ID cannot retarget");
        --player.handle;
        expect(resolve(selectNpc,&player,snap.studioSession+1)==&player,"old drained click refused in new session");
        const auto oldView=bridge.ReadSnapshotPtrForRender();
        ++snap.studioSession;
        bridge.PublishSnapshotFromMain(snap);
        bridge.PushTriggerDiagCaptureFromRender();
        bridge.PushSelectTargetFromRender(front,*oldView);
        const auto mixed=bridge.DrainCommandsOnMain();
        expect(!mixed.selectTargetFid && mixed.triggerDiagCaptureCmd,"stale roster callback preserves queued recording toggle");
        --snap.studioSession;
        bridge.PublishSnapshotFromMain(snap);
        std::cout<<"studio_roster reference generation, unload, combat, stale session and independent batch command PASS\n";
    }
    publishTarget(selectNpc.selectTargetFid);
    expect(click("##close").requestCloseStudio,"close studio with NPC selected");
    snap.roster.pop_back();
    front={};
    publishTarget(snap.playerActor.formID);
    frame(idle,false);
    auto a=click("head-A");
    expect(a.hasPackCheckboxCmd && !session.workingState.metaHeadEnabled && session.undoStack.empty(),
        "A must remain unselected before acknowledgement");
    expect(!click("head-B").hasPackCheckboxCmd,"cannot replace a pending edit");
    ack(a,1);
    expect(session.workingState.metaHeadEnabled && session.undoStack.size()==1,"accepted first equip");
    auto b=click("head-B");
    expect(b.hasPackCheckboxCmd && session.workingState.packId=="head-A","preserve A while B is staged");
    ack(b,3);
    expect(session.workingState.packId=="head-A" && session.undoStack.size()==1 &&
        session.toastMessage=="Cannot bind test mesh","rejected B retains A and reports the failed stage");
    auto undo=click("##undo");
    expect(undo.hasPackCheckboxCmd && !undo.packCheckboxChecked && session.redoStack.empty(),"undo awaits native restore");
    ack(undo,2);
    expect(!session.workingState.metaHeadEnabled && session.redoStack.size()==1,"native restore completes undo");
    auto redo=click("##redo");
    expect(redo.hasPackCheckboxCmd && redo.packCheckboxChecked,"redo sends actual equip");
    ack(redo,4);
    expect(session.workingState.metaHeadEnabled && session.toastMessage.find("pending")!=std::string::npos,
        "geometry accepted with material waiting");
    snap.activeMaterialPending=false;
    bridge.PublishSnapshotFromMain(snap);
    frame(idle,false);
    expect(session.toastMessage=="Actor materials synchronized","asynchronous material retry reports recovery");
    const auto* rect=session.testHooks.Find("##holdCmp");
    expect(rect && rect->valid,"compare button available");
    auto point=rect->Center();
    frame(point,false); frame(point,true);
    auto pressed=bridge.DrainCommandsOnMain();
    expect(pressed.hasHoldCompareChange && pressed.holdCompareActive && pressed.compareActor==20 && pressed.compareSession==1,"hold shows original for this actor");
    frame(point,false); auto released=bridge.DrainCommandsOnMain();
    expect(released.hasHoldCompareChange && !released.holdCompareActive && !released.hasStateEdit,"release leaves saved settings untouched");
    auto capture=click("##capP");
    expect(capture.capturePortraitPackId=="head-A" && capture.portraitSession==1 && capture.portraitActor==20,"portrait bound to equipped reference");
    snap.portraitSerial=1; snap.portraitUpdated=false;
    bridge.PublishSnapshotFromMain(snap);frame(idle,false);
    expect(session.toastMessage.find("Could not")!=std::string::npos,"capture failure is visible");
    session.activeNavTab=metahead_ui::kTabGrooms; session.groomSubTab=1;
    snap.activeState.eyebrowMode=2;
    ++snap.stateRevision;bridge.PublishSnapshotFromMain(snap);frame(idle,false);
    auto missing=click("##bm#0");
    expect(!missing.hasPackCheckboxCmd && !missing.hasStateEdit && session.workingState.eyebrowMode==2,"empty brow catalog leaves selection intact");
    for (auto id:{"head-B","head-A"}) {
        auto& item=snap.modularEyebrows.emplace_back();
        item.ownerPackId=id; item.groomId="brow"; item.groomKey=std::string(id)+":brow"; item.displayNameEn=item.groomKey;
    }
    ++snap.stateRevision;bridge.PublishSnapshotFromMain(snap);frame(idle,false);
    auto brow=click("##bm#0");
    expect(brow.hasPackCheckboxCmd && brow.packCheckboxNextState.eyebrowMode==0 &&
        brow.packCheckboxNextState.selectedModularEyebrowKey=="head-A:brow","switch back to own 3D brow");
    ack(brow,1);
    auto pickedBrow=click("opt:head-B:brow");
    expect(pickedBrow.hasPackCheckboxCmd && pickedBrow.packCheckboxNextState.selectedModularEyebrowKey=="head-B:brow","modular option row selects the other author's part");
    ack(pickedBrow,1);
    auto originalBrow=click("opt:head-A:brow");
    expect(originalBrow.hasPackCheckboxCmd && originalBrow.packCheckboxNextState.selectedModularEyebrowKey=="head-A:brow","modular row restores the original part");
    ack(originalBrow,1);
    std::cout<<"studio_control ##g committed\n";
    session.groomSubTab=3;
    snap.activeState.beardMode=2;
    snap.modularBeards=snap.modularEyebrows;
    ++snap.stateRevision;bridge.PublishSnapshotFromMain(snap);frame(idle,false);
    auto beard=click("##fm#0");
    expect(beard.hasPackCheckboxCmd && beard.packCheckboxNextState.beardMode==0,"switch back to 3D beard");
    ack(beard,1);
    // Both the game and an enabled mod can use the same plugin-local form ID.
    // The parts browser must carry the source plugin through a real row click.
    const auto beforeSources=snap.activeState;
    for (int tab : {0,1,3}) {
        auto& pool=tab==0 ? snap.externalHairs : tab==1 ? snap.externalEyebrows : snap.externalBeards;
        pool={
            {"Skyrim.esm",37,"VanillaPart","Original part",true,true},
            {"Appearance.esp",37,"StyledPart","Custom part",true,true}
        };
        session.groomSubTab=tab;
        snap.activeState=beforeSources;
        snap.activeState.hairMode=snap.activeState.eyebrowMode=snap.activeState.beardMode=2;
        ++snap.stateRevision;
        bridge.PublishSnapshotFromMain(snap);
        frame(idle,false);
        auto source=click(tab==0 ? "##hm#1" : tab==1 ? "##bm#1" : "##fm#1");
        expect(!source.hasPackCheckboxCmd && !source.hasStateEdit && session.browsingExternalTab==tab,"browsing enabled sources keeps current parts");
        const char* selector = tab==0 ? "##hm#1" : tab==1 ? "##bm#1" : "##fm#1";
        expect(session.testHooks.Find(selector) && session.testHooks.Find("opt:Custom part"),"source selector stays with its list");
        const auto rowBefore=session.testHooks.Find("opt:Custom part")->Center();
        auto picked=click("opt:Custom part");
        const auto& state=picked.packCheckboxNextState;
        const auto& plugin=tab==0 ? state.externalHairPlugin : tab==1 ? state.externalEyebrowPlugin : state.externalBeardPlugin;
        const auto form=tab==0 ? state.externalHairLocalFormID : tab==1 ? state.externalEyebrowLocalFormID : state.externalBeardLocalFormID;
        expect(picked.hasPackCheckboxCmd && plugin=="Appearance.esp" && form==37,"selected source plugin and local ID");
        ack(picked,1);
        expect(session.testHooks.Find(selector) && session.testHooks.Find("opt:Custom part"),"selection keeps the same panel");
        const auto rowAfter=session.testHooks.Find("opt:Custom part")->Center();
        expect(std::abs(rowAfter.y-rowBefore.y)<1.f && std::abs(rowAfter.x-rowBefore.x)<1.f,"row position stable after acknowledgement");
        pool.clear();
    }
    snap.activeState=beforeSources;
    std::cout<<"studio_clicks source_plugin hair brows beard game_and_mod_selection PASS\n";
    session.groomSubTab=0;
    snap.activeState.hairMode=0;
    ++snap.stateRevision;
    bridge.PublishSnapshotFromMain(snap);
    frame(idle,false);
    // Drive the right-hand scrollbar itself. Wheel events alone do not
    // exercise the narrow hit target reported by players.
    frame(idle,false);
    ImGuiWindow* body=nullptr;
    for (auto* window:ImGui::GetCurrentContext()->Windows) {
        if (window->Active && window->ScrollbarY && std::strstr(window->Name,"##StudioTabBody") &&
            window->ParentWindow && std::strcmp(window->ParentWindow->Name,"##MetaHeadStudioPanel")==0) {
            body=window;
            break;
        }
    }
    expect(body!=nullptr,"scrollable studio body");
    const auto rail=ImGui::GetWindowScrollbarRect(body,ImGuiAxis_Y);
    expect(rail.GetWidth()>=12.f,"right scroll rail presents a practical hit target");
    const ImVec2 handle{rail.GetCenter().x,rail.Min.y+10.f};
    const ImVec2 down{handle.x,rail.Max.y-12.f};
    frame(handle,false); frame(handle,true); frame(down,true); frame(down,false);
    expect(body->Scroll.y>20.f,"dragging the main scroll handle moves its content");
    frame(down,true); frame(handle,true); frame(handle,false);
    expect(body->Scroll.y<10.f,"main scroll handle returns to top");
    std::cout<<"studio_clicks main_scrollbar_drag width="<<rail.GetWidth()<<" PASS\n";
    auto dragSlider=[&](const char* control,float fraction=.8f) {
        const ImVec2 panel{1660,690};
        for (unsigned step=0;step<32;++step) {
            const auto* bounds=session.testHooks.Find(control);
            if (bounds && bounds->valid && bounds->min.y>body->InnerClipRect.Min.y && bounds->max.y<body->InnerClipRect.Max.y) {
                const ImVec2 grab{bounds->min.x+fraction*(bounds->max.x-bounds->min.x),bounds->Center().y};
                frame(grab,false);frame(grab,true);frame(grab,false);
                std::cout<<"studio_input "<<control<<"\n";
                return bridge.DrainCommandsOnMain();
            }
            const float direction=bounds && bounds->Center().y<body->InnerClipRect.Min.y ? 2.f : -2.f;
            frame(panel,false);
            io.AddMouseWheelEvent(0,direction);
            frame(panel,false);
        }
        const auto* end=session.testHooks.Find(control);
        throw std::runtime_error(std::string("unreachable slider ")+control+" y="+std::to_string(end?end->Center().y:-1.f));
    };
    if (!installed.empty()) {
        const auto previous=snap;
        auto& st=snap.activeState;
        auto& currentCard=snap.packCards.front();
        currentCard.hasEarAperture=currentCard.hasNeckMusclePsd=currentCard.hasFaceContour=currentCard.hasBuiltinMarkings=true;
        st.ApplyPackDefaults(currentCard.meta,true);
        st.hairMode=st.eyebrowMode=st.beardMode=0;
        st.selectedModularHairKey="demo-style";
        st.customHairColorEnabled=st.customEyeColorEnabled=st.accessoryAutoTrackHead=true;
        st.builtinDecalSlot=1; st.customMakeupSlots[0].textureId="test.dds";
        st.cervicalPoiseEnabled=true;
        session.showAdvanced=true;
        session.pendingRequest=0;
        auto publish=[&]() {
            ++snap.stateRevision; bridge.PublishSnapshotFromMain(snap); frame(idle,false);
        };
        std::ofstream interactionLog;
        if(const auto path=_wgetenv(L"METAHEAD_QA_INTERACTIONS")) interactionLog.open(std::filesystem::path(path),std::ios::binary);
        auto compact=[&](const ActorCustomizationState& state){
            rapidjson::Document obj;obj.Parse(SerializeActorStateToJson(state,"audit",true).c_str());
            rapidjson::StringBuffer buf;rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
            obj.Accept(writer);return std::string(buf.GetString());
        };
        auto accept=[&](const StudioUiCommandBatch& cmd,const char* label) {
            expect(cmd.CanCommitEdit(snap.headActionSerial,st,snap.studioSession),label);
            if(interactionLog.is_open()) interactionLog<<label<<'\t'<<compact(st)<<'\t'<<compact(cmd.editedState)<<'\n';
            st=cmd.editedState; snap.stateEditRequest=cmd.stateEditRequest; publish();
            std::cout<<"studio_control "<<label<<" committed\n";
        };
        auto page=[&](int tab,int sub=0) {
            session.activeNavTab=tab; session.groomSubTab=sub; session.skinSubTab=sub;
            session.browsingExternalTab=-1; session.sculptFilterGroup=0;
            ImGui::SetScrollY(body,0); publish(); frame(idle,false);
        };
        auto scalar=[&](const char* id,float ActorCustomizationState::*field) {
            auto cmd=dragSlider(id);
            expect(cmd.hasStateEdit && std::abs(cmd.editedState.*field-st.*field)>.001f,id);
            accept(cmd,id);
            std::string error;
            ActorCustomizationState readback{};
            expect(DeserializeActorStateFromJson(SerializeActorStateToJson(st,"audit",true),readback,error,true) &&
                   std::abs(readback.*field-st.*field)<.0002f,id);
        };
        page(metahead_ui::kTabSculpt);
        auto zero=dragSlider("neckMus",.005f); accept(zero,"neckMus/off");
        auto strong=dragSlider("neckMus",.995f); accept(strong,"neckMus/strong");
        expect(zero.editedState.neckMuscleStrength==0 && strong.editedState.neckMuscleStrength==2 &&
            zero.editedState.ComputeGeometryHash()!=st.ComputeGeometryHash() &&
            zero.editedState.ComputeGeometryHash(false)==st.ComputeGeometryHash(false),"pose strength invalidated static fit");
        click("##onlyMod"); frame(idle,false);
        accept(dragSlider("neckMus",.25f),"neckMus/modified-only");
        click("##onlyMod"); frame(idle,false);
        scalar("collarTuck",&ActorCustomizationState::collarAntiClipTuck);
        scalar("neckInclination",&ActorCustomizationState::neckInclinationDeg);
        accept(click("##autoProp"),"autoProp");
        session.sculptFilterGroup=5; frame(idle,false);
        const auto opened=dragSlider("earAperture",.005f); accept(opened,"earAperture/open");
        expect(st.earApertureDeg==agy_m3::kEarOpenLimit,"ear control negative opens");
        const auto tucked=dragSlider("earAperture",.995f); accept(tucked,"earAperture/tuck");
        expect(st.earApertureDeg==agy_m3::kEarCloseLimit &&
            opened.editedState.ComputeGeometryHash(false)!=st.ComputeGeometryHash(false),"ear control positive tucks");
        scalar("earAperture",&ActorCustomizationState::earApertureDeg);
        for (const auto& ch:kChannelMeta) {
            session.sculptFilterGroup=int(ch.groupIndex)+1; frame(idle,false);
            auto cmd=dragSlider(ch.id);
            expect(cmd.hasStateEdit && std::abs(cmd.editedState.sculptWeights[ch.index])>.1f,ch.id);
            accept(cmd,ch.id);
        }
        page(metahead_ui::kTabSculpt);
        accept(click("##rstAll"),"reset sculpt");
        expect(st.autoProportionEnabled && st.neckMuscleStrength==1 && st.collarAntiClipTuck==0 && st.neckInclinationDeg==0 && st.earApertureDeg==0 &&
            std::all_of(st.sculptWeights.begin(),st.sculptWeights.end(),[](float v){return v==0;}),"all sculpt defaults");
        std::array<float,3> strengths{zero.editedState.neckMuscleStrength,st.neckMuscleStrength,strong.editedState.neckMuscleStrength};
        verifyInstalledMuscleResponse(installed,strengths);
        metahead::NeckStrengthPreview preview;
        preview.OnEdit(100,0,0);
        expect(preview.TargetYaw(101,0,true)>.5f && preview.TargetYaw(2500,0,true)==0,
               "frontal muscle preview and neutral recovery");
        preview.OnEdit(3000,.4f,0);
        expect(preview.TargetYaw(3001,.4f,true)==.4f,"manual turn retained");
        preview.OnEdit(4000,0,0);
        expect(preview.TargetYaw(4001,0,false)==0 && preview.TargetYaw(4002,0,true)==0,
               "scripted or interrupted preview released");
        // Exercise every scalar binding in each tab on a head with all relevant capabilities.
        // Publish the acknowledged main-thread snapshot after each edit, then reload its saved value.
        page(metahead_ui::kTabGrooms,0);
        scalar("hRootD",&ActorCustomizationState::hairRootDarkening);
        scalar("hSilv",&ActorCustomizationState::hairSilverRatio);
        scalar("hfSkullPush",&ActorCustomizationState::hairSkullPushOut);
        scalar("hfScale",&ActorCustomizationState::hairFitScale);
        scalar("hfScaleX",&ActorCustomizationState::hairFitScaleX);
        scalar("hfScaleY",&ActorCustomizationState::hairFitScaleY);
        scalar("hfScaleZ",&ActorCustomizationState::hairFitScaleZ);
        scalar("hfOffX",&ActorCustomizationState::hairFitOffsetX);
        scalar("hfOffY",&ActorCustomizationState::hairFitOffsetY);
        scalar("hfOffZ",&ActorCustomizationState::hairFitOffsetZ);
        scalar("hfPitch",&ActorCustomizationState::hairFitPitchDeg);
        scalar("hfYaw",&ActorCustomizationState::hairFitYawDeg);
        scalar("hfRoll",&ActorCustomizationState::hairFitRollDeg);
        page(metahead_ui::kTabGrooms,1);
        scalar("grBrowRoot",&ActorCustomizationState::browRootDarkening);
        scalar("grBrowAlpha",&ActorCustomizationState::browAlphaScale);
        scalar("bSilv",&ActorCustomizationState::beardSilverRatio);
        st.eyebrowMode=1; page(metahead_ui::kTabGrooms,1);
        for (auto id : {"bf_scale","bf_width","bf_depth","bf_height","bf_x","bf_y","bf_z","bf_pitch","bf_yaw","bf_roll"}) {
            auto cmd=dragSlider(id);
            expect(cmd.hasStateEdit && cmd.editedState.browFit!=st.browFit,id);
            accept(cmd,id);
        }
        ActorCustomizationState savedBrows{};
        std::string browError;
        expect(DeserializeActorStateFromJson(SerializeActorStateToJson(st,"brows",true),savedBrows,browError,true)
            && savedBrows.browFit==st.browFit,"external brow sliders survive reload");
        page(metahead_ui::kTabGrooms,1);
        accept(click("##resetBrowFit"),"reset external brow placement");
        expect(st.browFit==ExternalBrowFit{},"external brow reset");
        st.eyebrowMode=0; publish();
        page(metahead_ui::kTabGrooms,3);
        scalar("bRootD",&ActorCustomizationState::beardRootDarkening);
        scalar("grBeardAlpha",&ActorCustomizationState::beardAlphaScale);
        page(metahead_ui::kTabGrooms,4);
        scalar("accScale",&ActorCustomizationState::accessoryFitScale);
        scalar("accOffX",&ActorCustomizationState::accessoryFitOffsetX);
        scalar("accOffY",&ActorCustomizationState::accessoryFitOffsetY);
        scalar("accOffZ",&ActorCustomizationState::accessoryFitOffsetZ);
        scalar("accPitch",&ActorCustomizationState::accessoryFitPitchDeg);
        page(metahead_ui::kTabSkin,0);
        scalar("skinBias",&ActorCustomizationState::skinLightnessBias);
        page(metahead_ui::kTabSkin,1);
        scalar("mkLipStr",&ActorCustomizationState::lipTintStrength);
        scalar("lipGloss",&ActorCustomizationState::lipGlossBoost);
        scalar("mkBlushStr",&ActorCustomizationState::blushStrength);
        page(metahead_ui::kTabSkin,2);
        scalar("mkEyeShStr",&ActorCustomizationState::eyeshadowStrength);
        scalar("mkEyeShim",&ActorCustomizationState::eyeshadowShimmer);
        scalar("mkEyeLnStr",&ActorCustomizationState::eyelinerStrength);
        st.eyebrowMode=2;st.browStyle=4;st.browOpacity=0;publish();
        scalar("mkBrowOp",&ActorCustomizationState::browOpacity);
        expect(st.browStyle==0 && st.eyebrowMode==2 && st.browOpacity>0,"2D-only brows survived disabled 3D brows and empty style");
        scalar("eyeBr",&ActorCustomizationState::eyeBrightness);
        scalar("eyeSclBr",&ActorCustomizationState::scleraBrightness);
        scalar("eyeCube",&ActorCustomizationState::eyeCubemapScale);
        page(metahead_ui::kTabSkin,3);
        scalar("mkNoseStr",&ActorCustomizationState::noseContourStrength);
        scalar("mkFaceCtStr",&ActorCustomizationState::faceContourStrength);
        scalar("mkUnderEyeStr",&ActorCustomizationState::underEyeStrength);
        scalar("mkHiLightStr",&ActorCustomizationState::highlightStrength);
        scalar("mkHiGloss",&ActorCustomizationState::highlightGloss);
        page(metahead_ui::kTabSkin,4);
        scalar("mkDecalAlpha",&ActorCustomizationState::builtinDecalAlpha);
        scalar("cnFe",&ActorCustomizationState::bodyTatFeather);
        page(metahead_ui::kTabSystem,0);
        scalar("cervStr",&ActorCustomizationState::cervicalPoiseStrength);
        page(metahead_ui::kTabSkin,4);
        for (int i=0;i<4;++i) {
            session.activeCustomSlot=i; st.customMakeupSlots[i].textureId="test.dds"; publish();
            for (const char* id:{"cmSlotStr","cmSlotGloss"}) {
                const auto old=st.customMakeupSlots;
                auto cmd=dragSlider(id);accept(cmd,id);
                expect(st.customMakeupSlots[i].strength!=old[i].strength ||
                    st.customMakeupSlots[i].glossBoost!=old[i].glossBoost,id);
                for(int j=0;j<4;++j) if(j!=i)
                    expect(st.customMakeupSlots[j].strength==old[j].strength && st.customMakeupSlots[j].glossBoost==old[j].glossBoost,"layer isolation");
            }
        }
        page(metahead_ui::kTabLight);
        for (auto [id,field]:std::initializer_list<std::pair<const char*,float StudioLightConfig::*>>{
            {"keyInt",&StudioLightConfig::intensity},{"fillInt",&StudioLightConfig::fillIntensity},
            {"rimInt",&StudioLightConfig::rimIntensity},{"keyAzim",&StudioLightConfig::keyAzimuthDeg},
            {"keyElev",&StudioLightConfig::keyElevation}}) {
            auto cmd=dragSlider(id);
            expect(cmd.hasLightChange && cmd.newLightCfg.enabled && cmd.newLightCfg.*field!=snap.lightCfg.*field,id);
            snap.lightCfg=cmd.newLightCfg; snap.lightRequest=cmd.lightRequest; publish();
            std::cout<<"studio_control "<<id<<" committed\n";
        }
        auto press=[&](const char* id) {
            session.lastHeavyActionTime=-100;
            frame(idle,false);
            return dragSlider(id,.5f);
        };
        auto choice=[&](const char* group, std::uint32_t ActorCustomizationState::*field,int count) {
            for(int i=0;i<count;++i) {
                if (st.*field==static_cast<unsigned>(i)) continue;
                const auto id=std::string(group)+"#"+std::to_string(i);
                auto cmd=press(id.c_str());
                expect(cmd.hasStateEdit && cmd.editedState.*field==static_cast<unsigned>(i),id.c_str());
                accept(cmd,id.c_str());
            }
        };
        page(metahead_ui::kTabGrooms,4);
        choice("##helm",&ActorCustomizationState::helmetHairPolicy,3);
        const bool followed=st.accessoryAutoTrackHead;
        accept(press("##acc"),"##acc"); expect(st.accessoryAutoTrackHead!=followed,"accessory tracking");
        page(metahead_ui::kTabSkin,0);
        accept(press("##autoSkin"),"##autoSkin"); expect(!st.autoSkinEnabled,"manual skin");
        accept(press("##autoSkin"),"##autoSkin"); expect(st.autoSkinEnabled,"automatic skin");
        page(metahead_ui::kTabSkin,1);
        choice("##mkLipSty",&ActorCustomizationState::lipStyle,4);
        choice("##mkBlushSty",&ActorCustomizationState::blushStyle,4);
        const auto lip=st.lipTintRGB[0], liner=st.eyelinerStrength;
        accept(dragSlider("mkBlushStr",.16f),"blush independent");
        expect(st.lipTintRGB[0]==lip && st.eyelinerStrength==liner,"blush leaves lip and eye controls independent");
        page(metahead_ui::kTabSkin,2);
        choice("##mkEyeShSty",&ActorCustomizationState::eyeshadowStyle,4);
        choice("##mkEyeLnSty",&ActorCustomizationState::eyelinerStyle,4);
        accept(press("##mkEyeLnSty#2"),"full liner");
        accept(dragSlider("mkLowerLiner",.85f),"lower lash weight");
        expect(st.lowerLinerWeight>.7f,"lower liner changes on drag");
        choice("##mkBrowSty",&ActorCustomizationState::browStyle,4);
        page(metahead_ui::kTabSkin,4);
        choice("##mkDecalSty",&ActorCustomizationState::builtinDecalSlot,4);
        for (int i=0;i<4;++i) {
            const auto slot="##cmSlot#"+std::to_string(i);
            press(slot.c_str()); expect(session.activeCustomSlot==i,slot.c_str());
            for (unsigned mode=0;mode<4;++mode) {
                if(st.customMakeupSlots[i].blendMode==mode) continue;
                const auto id="##cmMode#"+std::to_string(mode);
                accept(press(id.c_str()),id.c_str());
                expect(st.customMakeupSlots[i].blendMode==mode,"selected layer blend mode");
            }
        }
        expect(press("##cmReload").reloadCustomMakeupCmd,"reload library command");
        expect(press("##cmExportUv").exportUvTemplateCmd,"UV export command");
        page(metahead_ui::kTabSkin,0);
        accept(press("##bare"),"##bare"); expect(st.lipTintStrength==0 && st.builtinDecalSlot==0,"bare makeup");
        accept(press("##defMk"),"##defMk"); expect(st.lipTintStrength==currentCard.meta.defaultLipTintStrength,"pack makeup");
        page(metahead_ui::kTabLight);
        for(int i=0;i<6;++i) {
            const auto id="##lp"+std::to_string(i); auto cmd=press(id.c_str());
            expect(cmd.hasLightChange && cmd.newLightCfg.enabled==(i!=StudioLightConfig::kPresetOff),id.c_str());
            snap.lightCfg=cmd.newLightCfg; snap.lightRequest=cmd.lightRequest; publish();
        }
        auto pin=press("##keepActorLight");
        expect(pin.hasLightChange && pin.newLightCfg.keepInGame && pin.lightActor==snap.activeFid && pin.lightSession==snap.studioSession,"persistent light on selected actor");
        expect(pin.newLightCfg.presetIndex==4 && pin.newLightCfg.radius==260.f,"resume flat preset after game light");
        snap.lightCfg=pin.newLightCfg; snap.lightRequest=pin.lightRequest; publish();
        auto unpin=press("##keepActorLight");
        expect(unpin.hasLightChange && !unpin.newLightCfg.keepInGame,"remove persistent light");
        snap.lightCfg=unpin.newLightCfg; snap.lightRequest=unpin.lightRequest; publish();
        auto pickColor=[&](const char* id) {
            press(id);frame(idle,false);frame(idle,false);
            auto& popups=ImGui::GetCurrentContext()->OpenPopupStack;
            if (popups.empty() || !popups.back().Window) throw std::runtime_error(std::string("picker did not open ")+id);
            const auto rect=popups.back().Window->InnerRect;
            StudioUiCommandBatch changed;
            for (float offset:{-.04f,.06f,-.14f,.13f}) {
                const ImVec2 swatch{rect.Min.x+rect.GetWidth()*(.48f+offset),rect.Min.y+rect.GetWidth()*.42f};
                frame(swatch,false);frame(swatch,true);frame(swatch,false);
                changed=bridge.DrainCommandsOnMain();
                if (changed.hasStateEdit || changed.hasLightChange) break;
            }
            if (!changed.hasStateEdit && !changed.hasLightChange)
                throw std::runtime_error(std::string("picker did not deliver a change ")+id);
            io.AddKeyEvent(ImGuiKey_Escape,true);frame(idle,false);
            io.AddKeyEvent(ImGuiKey_Escape,false);frame(idle,false);
            if (!popups.empty()) {
                frame(idle,true);frame(idle,false);frame(idle,false);
            }
            return changed;
        };
        for(auto [sub,id,field]:std::initializer_list<std::tuple<int,const char*,float (ActorCustomizationState::*)[3]>>{
            {1,"##mkLipCol",&ActorCustomizationState::lipTintRGB},{1,"##mkBlushCol",&ActorCustomizationState::blushRGB},
            {2,"##mkEyeShCol",&ActorCustomizationState::eyeshadowRGB},{2,"##mkEyeLnCol",&ActorCustomizationState::eyelinerRGB},
            {2,"##mkBrowCol",&ActorCustomizationState::browTintRGB},{3,"##mkNoseCol",&ActorCustomizationState::noseContourRGB},
            {3,"##mkFaceCtCol",&ActorCustomizationState::faceContourRGB},{3,"##mkUnderEyeCol",&ActorCustomizationState::underEyeRGB},
            {3,"##mkHiLightCol",&ActorCustomizationState::highlightRGB}}) {
            page(metahead_ui::kTabSkin,sub);
            auto cmd=pickColor(id);
            expect(cmd.hasStateEdit && !std::equal(std::begin(st.*field),std::end(st.*field),std::begin(cmd.editedState.*field)),id);
            accept(cmd,id);
        }
        page(metahead_ui::kTabSkin,4);
        st.customMakeupSlots[session.activeCustomSlot].textureId="test.dds";publish();
        accept(pickColor("##cmSlotCol"),"##cmSlotCol");
        accept(press("##cmNone"),"##cmNone"); expect(st.customMakeupSlots[session.activeCustomSlot].textureId.empty(),"remove one layer");
        page(metahead_ui::kTabLight);
        for (int i=0;i<3;++i) {
            const auto id="##lc"+std::to_string(i); const auto cmd=pickColor(id.c_str());
            expect(cmd.hasLightChange && cmd.newLightCfg.enabled,id.c_str());
            snap.lightCfg=cmd.newLightCfg;snap.lightRequest=cmd.lightRequest;publish();
        }
        page(metahead_ui::kTabGrooms,0);
        const bool wasDragging=session.hairViewportDragMode;
        press("##hairDragMode"); expect(session.hairViewportDragMode!=wasDragging,"direct hair drag");
        press("##hairDragMode"); const float clearance=st.hairSkullPushOut;
        accept(press("##hfExpand"),"##hfExpand"); expect(st.hairSkullPushOut>clearance,"increase clearance");
        accept(press("##hfTighten"),"##hfTighten"); expect(std::abs(st.hairSkullPushOut-clearance)<.0001f,"restore clearance");
        expect(press("##hfSaveDef").hairFitRequest.command==HairFitCommand::save,"save pairing");
        for(int i=0;i<5;++i) {const auto id="##hsw#"+std::to_string(i);accept(press(id.c_str()),id.c_str());}
        accept(press("##hc"),"##hc"); expect(!st.customHairColorEnabled,"disable custom hair colour");
        page(metahead_ui::kTabGrooms,1);
        accept(press("##fhc"),"##fhc"); expect(st.customFacialHairColorEnabled,"custom facial hair colour");
        for(int i=0;i<5;++i) {const auto id="##fsw#"+std::to_string(i);accept(press(id.c_str()),id.c_str());}
        page(metahead_ui::kTabSkin,2);
        for(int i=0;i<7;++i) {const auto id="##esw#"+std::to_string(i);accept(press(id.c_str()),id.c_str());}
        page(metahead_ui::kTabSystem);
        const bool guide=session.showGamepadGuide;
        press("##padGuide"); expect(session.showGamepadGuide!=guide,"gamepad help");
        press("##padGuide"); press("##adv"); expect(!session.showAdvanced,"hide advanced");
        press("##adv"); expect(session.showAdvanced,"show advanced");
        expect(press("##diagCap").triggerDiagCaptureCmd,"manual diagnostic start or stop");
        press("##diagKey"); expect(bridge.IsHotkeyCaptureActive(),"bind optional diagnostic key");
        {
            const StudioHotkeyBinding key{.dik=0x0fu,.vk=0x09u,.ctrl=true};
            bridge.PushCapturedKey(key);
            const auto binding=bridge.DrainCommandsOnMain();
            expect(binding.changeDiagnosticKey && binding.diagnosticKey==key && !binding.hasHotkeyChange,
                "recording key capture assigns Ctrl+Tab to diagnostics");
            FrameworkConfig cfg;
            cfg.diagnosticKey=binding.diagnosticKey;
            using Shortcut=FrameworkConfig::StudioShortcut;
            expect(cfg.StudioKey(0x0f,true,true,false,false,false)==Shortcut::Capture &&
                   cfg.StudioKey(0x0f,false,true,false,false,false)==Shortcut::None &&
                   cfg.StudioKey(0x0f,true,true,false,false,true)==Shortcut::None &&
                   cfg.StudioKey(0x0f,true,false,false,false,false)==Shortcut::Close,
                   "explicit Ctrl+Tab wins; release, text input and default Tab retain their actions");
            cfg.diagnosticKey.ctrl=false;
            expect(cfg.StudioKey(0x0f,true,false,false,false,false)==Shortcut::Capture &&
                   cfg.StudioKey(0x01,true,false,false,false,false)==Shortcut::Close &&
                   cfg.StudioKey(cfg.studioHotkeyDIK,true,false,false,false,false)==Shortcut::Close,
                   "saved plain Tab records while Escape and the studio shortcut close");
            std::cout<<"studio_keyboard explicit Tab recording, key release, text entry and close PASS\n";
        }
        press("##recHk"); expect(bridge.IsHotkeyCaptureActive(),"hotkey capture");
        for (const auto key:{ImGuiKey_F5,ImGuiKey_F9}) {
            io.AddKeyEvent(key,true);frame(idle,false);io.AddKeyEvent(key,false);frame(idle,false);
            expect(!bridge.DrainCommandsOnMain().hasHotkeyChange && bridge.IsHotkeyCaptureActive(),"reserve quicksave keys");
        }
        expect(press("##rstHk").hasHotkeyChange && !bridge.IsHotkeyCaptureActive(),"hotkey reset");
        for (const bool diagnostic:{false,true}) {
            press(diagnostic ? "##diagKey" : "##recHk");
            const auto code=diagnostic ? ImGuiKey_F10 : ImGuiKey_F8;
            io.AddKeyEvent(code,true); frame(idle,false);
            io.AddKeyEvent(code,false); frame(idle,false);
            bridge.RequestCloseFromRender();
            const auto queued=bridge.DrainCommandsOnMain(true);
            expect(queued.requestCloseStudio && !bridge.IsHotkeyCaptureActive() &&
                (diagnostic ? (queued.changeDiagnosticKey && queued.diagnosticKey.dik==0x44 && !queued.hasHotkeyChange) :
                              (queued.hasHotkeyChange && queued.newHotkey.dik==0x42 && !queued.changeDiagnosticKey)),
                "ImGui hotkey recording reaches the correct pending edit even on close");
        }
        for(auto [id,field]:std::initializer_list<std::pair<const char*,bool ActorCustomizationState::*>>{
            {"##geo",&ActorCustomizationState::geometryEngineEnabled},{"##cerv",&ActorCustomizationState::cervicalPoiseEnabled},
            {"##anti",&ActorCustomizationState::antiClipEnabled}}) {
            const auto before=st;
            accept(press(id),id); expect(st.*field!=before.*field,id);
            accept(click("##undo"),"toggle undo"); expect(st==before,"toggle undo restored all fields");
            accept(click("##redo"),"toggle redo"); expect(st.*field!=before.*field,"toggle redo");
        }
        for (const auto key:{StudioHotkeyBinding{0x3F,0x74,false,false,false},StudioHotkeyBinding{0x43,0x78,false,false,false}}) {
            auto modified=key; modified.ctrl=true;
            expect(!IsAllowedStudioHotkey(key) && IsAllowedStudioHotkey(modified),"modified quicksave keys may be bound");
        }
        currentCard.hasNeckMusclePsd=false;
        page(metahead_ui::kTabSculpt);
        expect(!press("neckMus").hasStateEdit,"missing pose data ignores input");
        currentCard.hasNeckMusclePsd=true;st.geometryEngineEnabled=false;publish();
        expect(!press("neckMus").hasStateEdit,"disabled engine ignores muscle edit");
        StudioEditHistory history;
        auto distinct=st;
        history.RecordEdit(distinct); distinct.cervicalPoiseStrength+=.01f; history.RecordEdit(distinct);
        distinct.antiClipEnabled=!distinct.antiClipEnabled; history.RecordEdit(distinct);
        history.RecordEdit(distinct);
        expect(history.undoStack.size()==3,"history distinguishes saved settings and skips identical entries");
        std::cout<<"studio_actions styles_layers_light_hotkeys_diagnostics_settings_undo PASS\n";
        if (extended) {
            // A second pass uses the ordinary installed product paths and the same ImGui harness.
            for(int tab=0;tab<metahead_ui::kTabCount;++tab) {
                const auto id="##nav"+std::to_string(tab); click(id.c_str());
                expect(session.activeNavTab==tab,id.c_str());
            }
            const bool oldLanguage=session.langEn;
            session.chineseFontAvailable=true;publish();
            click("##langQuick"); expect(session.langEn!=oldLanguage,"quick language switch");
            press("##lang#0");expect(!session.langEn,"Chinese in settings");
            press("##lang#1");expect(session.langEn,"English in settings");
            for(int i=0;i<4;++i) {
                const auto id="##cam#"+std::to_string(i);expect(click(id.c_str()).cameraPresetCmd==i,id.c_str());
            }
            const auto resetCamera=click("##camRst");
            expect(resetCamera.resetHeadPose && resetCamera.cameraPresetCmd==99,"reset camera and turn");
            expect(click("##dragM").hasLeftDragModeCmd,"toggle left drag");
            expect(click("##done").requestCloseStudio,"finish editing");
            page(metahead_ui::kTabSculpt);
            for(int i=0;i<6;++i) {
                const auto id="##sg#"+std::to_string(i); press(id.c_str());expect(session.sculptFilterGroup==i,id.c_str());
            }
            page(metahead_ui::kTabHeads);currentCard.hasUserPortraitOverride=true;publish();
            const auto portrait=press("##rstP");
            expect(portrait.resetPortraitPackId==st.packId && portrait.portraitActor==snap.activeFid &&
                portrait.portraitSession==snap.studioSession,"restore the portrait of the correct actor's head");
            snap.customMakeupCatalog=ScanCustomMakeupDirectories({installed/"textures/MetaHeadMakeup",
                installed/"SKSE/Plugins/MetaHeadUser/CustomMakeup"});
            if (snap.customMakeupCatalog.empty()) {
                auto& fixture=snap.customMakeupCatalog.emplace_back();
                fixture.id="offline-pattern"; fixture.displayNameZh="测量纹理"; fixture.displayNameEn="Measured layer";
                fixture.defaultStrength=.62f; fixture.defaultMode=2u;
            }
            snap.customMakeupReady=true;
            const auto pattern=snap.customMakeupCatalog.front();
            page(metahead_ui::kTabSkin,4);session.activeCustomSlot=0;publish();
            accept(press("##cmItem0"),"##cmItem0");
            expect(st.customMakeupSlots[0].textureId==pattern.id && st.customMakeupSlots[0].strength==pattern.defaultStrength &&
                   st.customMakeupSlots[0].blendMode==pattern.defaultMode,"apply chosen custom layer");
            std::cout<<"studio_makeup clicked="<<pattern.id<<" strength="<<pattern.defaultStrength<<" mode="<<pattern.defaultMode<<"\n";
            accept(press("##cmNone"),"##cmNone");
            expect(st.customMakeupSlots[0].textureId.empty() && st.customMakeupSlots[0].strength==0,"clear custom layer");
            page(metahead_ui::kTabHeads);
            {
                FrameworkConfig cfg;
                expect(cfg.uiLanguage=="zh", "first boot language");
                cfg.LoadFromText("UIScaleOverride=1.25\nDefaultStudioLightIntensity=1.5\n");
                cfg.LoadFromText("UIScaleOverride=nan\nDefaultStudioLightIntensity=inf\nStudioHotkeyDIK=0x3f\nStudioHotkeyVK=0x74\n");
                expect(cfg.uiScaleOverride==1.25f && cfg.defaultStudioLightIntensity==1.5f &&
                       cfg.studioHotkeyDIK==0x3c && cfg.studioHotkeyVK==0x71, "reject nonfinite values and old bare quicksave binding");
                cfg.LoadFromText("StudioHotkeyDIK=0x43\nStudioHotkeyVK=0x78\nStudioHotkeyCtrl=true\nUILanguage=en\n");
                expect(cfg.studioHotkeyCtrl && cfg.studioHotkeyDIK==0x43 && cfg.uiLanguage=="en","modified F9 and explicit language are retained");
            }
            snap.vfsWarningZh="测试提示";snap.vfsWarningEn="Test notice";publish();
            click("##callAct");expect(session.dismissedVfsWarn==snap.vfsWarningEn,"dismiss pinned notice");
            snap.vfsWarningZh.clear();snap.vfsWarningEn.clear();publish();
            auto oldRoster=snap.roster;
            snap.playerActor.isBeastRace=true;
            for(auto& actor:snap.roster) if(actor.formID==snap.activeFid) actor.isBeastRace=true;
            page(metahead_ui::kTabHeads);expect(!session.testHooks.Find("##vanilla") && !session.testHooks.Find("head-A"),"unsupported actor cannot select a head");
            snap.playerActor.isBeastRace=false;snap.roster=oldRoster;publish();
            expect(session.testHooks.Find("##vanilla")!=nullptr,"supported actor regains original head control");
            std::cout<<"supplemental_config_nonfinite_hotkeys_beast_vfs PASS\n";
            const auto prevState=st;
            const auto reset=click("##rstDef");
            expect(reset.hasPackCheckboxCmd && reset.packCheckboxNextState.neckMuscleStrength==1 &&
                reset.packCheckboxNextState.hairMode!=prevState.hairMode,"reset requiring actual part replacement is staged");
            ack(reset,3);expect(st==prevState,"rejected reset retains the previous appearance");
            const auto retry=click("##rstDef");expect(retry.hasPackCheckboxCmd,"reset can be retried");
            ack(retry,1);expect(st.packId==prevState.packId && st.neckMuscleStrength==1,"successful reset applies defaults");
            auto restore=click("##undo"); expect(restore.hasPackCheckboxCmd && restore.packCheckboxNextState==prevState,"undo defaults");
            ack(restore,1);expect(st==prevState,"undo restores non-default parts");
            snap.modularEyelashes.clear();auto& lash=snap.modularEyelashes.emplace_back();
            lash.ownerPackId=st.packId;lash.groomKey="head-A:test-lash";lash.displayNameEn="Test lash";lash.groomId="test-lash";
            st.eyelashMode=1;publish();page(metahead_ui::kTabGrooms,2);
            auto useLash=press("##lm#0");expect(useLash.hasPackCheckboxCmd && useLash.packCheckboxNextState.selectedModularEyelashKey==lash.groomKey,"enable lash");
            ack(useLash,1);auto removeLash=press("##lm#1");expect(removeLash.hasPackCheckboxCmd && removeLash.packCheckboxNextState.eyelashMode==1,"disable lash");ack(removeLash,1);
            page(metahead_ui::kTabGrooms);
            for(int i=0;i<5;++i) {
                const auto id="##groomSub#"+std::to_string(i);press(id.c_str());expect(session.groomSubTab==i,id.c_str());
            }
            const auto useGrooms=press("##packGrooms");expect(useGrooms.hasPackCheckboxCmd,"restore pack grooms");ack(useGrooms,1);
            st.hairMode=1;st.externalHairEditorID="Style";st.externalHairLocalFormID=37;
            st.externalHairPlugin="Appearance.esp";snap.legacyFitAvailable=true;
            st.SyncHairFlags();page(metahead_ui::kTabGrooms);
            expect(press("##loadStyleFit").hairFitRequest.command==HairFitCommand::load,"load pairing");
            expect(press("##hfLegacy").hairFitRequest.command==HairFitCommand::importLegacy,"load legacy pairing");
            st.metaHeadEnabled=false;st.packId.clear();st.originalPartMask=0;
            page(metahead_ui::kTabSculpt);
            expect(!session.testHooks.Find("neckMus"),"original head has no editable morph");
            press("##callAct");expect(session.activeNavTab==metahead_ui::kTabHeads,"go to heads from original sculpt");
            page(metahead_ui::kTabSkin);press("##callAct");expect(session.activeNavTab==metahead_ui::kTabHeads,"go to heads from original skin");
            page(metahead_ui::kTabGrooms);
            for(int i=0;i<3;++i) {
                const auto id="##originalKind#"+std::to_string(i);press(id.c_str());
                expect(session.groomSubTab==(i==2?3:i),id.c_str());
            }
            auto npc1=snap.playerActor;npc1.isPlayer=false;npc1.formID=0x3917;npc1.runtimeHandle=0x20002;npc1.displayName="Second";
            auto npc2=npc1;npc2.formID=0x3918;npc2.runtimeHandle=0x20003;npc2.displayName="Third";
            snap.roster={snap.playerActor,npc1,npc2};snap.frontNpcActor=npc1;snap.femaleShowcaseRefFid=0x3920;publish();
            expect(click("##disShow").dismissShowcaseNpcs,"dismiss older showcase actors");
            click("##tMore");frame(idle,false);expect(!ImGui::GetCurrentContext()->OpenPopupStack.empty(),"roster popup");
            const auto* roster=ImGui::GetCurrentContext()->OpenPopupStack.back().Window;
            expect(roster!=nullptr,"roster window");
            const ImVec2 third{roster->InnerRect.GetCenter().x,roster->DC.CursorPosPrevLine.y+ImGui::GetTextLineHeight()*.45f};
            frame(third,false);frame(third,true);frame(third,false);frame(idle,false);
            const auto thirdRequest=bridge.DrainCommandsOnMain();
            expect(thirdRequest.selectTargetFid==npc2.formID && thirdRequest.selectTargetHandle==npc2.runtimeHandle &&
                   thirdRequest.selectFromHandle==snap.activeHandle && thirdRequest.selectSession==snap.studioSession,
                   "third roster actor selected with the same reference identity as the top bar");
            std::cout<<"supplemental_nav_cameras_portrait_reset_undo_lashes_grooms_languages_roster PASS\n";
            return;
        }
        snap=previous; ++snap.studioSession; session.activeCustomSlot=0; session.showAdvanced=false;
        session.activeNavTab=metahead_ui::kTabGrooms; session.groomSubTab=0; publish();
    }
    auto yaw=dragSlider("hfYaw");
    expect(yaw.hasStateEdit && yaw.editedState.hairFitYawDeg>12,"horizontal turn reaches actor state");
    auto roll=dragSlider("hfRoll");
    expect(roll.hasStateEdit && roll.editedState.hairFitRollDeg>8 &&
        roll.editedState.hairFitYawDeg==yaw.editedState.hairFitYawDeg,"side tilt preserves horizontal turn");
    const auto turnPoint=session.testHooks.Find("hfRoll")->Center();
    frame(turnPoint,false);
    io.AddKeyEvent(ImGuiKey_LeftArrow,true);
    frame(turnPoint,false);
    io.AddKeyEvent(ImGuiKey_LeftArrow,false);
    frame(turnPoint,false);
    auto nudge=bridge.DrainCommandsOnMain();
    expect(nudge.hasStateEdit && nudge.editedState.hairFitRollDeg<roll.editedState.hairFitRollDeg,"keyboard step on built-in hairstyle");
    // Stale main-thread snapshot (older stateEditRequest) must NOT snap workingState back!
    ++snap.stateRevision;
    bridge.PublishSnapshotFromMain(snap);
    frame(idle,false);
    expect(session.workingState.hairFitRollDeg==nudge.editedState.hairFitRollDeg,
        "stale state snapshot cannot revert an unacknowledged render edit");
    snap.stateEditRequest=nudge.stateEditRequest;
    snap.activeState=nudge.editedState;
    snap.activeState.hairMode=1;
    snap.activeState.externalHairPlugin="example.esp";
    snap.activeState.externalHairLocalFormID=42;
    snap.activeState.hairFitRollDeg=0;
    auto& external=snap.externalHairs.emplace_back();
    external.pluginName="example.esp"; external.localFormID=42; external.isFemale=true;
    ++snap.stateRevision;
    bridge.PublishSnapshotFromMain(snap);
    frame(idle,false);
    // A second click at the same screen position is intentionally a reset. Let the double-click window expire.
    for(int i=0;i<24;++i) frame(idle,false);
    auto externalRoll=dragSlider("hfRoll");
    expect(externalRoll.hasStateEdit && externalRoll.editedState.hairMode==1 && externalRoll.editedState.hairFitRollDeg>8,
        "external hairstyle exposes the same pose controls");
    const auto externalPoint=session.testHooks.Find("hfRoll")->Center();
    frame(externalPoint,false);
    io.AddKeyEvent(ImGuiKey_Home,true);
    frame(externalPoint,false);
    io.AddKeyEvent(ImGuiKey_Home,false);
    frame(externalPoint,false);
    auto centred=bridge.DrainCommandsOnMain();
    expect(centred.hasStateEdit && centred.editedState.hairFitRollDeg==0 &&
        centred.editedState.hairFitYawDeg==yaw.editedState.hairFitYawDeg,"Home resets one axis on external hairstyle");
    // Restore panel scroll before continuing in another section.
    io.AddMouseWheelEvent(0,+40);
    frame({1660,690},false);
    std::cout<<"studio_clicks hair_yaw hair_roll modular_and_external keyboard_step single_axis_reset PASS\n";
    session.groomSubTab=1;
    snap.stateEditRequest=centred.stateEditRequest;
    snap.activeState=centred.editedState;
    snap.activeState.eyebrowMode=0;
    ++snap.stateRevision;
    bridge.PublishSnapshotFromMain(snap);
    frame(idle,false);
    expect(session.workingState.browRootDarkening==1.f && session.workingState.browAlphaScale==.6f,
        "fresh 3D brows use the player-tested pigment and density");
    auto deeper=dragSlider("grBrowRoot");
    expect(deeper.hasStateEdit && deeper.editedState.browRootDarkening>1.5f &&
        deeper.editedState.beardRootDarkening==.34f && deeper.editedState.hairRootDarkening==.36f &&
        deeper.editedState.ComputeGeometryHash()==snap.activeState.ComputeGeometryHash() &&
        deeper.editedState.ComputeVisualHash()!=snap.activeState.ComputeVisualHash() &&
        deeper.editedState.ComputeSkinComposeHash()==snap.activeState.ComputeSkinComposeHash(),"brow affects groom pigment only, never skin compose");
    const auto rootPoint=session.testHooks.Find("grBrowRoot")->Center();
    frame(rootPoint,false);io.AddKeyEvent(ImGuiKey_Home,true);frame(rootPoint,false);
    io.AddKeyEvent(ImGuiKey_Home,false);frame(rootPoint,false);
    auto rootReset=bridge.DrainCommandsOnMain();
    expect(rootReset.hasStateEdit && rootReset.editedState.browRootDarkening==1.f,"Home restores brow depth");
    auto denser=dragSlider("grBrowAlpha");
    expect(denser.hasStateEdit && denser.editedState.browAlphaScale>1.f && denser.editedState.beardAlphaScale==1.f,
        "brow opacity independent from beard opacity");
    const auto alphaPoint=session.testHooks.Find("grBrowAlpha")->Center();
    frame(alphaPoint,false);io.AddKeyEvent(ImGuiKey_Home,true);frame(alphaPoint,false);
    io.AddKeyEvent(ImGuiKey_Home,false);frame(alphaPoint,false);
    auto alphaReset=bridge.DrainCommandsOnMain();
    expect(alphaReset.hasStateEdit && alphaReset.editedState.browAlphaScale==.6f,"Home restores brow density");
    ActorCustomizationState old{},saved{};
    std::string error;
    for (bool cosave:{false,true}) {
        for (float oldRoot:{.34f,.73f,1.f}) {
            const auto legacy="{\"schema\":\"agy-metahead-preset/6\",\"beard_root_darkening\":"+
                std::to_string(oldRoot)+",\"brow_alpha_scale\":1.2}";
            expect(DeserializeActorStateFromJson(legacy,old,error,cosave) && old.browRootDarkening==oldRoot &&
                old.beardRootDarkening==oldRoot && old.browAlphaScale==1.2f,"old shared root and explicit opacity survive load");
        }
        old.browRootDarkening=1.75f;
        expect(DeserializeActorStateFromJson(SerializeActorStateToJson(old,"brow",cosave),saved,error,cosave) &&
            saved.browRootDarkening==1.75f && saved.beardRootDarkening==1.f && saved.browAlphaScale==1.2f,
            "extended independent brow setting survives save and load");
    }
    std::cout<<"studio_clicks brow_depth opacity defaults reset legacy_preset_cosave PASS\n";
    io.AddMouseWheelEvent(0,+40);frame({1660,690},false);
    session.activeNavTab=metahead_ui::kTabSkin;
    auto tone=click("##autoSkin");
    expect(tone.hasStateEdit && !session.workingState.autoSkinEnabled,"authored face tone");
    click("##mkSub#1");
    auto lips=click("##mkLipSty#2");
    expect(lips.hasStateEdit && session.workingState.lipStyle==2 && session.workingState.lipTintStrength>0 &&
           !session.workingState.autoSkinEnabled,"lip style selectable on authored skin");
    const auto gloss=dragSlider("lipGloss");
    expect(gloss.hasStateEdit && gloss.editedState.lipGlossBoost>2.6f &&
           !gloss.editedState.autoSkinEnabled,"lip gloss slider reaches actor state");
    click("##mkSub#2");
    auto shadow=click("##mkEyeShSty#3");
    expect(shadow.hasStateEdit && session.workingState.eyeshadowStyle==3 &&
           session.workingState.eyeshadowStrength>0,"eyeshadow sends visible style and strength");
    auto bare=click("##bare");
    expect(bare.hasStateEdit && session.workingState.eyeshadowStrength==0 &&
        session.workingState.lipTintStrength==0,"clear both visible and hidden makeup sections");
    // Custom eye colour toggle, curated swatch, section reset, and preset/cosave round-trip
    expect(!session.workingState.customEyeColorEnabled && !session.testHooks.Find("##esw#3"),
        "custom eye colour swatches hidden until enabled");
    const auto geomBeforeEye=session.workingState.ComputeGeometryHash();
    const auto visBeforeEye=session.workingState.ComputeVisualHash();
    auto eyeOn=click("##ec");
    expect(eyeOn.hasStateEdit && eyeOn.editedState.customEyeColorEnabled &&
        eyeOn.editedState.ComputeGeometryHash()==geomBeforeEye &&
        eyeOn.editedState.ComputeVisualHash()!=visBeforeEye,"enabling custom eye colour changes visuals only");
    auto eyeBlue=click("##esw#3");
    expect(eyeBlue.hasStateEdit && eyeBlue.editedState.customEyeColorEnabled &&
        std::abs(eyeBlue.editedState.eyeColorRGB[0]-0.24f)<1e-3f &&
        std::abs(eyeBlue.editedState.eyeColorRGB[1]-0.52f)<1e-3f &&
        std::abs(eyeBlue.editedState.eyeColorRGB[2]-0.78f)<1e-3f &&
        eyeBlue.editedState.ComputeGeometryHash()==geomBeforeEye &&
        eyeBlue.editedState.ComputeVisualHash()!=eyeOn.editedState.ComputeVisualHash(),
        "selecting glacier eye swatch updates eyeColorRGB without geometry rebuild");
    for (bool cosave:{false,true}) {
        ActorCustomizationState rt{};
        expect(DeserializeActorStateFromJson(SerializeActorStateToJson(eyeBlue.editedState,"eyes",cosave),rt,error,cosave) &&
            rt.customEyeColorEnabled &&
            std::abs(rt.eyeColorRGB[0]-0.24f)<1e-3f &&
            std::abs(rt.eyeColorRGB[1]-0.52f)<1e-3f &&
            std::abs(rt.eyeColorRGB[2]-0.78f)<1e-3f,
            "custom eye colour survives preset and cosave round-trip");
        expect(DeserializeActorStateFromJson("{\"schema\":\"agy-metahead-preset/6\",\"eye_brightness\":1.1}",rt,error,cosave) &&
            !rt.customEyeColorEnabled && std::abs(rt.eyeBrightness-1.1f)<1e-3f,
            "legacy preset without custom eye colour resets custom eye toggle cleanly");
    }
    auto eyeReset=click("Eye colour & optics#act");
    expect(eyeReset.hasStateEdit && !eyeReset.editedState.customEyeColorEnabled &&
        std::abs(eyeReset.editedState.eyeBrightness-1.00f)<1e-3f &&
        std::abs(eyeReset.editedState.scleraBrightness-1.00f)<1e-3f,
        "eye section reset disables custom eye colour and restores optics");
    // Verify ComputeSkinComposeHash() decouples 2048^2 BC7 skin composition from sculpt/hair/groom/eye/helmet edits!
    {
        const ActorCustomizationState base = eyeReset.editedState;
        const auto baseSkin = base.ComputeSkinComposeHash();
        auto tweak = [&](auto fn, const char* label, bool shouldChangeSkin) {
            ActorCustomizationState s = base;
            fn(s);
            const bool changed = (s.ComputeSkinComposeHash() != baseSkin);
            expect(changed == shouldChangeSkin, label);
        };
        tweak([](auto& s){ s.sculptWeights[2] += 0.35f; }, "sculpt must not trigger skin BC7 recompose", false);
        tweak([](auto& s){ s.hairFitYawDeg += 15.f; s.hairFitOffsetZ += 1.f; }, "hair fit must not trigger skin BC7 recompose", false);
        tweak([](auto& s){ s.customHairColorEnabled = true; s.hairColorRGB[0] = 0.8f; s.hairRootDarkening = 0.9f; s.hairSilverRatio = 0.4f; }, "hair colour must not trigger skin BC7 recompose", false);
        tweak([](auto& s){ s.customFacialHairColorEnabled = true; s.facialHairColorRGB[1] = 0.5f; s.browAlphaScale = 1.4f; s.beardAlphaScale = 1.2f; }, "brow/beard pigment must not trigger skin BC7 recompose", false);
        tweak([](auto& s){ s.customEyeColorEnabled = true; s.eyeColorRGB[2] = 0.9f; s.eyeBrightness = 1.2f; s.scleraBrightness = 0.9f; s.eyeCubemapScale = 0.6f; }, "eye optics must not trigger skin BC7 recompose", false);
        tweak([](auto& s){ s.helmetHairPolicy = 2u; }, "helmet policy must not trigger skin BC7 recompose", false);
        tweak([](auto& s){ s.autoSkinEnabled = !s.autoSkinEnabled; }, "autoSkin toggle MUST trigger skin BC7 recompose", true);
        tweak([](auto& s){ s.skinLightnessBias += 0.25f; }, "skinLightnessBias MUST trigger skin BC7 recompose", true);
        tweak([](auto& s){ s.lipTintStrength += 0.5f; }, "lip makeup MUST trigger skin BC7 recompose", true);
        tweak([](auto& s){ s.browOpacity = 0.6f; }, "2D brow powder MUST trigger skin BC7 recompose", true);
        tweak([](auto& s){ s.builtinDecalSlot = 1u; s.builtinDecalAlpha = 0.8f; }, "builtin decal MUST trigger skin BC7 recompose", true);
        // Same-part Undo/Redo must apply directly via PushStateEditFromRender (no heavy RequestHead!)
        snap.stateEditRequest = eyeReset.stateEditRequest;
        snap.activeState = eyeReset.editedState;
        ++snap.stateRevision;
        bridge.PublishSnapshotFromMain(snap);
        frame(idle, false);
        auto undoEye = click("##undo");
        expect(undoEye.hasStateEdit && !undoEye.hasPackCheckboxCmd, "same-head-parts undo must not issue RequestHead");
        auto redoEye = click("##redo");
        expect(redoEye.hasStateEdit && !redoEye.hasPackCheckboxCmd, "same-head-parts redo must not issue RequestHead");
        snap.stateEditRequest = redoEye.stateEditRequest;
        snap.activeState = redoEye.editedState;
        ++snap.stateRevision;
        bridge.PublishSnapshotFromMain(snap);
        frame(idle, false);
    }
    std::cout<<"studio_clicks custom_eye_colour swatch reset skin_hash_decouple same_part_undo_redo legacy_preset_cosave PASS\n";
    click("##mkSub#3");
    expect(!session.testHooks.Find("mkNoseStr"),"hide absent contour data");
    click("##mkSub#4");
    expect(session.skinSubTab==4,"fifth page reachable");
    expect(!session.testHooks.Find("##mkDecalSty#1"),"hide absent optional markings");
    for(auto& card:snap.packCards) card.hasBuiltinMarkings=true;
    ++snap.stateRevision;bridge.PublishSnapshotFromMain(snap);frame(idle,false);
    auto marking=click("##mkDecalSty#2");
    expect(marking.hasStateEdit && marking.editedState.builtinDecalSlot==2 &&
           marking.editedState.builtinDecalAlpha>0,"installed markings reach compose state");
    std::cout<<"studio_clicks lip_finish optional_markings PASS\n";
    metahead_fw::ModularGroomEntry facial{};
    const float custom[]={.08f,.24f,.46f};
    facial.category=metahead_fw::GroomCategory::kEyebrow;
    expect(metahead_fw::FacialPartPigment(true,&facial,custom)==custom,"brow follows hair colour");
    facial.category=metahead_fw::GroomCategory::kBeard;
    expect(metahead_fw::FacialPartPigment(true,&facial,custom)==facial.defaultTintRGB &&
        metahead_fw::FacialPartPigment(false,&facial,custom)==custom,"beard pigment and manual override");
    session.activeNavTab=metahead_ui::kTabLight;
    // Let ImGui settle the new tab's scrollbar before sampling the physical midpoint.
    frame(idle,false); frame(idle,false);
    auto light=click("keyInt");
    std::cout<<"light_slider queued="<<light.hasLightChange<<" owner="<<light.lightActor
             <<" session="<<light.lightSession<<" value="<<light.newLightCfg.intensity
             <<" widget="<<session.workingLightCfg.intensity<<" active="<<snap.activeFid
             <<" request="<<session.lastLightRequest<<"\n";
    expect(light.hasLightChange && light.newLightCfg.intensity>1.37f && light.newLightCfg.intensity<1.43f,"key brightness slider reaches scene command");
    frame(idle,false);
    expect(session.workingLightCfg.intensity==light.newLightCfg.intensity,"stale light snapshot cannot undo a drag");
    snap.lightRequest=light.lightRequest;
    snap.lightCfg=light.newLightCfg;
    bridge.PublishSnapshotFromMain(snap);
    metahead_sdk::StudioActions extensions;
    struct Probe { metahead_sdk::StudioActions* api; uint32_t actor=0; uint64_t token=0; uint32_t during=0; } probe{&extensions};
    MHS_Action action{sizeof(MHS_Action),"example.inspect","Inspect reference",
        [](uint32_t actor,void* context) {
            auto& p=*static_cast<Probe*>(context);
            p.actor=actor;
            p.during=p.api->Remove(p.token);
        },&probe};
    expect(extensions.Add(&action,&probe.token)==MHS_OK,"register external tool");
    extensions.Snapshot(snap.extensionActions);
    bridge.PublishSnapshotFromMain(snap);
    session.activeNavTab=metahead_ui::kTabSystem;
    auto tool=click(("##extension"+std::to_string(probe.token)).c_str());
    expect(tool.actionToken==probe.token && tool.actionActor==20 && tool.actionSession==snap.studioSession,"click plugin action");
    expect(extensions.Invoke(tool.actionToken,tool.actionActor)==MHS_OK && probe.actor==20 && probe.during==MHS_BUSY,"game-thread callback lifetime");
    expect(extensions.Remove(probe.token)==MHS_OK && extensions.Invoke(probe.token,20)==MHS_NOT_FOUND,"removed plugin handler");
    std::cout<<"studio_clicks authored_skin lip_style eye_style clear_makeup pages brow_colour PASS\n";
    session.activeNavTab=0;
    auto late=click("head-B");
    expect(late.hasPackCheckboxCmd,"late request issued");
    ++snap.studioSession;
    ++snap.stateRevision;
    snap.activeState.metaHeadEnabled=false;
    bridge.PublishSnapshotFromMain(snap);
    frame(idle,false);
    expect(!bridge.PushPackCheckboxFromRender(snap.activeFid,"head-B",true,late.packCheckboxNextState,
        snap.headActionSerial,false,snap.studioSession-1),"discard a render submission from the old save");
    snap.headActionRequest=late.packCheckboxRequest;
    snap.headActionResult=1;
    ++snap.headActionSerial;
    bridge.PublishSnapshotFromMain(snap);
    frame(idle,false);
    expect(!session.pendingRequest && !session.workingState.metaHeadEnabled && session.undoStack.empty(),
        "old save acknowledgement ignored on a reopened session with the same FormID");
    std::cout<<"studio_clicks lighting external_action unregister PASS\n";
    snap.packCards.clear();
    snap.activeState={};
    snap.activeState.metaHeadEnabled=false;
    session.activeNavTab=metahead_ui::kTabGrooms;
    for (int tab:{0,1,3}) {
        auto& pool=tab==0 ? snap.externalHairs : tab==1 ? snap.externalEyebrows : snap.externalBeards;
        pool={{"Skyrim.esm",37,"VanillaPart","Original part",true,true},{"Appearance.esp",37,"StyledPart","Custom part",true,true}};
        session.groomSubTab=tab;
        ++snap.stateRevision;bridge.PublishSnapshotFromMain(snap);frame(idle,false);
        auto choice=click("opt:Custom part");
        const auto bit=1u<<tab;
        const auto& next=choice.packCheckboxNextState;
        expect(choice.hasPackCheckboxCmd && !choice.packCheckboxChecked && next.packId.empty() &&
            next.originalPartMask==(snap.activeState.originalPartMask|bit),"external part on original face alone");
        expect(choice.hairFitRequest.command==HairFitCommand::none && (tab!=0 || !HasNonDefaultHairFitParams(next)),
            "trying the original-face hairstyle submits no fit");
        ack(choice,2);
    }
    auto removeBeard=click("##origPartReset");
    expect(removeBeard.hasPackCheckboxCmd && removeBeard.packCheckboxNextState.originalPartMask==3,
        "restore original beard leaves the chosen hair and brows");
    ack(removeBeard,2);
    session.groomSubTab=0;
    auto fit=click("##hfAuto");
    expect(!fit.hasPackCheckboxCmd && fit.hairFitRequest.command==HairFitCommand::measure &&
        fit.hairFitRequest.Matches(snap.activeFid,snap.studioSession,snap.headActionSerial,snap.activeState),
        "explicit match click targets original face and selected hairstyle");
    session.activeNavTab=metahead_ui::kTabHeads;
    auto clearParts=click("##restoreAllOriginal");
    expect(clearParts.hasPackCheckboxCmd && clearParts.packCheckboxNextState.originalPartMask==0,"framework-only restore all");
    ack(clearParts,2);
    for (const bool emptyCatalog:{true,false}) {
        if (!emptyCatalog) {
            auto& card=snap.packCards.emplace_back();
            card.meta.packId="remaining-head";
            card.meta.gender="male";
        }
        snap.activeSavedHeadMissing=true;
        snap.activeState.packId="uninstalled-saved-head";
        ++snap.stateRevision;
        bridge.PublishSnapshotFromMain(snap);
        frame(idle,false);
        session.lastHeavyActionTime=-10;
        auto restoreMissing=click(emptyCatalog ? "##restoreAllOriginal" : "##vanilla");
        expect(restoreMissing.hasPackCheckboxCmd && restoreMissing.packCheckboxFid==snap.activeFid &&
            !restoreMissing.packCheckboxChecked && restoreMissing.packCheckboxNextState.packId.empty(),
            "explicit original for a missing saved head targets just this actor");
        snap.activeSavedHeadMissing=false;
        ack(restoreMissing,2);
    }
    std::cout<<"studio_clicks missing_saved_head explicit_original empty_and_partial_catalogs PASS\n";
    std::cout<<"studio_clicks framework_alone original_face_parts=3 compared_sources explicit_fit selective_restore restore_all PASS\n";
    std::cout<<"studio_clicks equip replacement_failure undo redo material_wait save_session original_hold_release portrait_failure empty_catalog own_3d_brow own_3d_beard PASS\n";
}
