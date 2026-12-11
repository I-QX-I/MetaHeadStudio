#pragma once
#include <iomanip>
#include "../src/metahead-framework/skin_surface.h"

// Fixture input is decoded from the installed SSE NIF blocks by torso_model_lighting.py.
inline int replayNakedTorsoLighting(std::istream& input) {
    struct Color {float red,green,blue; bool operator==(const Color&) const = default;};
    struct Lighting {
        float specularPower{};
        Color specularColor{};
        float specularColorScale{}, subSurfaceLightRolloff{}, rimLightPower{};
        bool operator==(const Lighting&) const = default;
    };
    check(metahead::skinRainParticipation(true,true,1,1.f,false,false)==true &&
          metahead::skinRainParticipation(false,false,0,1.f,false,false)==false &&
          metahead::skinRainParticipation(true,true,1,1.f,true,false)==false &&
          !metahead::skinRainParticipation(true,true,2,1.f,false,false).has_value() &&
          !metahead::skinRainParticipation(true,false,0,1.f,false,false).has_value(),"Optional renderer rain classification");
    struct Observed : Lighting {bool valid=true;};
    Observed first{},second{};
    first.specularColorScale=second.specularColorScale=3;second.specularPower=75;
    auto adjusted=first;adjusted.specularColorScale=.25f;
    metahead::mergeSkinLighting(second,first,adjusted);
    check(adjusted.specularColorScale==.25f && adjusted.specularPower==75,"External face finish survives independent body power change");
    metahead::mergeSkinLighting(first,second,adjusted);
    check(adjusted.specularPower==first.specularPower && adjusted.specularColorScale==.25f,"Dry transition or direct override lost");
    const Lighting head{9.f,{1.f,1.f,1.f},.5f,.25f,1.f};
    Lighting actors[]{head,head}, bodies[]{head,head};
    std::array<Lighting,3> wearers{head,head,head};
    const std::array<float,5> weights{0.f,.5f,1.f,.25f,0.f};
    for (unsigned step=0;step<weights.size();++step) {
        const auto previous=wearers;
        const auto id=step%3;
        auto reference=head;
        reference.specularColorScale+=weights[step];
        check(metahead::copyTorsoLighting(reference,wearers[id]) && metahead::sameTorsoLighting(reference,wearers[id]),"Live wet-gloss binding");
        for (unsigned i=0;i<wearers.size();++i)
            check(i==id || wearers[i]==previous[i],"Another actor's gloss changed");
    }

    std::string winners[2];
    metahead::ReceiverLightingState flags[2];
    for (int i=0;i<2;++i) {
        unsigned count=0;
        check(bool(input >> count) && count>0 && count<64,"Missing fixture shapes");
        int bestScore=-1;
        for (unsigned shape=0;shape<count;++shape) {
            std::string name,map;
            int feature,skinned,decal,reflective;
            unsigned vertices;
            std::uint64_t rawFlags;
            Lighting model;
            check(bool(input >> std::quoted(name) >> std::quoted(map) >> vertices >> feature >> skinned >> decal >> reflective >> rawFlags
                >> model.specularPower >> model.specularColor.red >> model.specularColor.green >> model.specularColor.blue
                >> model.specularColorScale >> model.subSurfaceLightRolloff >> model.rimLightPower),"Incomplete fixture shape");
            const bool eligible=metahead::canSupplyTorsoMaterial(feature==5,decal!=0,reflective!=0);
            const int score=metahead_fw::NakedModelSkinScore(name,map,vertices,skinned!=0,eligible,false,false);
            if (score<=bestScore) continue;
            check(metahead::copyTorsoLighting(model,bodies[i]),"Invalid fixture lighting");
            flags[i]=metahead::ReceiverLightingState::read(rawFlags,true,1.f);
            bestScore=score;
            winners[i]=name;
        }
        check(bestScore>=0,"No torso material in body fixture");
        check(metahead::copyTorsoLighting(bodies[i],actors[i]) && bodies[i]==actors[i],"Cold model lighting transfer failed");
    }
    check(actors[0]!=actors[1],"Fixture pair must distinguish two receiver materials");
    auto live=bodies[0];
    live.specularColorScale+=.125f;
    check(metahead::copyTorsoLighting(live,actors[0]) && actors[0]==live && actors[1]==bodies[1],
          "Changing to exposed skin affected the wrong receiver");
    Lighting cached=actors[0], covered=head;
    check(metahead::copyTorsoLighting(cached,covered) && covered==live,"Glass outfit lost previous live lighting");
    auto invalid=bodies[1];
    invalid.rimLightPower=std::numeric_limits<float>::quiet_NaN();
    auto fallback=head;
    check(!metahead::copyTorsoLighting(invalid,fallback) && fallback==head,"Malformed source partially replaced original head lighting");
    constexpr std::uint64_t modelSpace=1ull<<12, tint=1ull<<21;
    const auto original=metahead::ReceiverLightingState::read(modelSpace|tint,true,0);
    auto verify=[&](const auto& source) {
        auto dest=modelSpace|tint;
        float emissive=0;
        source.transfer(original,[&](unsigned bit,bool on){
            if (on) dest|=1ull<<bit;else dest&=~(1ull<<bit);
        },emissive);
        check(source.matches(metahead::ReceiverLightingState::read(dest,true,emissive)) &&
            (dest&(modelSpace|tint))==(modelSpace|tint),"Flag handoff changed destination normal/tint semantics");
    };
    verify(flags[0]);verify(flags[1]);
    auto changed=flags[0];
    changed.mask^=1u<<2;
    check(flags[0].cacheKey()!=changed.cacheKey() && !flags[0].matches(changed),"Flag-only source change was skipped");
    verify(changed);
    for (int i=0;i<2;++i)
        std::cout << std::quoted(winners[i]) << ' ' << bodies[i].specularPower << ' ' << bodies[i].specularColorScale << ' ' << flags[i].mask << '\n';
    return 0;
}

// Replay scene-source decisions with the same predicates and score the DLL uses.
// Geometry and SRV readiness are supplied as inputs; no Skyrim scene is created here.
inline int checkTorsoSkinSource()
{
    using metahead::SkinOverlayRegion;
    using metahead::TorsoSkinSource;
    using metahead_fw::IsGenuineTorsoSkinGeometry;
    using metahead_fw::TorsoSkinMaterialScore;

    constexpr std::string_view baseMap = R"(textures\actors\character\female\femalebody_1.dds)";
    constexpr std::string_view blank = R"(textures\actors\character\overlays\default.dds)";
    constexpr std::string_view ink = R"(textures\actors\character\overlays\ink.dds)";
    struct Surface {
        std::string_view name;
        std::string_view map;
        unsigned vertices;
    };
    constexpr Surface cbbe{"CBBE", baseMap, 4000};
    constexpr Surface so{"Body [SOvl0]", blank, 4000};
    constexpr Surface tattoo{"Body [Ovl3]", ink, 4000};
    // A cloned overlay can share the base mesh, its texture or its collar ring.
    // Check both ways into the body-candidate set, including unlabelled probes.
    for (const auto& layer : {so, tattoo, Surface{"Body [SOvl10]", baseMap, 4000},
            Surface{"Face [Ovl2]", ink, 4000}, Surface{"战纹", ink, 4000}}) {
        check(!IsGenuineTorsoSkinGeometry(layer.name, layer.map) &&
              !IsGenuineTorsoSkinGeometry(layer.name, layer.map, true) &&
              TorsoSkinMaterialScore(layer.name, layer.map, layer.vertices) < 0,
              "An overlay was eligible for torso colour or anatomical collar discovery");
    }
    check(metahead::skinOverlayRegion(so.name) == SkinOverlayRegion::body &&
          metahead::skinOverlayRegion(tattoo.name) == SkinOverlayRegion::body &&
          metahead::skinOverlayRegion("fAcE [sOvL12]") == SkinOverlayRegion::face &&
          metahead::skinOverlayRegion("Hands [Ovl1]") == SkinOverlayRegion::other &&
          metahead::skinOverlayRegion("Body [LOD0]") == SkinOverlayRegion::none,
          "RaceMenu overlay region or regular geometry classification changed");
    check(metahead::isOverlayPlaceholder(blank) && !metahead::isOverlayPlaceholder(ink),
          "The blank RaceMenu layer or a real tattoo was misclassified");

    // The two overlay clones intentionally have the same vertex count as the body.
    // Require both filter paths to select only the base, in every traversal order.
    const std::array surfaces{cbbe, so, tattoo};
    std::array<unsigned,3> order{0,1,2};
    unsigned permutations = 0;
    do {
        int best = -1;
        const Surface* material = nullptr;
        std::vector<const Surface*> collars;
        for (unsigned index : order) {
            const auto& s = surfaces[index];
            const int score = TorsoSkinMaterialScore(s.name, s.map, s.vertices);
            if (score > best) {
                best = score;
                material = &s;
            }
            if (IsGenuineTorsoSkinGeometry(s.name, s.map, true)) collars.push_back(&s);
        }
        check(material == &surfaces[0] && collars.size() == 1 && collars[0] == material,
              "Overlay won material selection or preempted the genuine collar");
        ++permutations;
    } while (std::next_permutation(order.begin(), order.end()));

    // Authored dark skin and unknown names have no brightness or default-ID gate.
    check(TorsoSkinMaterialScore("Nord Body", R"(textures\artisan\dark_skin.dds)", 932) >= 0 &&
          TorsoSkinMaterialScore("HIMBO", R"(textures\actors\character\male\malebody_1.dds)", 2400) >= 0 &&
          IsGenuineTorsoSkinGeometry("素体", R"(textures\artisan\charcoal.dds)", true) &&
          IsGenuineTorsoSkinGeometry("素体", "", true),
          "A genuine dark, male or unlabelled third-party skin was rejected");
    check(!IsGenuineTorsoSkinGeometry("甲片", R"(textures\armor\hide\cuirass.dds)", true),
          "Opaque armour must not provide a body colour");

    // The same naked-skin texture can have a different prefix, separator and
    // case in the live material. An artist's directory can contain "scar" or
    // "bra" even when this map is confirmed in the actor's torso diffuse slot.
    constexpr std::string_view customLive = R"(Textures\Armor\Scarlett\handpainted.dds)";
    constexpr std::string_view customRecord = "armor/SCARLETT/HANDPAINTED.dds";
    constexpr std::string_view otherRecord = "armor/SCARLETT/other.dds";
    const bool own = metahead::sameSkinResource(customLive,customRecord);
    const bool other = metahead::sameSkinResource(customLive,otherRecord);
    check(own && metahead::sameSkinResource(R"(data\TEXTURES\Armor\Scarlett\handpainted.dds)",customRecord) &&
          !other && !metahead::sameSkinResource("","") &&
          TorsoSkinMaterialScore("Torso",customLive,1300,own) >= 0 &&
          TorsoSkinMaterialScore("Torso",customLive,1300,other) < 0 &&
          IsGenuineTorsoSkinGeometry("素体",R"(textures\custom\BrandA\torso_d.dds)",true,true),
          "Actor-specific custom skin identity or artist directories changed torso admission");
    check(!IsGenuineTorsoSkinGeometry("Body [SOvl0]",customLive,true,own) &&
          !IsGenuineTorsoSkinGeometry("Hand",customLive,true,own) &&
          !IsGenuineTorsoSkinGeometry("Torso",R"(textures\cubemaps\metal.dds)",true,true),
          "A recorded path overrode an overlay, appendage or environment map");

    // The cached ring is validated against both the receiver's naked texture
    // set and the head pack's collar reference. A failure for one receiver or
    // pack must not poison the next actor sharing its body NIF.
    constexpr std::string_view model = R"(actors\character\shared\body_1.nif)";
    const auto first = metahead::nakedCollarCacheKey(model,42,"author-a");
    std::unordered_map<std::string,bool> collars{{first,false}};
    const auto second = metahead::nakedCollarCacheKey(model,43,"author-a");
    const auto third = metahead::nakedCollarCacheKey(model,42,"author-b");
    check(!collars.contains(second) && !collars.contains(third) && second != third,
          "Shared body NIF reused a collar result from a different texture set or head pack");
    collars[second]=true;
    check(collars.at(metahead::nakedCollarCacheKey(model,43,"author-a")) && !collars.at(first),
          "A successful collar lookup changed another actor's failure or could not be reused");

    // Glass and exposed skin can be siblings in the same outfit. A reflection
    // probe, a renamed metal panel or a projected decal cannot supply *any*
    // torso material channels, including specular and subsurface parameters.
    check(!metahead::canSupplyTorsoMaterial(false, false, true) &&
          !metahead::canSupplyTorsoMaterial(true, false, true) &&
          !metahead::canSupplyTorsoMaterial(true, true, false) &&
           metahead::canSupplyTorsoMaterial(true, false, false),
          "Metal, refractive or decal shaders were admitted as exposed body skin");
    for (const auto path : {R"(textures\armor\glass\glassbody.dds)",
                            R"(textures\cubemaps\ore.dds)"}) {
        check(!IsGenuineTorsoSkinGeometry("Body", path, true) &&
              TorsoSkinMaterialScore("Body", path, 8000) < 0,
              "A large reflective armour panel named Body was accepted");
    }
    check(IsGenuineTorsoSkinGeometry("Exposed skin", baseMap) &&
          IsGenuineTorsoSkinGeometry("Custom torso", R"(textures\armor\custom\skins\painted.dds)"),
          "Armour with genuine visible skin lost its torso material");
    for (auto path : {R"(textures\pbr\armor\glass\f\curiass_n.dds)",
                      R"(textures\pbr\armor\glass\m\curiass_rmaos.dds)",
                      R"(textures\pbr\armor\glass\f\curiass_coat.dds)"}) {
        check(metahead::isEquipmentSurfaceTexture(path),
              "Glass normal, reflective or coating map admitted into skin channels");
    }
    check(!metahead::isEquipmentSurfaceTexture(R"(textures\actors\character\female\femalebody_1_s.dds)") &&
          !metahead::isEquipmentSurfaceTexture(R"(textures\armor\custom\skins\warm_sk.dds)"),
          "Genuine skin specular or scattering texture was excluded");

    // Slot 32 from the reported setup: both glass cuirasses use feature 11
    // (multi-layer parallax), while the exposed CBBE material uses feature 5.
    // The installed PBR texture really is named "curiass.dds".
    for (const auto& armour : {
            Surface{"GlassCuirass", R"(textures\pbr\armor\glass\f\curiass.dds)", 4000},
            Surface{"GlassCuirass:0", R"(textures\pbr\armor\glass\m\curiass.dds)", 4000},
            Surface{"GlassCuirass:1", R"(textures\pbr\armor\glass\m\curiass.dds)", 4000}}) {
        const bool glassTintFeature = false;
        const bool glassLive = metahead::canSupplyTorsoMaterial(glassTintFeature,false,false) &&
            TorsoSkinMaterialScore(armour.name, armour.map, armour.vertices) >= 0;
        const bool exposedLive = metahead::canSupplyTorsoMaterial(true,false,false) &&
            TorsoSkinMaterialScore(cbbe.name, cbbe.map, cbbe.vertices) >= 0;
        check(metahead::chooseTorsoSkinSource(glassLive,false) == TorsoSkinSource::record &&
              metahead::chooseTorsoSkinSource(exposedLive,false) == TorsoSkinSource::live &&
              metahead::chooseTorsoSkinSource(glassLive,exposedLive) == TorsoSkinSource::cached,
              "Glass -> exposed skin -> glass selected the armour material");
    }

    // A fully covered actor may reuse its own good live source; an actor first
    // met in closed armour must resolve its own skin record. On uncover, live wins.
    check(metahead::chooseTorsoSkinSource(false, false) == TorsoSkinSource::record &&
          metahead::chooseTorsoSkinSource(true, false) == TorsoSkinSource::live &&
          metahead::chooseTorsoSkinSource(false, true) == TorsoSkinSource::cached &&
          metahead::chooseTorsoSkinSource(true, true) == TorsoSkinSource::live,
          "Torso source priority failed for initial armour, clothing changes or return to live skin");
    // Two character slots. Losing a map on the same source can wait. A known
    // replacement must release the face even if the new pair cannot compose.
    metahead::ReceiverSkinOwner owners[2];
    const std::array<std::uint32_t,5> female{1,2,0,0x112233,3}, male{4,5,1,0x778899,6};
    owners[0].observe(female,"a",false);
    owners[1].observe(male,"b",false);
    auto same = owners[0].observe(female,"a",false);
    check(!same.discardInputs && !same.restoreFace,"Transient loss discarded the same actor's known skin");
    int oldView=0,newView=1;
    check(!metahead::conflictsWithCachedSkin("",baseMap,nullptr,&oldView) &&
          !metahead::conflictsWithCachedSkin(baseMap,baseMap,&oldView,&oldView) &&
          metahead::conflictsWithCachedSkin(baseMap,baseMap,&newView,&oldView) &&
          metahead::conflictsWithCachedSkin(customRecord,baseMap,nullptr,&oldView),
          "Incomplete material comparison confused a pending upload with a known replacement");
    auto partial = owners[0].observe(female,"a",true);
    auto changedPack = owners[0].observe(female,"c",false);
    auto newIdentity = female; newIdentity[3] ^= 1;
    auto changedTint = owners[0].observe(newIdentity,"c",false);
    check(partial.restoreFace && partial.discardInputs && changedPack.restoreFace && !changedPack.discardInputs &&
          changedTint.restoreFace && changedTint.discardInputs && !owners[0].observe(newIdentity,"c",false).restoreFace &&
          !owners[1].observe(male,"b",false).restoreFace,
          "A stale face survived its source change or an unrelated actor was invalidated");
    std::cout << "receiver-skin-owner: transient loss, partial replacement, pack, record/tint, repeat and bystander PASS\n";
    std::cout << "torso-skin-source: CBBE vs Body [SOvl0] and Body [Ovl3], "
              << permutations << " traversal orders; blank and painted layers, independent skins, "
              << "four live/cache/record combinations passed\n";
    return 0;
}
