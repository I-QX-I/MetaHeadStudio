#pragma once
#include "../src/metahead-framework/headwear_fit.h"
#include "../src/metahead-framework/skin_surface.h"
#include <iomanip>

int checkHeadwear(const fs::path& packDir,const fs::path& fixture,const fs::path& capture={}) {
    // 3.5.13 regression: solid headgear biped slots (kHead=0/30, kHair=1/31, kLongHair=11/41)
    // must be excluded from MH_AccSocket redirection so AlignVisor is never undone, while face
    // accessories (kCirclet=12/42, kEars=13/43, glasses slot 55) remain eligible.
    check(metahead_fw::IsHeadwearBipedSlotExcludedFromAccessorySocket(0u) &&
          metahead_fw::IsHeadwearBipedSlotExcludedFromAccessorySocket(1u) &&
          metahead_fw::IsHeadwearBipedSlotExcludedFromAccessorySocket(11u) &&
          !metahead_fw::IsHeadwearBipedSlotExcludedFromAccessorySocket(12u) &&
          !metahead_fw::IsHeadwearBipedSlotExcludedFromAccessorySocket(13u) &&
          !metahead_fw::IsHeadwearBipedSlotExcludedFromAccessorySocket(25u),
          "headwear MH_AccSocket exclusion policy regressed");
    // 3.5.13 regression: skip AlphaBlend overlays (0x10ED shades) while retaining solid
    // AlphaTest-only helmets (0x12EC Dragonbone) and opaque helmets (0x0000).
    check(metahead_fw::IsHeadwearAlphaBlended(0x10EDu) &&
          !metahead_fw::IsHeadwearAlphaBlended(0x12ECu) &&
          !metahead_fw::IsHeadwearAlphaBlended(0x0000u),
          "headwear alpha blend/test filter regressed");
    // 3.5.13 regression: closed-armor BSModelDB naked body template must retain kCharacterLighting (bit 40).
    {
        auto tmpl = metahead::ReceiverLightingState::read(0x0200800182400703ull, true, 1.0f);
        check((tmpl.mask & (1u << 4u)) == 0u, "unexpected bit 40 on unequipped template fixture");
        tmpl.assumeEquippedCharacterLighting();
        check((tmpl.mask & (1u << 4u)) != 0u, "assumeEquippedCharacterLighting failed to preserve bit 40");
    }
    struct Group { unsigned slot; bool editorVisible; };
    const Group legacyGroups[]={{230,true},{130,true},{143,false},{43,false},{42,false}};
    for (const bool faceVisible:{false,true}) {
        Group copy[std::size(legacyGroups)];
        std::copy(std::begin(legacyGroups),std::end(legacyGroups),copy);
        copy[1].editorVisible=faceVisible;
        check(metahead_fw::BindLegacyEarPartitionsToFace(copy,copy,5)==0,"refuse shared skin group table");
        check(metahead_fw::BindLegacyEarPartitionsToFace(copy,legacyGroups,5)==2,"legacy face-clone ear visibility");
        check(copy[2].slot==130 && copy[3].slot==130 && copy[2].editorVisible==faceVisible &&
            copy[3].editorVisible==faceVisible && copy[4].slot==42 && !copy[4].editorVisible &&
            legacyGroups[2].slot==143 && !legacyGroups[2].editorVisible,"full mask, unrelated slot or source modified");
        check(metahead_fw::BindLegacyEarPartitionsToFace(copy,legacyGroups,5)==0,"repeated ear binding");
    }
    std::string err;
    agy_m3::CanonicalGeometryPack pack;
    auto neck=readFile(packDir/"NeckBasis_G.bin"), sculpt=readFile(packDir/"SculptBasis.bin");
    check(pack.LoadFromMemory(neck.data(),neck.size(),sculpt.data(),sculpt.size(),err),err);
    std::ifstream in(fixture,std::ios::binary);
    const auto read=[&]<class T>(T& v) { in.read(reinterpret_cast<char*>(&v),sizeof(v)); check(bool(in),"headwear fixture truncated"); };
    unsigned n=0; read(n);
    const bool hasMaterials=n>>31; n&=0x7fffffffu;
    check(n>=3 && n<100000,"headwear fixture triangles");
    metahead_fw::HeadwearShell shell;
    shell.Prepare(pack);
    std::vector<agy_m3::Vec3> wornMesh;
    for(unsigned i=0;i<n;++i) {
        agy_m3::Vec3 a{},b{},c{};read(a);read(b);read(c);
        a=pack.restBones[2].TransformPoint(a); b=pack.restBones[2].TransformPoint(b); c=pack.restBones[2].TransformPoint(c);
        std::uint8_t opaque=1; if (hasMaterials) read(opaque);
        shell.Add(a,b,c,opaque!=0);
        if (opaque && !capture.empty()) wornMesh.insert(wornMesh.end(),{a,b,c});
    }
    std::uint32_t vertices=0;read(vertices);
    check(vertices>100 && vertices<65536,"original face fixture vertices");
    std::vector<agy_m3::Vec3> original(vertices);
    for (auto& p:original) { read(p); p=pack.restBones[2].TransformPoint(p); }
    std::uint32_t faceTriangles=0;read(faceTriangles);
    check(faceTriangles>50 && faceTriangles<200000,"original triangle count");
    std::vector<std::uint16_t> indices(3*faceTriangles);
    in.read(reinterpret_cast<char*>(indices.data()),indices.size()*sizeof(indices[0]));
    check(bool(in),"original topology truncated");
    agy_m3::CachedCollarTopology seam;
    check(metahead_fw::ExtractOriginalHeadCollar(original,indices,seam) && seam.cycleVertices.size()==26,"retail neck collar must have 26 welded boundary stations");
    metahead_fw::HeadAnatomyMetrics orig{},ref{};
    check(metahead_fw::ComputeBindSpaceHeadMetrics(original.data(),original.size(),seam.valid ? &seam : nullptr,orig,nullptr,nullptr,indices),"retail original head measurements");
    check(metahead_fw::DerivePackHeadMetrics(pack,ref),"package head measurements");
    check(orig.measuredCollar && ref.measuredCollar,"head collars measured from the actual boundaries");
    metahead_fw::ActorCustomizationState state{},loaded{},legacy{};
    state.hasCapturedOrigHeadMetrics=true; state.origHeadMetrics=orig;
    auto saved=metahead_fw::SerializeActorStateToJson(state,"",true);
    check(metahead_fw::DeserializeActorStateFromJson(saved,loaded,err,true) && loaded.origHeadMetrics.measuredCollar,
        "cosave lost measured neck boundary");
    rapidjson::Document old;
    old.Parse(saved.c_str());
    check(!old.HasParseError() && old.HasMember("orig_head_metrics") &&
        old["orig_head_metrics"].RemoveMember("measured_collar"),"missing cosave neck marker");
    rapidjson::StringBuffer legacyJson;
    rapidjson::Writer<rapidjson::StringBuffer> compact(legacyJson);
    old.Accept(compact);
    check(metahead_fw::DeserializeActorStateFromJson(legacyJson.GetString(),legacy,err,true) && legacy.hasCapturedOrigHeadMetrics &&
        !legacy.origHeadMetrics.measuredCollar,"old estimated measurement treated as exact or dropped");
    float h=0,l=0,g=0;
    metahead_fw::ComputeAnthropometricAutoProportionBiases(pack.collarHeadRest,&pack.collarHeadRest,0.5f,0,0,false,h,l,g,&ref,&orig);
    // Headwear uses the same crown-to-chin reference as the bare head. Width
    // can refine stature by one percent within the supported slider travel.
    const float heightRatio=orig.headHeight/ref.headHeight;
    const auto reachable=[](float scale) { return std::clamp(scale,1.f-.08f*2.45f,1.f+.08f*2.45f); };
    const float target=std::clamp(orig.headWidth/ref.headWidth,reachable(.99f*heightRatio),reachable(1.01f*heightRatio));
    check(std::abs(1.f+.08f*h-target)<1e-5f,"headwear preserves the original stature and bounded width adjustment");
    check(orig.neckLength>0 && ref.neckLength>0 && std::isfinite(l) && std::abs(l)<=2.45f,"original neck landmark and supported channel range");
    auto shiftedRing=pack.collarHeadRest;
    for(auto& p:shiftedRing) {p.z+=1.4f;p.x*=1.07f;}
    float hh=0,ll=0,gg=0;
    metahead_fw::ComputeAnthropometricAutoProportionBiases(pack.collarHeadRest,&shiftedRing,0.1f,0,0,false,hh,ll,gg,&ref,&orig);
    check(hh==h && ll==l && gg==g,"animation and clothes preserve original proportions");
    float firstHead=0,firstLength=0,firstGirth=0;
    metahead_fw::ComputeAnthropometricAutoProportionBiases(pack.collarHeadRest,&pack.collarHeadRest,.45f,0,0,false,
                                                          firstHead,firstLength,firstGirth,&ref,nullptr);
    metahead_fw::ComputeAnthropometricAutoProportionBiases(pack.collarHeadRest,&shiftedRing,.45f,1,1,false,
                                                          hh,ll,gg,&ref,nullptr);
    check(firstLength==0 && ll==0 && firstHead==hh && firstGirth==gg,
          "unmeasured original proportions changed with the equipped collar or pose");
    // Replay a temporary unavailable renderer buffer, a competing body shape during
    // animation, a real persistent replacement, and a different actor/outfit.
    metahead_fw::LiveCollarHistory player,npc;
    player.lastMesh="body A"; npc.lastMesh="body B";
    using Source=metahead_fw::CollarSource;
    unsigned stableFrames=0;
    for (unsigned f=0; f<7200; ++f) {
        const bool available = f%12!=0;
        const bool substitute = (f%120==51 || f%120==52);
        const auto chosen = player.Choose(available,true,substitute ? "runner-up" : "body A",f*16);
        check(chosen==(available && !substitute ? Source::Live : Source::CachedLive),"transient collar source jump");
        check(npc.Choose(false,true,"none",f*16)==Source::CachedLive,"other actor collar changed");
        ++stableFrames;
    }
    check(player.Choose(true,true,"body C",120000)==Source::CachedLive &&
          player.Choose(true,true,"body C",120351)==Source::Live, "permanent new geometry never accepted");
    check(player.Choose(false,false,"",120352)==Source::Fallback,"reused previous outfit collar");
    const auto stable=metahead_fw::LiveCollarHistory::Measure(pack.collarHeadRest);
    const auto jumped=metahead_fw::LiveCollarHistory::Measure(shiftedRing);
    check(player.Choose(true,true,"body A",120500,jumped,stable)==Source::CachedLive &&
          player.Choose(true,true,"body A",120517,stable,stable)==Source::Live,
          "one-frame bind-space jump from an identically named mesh");
    check(player.Choose(true,true,"body A",120600,jumped,stable)==Source::CachedLive &&
          player.Choose(true,true,"body A",120951,jumped,stable)==Source::Live,
          "stable new collar under the same name must be admitted");
    std::uint32_t elf=0; read(elf);
    std::array<float,24> weights{};
    metahead_fw::ApplyAutoProportionBiases(weights,h,l,g); weights[23]=elf ? 2.0f : 0.0f;
    std::vector<std::vector<agy_m3::Vec3>> bare;
    agy_m3::EvaluateMultiPartGeometry(pack,nullptr,nullptr,weights,bare);
    agy_m3::CachedCollarTopology packRing;
    std::array<bool,26> seen{};
    for(std::size_t i=0;i<pack.renderVertexClass.size();++i) {
        const int k=pack.renderVertexClass[i]-1000;
        if(k>=0 && k<26 && !seen[k]) {seen[k]=true;packRing.cycleVertices.push_back(static_cast<std::uint16_t>(i));}
    }
    packRing.valid=packRing.cycleVertices.size()==26;
    metahead_fw::HeadAnatomyMetrics result;
    check(metahead_fw::ComputeBindSpaceHeadMetrics(bare[0].data(),bare[0].size(),&packRing,result) && result.neckLength>0, "measure rendered radial neck fit for retail actor");
    check(std::abs(result.neckLength-orig.neckLength)<.23f,"retail original neck missed by evaluated head");
    if (in.peek()!=std::char_traits<char>::eof()) {
        for (unsigned k=0;k<3;++k) {read(weights[k]);check(std::abs(weights[k])<=2.45f,"recorded bias range");}
        agy_m3::EvaluateMultiPartGeometry(pack,nullptr,nullptr,weights,bare);
    }
    const auto visorBefore=shell.VisorLift(bare[1]);
    auto wornWeights=weights;
    auto aligned=bare;
    const float visorWeight=shell.AlignVisor(pack,nullptr,nullptr,wornWeights,aligned);
    const auto visorAfter=shell.VisorLift(aligned[1]);
    if (visorWeight) check(std::abs(visorAfter)<std::abs(visorBefore),"visor aperture alignment");

    // The only allowed outfit effect is the pack's shared length channel.
    auto expectedWeights=weights;
    expectedWeights[1]+=visorWeight;
    check(expectedWeights==wornWeights,"equipment changed a sculpt slider");
    std::vector<std::vector<agy_m3::Vec3>> expected;
    agy_m3::EvaluateMultiPartGeometry(pack,nullptr,nullptr,expectedWeights,expected);
    auto same=[](const auto& a,const auto& b){return a.size()==b.size() && !std::memcmp(a.data(),b.data(),a.size()*sizeof(agy_m3::Vec3));};
    for (std::size_t p=0;p<aligned.size();++p) check(same(expected[p],aligned[p]),"headwear altered authored geometry");
    std::vector<std::uint16_t> ears;
    for (unsigned ch : {22u,23u})
        for (const auto& e : pack.blocks.at(ch).at(0).entries)
            if (e.qx || e.qy || e.qz) ears.push_back(e.v);
    std::sort(ears.begin(),ears.end());
    ears.erase(std::unique(ears.begin(),ears.end()),ears.end());
    check(!ears.empty(),"shipped head must exercise ear sculpts");
    const auto& before=bare[0];
    const auto& suited=aligned[0];
    float maxLateralShift=0;
    const float eyeLift=aligned[1].front().z-bare[1].front().z;
    float maxEarDeltaFromEyes=0;
    for (auto i:ears) {
        const auto delta=suited.at(i)-before.at(i);
        maxLateralShift=std::max(maxLateralShift,std::hypot(delta.x,delta.y));
        maxEarDeltaFromEyes=std::max(maxEarDeltaFromEyes,std::abs(delta.z-eyeLift));
    }
    check(maxLateralShift<.001f,"hat pulled an ear inward or folded it back");
    std::vector<std::vector<agy_m3::Vec3>> undressed;
    agy_m3::EvaluateMultiPartGeometry(pack,nullptr,nullptr,weights,undressed);
    for(unsigned p=0;p<bare.size();++p)check(same(undressed[p],bare[p]),"unequip exact restoration for all head parts");
    if (!capture.empty()) {
        std::ofstream file(capture,std::ios::binary);
        auto writeArray=[&](const auto& values) {
            std::uint32_t count=static_cast<std::uint32_t>(values.size());
            file.write(reinterpret_cast<const char*>(&count),sizeof(count));
            file.write(reinterpret_cast<const char*>(values.data()),count*sizeof(values[0]));
        };
        writeArray(before);writeArray(suited);writeArray(ears);writeArray(wornMesh);
        check(bool(file),"headwear capture could not be written");
        file.close();
        file.open(capture.wstring()+L".sight",std::ios::binary);
        writeArray(bare[0]);writeArray(bare[1]);writeArray(aligned[1]);
        check(bool(file),"visor capture could not be written");
    }
    std::cout<<std::setprecision(6)<<"{\"visor_before\":"<<visorBefore<<",\"visor_after\":"<<visorAfter<<",\"visor_weight\":"<<visorWeight<<",\"ear_mask\":"<<ears.size()<<",\"triangles\":"<<n
             <<",\"max_ear_height_delta_from_eyes\":"<<maxEarDeltaFromEyes<<",\"max_ear_lateral_shift\":"<<maxLateralShift<<",\"original_width\":"<<orig.headWidth
             <<",\"original_collar_points\":"<<seam.cycleVertices.size()<<",\"original_height\":"<<orig.headHeight<<",\"head_scale\":"<<(1+.08f*h)<<",\"neck_weight\":"<<g<<",\"auto_neck_length\":"<<l
             <<",\"original_neck_length\":"<<orig.neckLength<<",\"package_neck_length\":"<<ref.neckLength
             <<",\"fitted_neck_length\":"<<result.neckLength<<",\"source_replay_frames\":"<<stableFrames
             <<",\"exact_restored_parts\":"<<bare.size()<<"}\n";
    return 0;
}
