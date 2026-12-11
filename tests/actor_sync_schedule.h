#pragma once
#include <set>
#include "../src/metahead-framework/actor_sync_schedule.h"
#include "../src/metahead-framework/collar_partitions.h"
#include "../src/metahead-framework/headwear_fit.h"

inline void checkCollarPoll() {
    constexpr std::uint16_t n = 26;
    std::vector<agy_m3::Vec3> points;
    std::vector<std::uint16_t> lower, upperLocal, map;
    for (unsigned row = 0; row != 3; ++row) {
        for (unsigned i = 0; i < n; ++i) {
            const auto angle = i * 2.f * std::numbers::pi_v<float> / n;
            points.push_back({4.f*std::cos(angle),4.f*std::sin(angle),100.f+6.65f*row});
        }
    }
    // Local indices for the upper strip deliberately overlap indices in the
    // lower strip. Their drawn vertices and their bone palettes are different.
    for (std::uint16_t i = 0; i < 2*n; ++i) map.push_back(i+n);
    for (std::uint16_t i = 0; i < n; ++i) {
        auto j = static_cast<std::uint16_t>((i+1)%n);
        for (auto* strip : {&lower,&upperLocal}) strip->insert(strip->end(),
            {i,j,static_cast<std::uint16_t>(j+n),i,static_cast<std::uint16_t>(j+n),static_cast<std::uint16_t>(i+n)});
    }
    std::array<metahead_fw::CollarPartitionIndices,2> parts{{
        {lower.data(),nullptr,lower.size(),0}, {upperLocal.data(),map.data(),upperLocal.size(),map.size()}
    }};
    metahead_fw::CollarSkinTopology collar;
    agy_m3::Mat4 basis;
    unsigned reads = 0;
    std::uint64_t nowMs = 0;
    auto update = [&](const void* owner) {
        collar.update(owner,points.data(),static_cast<unsigned>(points.size()),16,basis,parts,nowMs,[&](std::uint32_t i) {
            ++reads;
            return basis.TransformPoint(points[i]);
        });
    };
    for (unsigned poll = 0; poll < 144; ++poll) update(&lower);
    check(collar.mesh.valid && collar.mesh.cycleVertices.size()==n && reads==points.size(),
        "Steady collar watchdog rebuilt an unchanged torso");
    for (std::size_t i=0; i<n; ++i) check(collar.mesh.cycleVertices[i]>=2*n && collar.ringPartitions[i]==1,
        "Partition-local triangle selected another skin palette");
    basis.m[2][3] = .05f;
    update(&lower);
    update(&upperLocal);
    check(reads==points.size()*3 && collar.mesh.valid,"Mesh owner or head-space transform did not invalidate collar topology");
    parts[1].localVertices = 1;
    update(&upperLocal);
    check(!collar.mesh.valid && collar.ringPartitions.empty(),"Invalid remap retained another model's collar");
    parts[1].localVertices = map.size();
    update(&upperLocal);
    check(collar.mesh.valid,"Repaired mesh failed to restore the collar");
    auto saved=upperLocal[0];
    upperLocal[0]=65535;
    update(&lower);
    check(!collar.mesh.valid,"Invalid same-allocation mesh admitted");
    upperLocal[0]=saved;
    ++nowMs;
    update(&lower);
    check(!collar.mesh.valid,"Failed topology retried every frame");
    nowMs+=1000;
    update(&lower);
    check(collar.mesh.valid,"Repaired index data in the same allocation failed to recover");

    auto sculpt = points;
    for (auto& v : sculpt) { v.x+=.5f; v.y-=.25f; v.z+=.125f; }
    const auto shift=metahead_fw::MeasureAccessoryBridge(points,sculpt);
    check(std::abs(shift.x-.5f)<1e-5f && std::abs(shift.y+.25f)<1e-5f && std::abs(shift.z-.125f)<1e-5f,
        "Accessory bridge changed the authored displacement");
    const auto empty=metahead_fw::MeasureAccessoryBridge(points,{});
    check(empty.x==0 && empty.y==0 && empty.z==0,"Unavailable accessory bridge did not fall back");
}

int checkActorSyncSchedule() {
    {
        struct State { bool metaHeadEnabled=false; unsigned originalPartMask=0; };
        std::unordered_map<unsigned,State> states{{20,{true,0}}};
        std::unordered_map<unsigned,unsigned> backups{{20,1}};
        std::set<unsigned> resolved;
        unsigned scans=0;
        auto visit=[&](std::size_t count) {
            resolved.clear(); scans=0;
            metahead_fw::visitTrackedNpcs(states,backups,20,count,[&](auto id){resolved.insert(id);},[&]{++scans;});
        };
        visit(512);
        check(scans==0 && resolved.empty(),"Player-only watchdog visited NPCs");
        states[21]={true,0}; states[22]={false,2}; states[23]={}; backups[21]=1; backups[24]=1;
        visit(512);
        check(scans==0 && resolved==std::set<unsigned>{21,22,24},"Sparse watchdog missed edits or inspected unrelated NPCs");
        visit(0);
        check(!scans && resolved.empty(),"Empty world watchdog resolved an NPC");
        visit(2);
        check(scans==1 && resolved.empty(),"Large roster did not fall back to the loaded list");
    }
    checkCollarPoll();
    using Schedule = metahead_fw::ActorSyncSchedule;
    using Cause = Schedule::Cause;
    {
        Schedule schedule;
        schedule.reconcile({1,2},1,100);
        schedule.event(1,Cause::Equip);
        schedule.event(1,Cause::ReceiverMaterial);
        check(schedule.takePortrait(1,100)->cause==Cause::Equip,"Receiver binding superseded equipment");
        schedule.event(2,Cause::ReceiverMaterial);
        auto bind=schedule.takePortrait(2,101);
        check(bind && bind->cause==Cause::ReceiverMaterial && !bind->force,"Receiver binding forced a new skin composition");
        schedule.portraitEquipped(2,110);
        schedule.event(2,Cause::ReceiverMaterial);
        check(schedule.takePortrait(2,470)->cause==Cause::PortraitMaterial,"Receiver binding replaced a due portrait settle");
    }
    {
        Schedule portraits;
        portraits.reconcile({1,2},1,100);
        portraits.event(2,Cause::Equip);
        portraits.takePortrait(1,100);
        portraits.portraitEquipped(1,200);
        portraits.event(1,Cause::Equip);
        const auto event=portraits.takePortrait(1,300);
        if (!event || event->cause!=Cause::Equip || event->force)
            throw std::runtime_error("equipment notification lost before portrait settle");
        if (portraits.takePortrait(1,549)) throw std::runtime_error("premature portrait material refresh");
        const auto settled=portraits.takePortrait(1,550);
        if (!settled || settled->id!=1 || !settled->force || settled->cause!=Cause::NodeUpdate)
            throw std::runtime_error("selected portrait did not settle during menu pause");
        if (portraits.takePortrait(1,850)) throw std::runtime_error("duplicate forced portrait settle");
        const auto background=portraits.take(851);
        if (!background || background->id!=2 || background->cause!=Cause::Equip)
            throw std::runtime_error("background wardrobe event lost during portrait");
        std::cout << "portrait pause: settled selected material; retained background equip PASS\n";
    }
    {
        Schedule stablePortrait;
        stablePortrait.portraitEquipped(7, 100);
        const auto pass = stablePortrait.takePortrait(7, 450);
        check(pass && pass->cause == Cause::PortraitMaterial && !pass->force,
              "Unchanged portrait should settle skin without a full wardrobe rebuild");
        check(!stablePortrait.takePortrait(7, 451), "Duplicated material-only settle");
    }
    Schedule queue;
    // 3.4.4 ordinary female/male receipts contained 15/16 installed children.
    // A third-party rebuild, hairstyle edit or detach must force validation again.
    for (unsigned count : {15u,16u,35u}) {
        struct Scene { std::vector<unsigned> loaded; auto nodes() const { return loaded; } } scene;
        metahead::SceneReceipt<unsigned> receipt;
        auto stillMounted=[&](unsigned child){return child<count;};
        check(!receipt.allInstalledAttached(stillMounted),"Empty receipt accepted");
        for (unsigned i=0;i<count;++i) scene.loaded.push_back(i);
        receipt.installed=scene.loaded;
        check(receipt.present(scene) && receipt.allInstalledAttached(stillMounted),"Intact receipt rejected");
        const unsigned replaced=count/2;
        scene.loaded[replaced]=count;
        check(!receipt.present(scene) && !receipt.allInstalledAttached([&](unsigned id){return id!=replaced;}),
            "Another actor's replacement reused a preflight");
    }
    metahead_fw::ActorCustomizationState state;
    state.selectedModularHairKey="diao-chan:hair";
    const auto selection=metahead_fw::CopyStudioHeadParts(state);
    state.browAlphaScale=.73f;
    check(selection==metahead_fw::StudioHeadPartFields(state),"Material-only edit invalidated installed part identity");
    state.selectedModularHairKey="diao-chan:individual-fibers";
    check(selection!=metahead_fw::StudioHeadPartFields(state),"Changed selection reused mounted hair");
    queue.reconcile({1,2,3,4},1,0);
    queue.event(3,Cause::NodeUpdate);
    queue.event(3,Cause::Equip);
    auto work = queue.take(0);
    check(work && work->id==3 && work->cause==Cause::Equip,"Equipment event must coalesce and precede watchdog");
    queue.event(999,Cause::ObjectLoaded);
    queue.remove(1);
    queue.reconcile({2,3,4},0,10,Cause::Refresh,true);
    queue.event(4,Cause::NodeUpdate);
    std::set<unsigned> seen;
    while (auto request=queue.take(10)) {
        check(request->force,"Local event lost the pending forced refresh");
        check(seen.insert(request->id).second,"Duplicate actor refresh");
    }
    check(seen==std::set<unsigned>{2,3,4},"Unloaded actor or unrelated event accepted");
    queue.reconcile({2},0,360,Cause::Watchdog,false,false);
    check(!queue.take(360),"Recurring background poll while Studio is open");
    queue.reconcile({2},0,360);
    check(queue.take(360).has_value(),"Missed change must be discovered without an event");
    queue = {};
    check(!queue.take(360) && !queue.size(),"Queue survived session reset");
    queue.reconcile({1,2},1,0);
    for (unsigned n=0;n!=3;++n) {
        queue.event(2,Cause::Equip);
        check(queue.take(n)->id==2,"Isolated event lost priority");
    }
    queue.event(2,Cause::Equip);
    check(queue.take(3)->id==1,"Continuous local events starved another actor");
    queue.reconcile({},0,20);
    queue.reconcile({2},0,30);
    check(queue.take(30)->cause==Cause::Watchdog,"Old event applied after actor reload");

    // One-shot 300ms settle pass after Equip/NodeUpdate catches deferred SexLab/OStim/NiOverride swaps
    // without causing an infinite settle loop or firing while Studio is open.
    queue = {};
    queue.reconcile({10, 11}, 10, 100);
    while (queue.take(100)) {}
    queue.event(11, Cause::Equip);
    auto eqWork = queue.take(100);
    check(eqWork && eqWork->id == 11 && eqWork->cause == Cause::Equip, "Immediate equip work");
    queue.reconcile({10, 11}, 10, 399);
    while (auto w = queue.take(399)) check(w->id != 11, "Settle pass must not fire early");
    queue.reconcile({10, 11}, 10, 400);
    bool sawSettle = false;
    while (auto w = queue.take(400)) {
        if (w->id == 11) {
            check(w->cause == Cause::NodeUpdate, "Delayed settle pass should run as NodeUpdate");
            sawSettle = true;
        }
    }
    check(sawSettle, "300ms delayed post-Equip settle pass did not run");
    queue.reconcile({10, 11}, 10, 750);
    while (auto w = queue.take(750)) check(w->id != 11, "Settle pass must be strictly one-shot");

    // Fixed 60 Hz timeline. Count actual schedule dispatches, without inventing a
    // per-actor render time or interpreting offline dispatch counts as game FPS.
    for (const int count : {1,4,8,12,16}) {
        for (const bool withEvents : {false,true}) {
            queue = {};
            std::vector<unsigned> actors(count);
            for (int i=0;i<count;++i) actors[i]=i+1;
            std::vector<int> visits(count);
            int legacyCalls=0, calls=0, steadyPreflights=0;
            std::uint64_t nextSweep=0;
            for (unsigned frame=0;frame<1200;++frame) {
                const auto now=frame*1000ull/60;
                const bool sweep=now>=nextSweep;
                if (sweep) { nextSweep=now+350; queue.reconcile(actors,1,now); }
                // A burst of 24 equipment/mesh events on one actor, once per
                // second. Unrelated object notifications arrive on other frames.
                const bool equip=withEvents && frame%60==12;
                const bool clutter=withEvents && frame%20==4;
                if (equip) for (int i=0;i!=24;++i) queue.event(actors[(frame/60)%count],Cause::Equip);
                if (clutter) queue.event(0xffff,Cause::ObjectLoaded);
                if (sweep || equip || clutter) legacyCalls+=count;
                if (auto request=queue.take(now)) {
                    ++calls;
                    auto& prior=visits.at(request->id-1);
                    if (!prior || request->cause!=Cause::Watchdog) ++steadyPreflights;
                    ++prior;
                }
            }
            check(*std::min_element(visits.begin(),visits.end())>=13,"Actor missed recurring fallback");
            check(calls<=legacyCalls,"Scheduler increased full actor sync dispatches");
            std::cout<<"crowd_sync actors="<<count<<" seconds=20 events="<<withEvents<<" old_calls="<<legacyCalls
                     <<" new_calls="<<calls<<" old_peak_per_frame="<<count<<" new_peak_per_frame=1"
                     <<" preflights_344="<<calls<<" preflights_if_mounted="<<steadyPreflights<<"\n";
        }
    }
    std::cout<<"PASS actor_sync_schedule\n";
    return 0;
}
