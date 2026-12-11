// Exercise the same bind-space measurement, actor record, slider composition,
// body weld and part evaluator used by the plugin. Python owns the independent
// anatomical landmarks and compares the exported face vertices.
#pragma once

inline int checkActorNecks(const fs::path& basis, const fs::path& fixtures) {
    using namespace metahead_fw;
    using namespace agy_m3;
    using Ring = std::array<Vec3,26>;
    using Records = std::unordered_map<std::uint32_t,ActorCustomizationState>;
    struct Actor {
        Ring collar{};
        CachedCollarTopology topology;
        std::vector<Vec3> original;
        fs::path directory;
    };
    std::string error;
    CanonicalGeometryPack pack;
    const auto neck=readFile(basis/"NeckBasis_G.bin"), sculpt=readFile(basis/"SculptBasis.bin");
    check(pack.LoadFromMemory(neck.data(),neck.size(),sculpt.data(),sculpt.size(),error),error);
    const auto faceBytes=readFile(fixtures/"short"/"face.u16");
    check(faceBytes.size()%6==0 && !faceBytes.empty(),"missing fixture's face topology");
    std::vector<std::uint16_t> faceTriangles(faceBytes.size()/2);
    std::memcpy(faceTriangles.data(),faceBytes.data(),faceBytes.size());
    const auto& rest=pack.parts.front().restPos;
    const auto nv=static_cast<std::uint32_t>(rest.size()), nf=static_cast<std::uint32_t>(faceTriangles.size()/3);
    std::vector<std::uint8_t> tri(64+nv*12+nf*12);
    std::memcpy(tri.data(),"FRTRI003",8);
    std::memcpy(tri.data()+8,&nv,4);
    std::memcpy(tri.data()+12,&nf,4);
    std::memcpy(tri.data()+64,rest.data(),nv*12);
    for (std::size_t k=0;k<faceTriangles.size();++k) {
        const std::uint32_t v=faceTriangles[k];
        std::memcpy(tri.data()+64+nv*12+4*k,&v,4);
    }
    auto neckFaces=NeckSectionTriangles(tri,pack);
    check(!neckFaces.empty() && neckFaces.size()<faceTriangles.size(),"package neck triangle subset");
    const auto neckVertex=neckFaces.front();
    const float wrong=rest[neckVertex].x+.04f;
    std::memcpy(tri.data()+64+12*neckVertex,&wrong,4);
    check(NeckSectionTriangles(tri,pack).empty(),"mismatched TRI supplied a fitted width");
    HeadAnatomyMetrics reference;
    check(DerivePackHeadMetrics(pack,reference,neckFaces) && reference.neckLength>0 &&
          reference.fittedNeckSection, "missing measured studio head");
    HeadAnatomyMetrics legacyPack;
    check(DerivePackHeadMetrics(pack,legacyPack) && !legacyPack.fittedNeckSection,
          "a pack without triangle topology should preserve its original linear fit");
    const auto roundtrip=[](const Records& records) {
        const auto bytes=SerializeActorMapToCosaveBlob(records);
        Records out;
        check(DeserializeActorMapFromCosaveBlob(bytes.data(),bytes.size(),out,
              [](auto id,auto& mapped){mapped=id;return true;}),"two-actor cosave load");
        return out;
    };
    Records records;
    std::array<Actor,2> actors;
    for (unsigned i=0;i<actors.size();++i) {
        auto& a=actors[i]; a.directory=fixtures/(i?"long":"short");
        const auto bytes=readFile(a.directory/"original.f32");
        check(bytes.size()==pack.parts[0].restPos.size()*sizeof(Vec3),"original fixture vertex count");
        a.original.resize(bytes.size()/sizeof(Vec3));
        std::memcpy(a.original.data(),bytes.data(),bytes.size());
        const auto ringBytes=readFile(a.directory/"collar.f32");
        check(ringBytes.size()==sizeof(a.collar),"body ring fixture size");
        std::memcpy(a.collar.data(),ringBytes.data(),ringBytes.size());
        const auto indexBytes=readFile(a.directory/"face.u16");
        std::vector<std::uint16_t> indices(indexBytes.size()/2);
        check(indices.size()>100 && indexBytes.size()==indices.size()*2,"original triangles");
        std::memcpy(indices.data(),indexBytes.data(),indexBytes.size());
        check(ExtractOriginalHeadCollar(a.original,indices,a.topology) && a.topology.cycleVertices.size()==26,"original collar boundary extraction");
        auto& st=records[100+i]; st.packId="neck-fixture"; st.metaHeadEnabled=true;
        check(st.autoProportionEnabled,"fresh character must default to original proportions");
        st.hasCapturedOrigHeadMetrics=ComputeBindSpaceHeadMetrics(a.original.data(),a.original.size(),&a.topology,st.origHeadMetrics,nullptr,nullptr,indices);
        check(st.hasCapturedOrigHeadMetrics && st.origHeadMetrics.neckLength>0,"original actor landmarks");
        check(st.origHeadMetrics.widthFromTriangles,"true body-neck section unavailable on the complete test mesh");
        HeadAnatomyMetrics legacyWidth;
        check(ComputeBindSpaceHeadMetrics(a.original.data(),a.original.size(),&a.topology,legacyWidth) &&
              !legacyWidth.widthFromTriangles && legacyWidth.midNeckWidth>0,"legacy width sampler unavailable");
        check(!CanAdoptOriginalAnatomy(&legacyWidth,legacyWidth,true) &&
              !CanAdoptOriginalAnatomy(&legacyWidth,HeadAnatomyMetrics{},true) &&
              CanAdoptOriginalAnatomy(&legacyWidth,st.origHeadMetrics,true) &&
              !CanAdoptOriginalAnatomy(&st.origHeadMetrics,legacyWidth,false),
              "restoring a legacy width requires an original surface; a fallback cannot downgrade it");
        for (const std::vector<std::uint16_t>& incomplete : {std::vector<std::uint16_t>{0,0,0},
                std::vector<std::uint16_t>{0,1},std::vector<std::uint16_t>{0,1,65535}}) {
            HeadAnatomyMetrics fallback;
            check(ComputeBindSpaceHeadMetrics(a.original.data(),a.original.size(),&a.topology,fallback,nullptr,nullptr,incomplete) &&
                  !fallback.widthFromTriangles && fallback.midNeckWidth==legacyWidth.midNeckWidth,
                  "incomplete or invalid original triangle data changed the legacy fallback");
        }
    }
    const auto prev=roundtrip(records);
    auto adjusted=records;
    adjusted[100].sculptWeights[0]=.20f;
    adjusted[100].sculptWeights[1]=.45f;
    adjusted[100].sculptWeights[2]=.30f;
    const auto adjustedLoaded=roundtrip(adjusted);
    auto singleRestore=adjusted;singleRestore[100].metaHeadEnabled=false;
    const auto restored=roundtrip(singleRestore);
    check(!restored.at(100).metaHeadEnabled && restored.at(101).metaHeadEnabled,"one actor restore isolation");
    for (unsigned i=0;i<actors.size();++i) {
        auto& a=actors[i];const unsigned id=100+i;
        std::ofstream detail(a.directory/"weights.csv");
        detail<<"case,head,length,girth,original_neck,reference_neck\n"<<std::setprecision(9);
        const auto eval=[&](const char* label,const ActorCustomizationState& st,const Ring& collar,bool clothes) {
            float h=0,l=0,g=0;
            if (st.autoProportionEnabled)
                ComputeAnthropometricAutoProportionBiases(pack.collarHeadRest,&collar,.5f,0,0,false,h,l,g,
                                                          &reference,st.hasCapturedOrigHeadMetrics?&st.origHeadMetrics:nullptr,
                                                          &pack,&pack.bodyInwardRest);
            auto weights=st.sculptWeights;
            ApplyAutoProportionBiases(weights,h,l,g);
            std::vector<std::vector<Vec3>> parts;
            EvaluateMultiPartGeometry(pack,&collar,&pack.bodyInwardRest,weights,parts);
            if(clothes) ApplyClothedSubCollarClearanceTuck(parts[0],collar,st.collarAntiClipTuck,pack.renderVertexClass);
            if(std::string_view(label)=="fitted") {
                const auto& rest=pack.parts[0].restPos;
                const auto& target=parts[0];
                const auto probes=ChooseProportionRefreshProbes(rest,target,pack.renderVertexClass);
                const auto needs=[&](const auto& neutral) {
                    return ProportionRefreshRequired(probes,target.size(),target,[&](std::size_t v){return neutral[v];});
                };
                check(probes[0]<target.size() && probes[1]<target.size() && !needs(target),"stable applied head refresh probes");
                auto rebuilt=target;
                for(std::size_t v=0;v<rebuilt.size();++v)
                    if(pack.renderVertexClass[v]<1000) rebuilt[v]=rest[v];
                check(needs(rebuilt),"missed outfit redraw with untouched collar seam");
                const Vec3 expression{.125f,-.22f,.07f};
                const auto test=probes[0];
                const auto retarget=RetargetNeutralVertex(rest[test]+expression,rest[test],target[test]);
                check(Length(retarget-(target[test]+expression))<1.e-5f &&
                      Length(RetargetNeutralVertex(retarget,target[test],target[test])-retarget)<1.e-5f,
                      "lost or accumulated expression after a neutral geometry repair");
            }
            std::ofstream out(a.directory/(std::string(label)+".f32"),std::ios::binary);
            out.write(reinterpret_cast<const char*>(parts[0].data()),parts[0].size()*sizeof(Vec3));
            check(bool(out),"face capture failed");
            detail<<label<<','<<weights[0]<<','<<weights[1]<<','<<weights[2]<<','<<st.origHeadMetrics.neckLength<<','<<reference.neckLength<<'\n';
        };
        const auto& base=records.at(id);
        auto disabled=base;
        disabled.autoProportionEnabled=false;
        eval("disabled",disabled,a.collar,false);
        eval("fitted",base,a.collar,false);
        eval("reloaded",prev.at(id),a.collar,false);
        eval("manual",adjusted.at(id),a.collar,false);
        eval("manual-load",adjustedLoaded.at(id),a.collar,false);
        eval("reset",records.at(id),a.collar,false);
        if(i) eval("other-restored",restored.at(id),a.collar,false);
        eval("swapped",records.at(201-id),a.collar,false);
        eval("clothed",base,a.collar,true);
        auto transient=a.collar;
        for(auto& p:transient){p.z+=1.25f;p.x*=1.09f;}
        LiveCollarHistory hist;hist.lastMesh="body";
        const auto stable=LiveCollarHistory::Measure(a.collar),changed=LiveCollarHistory::Measure(transient);
        const auto pick=hist.Choose(true,true,"body",320,changed,stable);
        check(pick==CollarSource::CachedLive,"single-frame collar spike not rejected");
        eval("transient",base,pick==CollarSource::CachedLive?a.collar:transient,false);
        auto eq=a.collar;
        for(auto& p:eq){p.x*=1.035f;p.y*=1.035f;}
        const auto newShape=LiveCollarHistory::Measure(eq);
        check(hist.Choose(true,true,"outfit",640,newShape,stable)==CollarSource::CachedLive &&
              hist.Choose(true,true,"outfit",1010,newShape,stable)==CollarSource::Live,"new persistent outfit not admitted");
        eval("outfit",base,eq,true);
        // Remove actual newly written keys before decoding a legacy save, just as
        // an old file would have reached the plugin. Absent length stays manual.
        auto json=SerializeActorStateToJson(base,"",true);
        rapidjson::Document legacy;legacy.Parse(json.c_str());
        auto& metrics=legacy["orig_head_metrics"];
        check(metrics.RemoveMember("width_from_triangles") && prev.at(100+i).origHeadMetrics.widthFromTriangles &&
              prev.at(100+i).origHeadMetrics.midNeckWidth==base.origHeadMetrics.midNeckWidth,
              "measured section provenance lost during co-save roundtrip");
        rapidjson::StringBuffer priorBytes;rapidjson::Writer<rapidjson::StringBuffer> priorWriter(priorBytes);legacy.Accept(priorWriter);
        ActorCustomizationState previousFormat;
        check(DeserializeActorStateFromJson(priorBytes.GetString(),previousFormat,error,true) &&
              !previousFormat.origHeadMetrics.widthFromTriangles &&
              previousFormat.origHeadMetrics.midNeckWidth==base.origHeadMetrics.midNeckWidth,
              "previous co-save with an estimated neck width was changed on load");
        check(metrics.RemoveMember("neck_length") && metrics.RemoveMember("neck_measurement_version"),"schema did not persist original length");
        rapidjson::StringBuffer raw;rapidjson::Writer<rapidjson::StringBuffer> writer(raw);legacy.Accept(writer);
        ActorCustomizationState old;
        check(DeserializeActorStateFromJson(raw.GetString(),old,error,true) && old.origHeadMetrics.neckLength==0 && old.origHeadMetrics.valid,
              "legacy length estimated or loss of width/girth");
        eval("legacy",old,a.collar,false);
        old.sculptWeights[1]=.40f;
        eval("legacy-manual",old,a.collar,false);
        auto bad=base;bad.origHeadMetrics.neckLength=std::numeric_limits<float>::quiet_NaN();
        eval("invalid",bad,a.collar,false);
        bad.origHeadMetrics.neckLength=std::numeric_limits<float>::infinity();
        eval("infinite",bad,a.collar,false);
        ActorCustomizationState unknown;
        eval("no-original",unknown,a.collar,false);
        auto extreme=base;
        std::fill_n(extreme.sculptWeights.begin(),3,i?2.45f:-2.45f);
        eval("limit",extreme,a.collar,false);
        check(bool(detail),"neck test trace failed");
    }
    return 0;
}
