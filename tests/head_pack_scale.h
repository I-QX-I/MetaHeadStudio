#pragma once
#include "../src/metahead-framework/studio_geometry_preparation.h"

inline std::uint64_t scaleProcessPrivate() {
    PROCESS_MEMORY_COUNTERS_EX c{}; c.cb=sizeof(c);
    check(GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c),sizeof(c))!=0,"private bytes");
    return c.PrivateUsage;
}

inline std::string scaleGeometryFingerprint(const metahead_fw::LoadedHeadPack& p) {
    std::string value=p.meta.faceNifSha256;
    auto digest=[&](const auto& items) {
        if (!items.empty()) value+=metahead::DigestAssetBytes(reinterpret_cast<const std::uint8_t*>(items.data()),
            items.size()*sizeof(items.front()));
    };
    std::array<float,24> weights{};
    for (unsigned i=0;i<weights.size();++i) weights[i]=i%2 ? -.125f : .25f;
    std::vector<std::vector<agy_m3::Vec3>> shaped;
    agy_m3::EvaluateMultiPartGeometry(p.geomPack,&p.geomPack.collarHeadRest,nullptr,weights,shaped);
    for(const auto& part:shaped) digest(part);
    digest(p.geomPack.renderVertexClass); digest(p.hairFaceAnchors); digest(p.cranialTriangles);
    digest(p.neckMusclePsd.neckVertIndices);
    const auto& m=p.meta.packHeadMetrics;
    digest(std::array{m.headWidth,m.headHeight,m.neckLength,m.midNeckWidth,m.collarRadius});
    digest(m.chinResponse); digest(m.widthResponse);
    if(p.lashPose) digest(p.lashPose->column);
    value+=std::to_string(bool(p.hairSkinProfile))+std::to_string(p.hasValidatedNeckPsd)+p.lashRootNode;
    return metahead::DigestAssetBytes(reinterpret_cast<const std::uint8_t*>(value.data()),value.size());
}

inline int checkHeadPackScale(const fs::path& data,const fs::path& discovery,std::size_t limit) {
    using Registry=metahead_fw::MultiPackRegistry;
    Registry reg;
    RegistryIoProbe io{data};
    std::string err,damage,missing;
    Registry::VirtualReaderFn read=[&](const std::string& path,auto& out) {
        if ((!missing.empty() && path.ends_with(missing)) || !io.full(path,out)) return false;
        if (!damage.empty() && path.ends_with(damage) && !out.empty()) out.back()^=1;
        return true;
    };
    auto inspect=[&](const auto& path,auto& out){return io.inspect(path,out,true);};
    const auto before=scaleProcessPrivate();
    auto start=Clock::now();
    check(reg.InitializeFromVFS(read,err,discovery,inspect,limit),err);
    const auto startMs=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    const auto basePrivate=scaleProcessPrivate(),initialBytes=io.bytesRead,initialResidents=reg.residentGeometryIds.size();
    if (!reg.rejectedPackWarnings.empty()) throw std::runtime_error(reg.rejectedPackWarnings.front());
    const auto total=reg.entries.size();
    check(total>=3 && initialResidents==std::min(total,limit),"Incomplete staged gallery");
    std::size_t rules=0,recordCount=0;
    std::vector<std::string> labels{"Unrelated clothing mesh","Scalp supporter","FACE","unknown hair",""};
    for (const auto& pack:reg.entries) {
        labels.push_back(pack.faceGeometryNodeName);
        for (const auto& name:pack.coreGeometryNodes) labels.push_back(name);
        for (const auto& group:{&pack.hairs,&pack.eyebrows,&pack.eyelashes,&pack.beards}) {
            for(const auto& part:*group) {
                for (auto item:part.geometryNodes) {
                    for(auto& c:item) c=static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                    labels.push_back(std::move(item));
                }
                labels.insert(labels.end(),part.staticFallbackGeometryNodes.begin(),part.staticFallbackGeometryNodes.end());
                labels.push_back(part.scalpNode);
            }
        }
        labels.push_back("Armor detail "+std::to_string(labels.size()));
    }
    std::uint64_t queryHash[2]{};
    double queryUs[2]{};
    for (unsigned mode=0;mode<2;++mode) {
        reg.sceneIndexesBuilt=mode==1;
        start=Clock::now();
        for (unsigned iter=0;iter<20;++iter) for (const auto& label:labels) {
            const auto* groom=reg.FindModularGroomByGeometryNode(label);
            const auto match=(groom ? groom->localFormID : 0u)+(reg.IsRegisteredCoreGeometryName(label) ? 1u<<30 : 0u);
            queryHash[mode]=(queryHash[mode]^match)*1099511628211ull;
        }
        queryUs[mode]=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
    }
    check(queryHash[0]==queryHash[1],"Scene node classification changed");
    for (const auto& p:reg.entries) {
        check(reg.FindEntry(p.packId) && reg.FindLoadedExact(p.packId) && !p.faceNifSha256.empty(),"Gallery capability missing");
        rules+=reg.FindLoadedExact(p.packId)->hasValidatedNeckPsd;
        recordCount+=p.resourceParts.size();
    }
    check(io.bytesRead==initialBytes && initialResidents==reg.residentGeometryIds.size(),"Gallery browsing loaded geometry");
    auto use=[&](const std::string& id) -> auto& {
        check(reg.EnsureGeometryLoaded(id,read,err),err);
        auto& lp=reg.loadedPacks.at(id);
        check(lp.geometryLease && lp.geomLoaded && lp.geomPack.loaded && lp.geomPack.parts.size()>=2,"Unusable activated geometry");
        return lp;
    };
    auto trim=[&] {while(!reg.ReleaseOneUnusedGeometry().empty()) {}};
    const auto& receiver=reg.entries.back().packId;
    const auto& donor=reg.entries[total-2].packId;
    start=Clock::now();
    auto& p=use(receiver);
    const auto firstUseMs=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    const auto firstUseBytes=io.bytesRead-initialBytes;
    auto receiverLease=p.geometryLease;
    auto donorLease=use(donor).geometryLease;
    auto retainedWorker=receiverLease;
    const auto beforeHot=io.bytesRead;
    start=Clock::now();
    for(unsigned i=0;i<5000;++i) {use(receiver);use(donor);}
    const auto hotUs=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
    check(io.bytesRead==beforeHot,"Already mounted selection reread geometry");
    const auto ref=scaleGeometryFingerprint(p);
    const bool bounded=limit!=std::numeric_limits<std::size_t>::max();
    unsigned maxAfterSweep=0,mounts=0,evictions=0;
    const auto beforeTravel=io.bytesRead;
    std::uint64_t highPrivate=basePrivate;
    std::string aggregate;
    for (const auto& entry:reg.entries) {
        auto& now=use(entry.packId);
        auto npcLease=now.geometryLease;
        aggregate+=scaleGeometryFingerprint(now);
        ++mounts;
        if (bounded) {
            for (std::string victim;(victim=reg.ReleaseOneUnusedGeometry())!="";++evictions)
                check(victim!=receiver && victim!=donor && victim!=entry.packId,"An active role was evicted");
        }
        maxAfterSweep=std::max(maxAfterSweep,static_cast<unsigned>(reg.residentGeometryIds.size()));
        highPrivate=std::max(highPrivate,scaleProcessPrivate());
        check(!bounded || maxAfterSweep<=3+3,"Exceeded three unused plus three distinct active packs");
    }
    const auto travelBytes=io.bytesRead-beforeTravel;
    const auto sequence=metahead::DigestAssetBytes(reinterpret_cast<const std::uint8_t*>(aggregate.data()),aggregate.size());
    if (bounded) trim();
    receiverLease.reset(); donorLease.reset();
    if (bounded) trim();
    check(p.geomLoaded && scaleGeometryFingerprint(p)==ref,"Face worker saw an evicted basis after the actor left");
    retainedWorker.reset();
    if (bounded) trim();
    const auto finalPrivate=scaleProcessPrivate(),finalResidents=reg.residentGeometryIds.size();
    check(!bounded || finalResidents<=3,"Cleared scene kept unused travel packs");
    bool mutation=false;
    if (bounded && total>3) {
        const auto cold=std::find_if(reg.entries.begin(),reg.entries.end(),[&](const auto& e){return !reg.loadedPacks.at(e.packId).geomLoaded;});
        check(cold!=reg.entries.end(),"Expected an evicted head");
        for (const auto& suffix:std::array<std::string,2>{"SculptBasis.bin",cold->faceGeometryNodeName+".nif"}) {
            damage=suffix;
            check(!reg.EnsureGeometryLoaded(cold->packId,read,err) && !reg.loadedPacks.at(cold->packId).geomLoaded && !err.empty(),"Changed bytes published after eviction");
        }
        damage.clear();
        missing=cold->faceGeometryNodeName+".tri";
        check(!reg.EnsureGeometryLoaded(cold->packId,read,err) && reg.loadedPacks.at(cold->packId).geomPack.parts.empty(),
              "A missing required morph retained a failed partial load");
        missing.clear();
        use(cold->packId);
        trim();
        mutation=true;
    }
    double asyncFilePeakUs=0,asyncFileP95Us=0,asyncWall=0;
    std::size_t asyncFileSlices=0;
    if (bounded && total>3) {
        auto cold=std::find_if(reg.entries.begin(),reg.entries.end(),[&](const auto& e){return !reg.loadedPacks.at(e.packId).geomLoaded;});
        const auto id=cold->packId;
        metahead_fw::StudioGeometryPreparation prepare;
        using Step=metahead_fw::StudioGeometryPreparation::Result;
        std::string error;
        for(unsigned i=0;i<6;++i) check(prepare.Advance(id,reg,read,error)==Step::pending,"Worker submission failed");
        prepare.Cancel();
        for(unsigned tick=0;prepare.HasWork();++tick) {
            check(tick<5000,"Cancelled worker failed to drain");
            prepare.Advance({},reg,read,error);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(!reg.loadedPacks.at(id).geomLoaded,"Cancelled worker published an old selection");
        check(prepare.Advance(id,reg,read,error)==Step::pending && !reg.loadedPacks.at(id).geomLoaded,"Partial work published");
        check(prepare.Advance({},reg,read,error)==Step::ready && !prepare.HasWork(),"Cancelled file preparation kept resources");
        auto begun=Clock::now();
        std::vector<double> slices;
        for (unsigned tick=0;;++tick) {
            const auto b=Clock::now();
            const auto files=io.fullFiles;
            auto next=prepare.Advance(id,reg,read,error);
            const auto elapsed=std::chrono::duration<double,std::micro>(Clock::now()-b).count();
            check(io.fullFiles-files<=1,"More than one physical file read in one game-thread slice");
            if (io.fullFiles!=files) {slices.push_back(elapsed);++asyncFileSlices;}
            if (next==Step::ready) break;
            check(next==Step::pending && tick<5000,"Preparation failed or did not finish: "+error);
            if (tick>=5) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::sort(slices.begin(),slices.end());
        asyncFilePeakUs=slices.back();
        asyncFileP95Us=slices[static_cast<std::size_t>(std::ceil(.95*slices.size()))-1];
        asyncWall=std::chrono::duration<double,std::milli>(Clock::now()-begun).count();
        check(asyncFileSlices==6 && !prepare.HasWork(),"Wrong staged read count");
        const auto result=scaleGeometryFingerprint(reg.loadedPacks.at(id));
        // A synchronous public-SDK activation of the same bytes must produce identical output.
        for(const auto& e:reg.entries) if(e.packId!=id) {use(e.packId);trim();}
        check(!reg.loadedPacks.at(id).geomLoaded && result==scaleGeometryFingerprint(use(id)),"Worker and synchronous sculpt/neck results differ");
        trim();
    }
    std::cout<<"{\"packs\":"<<total<<",\"resident_at_admission\":"<<initialResidents
      <<",\"declared_headpart_resource_records\":"<<recordCount<<",\"admission_bytes\":"<<initialBytes<<",\"admission_ms\":"<<startMs<<",\"private_before\":"<<before
      <<",\"private_after_admission\":"<<basePrivate<<",\"highest_sampled_private\":"<<highPrivate
      <<",\"first_use_ms\":"<<firstUseMs<<",\"first_use_bytes\":"<<firstUseBytes
      <<",\"hot_10000_calls_us\":"<<hotUs<<",\"hot_reread_bytes\":0,\"travel_bytes\":"<<travelBytes
      <<",\"max_resident_after_sweep\":"<<maxAfterSweep<<",\"scene_clear_resident\":"<<finalResidents
      <<",\"private_after_scene_clear\":"<<finalPrivate<<",\"evicted_during_travel\":"<<evictions
      <<",\"lookup_labels_per_pass\":"<<labels.size()<<",\"lookup_passes\":20,\"old_lookup_total_us\":"<<queryUs[0]
      <<",\"new_lookup_total_us\":"<<queryUs[1]<<",\"async_file_slices\":"<<asyncFileSlices
      <<",\"async_game_file_slice_p95_us\":"<<asyncFileP95Us<<",\"async_game_file_slice_max_us\":"<<asyncFilePeakUs
      <<",\"async_end_to_end_ms\":"<<asyncWall<<",\"neck_capabilities\":"<<rules<<",\"activated\":"<<mounts<<",\"digest\":\""<<sequence
      <<"\",\"basis_and_face_replacement_rejected_then_recovered\":"<<(mutation?"true":"false")<<"}\n";
    return 0;
}
