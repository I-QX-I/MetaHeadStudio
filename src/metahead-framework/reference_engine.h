#pragma once
#include "reference_scene.h"
#include "face_runtime_guard.h"
#include "studio_model_preparation.h"

struct ActorFaceGraph {
    using Handle=RE::NiPointer<RE::NiAVObject>;
    RE::BSFaceGenNiNode* face;

    std::vector<Handle> nodes() const {
        std::vector<Handle> result;
        metahead::forEachActiveChild(face, [&](RE::NiAVObject* child) {
            result.emplace_back(child);
        });
        return result;
    }
    void removeIfAttached(const Handle& node) const {
        if (node && node->parent==face) face->DetachChild(node.get());
    }
    void restoreIfVacant(const Handle& node) const {
        if (!node || node->parent) return;
        // A third party can take over a named part while Studio is open.
        bool occupied = false;
        metahead::forEachActiveChild(face, [&](RE::NiAVObject* live) {
            if (!occupied && !node->name.empty() && live->name==node->name) occupied = true;
        });
        if (occupied) return;
        face->AttachChild(node.get(),true);
    }
};

inline bool IsAuthoredBoneName(const RE::BSFixedString& actual,const RE::BSFixedString& expected) {
    if (actual==expected) return true;
    if (actual.empty() || expected.empty()) return false;
    std::string_view name=actual.c_str();
    const auto space=name.find(' ');
    return name.starts_with("hdtSSEPhysics_AutoRename_Head_") && space!=name.npos &&
           name.substr(space+1)==expected.c_str();
}

inline bool ValidHairTransform(const RE::NiTransform& t) {
    if (!std::isfinite(t.scale) || std::abs(t.scale)<.0001f || !std::isfinite(t.translate.SqrLength())) return false;
    for (const auto& row:t.rotate.entry) for (float v:row) if (!std::isfinite(v)) return false;
    return true;
}

// Time-limited observation of the skin's actual joint pose relative to the
// actor's head. A moving/rotating rigid head alone produces zero joint angle.
// Dynamic hair bones are tracked strictly as non-owning pointers verified against
// the actor's live attached skeleton before every dereference (never owning
// NiPointer refcounts, which conflict with FSMP 2.5.0 cleanHead double-DecRef).
struct HairMotionWatch {
    enum class SampleStatus { Pending, Completed, Detached };
    struct Joint {
        const RE::NiAVObject* bone = nullptr;
        RE::NiMatrix3 start, previous;
        RE::NiPoint3 startOffset, previousOffset;
    };
    std::vector<Joint> joints;
    RE::NiPointer<RE::NiAVObject> head;
    RE::NiMatrix3 startHead,previousHead;
    RE::NiPoint3 previousHeadPosition;
    metahead::HairMotionInterval interval;
    std::string style;
    uint64_t nextSample=0,deadline=0,previousTime=0;
    float maxHead=0,maxJoint=0,maxJointTravel=0;
    bool retried=false;
    unsigned samples=0;

    static float DegreesBetween(const RE::NiMatrix3& a,const RE::NiMatrix3& b) {
        const auto delta=a.Transpose()*b;
        return std::acos(std::clamp(.5f*(delta.entry[0][0]+delta.entry[1][1]+delta.entry[2][2]-1.f),-1.f,1.f))
               *57.2957795f;
    }
    bool beginGameplaySample(uint64_t now, RE::NiNode* liveSkeletonRoot) {
        if (!head || !liveSkeletonRoot || joints.empty()) return false;
        std::vector<const RE::NiAVObject*> liveObjects;
        metahead::collectActiveSubtreeObjects<RE::NiAVObject>(
            liveSkeletonRoot, liveObjects,
            [](RE::NiAVObject* o) { return o ? o->AsNode() : nullptr; }, 48u, 4096u);
        if (!metahead::containsLiveSceneObject(liveObjects, static_cast<const RE::NiAVObject*>(head.get())))
            return false;
        joints.erase(std::remove_if(joints.begin(), joints.end(), [&](const Joint& j) {
            return !metahead::containsLiveSceneObject(liveObjects, j.bone);
        }), joints.end());
        if (joints.empty()) return false;
        previousHead=startHead=head->world.rotate;
        previousHeadPosition=head->world.translate;
        previousTime=now;
        interval={};
        const auto inverse=startHead.Transpose();
        for (auto& joint:joints) {
            joint.previous=joint.start=inverse*joint.bone->world.rotate;
            joint.previousOffset=joint.startOffset=head->world.Invert()*joint.bone->world.translate;
        }
        deadline=now+10000;
        nextSample=now;
        samples=0;
        maxHead=maxJoint=maxJointTravel=0;
        return true;
    }
    SampleStatus sample(uint64_t now, RE::NiNode* liveSkeletonRoot) {
        if (!head || joints.empty() || !liveSkeletonRoot) return SampleStatus::Detached;
        if (now<nextSample) return SampleStatus::Pending;
        std::vector<const RE::NiAVObject*> liveObjects;
        metahead::collectActiveSubtreeObjects<RE::NiAVObject>(
            liveSkeletonRoot, liveObjects,
            [](RE::NiAVObject* o) { return o ? o->AsNode() : nullptr; }, 48u, 4096u);
        if (!metahead::containsLiveSceneObject(liveObjects, static_cast<const RE::NiAVObject*>(head.get())))
            return SampleStatus::Detached;
        for (const auto& joint:joints) {
            if (!metahead::containsLiveSceneObject(liveObjects, joint.bone))
                return SampleStatus::Detached;
        }
        nextSample=now+80;
        ++samples;
        maxHead=std::max(maxHead,DegreesBetween(startHead,head->world.rotate));
        const auto inverseHead=head->world.rotate.Transpose();
        const auto headInverse=head->world.Invert();
        float step=0.f,travel=0.f;
        for (auto& joint:joints) {
            const auto relative=inverseHead*joint.bone->world.rotate;
            maxJoint=std::max(maxJoint,DegreesBetween(joint.start,relative));
            const auto offset=headInverse*joint.bone->world.translate;
            maxJointTravel=std::max(maxJointTravel,(offset-joint.startOffset).Length());
            step=std::max(step,DegreesBetween(joint.previous,relative));
            travel=std::max(travel,(offset-joint.previousOffset).Length());
            joint.previous=relative;
            joint.previousOffset=offset;
        }
        interval.observe(float(now-previousTime)*.001f,DegreesBetween(previousHead,head->world.rotate),
                         (previousHeadPosition-head->world.translate).Length(),step,travel);
        previousTime=now;previousHead=head->world.rotate;previousHeadPosition=head->world.translate;
        return now>=deadline ? SampleStatus::Completed : SampleStatus::Pending;
    }
};

struct ReferenceHeadLease {
    RE::NiPointer<RE::BSFaceGenNiNode> face;
    RE::NiPointer<RE::NiSkinPartition> faceCpuPartition;
    const std::uint8_t* faceCpuData = nullptr;
    std::size_t faceCpuSize = 0;
    metahead::SceneReceipt<ActorFaceGraph::Handle> changes;
    metahead::RetiredPartVisibility<ActorFaceGraph::Handle> retiredVisibility;
    std::vector<RE::BSGeometry*> hairAssembly, browAssembly;
    HairMotionWatch hairWatch;
    metahead::HairRecoveryHistory hairRecovery;
    std::string physicsStyle;
    // Retain the wearer's original surface for its native head-UV material channels.
    RE::NiPointer<RE::BSGeometry> originalSkinFace;
    std::optional<bool> originalRainPass;
    std::string originalSkinSpec,originalSkinNormal;
    std::uint64_t nextAnatomyAttempt=0;
    std::uint64_t signature=0;
    RE::FormID owner=0;
    using Selection = decltype(metahead_fw::CopyStudioHeadParts(std::declval<const metahead_fw::ActorCustomizationState&>()));
    std::optional<Selection> verifiedSelection;
    std::array<std::shared_ptr<const std::uint8_t>,5> geometryLeases{};

    bool hasMountedSelection(RE::BSFaceGenNiNode* live,const metahead_fw::ActorCustomizationState& state) const {
        if (!live || live!=face.get() || !verifiedSelection || *verifiedSelection!=metahead_fw::StudioHeadPartFields(state)) return false;
        // Each ref-counted child remains alive even if the game replaces the face.
        // Detaching/moving a child changes its parent immediately.
        return changes.allInstalledAttached([live](const auto& child){ return child && child->parent==live; });
    }

    void refreshRestoredSkin() const;

    void restore() {
        hairWatch={};
        hairRecovery={};
        retiredVisibility.reconcile({});
        if (face) {
            ActorFaceGraph graph{face.get()};
            changes.restore(graph);
            if (!changes.installed.empty()) refreshRestoredSkin();
        }
        changes={};
        hairAssembly.clear();
        physicsStyle.clear();
        originalSkinFace.reset();
        originalRainPass.reset();
        originalSkinSpec.clear();
        originalSkinNormal.clear();
        faceCpuPartition.reset();
        faceCpuData=nullptr;
        faceCpuSize=0;
        face.reset();
        signature=0;
        verifiedSelection.reset();
        geometryLeases={};
        nextAnatomyAttempt=0;
        owner=0;
    }
};

// The engine's public-facing actor replacement helper also edits TESNPC::headParts.
// Invoke only the model constructor inside its attach path. Skin using the same
// dispatch as FSMP (hdtSMP64/src/Hooks.h, SkinSingleGeometryCode1).
struct FacePartFunctions {
    using Build = void (*)(RE::BSFaceGenManager*, RE::BSFaceGenNiNode*, RE::BGSHeadPart*, RE::TESNPC*, bool);
    using Skin = void (*)(RE::BSFaceGenNiNode*, RE::NiNode*, RE::BSGeometry*, bool);
    Build build{};
    Skin skin{};
    const char* unavailable="FaceGen attachment layout did not match the supported contract";
};

inline FacePartFunctions ResolveFacePartFunctions() {
    // The only caller inspected here is the single-head-part attach helper.
    // Both its identity and the last call site are independently published by FSMP.
    const REL::Relocation<std::uintptr_t> attach{RELOCATION_ID(26466,27061)};
    const REL::Relocation<std::uintptr_t> managerSlot{RELOCATION_ID(514182,400331)};
    const REL::Relocation<std::uintptr_t> prepareShaders{RELOCATION_ID(26259,26838)};
    const auto start=attach.address();
    const bool ae=REL::Module::IsAE();
    const std::size_t skinOffset=ae ? 0x10F : 0x108;
    if (!metahead::startup::readableGameFaceCode(start,skinOffset+5))
        return {nullptr,nullptr,"FaceGen attachment code is not a readable part of the game executable"};
    const auto skinSite=start+skinOffset;
    const auto* bytes=reinterpret_cast<const std::uint8_t*>(start);
    DWORD64 imageBase{};
    const auto* fn=RtlLookupFunctionEntry(start,&imageBase,nullptr);
    // MSVC shrink-wrapping splits this function into multiple .pdata ranges.
    // Its 1.5.97 entry range ends at +0x15, far before the published skin call.
    DWORD64 skinBase{};
    const auto* tail=RtlLookupFunctionEntry(skinSite,&skinBase,nullptr);
    if (!fn || imageBase!=reinterpret_cast<DWORD64>(GetModuleHandleW(nullptr)) ||
        imageBase+fn->BeginAddress!=start || !tail || skinBase!=imageBase ||
        imageBase+tail->EndAddress<skinSite+5) return {};
    if (*reinterpret_cast<const std::uint8_t*>(skinSite)!=0xE8) return {};

    const auto validEntry=[&](std::uintptr_t target) {
        if (!metahead::startup::readableGameFaceCode(target,1)) return false;
        DWORD64 targetBase{};
        const auto* entry=RtlLookupFunctionEntry(target,&targetBase,nullptr);
        return entry && targetBase==imageBase && target==targetBase+entry->BeginAddress;
    };
    const auto build=metahead::facePartConstructor(start,bytes,skinSite-start,managerSlot.address(),prepareShaders.address(),validEntry);
    if (!build) return {};
    // The SE constructor and unmodified AE skin function have independent
    // published identities. Missing optional data disables this actor operation.
    const auto expectedId=ae ? std::uint64_t{26987} : std::uint64_t{26257};
    if (!metahead::startup::installedServices.has(expectedId))
        return {nullptr,nullptr,"the address library lacks an optional FaceGen identity"};
    const auto expected=REL::ID(expectedId).address();
    if (!ae && build!=expected) return {};
    const auto skin=metahead::relativeTarget(skinSite+5,reinterpret_cast<const void*>(skinSite+1));
    bool gameOwnsSkin=false;
    if (!metahead::startup::knownSkinOwner(skin,gameOwnsSkin))
        return {nullptr,nullptr,"skin callback is unavailable or its executable provider is unrecognized"};
    if (ae && gameOwnsSkin && skin!=expected)
        return {nullptr,nullptr,"the game's unmodified skin callback identity differs from the supported one"};
    return {reinterpret_cast<FacePartFunctions::Build>(build), reinterpret_cast<FacePartFunctions::Skin>(skin),nullptr};
}

inline void ReferenceHeadLease::refreshRestoredSkin() const {
    auto* actor=owner ? RE::TESForm::LookupByID<RE::Actor>(owner) : nullptr;
    if (!face || !actor || actor->GetFaceNodeSkinned()!=face.get()) return;
    auto* root=actor->Get3D(false);
    auto* skeleton=root ? root->AsNode() : nullptr;
    if (!skeleton) return;
    face->FixSkinInstances(skeleton,true);
    if (REL::Module::IsAE()) {
        // A failed switch can put back a reference-local head. FSMP's AE
        // player scan enumerates base records, which omit these installed parts.
        const auto functions=ResolveFacePartFunctions();
        if (functions.skin) for (const auto& restored:changes.installed) {
            if (restored && restored->parent==face.get())
                if (auto* geometry=restored->AsGeometry()) functions.skin(face.get(),skeleton,geometry,true);
        }
    }
    RE::NiUpdateData update{};
    face->Update(update);
}

struct PreparedFacePart {
    RE::BGSHeadPart* part{};
    RE::NiPointer<RE::NiNode> source;
    RE::BSGeometry* sourceGeometry{};
    RE::BSGeometry* geometry{};
    std::uint32_t restFallbackBones{};
    bool externalHair{};
    bool modularPhysicsHair{};
};

inline RE::BSFaceGenModelExtraData* GetHeadPartSource(RE::BSGeometry* shape) {
    auto* data=shape->GetExtraData("FMD");
    static const REL::Relocation<const RE::NiRTTI*> type{RE::NiRTTI_BSFaceGenModelExtraData};
    return data && data->GetRTTI() && data->GetRTTI()->IsKindOf(type.get())
        ? static_cast<RE::BSFaceGenModelExtraData*>(data) : nullptr;
}

inline std::vector<RE::BGSHeadPart*> ActorFacePartRecords(RE::TESNPC* npc) {
    std::vector<RE::BGSHeadPart*> records;
    std::vector<RE::TESNPC*> parents;
    for (auto* base=npc; base && std::find(parents.begin(),parents.end(),base)==parents.end(); base=base->faceNPC) {
        parents.push_back(base);
        auto add=[&](RE::BGSHeadPart** list,std::size_t size) {
            if (list) for (std::size_t i=0;i<size;++i) metahead::collectFaceParts(list[i],records);
        };
        if (base->numHeadParts>0) add(base->headParts,static_cast<std::size_t>(base->numHeadParts));
        if (base->HasOverlays()) add(base->GetBaseOverlays(),base->GetNumBaseOverlays());
    }
    if (npc->race) {
        auto* faceData=npc->race->faceRelatedData[npc->GetSex()==RE::SEX::kFemale ? 1 : 0];
        if (faceData && faceData->headParts) {
            for (auto* part:*faceData->headParts) metahead::collectFaceParts(part,records);
        }
    }
    return records;
}

// Only replace geometry belonging to the explicitly selected original slots.
// HNAM children can be kMisc and therefore inherit the root record's role.
inline std::vector<RE::BGSHeadPart*> OriginalPartRecords(RE::TESNPC* npc,std::uint32_t mask) {
    using State=metahead_fw::ActorCustomizationState;
    using Type=RE::BGSHeadPart::HeadPartType;
    std::vector<RE::BGSHeadPart*> scoped;
    for (auto* p:ActorFacePartRecords(npc)) {
        const auto type=p->type.get();
        if ((type==Type::kHair && (mask&State::originalHair)) ||
            (type==Type::kEyebrows && (mask&State::originalBrow)) ||
            (type==Type::kFacialHair && (mask&State::originalBeard))) metahead::collectFaceParts(p,scoped);
    }
    return scoped;
}

inline bool MatchesPartRecord(RE::BSGeometry* shape,RE::BGSHeadPart* part) {
    if (!shape || shape->name.empty() || !part) return false;
    const auto matches=[&](std::string_view name) {
        return metahead_fw::MultiPackRegistry::EqualsCI(shape->name.c_str(),name);
    };
    if (!part->formEditorID.empty() && matches(part->formEditorID.c_str())) return true;
    if (part->model.empty()) return false;
    std::string_view leaf=part->model.c_str();
    leaf.remove_prefix(leaf.find_last_of("/\\")+1);
    return matches(leaf.substr(0,leaf.find_last_of('.')));
}

inline bool IsReplaceableFaceGeometry(RE::BSGeometry* shape,const std::vector<RE::BGSHeadPart*>& records,bool hasMorphData) {
    if (!shape) return false;
    const std::string_view name=shape->name.c_str();
    const bool matchesRecord=std::any_of(records.begin(),records.end(),[&](const RE::BGSHeadPart* p) {
        if (name.empty()) return false;
        if (metahead_fw::MultiPackRegistry::EqualsCI(name,p->formEditorID.c_str())) return true;
        std::string_view model=p->model.c_str();
        model.remove_prefix(model.find_last_of("/\\")+1);
        if (const auto dot=model.find_last_of('.');dot!=std::string_view::npos) model=model.substr(0,dot);
        return metahead_fw::MultiPackRegistry::EqualsCI(name,model);
    });
    auto material=metahead::FacePartMaterial::other;
    if (auto* shader=shape->lightingShaderProp_cast();shader && shader->material) {
        using Feature=RE::BSShaderMaterial::Feature;
        switch (shader->material->GetFeature()) {
        case Feature::kFaceGen: material=metahead::FacePartMaterial::face; break;
        case Feature::kEye: material=metahead::FacePartMaterial::eye; break;
        case Feature::kHairTint: material=metahead::FacePartMaterial::hair; break;
        case Feature::kFaceGenRGBTint: material=metahead::FacePartMaterial::skinTint; break;
        default: break;
        }
    }
    return metahead::isFacePartGeometry(name,matchesRecord,hasMorphData || GetHeadPartSource(shape),
        bool(shape->GetGeometryRuntimeData().skinInstance),material);
}

using StudioFaceModelPreparation=metahead_fw::StudioModelPreparation<RE::NiPointer<RE::NiNode>>;

inline bool DemandFaceSource(const char* path,RE::NiPointer<RE::NiNode>& source) {
    RE::BSModelDB::DBTraits::ArgsType args{};
    args.unk8=false;
    args.unk9=true;
    args.unkA=false;
    return RE::BSModelDB::Demand(path,source,args)==RE::BSResource::ErrorCode::kNone && source;
}

inline const char* InspectFacePart(PreparedFacePart& prepared,bool externalHair,bool fsmpExtendedPalette) {
    const auto* part=prepared.part;
    prepared.externalHair=externalHair;
    if (part->formEditorID.empty()) return "empty HDPT editor ID";
    if (!prepared.source && !DemandFaceSource(part->model.c_str(),prepared.source)) return "model loader rejected NIF";
    // FaceGen selects one direct shape, then gives it the HDPT editor ID.
    for (const auto& child:prepared.source->GetChildren()) {
        if (!child || !child->AsGeometry()) continue;
        if (prepared.sourceGeometry) return "multiple shapes in one FaceGen head-part NIF";
        prepared.sourceGeometry=child->AsGeometry();
    }
    if (!prepared.sourceGeometry) return "no direct geometry in head-part NIF";
    auto& skin=prepared.sourceGeometry->GetGeometryRuntimeData().skinInstance;
    if (!skin || !skin->skinData || !skin->bones) return "missing source skin or bone table";
    const auto bones=skin->skinData->GetBoneCount();
    const auto route=metahead::classifyFacePalette(bones,externalHair,fsmpExtendedPalette);
    if (route==metahead::FacePalette::invalidPack) return "authored head-part palette exceeds the per-shape pack contract";
    if (route==metahead::FacePalette::missingProvider) return "external hair needs the extended palette support in Faster HDT-SMP 2.5.0 or later";
    if (!bones) return "empty source skin palette";
    for (std::uint32_t i=0; i<bones; ++i)
        if (!skin->bones[i] || skin->bones[i]->name.empty()) return "unresolved source bone";
    return nullptr;
}

// FaceGen may rename the only donor shape to the HDPT editor ID. A
// multi-shape donor needs an unambiguous exact match to the live layer.
inline RE::BSGeometry* AuthoredHairShape(RE::NiNode* root,const RE::BSFixedString& name) {
    RE::BSGeometry* only=nullptr;
    RE::BSGeometry* match=nullptr;
    unsigned count=0,matches=0;
    for (const auto& child:root->GetChildren()) {
        auto* shape=child ? child->AsGeometry() : nullptr;
        if (!shape) continue;
        only=shape; ++count;
        if (!name.empty() && shape->name==name) { match=shape; ++matches; }
    }
    return count==1u ? only : (matches==1u ? match : nullptr);
}

// Recover the mesh frame from its own unanimated source rig, including
// strand-only palettes that reach the head through a chain of authored bones.
template<class Convert>
bool ResolveExternalBindFrame(RE::BSGeometry* geom,const std::array<agy_m3::Mat4,3>& rest,
    agy_m3::Mat4& meshToCanon,agy_m3::Mat4& canonToMesh,Convert convert) {
    auto* fmd=geom ? GetHeadPartSource(geom) : nullptr;
    if (!fmd || !fmd->m_model || !fmd->m_model->modelMeshData) return false;
    auto* root=fmd->m_model->modelMeshData->faceNode.get();
    if (!root) return false;
    auto* source=AuthoredHairShape(root,geom->name);
    auto* skin=source ? source->GetGeometryRuntimeData().skinInstance.get() : nullptr;
    if (!skin || !skin->bones || !skin->skinData || !skin->skinData->GetBoneCount()) return false;
    auto toRoot=[root](RE::NiAVObject* n,RE::NiTransform& result) {
        for (unsigned depth=0;n && depth<128;++depth,n=n->parent) {
            if (n==root) return true;
            result=n->local*result;
        }
        return false;
    };
    static const char* const names[]{"NPC Spine2 [Spn2]","NPC Neck [Neck]","NPC Head [Head]"};
    for (int i=2;i>=0;--i) {
        auto* anchor=root->GetObjectByName(names[i]);
        RE::NiTransform anchorToRoot;
        if (!anchor || !toRoot(anchor,anchorToRoot) || std::abs(anchorToRoot.scale)<1e-6f) continue;
        std::uint32_t b=0;
        for (;b<skin->skinData->GetBoneCount();++b) if (skin->bones[b]==anchor) break;
        if (b==skin->skinData->GetBoneCount()) b=0;
        RE::NiTransform boneToRoot;
        if (!toRoot(skin->bones[b],boneToRoot)) continue;
        const auto meshToAnchor=anchorToRoot.Invert()*boneToRoot*skin->skinData->GetBoneDataSkinToBone(b);
        meshToCanon=rest[i]*convert(meshToAnchor);
        return metahead::invertHairBindFrame(meshToCanon,canonToMesh);
    }
    return false;
}

inline bool HasMatchingPhysicsModel(RE::BSFaceGenModelExtraData* fmd,RE::NiSkinInstance* original) {
    // FSMP takes the first direct geometry of the FMD's original NIF. Cross-check
    // that exact palette, including the slots not represented by FMD.bones.
    for (const auto& child:fmd->m_model->modelMeshData->faceNode->GetChildren()) {
        auto* shape=child ? child->AsGeometry() : nullptr;
        if (!shape) continue;
        auto skin=shape->GetGeometryRuntimeData().skinInstance;
        const auto count=original->skinData->GetBoneCount();
        if (!skin || !skin->skinData || !skin->bones || skin->skinData->GetBoneCount()!=count) return false;
        for (std::uint32_t b=0;b<count;++b)
            if (!skin->bones[b] || skin->bones[b]->name!=original->bones[b]->name) return false;
        return true;
    }
    return false;
}

inline bool BelongsToSkeleton(RE::NiAVObject* bone,RE::NiNode* skeleton) {
    for (;bone;bone=bone->parent) if (bone==skeleton) return true;
    return false;
}

// Vanilla retains model-template bone pointers when the actor lacks custom bones.
// Give those vertices a rest-pose transform that follows this actor's head.
// FSMP bones that have already been attached to the skeleton keep their bindings.
inline bool BindReferenceRestBones(PreparedFacePart& part, RE::BSFaceGenNiNode* face, RE::NiNode* skeleton) {
    auto* skin=part.geometry->GetGeometryRuntimeData().skinInstance.get();
    auto* source=part.sourceGeometry->GetGeometryRuntimeData().skinInstance.get();
    if (!skin || !skin->skinData || !skin->bones || !skin->boneWorldTransforms || skin==source ||
        skin->skinData->GetBoneCount()!=source->skinData->GetBoneCount()) return false;
    for (std::uint32_t i=0; i<skin->skinData->GetBoneCount(); ++i) {
        auto* ref=source->bones[i];
        auto* live=skin->bones[i];
        if (BelongsToSkeleton(live,skeleton)) {
            // An actor-owned pointer can still refer to the wrong bone. Validate
            // the per-index donor name and the actual world-transform pointer.
            const bool validate=part.externalHair || part.modularPhysicsHair;
            if (!validate || IsAuthoredBoneName(live->name,ref->name)) {
                skin->boneWorldTransforms[i]=&live->world;
                continue;
            }
        }
        RE::NiAVObject* anchor=skeleton->GetObjectByName(ref->name);
        if (!anchor && (part.modularPhysicsHair || part.externalHair) && ref && !ref->name.empty()) {
            // A sibling head shape may already have caused FSMP to merge and
            // rename this bone. Use a unique actor-local match, preserving a
            // static rest fallback if multiple previous hair rigs coexist.
            RE::NiAVObject* match=nullptr;
            unsigned count=0;
            auto visit=[&](auto&& self,RE::NiNode* node)->void {
                metahead::forEachActiveChild(node, [&](RE::NiAVObject* child) {
                    if (count>1) return;
                    if (IsAuthoredBoneName(child->name,ref->name)) {match=child;++count;}
                    if (auto* branch=child->AsNode()) self(self,branch);
                });
            };
            visit(visit,skeleton);
            if (count==1) anchor=match;
        }
        if (!anchor) {
            ++part.restFallbackBones;
            RE::NiTransform relative;
            while (ref && !anchor) {
                relative=ref->local*relative;
                ref=ref->parent;
                if (ref && !ref->name.empty()) anchor=skeleton->GetObjectByName(ref->name);
            }
            if (!anchor) return false;
            RE::NiPointer<RE::NiNode> rest{RE::NiNode::Create()};
            if (!rest) return false;
            rest->local=face->world.Invert()*anchor->world*relative;
            face->AttachChild(rest.get(),true);
            anchor=rest.get();
        }
        skin->bones[i]=anchor;
        skin->boneWorldTransforms[i]=&anchor->world;
    }
    skin->rootParent=face;
    return true;
}

// ---------------------------------------------------------------------------
// Scene lighting registration for reference-local head parts (3.5.7).
//
// The game's own single-head-part attach helper (SE 26466 / AE 27061) ends
// with two steps after skinning a freshly built part:
//   1. every shader property in the part references the actor's fade root
//      (BSShaderProperty::fadeNode), and
//   2. ShadowSceneNode::AttachObject(part) registers the geometry with the
//      scene's light and shadow bookkeeping.
// Up to 3.5.6 the framework called only the constructor and skin dispatch of
// that helper. The resulting face, eyes, brows and hair were drawn with the
// directional light alone: no shadow-light occlusion (hair could not shade the
// forehead, the head stayed sunlit inside an archway's shadow) and a visible
// light/colour step at the collar where the vanilla body still received both.
// This block reproduces exactly those two engine steps and takes the parts
// out of the bookkeeping again once they leave the actor's live face node.
//
// Every call happens on the game's main thread (assembly, restore and the
// 350 ms main watchdog). The engine functions only queue the object under the
// scene node's own object-list lock; they are the same calls the game makes.
namespace metahead::scene_lighting {

struct Services {
    using Attach=void(*)(RE::ShadowSceneNode*,RE::NiAVObject*);
    using Detach=void(*)(RE::ShadowSceneNode*,RE::NiAVObject*,bool,bool);
    Attach attach{};
    Detach detach{};
    const char* attachUnavailable="not resolved";
    const char* detachUnavailable="not resolved";
};

inline const Services& Resolve() {
    static const Services services=[] {
        Services out;
        const bool ae=REL::Module::IsAE();
        // Published CommonLib identity for AttachObject. The detach entry sits in the
        // same ShadowSceneNode block; SE 99705 was read from the 1.5.97 image and the
        // AE block keeps the identical order and spacing in every supported library.
        const std::uint64_t attachId=ae ? 106330u : 99696u;
        const std::uint64_t detachId=ae ? 106339u : 99705u;
        const std::uint64_t stateId=ae ? 390951u : 513211u;
        const auto& available=metahead::startup::installedServices;
        if (!available.has(attachId) || !available.has(stateId)) {
            out.attachUnavailable="the address library lacks ShadowSceneNode::AttachObject or BSShaderManager::State";
            out.detachUnavailable=out.attachUnavailable;
            return out;
        }
        const auto attach=REL::ID(attachId).address();
        if (!metahead::startup::readableGameFaceCode(attach,16)) {
            out.attachUnavailable="ShadowSceneNode::AttachObject is not executable game code";
            out.detachUnavailable=out.attachUnavailable;
            return out;
        }
        out.attach=reinterpret_cast<Services::Attach>(attach);
        out.attachUnavailable=nullptr;
        if (!available.has(detachId)) {
            out.detachUnavailable="the address library lacks ShadowSceneNode::DetachObject";
            return out;
        }
        const auto detach=REL::ID(detachId).address();
        DWORD64 imageBase{};
        const auto* entry=RtlLookupFunctionEntry(detach,&imageBase,nullptr);
        const bool entryStart=entry && imageBase==reinterpret_cast<DWORD64>(GetModuleHandleW(nullptr)) &&
                              imageBase+entry->BeginAddress==detach;
        // The detach routine follows AttachObject inside the same compiled block.
        // A different library layout keeps detach disabled; registration still works.
        const bool sameBlock=detach>attach && detach-attach>=0x1000 && detach-attach<=0x1800;
        if (!entryStart || !sameBlock || !metahead::startup::readableGameFaceCode(detach,16)) {
            out.detachUnavailable="ShadowSceneNode::DetachObject layout differs from the supported block";
            return out;
        }
        out.detach=reinterpret_cast<Services::Detach>(detach);
        out.detachUnavailable=nullptr;
        return out;
    }();
    return services;
}

inline RE::ShadowSceneNode* SceneNode() {
    if (!Resolve().attach) return nullptr;
    return RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
}

// Synchronous CPU render-frame counter (`BSGraphics::State::frameCount`, SE 524998 / AE 411479).
// Validated against the Address Library before touching CommonLib's Relocation singleton so a
// missing entry degrades safely to the zero-drop DXGI fallback without aborting startup.
inline std::optional<std::uint32_t> GraphicsStateFrameCount() noexcept {
    static const bool ready=metahead::startup::installedServices.has(REL::Module::IsAE() ? 411479u : 524998u);
    if (!ready) return std::nullopt;
    auto* state = RE::BSGraphics::State::GetSingleton();
    if (!state) return std::nullopt;
    return state->frameCount;
}

inline RE::BSFadeNode* FindFadeRoot(RE::BSFaceGenNiNode* face, RE::NiAVObject* actorRoot) {
    if (actorRoot) if (auto* fade=actorRoot->AsFadeNode()) return fade;
    for (RE::NiAVObject* node=face; node; node=node->parent) if (auto* fade=node->AsFadeNode()) return fade;
    return nullptr;
}

struct Entry {
    RE::NiPointer<RE::BSGeometry> geometry;
    RE::NiPointer<RE::BSFaceGenNiNode> face;
    RE::NiPointer<RE::NiNode> groomGroup;
    RE::FormID owner=0;
    RE::NiPointer<RE::ShadowSceneNode> registeredScene;
};

struct Stats {
    std::size_t registered=0, fadeRoots=0, pendingHidden=0, released=0, detached=0;
};

// Main thread only.
inline std::vector<Entry>& Entries() {
    static std::vector<Entry> entries;
    return entries;
}

inline bool IsLive(const Entry& entry) {
    auto* parent=entry.groomGroup?entry.groomGroup.get():static_cast<RE::NiNode*>(entry.face.get());
    if (!entry.geometry || !entry.face || entry.geometry->parent!=parent) return false;
    auto* actor=entry.owner ? RE::TESForm::LookupByID<RE::Actor>(entry.owner) : nullptr;
    if (!actor || actor->GetFaceNodeSkinned()!=entry.face.get()) return false;
    auto* root=actor->Get3D(false);
    if (!root) return false;
    for (const RE::NiAVObject* node=parent; node; node=node->parent) if (node==root) return true;
    return false;
}

inline bool TryAttach(Entry& entry, RE::ShadowSceneNode* scene) {
    const auto& services=Resolve();
    if (entry.registeredScene || !services.attach || !scene || !entry.geometry || entry.geometry->GetAppCulled()) return false;
    // GetRenderPasses_ShadowMapOrMask dereferences shader->fadeNode without a null check.
    auto* shader=entry.geometry->GetGeometryRuntimeData().shaderProperty.get();
    if (!shader) return false;
    if (!shader->fadeNode) {
        // A head part may become visible before the actor's fade root exists. Re-resolve it for this owner.
        auto* actor=RE::TESForm::LookupByID<RE::Actor>(entry.owner);
        if (!actor || actor->GetFaceNodeSkinned()!=entry.face.get()) return false;
        auto* fade=FindFadeRoot(entry.face.get(),actor->Get3D(false));
        if (!fade) return false;
        shader->fadeNode=fade;
    }
    services.attach(scene,entry.geometry.get());
    entry.registeredScene.reset(scene);
    return true;
}

// Mirror the engine's post-skin steps for each newly built, visible part.
inline Stats Register(RE::FormID owner, RE::BSFaceGenNiNode* face, RE::NiAVObject* actorRoot,
                      const std::vector<RE::BSGeometry*>& parts, bool enabled,RE::NiNode* groomGroup=nullptr) {
    Stats stats;
    if (!face) return stats;
    auto* fade=FindFadeRoot(face,actorRoot);
    auto* scene=enabled ? SceneNode() : nullptr;
    auto& entries=Entries();
    for (auto* geometry:parts) {
        if (!geometry || geometry->parent!=(groomGroup?groomGroup:static_cast<RE::NiNode*>(face))) continue;
        if (auto* shader=geometry->GetGeometryRuntimeData().shaderProperty.get(); shader && fade && shader->fadeNode!=fade) {
            shader->fadeNode=fade;
            ++stats.fadeRoots;
        }
        if (!enabled) continue;
        const bool known=std::any_of(entries.begin(),entries.end(),[&](const Entry& e){return e.geometry.get()==geometry;});
        if (known) continue;
        Entry& entry=entries.emplace_back();
        entry.geometry.reset(geometry);
        entry.face.reset(face);
        entry.groomGroup.reset(groomGroup);
        entry.owner=owner;
        if (TryAttach(entry,scene)) ++stats.registered;
        else ++stats.pendingHidden;
    }
    return stats;
}

// Re-bind restored original parts to the live actor's fade root and scene light list.
inline void ReattachRestored(RE::BSFaceGenNiNode* face, RE::NiAVObject* actorRoot,
                             const std::vector<ActorFaceGraph::Handle>& parts, bool enabled) {
    if (!face) return;
    auto* fade=FindFadeRoot(face,actorRoot);
    auto* scene=enabled ? SceneNode() : nullptr;
    const auto& services=Resolve();
    for (const auto& handle:parts) {
        auto* geometry=handle ? handle->AsGeometry() : nullptr;
        if (!geometry || geometry->parent!=face) continue;
        auto* shader=geometry->GetGeometryRuntimeData().shaderProperty.get();
        if (shader && fade && shader->fadeNode!=fade) shader->fadeNode=fade;
        if (enabled && services.attach && scene && !geometry->GetAppCulled() && shader && shader->fadeNode) {
            services.attach(scene,geometry);
        }
    }
}

// Releases parts that no longer belong to their actor's live face node and
// registers parts that were hidden (helmet, staged physics shell) when built.
inline Stats Sweep(RE::FormID owner=0) {
    Stats stats;
    auto& entries=Entries();
    if (entries.empty()) return stats;
    auto* scene=SceneNode();
    const auto& services=Resolve();
    for (auto it=entries.begin(); it!=entries.end();) {
        if (owner && it->owner!=owner) { ++it; continue; }
        const bool live=IsLive(*it);
        const bool visible=live && !it->geometry->GetAppCulled() &&
            (!it->groomGroup || !it->groomGroup->GetAppCulled());
        if (it->registeredScene && (!visible || it->registeredScene.get()!=scene)) {
            // Detach from the scene which received this shape. During a load
            // ClearSession drops the handles without invoking a resetting scene.
            if (services.detach) {
                services.detach(it->registeredScene.get(),it->geometry.get(),false,false);
                it->registeredScene.reset();
                ++stats.detached;
            } else if (!live || it->registeredScene.get()!=scene) {
                it->registeredScene.reset();
            }
        }
        if (live) {
            if (visible && !it->registeredScene && TryAttach(*it,scene)) ++stats.registered;
            ++it;
            continue;
        }
        if (it->geometry) {
            // The actor root can be released while the queued part lives on.
            if (!it->geometry->parent || (it->groomGroup && !it->groomGroup->parent))
                if (auto* shader=it->geometry->GetGeometryRuntimeData().shaderProperty.get()) shader->fadeNode=nullptr;
        }
        ++stats.released;
        it=entries.erase(it);
    }
    return stats;
}

// Drops all tracked handles during load/new-game/main-menu teardown without
// calling into a ShadowSceneNode that the game is resetting.
inline void ClearSession() {
    auto& entries=Entries();
    for (auto& entry:entries) {
        if (entry.geometry && (!entry.geometry->parent || (entry.groomGroup && !entry.groomGroup->parent))) {
            if (auto* shader=entry.geometry->GetGeometryRuntimeData().shaderProperty.get()) shader->fadeNode=nullptr;
        }
    }
    entries.clear();
}

inline std::size_t Count() { return Entries().size(); }
}
