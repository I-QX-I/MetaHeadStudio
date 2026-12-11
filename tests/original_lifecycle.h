#pragma once

// Drive the shipped receipt, missing-source and ACT9 code on original parts
// captured in two real saves. The node adapter is deliberately independent of Skyrim.
inline int checkOriginalLifecycle(const fs::path& twoActors,const fs::path& oneActor,const fs::path& output,const fs::path& installed) {
    using namespace metahead_fw;
    using Map=std::unordered_map<std::uint32_t,ActorCustomizationState>;
    const auto parse=[](const auto& bytes) {
        Map next;
        check(DeserializeActorMapFromCosaveBlob(bytes.data(),bytes.size(),next,[](auto old,auto& live){live=old;return true;}),
            "read production appearance record");
        return next;
    };
    const auto archiveA=readFile(twoActors),archiveB=readFile(oneActor);
    auto historical=parse(archiveA);
    check(historical.size()==2 && historical.contains(0x14) && historical.contains(0x9B7C8),"both archived actors");
    const auto baseline=[](const auto& actor) {
        std::vector<std::string> out;
        for (auto& ref:actor.origHeadPartRefs)
            out.push_back(ref.pluginName+"|"+std::to_string(ref.localFormID)+"|"+ref.editorID);
        std::sort(out.begin(),out.end());
        return out;
    };
    struct Graph {
        using Handle=std::string;
        std::vector<std::string> children;
        auto nodes() const {return children;}
        void removeIfAttached(const Handle& id) {std::erase(children,id);}
        void restoreIfVacant(const Handle& id) {
            if (std::find(children.begin(),children.end(),id)==children.end()) children.push_back(id);
        }
        auto sorted() const {auto v=children;std::sort(v.begin(),v.end());return v;}
    };
    using Receipt=metahead::SceneReceipt<std::string>;
    fs::create_directories(output);
    const auto female=baseline(historical.at(0x14)),male=baseline(historical.at(0x9B7C8));
    check(female.size()==6 && male.size()==7,"overhaul original face parts on both actors");
    const auto save=[&](const char* name,const Map& states) {
        auto data=SerializeActorMapToCosaveBlob(states);
        std::ofstream out(output/name,std::ios::binary);out.write(reinterpret_cast<const char*>(data.data()),data.size());out.close();
        check(static_cast<bool>(out),"save new appearance history");
        return parse(readFile(output/name));
    };
    using State=ActorCustomizationState;
    MultiPackRegistry empty;
    auto changes=historical;
    auto& st=changes.at(0x14);
    st.metaHeadEnabled=false; st.packId.clear();
    st.originalPartMask=State::originalHair|State::originalBrow;
    st.hairMode=st.eyebrowMode=1;
    st.externalHairPlugin="Style.esp";st.externalHairLocalFormID=21;st.externalHairEditorID="TrialHair";
    st.externalEyebrowPlugin="Brows.esp";st.externalEyebrowLocalFormID=21;st.externalEyebrowEditorID="TrialBrow";
    st.ResetHairFit();
    check(!HasNonDefaultHairFitParams(st),"raw author placement on first equip");
    st.hairFitOffsetZ=.63f;
    auto originalOverlay=save("original-face.act9",changes);
    auto& loaded=originalOverlay.at(0x14);
    ReconcileActorStateAgainstRegistry(empty,"female",loaded);
    check(!loaded.metaHeadEnabled && loaded.originalPartMask==3 && std::abs(loaded.hairFitOffsetZ-.63f)<.0001f,
        "original-face trial, explicit adjustment restore on load");
    check(ReconcileMissingExternalParts(empty,loaded,[](auto,const auto& plugin,auto id){return plugin=="Brows.esp" && id==21;}) &&
        loaded.originalPartMask==State::originalBrow && loaded.externalEyebrowLocalFormID==21 && loaded.externalHairPlugin.empty(),
        "uninstalled external hairstyle reverts its slot, preserving brow with identical local ID");
    check(SerializeActorStateToJson(originalOverlay.at(0x9B7C8),"",true)==SerializeActorStateToJson(historical.at(0x9B7C8),"",true),
        "loss of female hairstyle changed NPC");
    const auto one=parse(archiveB);
    check(one.size()==1 && one.contains(0x14),"separate real save slot");
    for (unsigned i=0;i<250;++i) {
        auto scoped=parse(i%2 ? archiveA : archiveB);
        check(scoped.size()==(i%2 ? 2u : 1u) && scoped.contains(0x9B7C8)==static_cast<bool>(i%2),"cross-save actor leak");
    }
    std::ofstream trace(output/"scene.tsv");
    const auto record=[&](const char* phase,std::uint32_t id,const Graph& graph) {
        for (auto& child:graph.sorted()) trace<<phase<<'\t'<<id<<'\t'<<child<<'\n';
    };
    Graph player{female},alfarinn{male},bystander{male};
    Receipt playerLease,npcLease;
    MultiPackRegistry registry;
    const auto reader=[&](const std::string& key,std::vector<std::uint8_t>& bytes) {
        bytes=readFile(installed/fs::path(key));return !bytes.empty();
    };
    std::string error;
    check(registry.InitializeFromVFS(reader,error,installed/L"SKSE/Plugins/MetaHeadPacks"),error);
    checkHistoricalResourceSelections(registry,historical);
    for (const bool enteredMale:{true,false}) {
        auto actors=historical;
        auto& playerState=actors.at(0x14);
        const auto* oldHead=registry.FindEntry(enteredMale ? "default-male" : "diao-chan");
        const auto* newHead=registry.FindEntry(enteredMale ? "diao-chan" : "default-male");
        check(oldHead && newHead,"both heads available for player RaceMenu replay");
        playerState.ApplyPackDefaults(*oldHead,true);
        const auto npcBefore=SerializeActorStateToJson(actors.at(0x9B7C8),"",true);
        check(!ApplyPlayerRaceMenuSexChange(enteredMale,enteredMale,playerState) &&
              playerState.metaHeadEnabled && playerState.packId==oldHead->packId,"unchanged or reverted RaceMenu sex");
        auto delayed=playerState;
        ReconcileActorStateAgainstRegistry(registry,newHead->gender,delayed,true);
        check(!delayed.metaHeadEnabled && delayed.packId.empty(),"late player FaceGen update must not auto-equip");
        check(ApplyPlayerRaceMenuSexChange(enteredMale,!enteredMale,playerState) &&
              !playerState.metaHeadEnabled && playerState.packId.empty() && !playerState.originalPartMask &&
              !playerState.hasCapturedOrigHeadMetrics && playerState.origHeadPartRefs.empty(),"RaceMenu changed sex should show the new original");
        const auto blob=SerializeActorMapToCosaveBlob(actors);
        auto reloaded=parse(blob);
        auto& savedPlayer=reloaded.at(0x14);
        ReconcileActorStateAgainstRegistry(registry,newHead->gender,savedPlayer,true);
        check(!savedPlayer.metaHeadEnabled && savedPlayer.packId.empty() &&
              SerializeActorStateToJson(reloaded.at(0x9B7C8),"",true)==npcBefore,"new original persists and NPC is unaffected");
        savedPlayer.ApplyPackDefaults(*newHead,true);
        ReconcileActorStateAgainstRegistry(registry,newHead->gender,savedPlayer,true);
        check(savedPlayer.metaHeadEnabled && savedPlayer.packId==newHead->packId,"explicit new-sex head selection remains available");
    }
    std::cout<<"racemenu_player both_directions=original same_final_sex=retained late_update=original resave=original npc=unchanged explicit_reequip=PASS\n";
    std::map<std::string,std::vector<std::string>> surfaces;
    for (const auto id:{"default-male","diao-chan"}) {
        auto* entry=registry.FindEntry(id);
        check(entry && registry.EnsureGeometryLoaded(id,reader,error),"read geometry of installed head for recovery replay");
        auto& nodes=surfaces[id];
        for (const auto& name:entry->coreGeometryNodes) nodes.push_back("meta:"+std::string(id)+":"+name);
        const auto* hair=registry.FindModularGroom(GroomCategory::kHair,entry->defaultEquippedHairKey);
        check(hair && !hair->geometryNodes.empty(),"read installed default hairstyle for recovery replay");
        for (const auto& name:hair->geometryNodes) nodes.push_back("meta:"+std::string(id)+":"+name);
        check(nodes.size()>2,"read multiple head/hair surfaces");
    }
    // Exercise the inverse of removing the male head below, with the male head
    // and all its groom sources still installed.
    MultiPackRegistry maleOnly;
    maleOnly.entries.push_back(*registry.FindEntry("default-male"));
    for (const auto& groom:registry.modularHairs)
        if (groom.ownerPackId=="default-male") maleOnly.modularHairs.push_back(groom);
    auto missingFemale=historical.at(0x14);
    auto remainingMale=historical.at(0x9B7C8);
    ReconcileActorStateAgainstRegistry(maleOnly,"female",missingFemale);
    ReconcileActorStateAgainstRegistry(maleOnly,"male",remainingMale);
    check(!missingFemale.metaHeadEnabled && missingFemale.packId=="diao-chan" &&
          remainingMale.metaHeadEnabled && remainingMale.packId=="default-male",
          "removing the female pack restores only that head");
    auto borrowed=historical.at(0x14);
    borrowed.hairMode=0;borrowed.selectedModularHairKey=registry.FindEntry("default-male")->defaultEquippedHairKey;
    auto& hairPool=registry.modularHairs;
    std::erase_if(hairPool,[](const auto& hair){return hair.ownerPackId=="default-male";});
    std::erase_if(registry.entries,[](const auto& item){return item.packId=="default-male";});
    ReconcileActorStateAgainstRegistry(registry,"female",borrowed);
    auto lostHead=historical.at(0x9B7C8);
    ReconcileActorStateAgainstRegistry(registry,"male",lostHead);
    check(borrowed.metaHeadEnabled && borrowed.packId=="diao-chan" &&
          borrowed.selectedModularHairKey==registry.FindEntry("diao-chan")->defaultEquippedHairKey && !lostHead.metaHeadEnabled,
          "head removal reverts its actor and just the borrowed hairstyle on another actor");
    const auto equip=[&](Graph& graph,Receipt& lease,const std::string& pack,bool valid) {
        return metahead::editReference(graph,lease,[&]{
            graph.children=valid ? surfaces.at(pack) : std::vector<std::string>{"failed-part"};
            return valid;
        },[&]{return graph.children==surfaces.at(pack);});
    };
    for (const auto& phase:{"baseline","equipped","failed_change","single_restore","female_restore","left_equipped"}) {
        const std::string_view step=phase;
        if (step=="equipped") {
            check(equip(player,playerLease,"diao-chan",true) && equip(alfarinn,npcLease,"default-male",true),"equip both references");
        } else if (step=="failed_change") {
            check(!equip(player,playerLease,"broken",false) && playerLease.present(player),"previous appearance survives failed replacement");
        } else if (step=="single_restore") {
            npcLease.restore(alfarinn);npcLease={};
            check(alfarinn.sorted()==male && playerLease.present(player),"independent actor restore");
            auto permanent=historical;permanent.at(0x9B7C8).metaHeadEnabled=false;
            auto reread=save("permanent-restore.act9",permanent);
            check(!reread.at(0x9B7C8).metaHeadEnabled && reread.at(0x14).metaHeadEnabled &&
                baseline(reread.at(0x9B7C8))==male,"permanent new save keeps distinct actor histories");
        } else if (step=="female_restore") {
            check(equip(alfarinn,npcLease,"default-male",true),"male equipped before female restoration");
            playerLease.restore(player);playerLease={};
            check(player.sorted()==female && npcLease.present(alfarinn),"female restoration leaves male equipped");
            auto permanent=historical;permanent.at(0x14).metaHeadEnabled=false;
            auto reread=save("permanent-female-restore.act9",permanent);
            check(!reread.at(0x14).metaHeadEnabled && reread.at(0x9B7C8).metaHeadEnabled &&
                baseline(reread.at(0x14))==female,"female restoration persists in a separate save");
        } else if (step=="left_equipped") {
            check(equip(player,playerLease,"diao-chan",true),"player equipped again before shutdown");
            auto reread=save("active-both.act9",historical);
            check(reread.at(0x9B7C8).metaHeadEnabled && reread.at(0x14).metaHeadEnabled,"active historical save");
        }
        check(bystander.sorted()==male,"shared base written by either actor");
        record(phase,0x14,player);record(phase,0x9B7C8,alfarinn);record(phase,0xFF001077,bystander);
    }
    trace.close();
    check(static_cast<bool>(trace) && playerLease.present(player) && npcLease.present(alfarinn),"both left equipped at exit");
    // No receipt restore runs on exit. The second process only receives the
    // protected, game-side appearance inputs and never receives a framework handle.
    std::cout<<"real_ACT9_inputs=2 original_source_parts=13 save_switches=250 original_face_conflicting_local_ids=PASS "
        "foreign_mod_loss=PASS single_restore=PASS partial_failure=PASS shared_base=PASS left_equipped=2\n";
    return 0;
}
