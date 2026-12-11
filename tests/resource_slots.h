#pragma once

template<class Bind>
bool bindWholeTestPack(metahead_fw::ResourcePartPool& pool,const std::string& owner,const std::string& gender,
                       const metahead_fw::ResourceGraph& graph,Bind bind) {
    std::vector<metahead_fw::ResourcePartRequest> requests;
    for (const auto& [key,part]:graph) requests.push_back({owner,gender,graph,key});
    std::uint32_t needed=0;
    return pool.Materialize(requests,needed,bind);
}

inline void checkHistoricalResourceSelections(const metahead_fw::MultiPackRegistry& registry,
        const std::unordered_map<std::uint32_t,metahead_fw::ActorCustomizationState>& actors) {
    using namespace metahead_fw;
    std::vector<const PackRegistryEntry*> heads;
    for (const auto& head:registry.entries) if (!head.resourceParts.empty()) heads.push_back(&head);
    if (heads.size()<2) return;  // Keep the legacy-ESP control case available.
    ResourcePartPool forward,reverse;
    for (const auto* head:heads)
        check(bindWholeTestPack(forward,head->packId,head->gender,head->resourceParts,[](const auto&){return true;}),"Resolve forward order");
    for (auto it=heads.rbegin();it!=heads.rend();++it)
        check(bindWholeTestPack(reverse,(*it)->packId,(*it)->gender,(*it)->resourceParts,[](const auto&){return true;}),"Resolve reversed first use");
    bool relocated=false;
    size_t checked=0;
    for (const auto& [reference,old]:actors) {
        auto state=old;
        const auto* head=registry.FindEntry(old.packId);
        check(head && !head->resourceParts.empty(),"Historical pack retained its public ID");
        ReconcileActorStateAgainstRegistry(registry,head->gender,state);
        check(state.packId==old.packId && state.metaHeadEnabled==old.metaHeadEnabled,"Historical head selected without substitution");
        auto qualify=[&](const auto& owner,auto key,const auto& node) {
            auto a=forward.Slot(owner.packId,key),b=reverse.Slot(owner.packId,key);
            check(a && b && owner.resourceParts.at(key).node==node,"Historical key resolves to the authored shape");
            relocated|=a!=b;
            ++checked;
        };
        qualify(*head,head->faceLocalFormID,head->faceGeometryNodeName);
        qualify(*head,head->eyesLocalFormID,head->eyesGeometryNodeName);
        auto groom=[&](auto category,const auto& before,const auto& after) {
            if (before.empty()) return;
            const auto* g=registry.FindModularGroom(category,before);
            if (!g) return; // A missing source is separately tested by the recovery replay.
            check(before==after,"Historical modular selection changed after carrier reassignment");
            const auto* owner=registry.FindEntry(g->ownerPackId);
            check(owner && !owner->resourceParts.empty(),"Historical groom owner retains its public ID");
            const auto& root=owner->resourceParts.at(g->localFormID).node;
            check(std::find(g->geometryNodes.begin(),g->geometryNodes.end(),root)!=g->geometryNodes.end(),"Selected groom contains the root model");
            qualify(*owner,g->localFormID,root);
        };
        groom(GroomCategory::kHair,old.selectedModularHairKey,state.selectedModularHairKey);
        groom(GroomCategory::kEyebrow,old.selectedModularEyebrowKey,state.selectedModularEyebrowKey);
        groom(GroomCategory::kEyelash,old.selectedModularEyelashKey,state.selectedModularEyelashKey);
        groom(GroomCategory::kBeard,old.selectedModularBeardKey,state.selectedModularBeardKey);
    }
    check(relocated && checked>=2*actors.size(),"Reallocation changed actual carrier numbers in this replay");
    std::cout<<"historical_private_keys="<<checked<<" saved_actors="<<actors.size()<<" reversed_first_use=relocated\n";
}

inline void checkSelectedResourceScale(const metahead_fw::MultiPackRegistry& registry) {
    using namespace metahead_fw;
    const PackRegistryEntry* source=nullptr;
    for (const auto& head:registry.entries) {
        if (!head.resourceParts.empty() && (!source || head.resourceParts.size()>source->resourceParts.size())) source=&head;
    }
    if (!source) return;
    const auto& graph=source->resourceParts;
    const auto hair=std::find_if(graph.begin(),graph.end(),[](const auto& pair){return pair.second.kind==3 && !pair.second.extra;});
    if (hair==graph.end()) return;
    std::set<std::uint32_t> paths,core,donorParts;
    check(VisitResourceParts(graph,source->faceLocalFormID,paths,core) &&
          VisitResourceParts(graph,source->eyesLocalFormID,paths,core) &&
          VisitResourceParts(graph,hair->first,paths,donorParts),"Invalid real test asset");
    const auto count=std::min<std::size_t>(128,(kResourceCapacity-donorParts.size())/core.size());
    const std::string donor="borrowed-style";
    ResourcePartPool pool;
    std::uint32_t needed=0;
    for (std::size_t i=0;i<count;++i) {
        const auto receiver="crowd-head-"+std::to_string(i);
        std::vector<ResourcePartRequest> selection={{receiver,source->gender,graph,source->faceLocalFormID},
            {receiver,source->gender,graph,source->eyesLocalFormID},{donor,source->gender,graph,hair->first}};
        check(pool.Materialize(selection,needed,[](const auto&){return true;}),"Core plus shared donor exhausted early");
        const auto first=pool.Slot(receiver,source->faceLocalFormID);
        for (int repeat=0;repeat<4;++repeat)
            check(pool.Materialize(selection,needed,[](const auto&){return false;}) && !needed &&
                  first && first==pool.Slot(receiver,source->faceLocalFormID),"Repeating a selected outfit used fresh records");
    }
    check(pool.Used()==count*core.size()+donorParts.size(),"Unworn parts reserved permanent slots");
    std::cout<<"selection_scale same_asset_ids="<<count<<" actor_selections="<<count*5
             <<" declared_as_full_packs="<<(count+1)*graph.size()<<" bound="<<pool.Used()
             <<" donor_parts="<<donorParts.size()<<" core_per_receiver="<<core.size()<<'\n';
}

inline void checkResourceSlots(const metahead_fw::MultiPackRegistry& registry,const fs::path& data) {
    using namespace metahead_fw;
    ResourcePartPool pool;
    std::set<std::uint32_t> occupied;
    for (const auto& head:registry.entries) {
        if (head.resourceParts.empty()) continue;
        auto bind=[&](const std::vector<ResourceBinding>& prepared) -> bool {
            std::map<std::string,std::uint32_t> slots;
            for (const auto& row:prepared) slots.emplace(row.node,row.slot);
            check(prepared.size()==head.resourceParts.size(),"Every requested resource has a prepared engine record");
            for (const auto& part:prepared) {
                check(part.slot>=0x800 && part.slot<=0xfff && occupied.insert(part.slot).second,"Distinct 1.5.97 light record");
                check(fs::is_regular_file(data/L"meshes"/fs::path(part.mesh)),"Prepared model is absent");
                if (!part.morph.empty()) check(fs::is_regular_file(data/L"meshes"/fs::path(part.morph)),"Prepared TRI is absent");
                auto src=head.resourceParts.begin();
                while (src!=head.resourceParts.end() && src->second.node!=part.node) ++src;
                check(src!=head.resourceParts.end() && src->second.node==part.node,"Mapped engine record has the same name");
                const auto& source=src->second;
                check((part.flags&6)==(head.gender=="male" ? 2 : 4) && source.kind==part.kind &&
                      (part.flags&8)==(source.extra ? 8 : 0),"Engine data matches author sex, slot and extra flags");
                check(source.children.size()==part.children.size(),"All child links survive relocation");
                for (size_t i=0;i<part.children.size();++i)
                    check(part.children[i]==slots.at(head.resourceParts.at(source.children[i]).node),"Relocated child linked into another package");
            }
            return true;
        };
        check(bindWholeTestPack(pool,head.packId,head.gender,head.resourceParts,bind),"Offline materialization from shipped record descriptors");
        auto face=pool.Slot(head.packId,head.faceLocalFormID), eyes=pool.Slot(head.packId,head.eyesLocalFormID);
        check(face && eyes && face!=eyes,"Face and eyes resolve");
        check(bindWholeTestPack(pool,head.packId,head.gender,head.resourceParts,[](const auto&){return false;}),"Repeated selection reused fixed records");
        std::cout<<"resource_head="<<head.packId<<" parts="<<head.resourceParts.size()<<" face_slot="<<face<<" eyes_slot="<<eyes
                 <<" root_name="<<head.faceGeometryNodeName<<" model_tri_children=verified\n";
    }
    check(pool.Used()==occupied.size(),"Reserved count matches records actually prepared");
    checkSelectedResourceScale(registry);
    {
        ResourceGraph shared{{1,{1,3,"Moving",false,false,{3}}},{2,{2,3,"Resting",false,false,{3}}},
                             {3,{3,3,"Roots",false,true,{}}}};
        const std::string owner="shared-scalp",gender="female";
        ResourcePartPool partial;
        std::uint32_t needed=0;
        check(partial.Materialize({{owner,gender,shared,1}},needed,[](const auto& rows){return rows.size()==2;}) && needed==2,
              "Unexpected records when first selecting moving hair");
        const auto sharedSlot=partial.Slot(owner,3);
        check(!partial.Materialize({{owner,gender,shared,2}},needed,[](const auto&){return false;}) &&
              partial.Used()==2 && !partial.Slot(owner,2),"Rejected fallback damaged a live branch");
        check(partial.Materialize({{owner,gender,shared,2}},needed,[&](const auto& rows) {
            return rows.size()==1 && rows[0].children==std::vector<std::uint32_t>{sharedSlot};
        }) && needed==1 && partial.Slot(owner,3)==sharedSlot,"New branch did not link to the original shared scalp");
    }
    ResourcePartPool boundary;
    ResourceGraph single;
    single.emplace(1,ResourcePart{});
    for (std::uint32_t i=0;i<kResourceCapacity;++i) {
        auto id=std::to_string(i);
        if (i==20) check(!bindWholeTestPack(boundary,id,"female",single,[](const auto&){return false;}),"Missing carrier slots rejected atomically");
        if (i==kResourceCapacity-1) {
            const std::string one="last-donor", two="last-receiver", gender="female";
            std::uint32_t needed=0;
            check(!boundary.Materialize({{one,gender,single,1},{two,gender,single,1}},needed,[](const auto&){return true;}) &&
                  needed==2 && !boundary.Slot(one,1) && !boundary.Slot(two,1) && boundary.Used()==i,
                  "A cross-owner selection must fail as one unit when one record short");
        }
        check(bindWholeTestPack(boundary,id,"female",single,[](const auto&){return true;}) &&
              boundary.Slot(id,1)==kResourceFirst+i,"Independent repeated private key");
    }
    check(!bindWholeTestPack(boundary,"overflow","female",single,[](const auto&){return true;}) && boundary.Slot("overflow",1)==0,"Overflow rejected");
    for (std::uint32_t i=0;i<kResourceCapacity;++i)
        check(boundary.Slot(std::to_string(i),1)==kResourceFirst+i,"Capacity failure changed an earlier head");
    std::cout<<"resource_capacity=2048 lower=2048 upper=4095 overflow_and_atomic_refusal=PASS\n";
}
