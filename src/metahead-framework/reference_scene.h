#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>
#include "skin_surface.h"
#include "studio_safety.h"

namespace metahead {
enum class StudioSceneRole { None, Member, ControlsActor };
constexpr StudioSceneRole ClassifyStudioScene(bool playing, bool stopping, bool scenePackage, bool sceneHeadTrack) {
    if (stopping || (playing && (scenePackage || sceneHeadTrack))) return StudioSceneRole::ControlsActor;
    return playing ? StudioSceneRole::Member : StudioSceneRole::None;
}

enum class StudioPoseMode { Free, Animated, Scene, Paired, Posture, Unavailable };
constexpr StudioPoseMode ClassifyStudioPose(bool unavailable, bool pairedOrExternallyHeld, bool sceneOwnsActor,
                                          bool protectedPosture, bool animationDrivenOrSceneMember) {
    if (unavailable) return StudioPoseMode::Unavailable;
    if (pairedOrExternallyHeld) return StudioPoseMode::Paired;
    if (sceneOwnsActor) return StudioPoseMode::Scene;
    if (protectedPosture) return StudioPoseMode::Posture;
    return animationDrivenOrSceneMember ? StudioPoseMode::Animated : StudioPoseMode::Free;
}
constexpr bool StudioCanHold(StudioPoseMode mode) { return mode == StudioPoseMode::Free; }
constexpr bool StudioCanTurn(StudioPoseMode mode) {
    return mode == StudioPoseMode::Free || mode == StudioPoseMode::Animated;
}

struct NeckStrengthPreview {
    std::uint64_t until = 0;
    void OnEdit(std::uint64_t now, float manualYaw, float manualPitch) noexcept {
        if (std::abs(manualYaw) < .07f && std::abs(manualPitch) < .07f) until = now + 2400;
    }
    float TargetYaw(std::uint64_t now, float manualYaw, bool available) noexcept {
        if (!available || now >= until) until = 0;
        return until ? .56f : manualYaw;
    }
};
constexpr bool StudioCanGuideGaze(StudioPoseMode mode, bool manualTurn) {
    return mode == StudioPoseMode::Free || (mode == StudioPoseMode::Animated && manualTurn);
}

// Keep ownership of the actual model that was changed. A skeleton swap must
// restore that model before taking a lease on its replacement.
template<class Handle>
struct PreviewVisibility {
    Handle node;
    bool previous=false, applied=false;
    void Restore() {
        if (node && node->GetAppCulled()==applied) node->SetAppCulled(previous);
        node.reset();
    }
    template<class Node>
    void Set(Node* next,bool hidden) {
        if (node.get()!=next) {
            Restore();
            if (next) { node.reset(next); previous=next->GetAppCulled(); }
        }
        if (node) { applied=hidden; if (node->GetAppCulled()!=hidden) node->SetAppCulled(hidden); }
    }
};

// Capture each physical root once, even if a camera mod aliases the two views
// or a skeleton rebuild swaps them during the session.
template<class Handle>
struct StudioPlayerModels {
    PreviewVisibility<Handle> body, arms;
    template<class Model>
    void Frame(Model* third, Model* first, bool viewingPlayer) {
        if (first == third) first = nullptr;
        if (body.node.get() != third) body.Restore();
        if (arms.node.get() != first) arms.Restore();
        body.Set(third, !viewingPlayer);
        arms.Set(first, true);
    }
    void Restore() {
        arms.Restore();
        body.Restore();
    }
};

// Capture the framing height on the selected actor, then follow the actor's
// movement without feeding an animated or manually turned head back into the camera.
template<class Point>
struct StudioPortraitPivot {
    Point offset{};
    const void* measuredHead = nullptr;
    unsigned posture = 0;
    float scale = 0;
    bool initialized = false;

    Point Resolve(Point origin, const void* head, Point sampledHead, unsigned currentPosture, float currentScale) {
        if (!initialized || (head && (head != measuredHead || posture != currentPosture || scale != currentScale))) {
            offset = sampledHead - origin;
            measuredHead = head;
            posture = currentPosture;
            scale = currentScale;
            initialized = true;
        }
        return origin + offset;
    }
};

// Compute the world-space action headtrack target matching Studio's left-drag head yaw/pitch.
// Positive headYaw turns counter-clockwise (matching StudioTurnFromAnimation's RotZMat3(yaw));
// positive headPitch tilts upward (+Z).
template<class Point>
inline Point StudioGazeTarget(Point anchor, float actorHeading, float headYaw, float headPitch) noexcept {
    const float lookAz = actorHeading - headYaw;
    const float cosHP = std::cos(headPitch);
    return Point{
        anchor.x + 140.0f * std::sin(lookAz) * cosHP,
        anchor.y + 140.0f * std::cos(lookAz) * cosHP,
        anchor.z + 4.0f + 140.0f * std::sin(headPitch)
    };
}

// The game keeps an action headtrack target until it is replaced or cleared.
// Submit only when ownership starts or the target moves past 0.1 units, and release
// cleanly on closed-eyes preview, synced/sleeping actors, retarget, or Studio close.
// Keep only a comparison token for the AI process, which may be replaced on a scene change.
template<class Point>
struct StudioGaze {
    const void* process = nullptr;
    Point point{};
    bool owned = false;

    template<class Set, class Clear>
    void Update(const void* liveProcess, const Point* next, Set set, Clear clear) {
        if (process != liveProcess) {
            owned = false;
            process = liveProcess;
        }
        if (!liveProcess || !next) {
            if (owned) clear();
            owned = false;
            return;
        }
        const auto dx = next->x - point.x, dy = next->y - point.y, dz = next->z - point.z;
        if (!owned || dx*dx + dy*dy + dz*dz > .01f) {
            set(*next);
            point = *next;
            owned = true;
        }
    }
};

// Follow reference movement immediately. Smooth changes to the measured
// portrait offset (posture, scale, retarget), independently of root motion.
template<class Point>
Point FollowPortraitAnchor(Point previous, Point previousOrigin, Point origin, Point target, float alpha) {
    const auto local = previous - previousOrigin;
    return origin + (local + ((target - origin) - local) * alpha);
}

struct StudioFreezeRoster {
    std::uint64_t next = 0;
    std::size_t size = 0;
    std::uint32_t target = 0;
    bool synced = false;

    bool Due(std::uint64_t now, std::size_t count, std::uint32_t actor, bool paired) {
        if (now < next && count == size && actor == target && paired == synced) return false;
        next = now + 200;
        size = count;
        target = actor;
        synced = paired;
        return true;
    }
};

template<class Handle, class View>
struct StudioPreviewCamera {
    View entry{}, expected{};
    StudioPlayerModels<Handle> models;
    bool openedFirst = false;
    bool openedFree = false;
    bool playerModelNeedsThirdPerson = false;
    unsigned playerWarmup = 0;

    template<class Camera>
    void Open(const Camera& camera) {
        models.Restore();
        entry = expected = camera.Current();
        openedFirst = camera.IsInFirstPerson();
        openedFree = camera.IsInFreeCameraMode();
        playerModelNeedsThirdPerson = openedFirst;
        playerWarmup = 0;
    }
    template<class Camera, class Player>
    bool StartFrame(Camera& camera, Player* player, bool viewingPlayer) {
        if (!player || !player->Get3D(false) || camera.Current()!=expected ||
            !camera.Available() || !camera.Restorable(entry)) {
            models.Restore();
            return false;
        }
        // Capture visibility before a mode switch can replace or hide either model.
        if (player && (!camera.IsInFreeCameraMode() || (viewingPlayer && playerModelNeedsThirdPerson)))
            models.Frame(player->Get3D(false), player->Get3D(true), viewingPlayer);
        if (viewingPlayer && playerModelNeedsThirdPerson) {
            expected = camera.Third();
            camera.Select(expected);
            // The engine advances this state. A nested Update can enter an
            // unrelated camera mod in the middle of its own state transition.
            if (camera.Current()!=expected || !player->Get3D(false) || !camera.Available()) {
                models.Restore();
                return false;
            }
            playerModelNeedsThirdPerson = false;
            playerWarmup = 2;
        }
        if (!viewingPlayer) playerWarmup = 0;
        if (playerWarmup && --playerWarmup) return true;
        if (!camera.IsInFreeCameraMode()) {
            expected = camera.Free();
            camera.Select(expected);
        }
        if (camera.Current()!=expected || !player->Get3D(false) || !camera.Available()) {
            models.Restore();
            return false;
        }
        return true;
    }
    template<class Player>
    bool FinishFrame(Player* player, bool viewingPlayer) {
        if (!player) return false;
        // The game advances the camera once per frame. Reconcile roots that its
        // update or a POV mod replaced, without advancing the camera a second time.
        auto* body = player->Get3D(false);
        auto* arms = player->Get3D(true);
        const bool revealed = !viewingPlayer && ((body && !body->GetAppCulled()) || (arms && !arms->GetAppCulled()));
        models.Frame(body, arms, viewingPlayer);
        return revealed;
    }
    template<class Camera>
    void Close(Camera* camera) {
        models.Restore();
        // Another menu or camera mod may already own the current state.
        if (camera && camera->Current() == expected && expected != entry && camera->Restorable(entry)) {
            camera->Select(entry);
        }
        entry = expected = View{};
    }
};

enum class FacePartMaterial { other, face, eye, hair, skinTint };
enum class FacePalette { native, extendedHair, missingProvider, invalidPack };

// SSE's position is float3 followed by the bitangent X even on meshes without
// VF_FULLPREC. Determine the actual stream layout from the attribute offsets.
inline bool hasSseHairPositions(std::uint64_t desc) {
    const auto flags=desc>>44;
    const auto stride=(desc&15u)*4u;
    if (!(flags&1u) || stride<16u) return false;
    for (unsigned i=1;i<=8;++i) {
        if (!(flags&(std::uint64_t{1}<<i))) continue;
        const auto offset=(desc>>(i*4+2))&0x3cu;
        if (offset<16u || offset>=stride) return false;
    }
    return true;
}

template<class Point>
inline bool readSseHairPosition(const std::uint8_t* stream,Point& point) {
    static_assert(sizeof(Point)==3*sizeof(float));
    std::memcpy(&point,stream,sizeof(point));
    return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
}

template<class Point>
inline void writeSseHairPosition(std::uint8_t* stream,const Point& point) {
    static_assert(sizeof(Point)==3*sizeof(float));
    std::memcpy(stream,&point,sizeof(point));
}

// SSE can give several skin partitions independent buffers for the very same
// position array. Fit each unique surface once and point all of its draws to it.
template<class Point>
std::size_t internHairSurface(std::vector<Point>& points,std::size_t start) {
    const auto count=points.size()-start;
    if (!count) return start;
    for (std::size_t offset=0;offset+count<=start;offset+=count) {
        if (std::memcmp(points.data()+offset,points.data()+start,count*sizeof(Point))==0) {
            points.resize(start);
            return offset;
        }
    }
    return start;
}

template<class Matrix>
bool invertHairBindFrame(const Matrix& forward,Matrix& inverse) {
    const auto& m=forward.m;
    const float scaleSq=m[0][0]*m[0][0]+m[1][0]*m[1][0]+m[2][0]*m[2][0];
    if (!std::isfinite(scaleSq) || scaleSq<1e-10f) return false;
    inverse=Matrix::Identity();
    for (int r=0;r<3;++r) {
        for (int c=0;c<3;++c) inverse.m[r][c]=m[c][r]/scaleSq;
        inverse.m[r][3]=-(m[0][r]*m[0][3]+m[1][r]*m[1][3]+m[2][r]*m[2][3])/scaleSq;
        if (!std::isfinite(inverse.m[r][3])) return false;
    }
    return true;
}

template<class Part>
bool isSelectedHairPart(const std::vector<Part*>& expanded,const Part* part) {
    return std::find(expanded.begin(),expanded.end(),part)!=expanded.end();
}

// FaceGen can refresh the draw stream from its model while a style remains
// installed. A root, midpoint, tip and rotating 1/64 sample catch native
// rewrites without scanning every unchanged strand on every head update.
template<class Point>
bool repairHairDraw(float* draw,const std::vector<Point>& fit,unsigned& phase) {
    if (!draw || fit.empty()) return false;
    const auto changed=[&](std::size_t i) { return std::memcmp(draw+4*i,&fit[i],3*sizeof(float))!=0; };
    bool needsWrite=changed(0) || changed(fit.size()/2) || changed(fit.size()-1);
    for (std::size_t i=phase%64u;!needsWrite && i<fit.size();i+=64) needsWrite=changed(i);
    ++phase;
    if (needsWrite) for (std::size_t i=0;i<fit.size();++i) std::memcpy(draw+4*i,&fit[i],3*sizeof(float));
    return needsWrite;
}

// The fitted vertices already contain their bind-space displacement. When a
// strand rotates, move only the difference between that displaced pivot in
// head space and the same displacement rotated by the simulated joint.
template<class Point, class InverseJointDirection>
Point fittedHairBindTranslation(const Point& rest, const Point& headWorldOffset,
                                const Point& jointLocalOffset, InverseJointDirection toJoint) {
    return rest + (toJoint(headWorldOffset) - jointLocalOffset);
}

// An invalid physics sample leaves the last finite actor-private bind intact.
template<class Point,class InverseJointDirection>
bool updateFittedHairBind(Point& out,const Point& rest,const Point& headWorldOffset,
                          const Point& jointLocalOffset,InverseJointDirection toJoint) {
    const auto next=fittedHairBindTranslation(rest,headWorldOffset,jointLocalOffset,toJoint);
    if (!std::isfinite(next.x*next.x+next.y*next.y+next.z*next.z)) return false;
    out=next;
    return true;
}

inline bool observedHairMotion(float jointDegrees,float jointTravel) {
    return jointDegrees>.5f || jointTravel>.04f;
}

// Compare successive *simultaneous* head and joint samples. A menu pause,
// loading hitch or teleport starts a new continuous observation interval.
struct HairMotionInterval {
    unsigned quietSamples{}, quietSteps{}, drivenSamples{},responseSamples{};
    float quietMaxDegrees{}, quietMaxTravel{};
    float continuousQuietSeconds{},settledMaxDegrees{},settledMaxTravel{};
    unsigned settledSamples{},settledSteps{};

    void observe(float seconds,float headDegrees,float headTravel,float jointDegrees,float jointTravel) {
        if (seconds<.012f || seconds>.35f || !std::isfinite(seconds+headDegrees+headTravel+jointDegrees+jointTravel) ||
            headDegrees>55.f || headTravel>30.f) {
            continuousQuietSeconds=0.f;
            return;
        }
        if (headDegrees<=seconds*3.5f && headTravel<=seconds*1.5f) {
            ++quietSamples;
            quietMaxDegrees=std::max(quietMaxDegrees,jointDegrees);
            quietMaxTravel=std::max(quietMaxTravel,jointTravel);
            const bool largeStep=jointDegrees>1.f || jointTravel>.08f;
            if (largeStep) ++quietSteps;
            continuousQuietSeconds+=seconds;
            if (continuousQuietSeconds>=2.f) {
                ++settledSamples;
                if (largeStep) ++settledSteps;
                settledMaxDegrees=std::max(settledMaxDegrees,jointDegrees);
                settledMaxTravel=std::max(settledMaxTravel,jointTravel);
            }
        } else {
            continuousQuietSeconds=0.f;
            if (headDegrees>seconds*6.f || headTravel>seconds*4.f) {
                ++drivenSamples;
                if (observedHairMotion(jointDegrees,jointTravel)) ++responseSamples;
            }
        }
    }
};

inline bool retryRigidHair(bool retried,bool playerFirstPerson,bool wearsHairArmor,unsigned samples,
                           float headDegrees,float jointDegrees,float jointTravel) {
    return !retried && !playerFirstPerson && !wearsHairArmor && samples>=12 &&
           headDegrees>=8.f && !observedHairMotion(jointDegrees,jointTravel);
}

struct HairRecoveryHistory {
    bool attempted{}, driven{};

    bool request(const HairMotionInterval& interval, bool eligible, bool firstPerson, bool hairArmor,
                 unsigned samples, float headDegrees, float jointDegrees, float jointTravel) {
        if (interval.responseSamples>=2) driven=true;
        if (!eligible || driven || interval.drivenSamples<3 ||
            !retryRigidHair(attempted,firstPerson,hairArmor,samples,headDegrees,jointDegrees,jointTravel))
            return false;
        attempted=true;
        return true;
    }
};

// Validate all selected layers before publishing any draw. The caller holds the
// renderer and all affected skin/position locks through the two passes.
template<class Layers,class Stage,class Publish>
bool fitSelectedHairAssembly(Layers& layers,Stage stage,Publish publish) {
    for (auto& layer:layers) if (!stage(layer)) return false;
    for (auto& layer:layers) publish(layer);
    return true;
}

template<class Point,class Transform>
bool stageHairPositions(const std::vector<Point>& rest,std::vector<Point>& out,Transform transform) {
    if (rest.empty()) return false;
    out.resize(rest.size());
    for (std::size_t i=0;i<rest.size();++i) {
        const auto p=transform(rest[i]);
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return false;
        out[i]=p;
    }
    return true;
}

constexpr FacePalette classifyFacePalette(std::uint32_t bones,bool externalHair,bool hasExtendedProvider) {
    if (bones<=8) return FacePalette::native;
    if (!externalHair) return FacePalette::invalidPack;
    return hasExtendedProvider ? FacePalette::extendedHair : FacePalette::missingProvider;
}

constexpr bool loadedFsmpProvider(bool loadedModule, bool skseRegistration) noexcept {
    return loadedModule && skseRegistration;
}

// Faster HDT-SMP reports its SKSE plugin version in two encodings across generations:
//   - Legacy SKSE64 FSMP 2.x (SE 1.5.97): decimal integer `major * 100000 + minor * 1000 + patch`
//     (e.g., `200500` = `0x00030F34` for v2.5.0, `200501` for v2.5.1 — both verified to ship
//     `BSFaceGenExtraModelData_BoneCount_Code` and full-palette `FMD` head skinning).
//   - CommonLibSSE-NG FSMP 2.5+/3.x/4.x: packed 8.8.12.4 `REL::Version` (`major >= 1` -> `>= 0x01000000`).
constexpr bool hasFsmpExtendedPaletteSupport(std::uint32_t rawVersion) noexcept {
    if (rawVersion == 0u) return false;
    if (rawVersion < 0x01000000u) {
        return rawVersion >= 200500u;
    }
    const std::uint32_t major = (rawVersion >> 24u) & 0xFFu;
    const std::uint32_t minor = (rawVersion >> 16u) & 0xFFu;
    return (major > 2u) || (major == 2u && minor >= 5u);
}

inline bool isFacePartGeometry(std::string_view name,bool matchesRecord,bool hasFaceGenData,
    bool skinned,FacePartMaterial material) {
    // Leave RaceMenu's live paint in the scene. Harvest reads its texture and
    // hides its original shaped surface until this actor's head is restored.
    if (skinOverlayRegion(name) != SkinOverlayRegion::none) return false;
    if (matchesRecord || hasFaceGenData) return true;
    if (!skinned) return false;
    if (material==FacePartMaterial::face || material==FacePartMaterial::eye) return true;
    std::string lower(name);
    for (char& c:lower) if (c>='A' && c<='Z') c=static_cast<char>(c-'A'+'a');
    if (material==FacePartMaterial::hair)
        return lower.starts_with("hair") || lower.starts_with("femalehair") || lower.starts_with("malehair") ||
               lower.starts_with("brow") || lower.starts_with("beard") || lower.starts_with("scalp");
    if (material==FacePartMaterial::skinTint)
        return lower.starts_with("femalehead") || lower.starts_with("malehead");
    return false;
}

inline std::uintptr_t relativeTarget(std::uintptr_t next, const void* operand) {
    std::int32_t delta{};
    std::memcpy(&delta,operand,sizeof(delta));
    return next+delta;
}

template<class EntryCheck>
std::uintptr_t facePartConstructor(std::uintptr_t start,const std::uint8_t* bytes,std::size_t size,
    std::uintptr_t managerSlot,std::uintptr_t shader,EntryCheck validEntry) {
    // Establish the constructor ABI from its caller: manager singleton as 'this',
    // a false fifth argument, and a direct call before the known shader call.
    // Never dispatch to an assumed AE ID or to code found elsewhere in the image.
    std::uintptr_t build{};
    bool sawShader=false;
    for (std::size_t i=0; i+7<size; ++i) {
        if (bytes[i]==0xE8 && relativeTarget(start+i+5,bytes+i+1)==shader) {
            sawShader=build!=0;
            break;
        }
        if (bytes[i]!=0x48 || bytes[i+1]!=0x8B || bytes[i+2]!=0x0D ||
            relativeTarget(start+i+7,bytes+i+3)!=managerSlot) continue;
        constexpr std::uint8_t fifthFalse[]{0xC6,0x44,0x24,0x20,0x00};
        auto end=std::min<std::size_t>(i+48,size);
        bool fifth=false;
        for (std::size_t j=i+7; j+5<=end; ++j) {
            if (std::memcmp(bytes+j,fifthFalse,sizeof(fifthFalse))==0) fifth=true;
            if (bytes[j]!=0xE8) continue;
            const auto target=relativeTarget(start+j+5,bytes+j+1);
            if (fifth) {
                if (build || !validEntry(target)) return 0;
                build=target;
            }
            break;
        }
    }
    return sawShader ? build : 0;
}

template<class Part>
void collectFaceParts(Part* part,std::vector<Part*>& result,unsigned depth=0) {
    if (!part || depth>8 || result.size()>=120 || std::find(result.begin(),result.end(),part)!=result.end()) return;
    result.push_back(part);
    for (auto* extra:part->extraParts) collectFaceParts(extra,result,depth+1);
}
// Strong handles live for one reference and one generation of its skinned face node.
// Only the difference produced by a synchronous, main-thread edit belongs to the lease.
template<class Handle>
struct SceneReceipt {
    std::vector<Handle> original;
    std::vector<Handle> installed;

    static bool contains(const std::vector<Handle>& items, const Handle& node) {
        return std::find(items.begin(),items.end(),node)!=items.end();
    }

    template<class Graph>
    static SceneReceipt difference(Graph& graph,const std::vector<Handle>& before) {
        SceneReceipt receipt;
        const auto after=graph.nodes();
        for (const auto& n:before)
            if (!contains(after,n)) receipt.original.push_back(n);
        for (const auto& n:after)
            if (!contains(before,n)) receipt.installed.push_back(n);
        return receipt;
    }

    template<class Graph>
    void restore(Graph& graph) const {
        for (const auto& node:installed) graph.removeIfAttached(node);
        for (const auto& node:original) graph.restoreIfVacant(node);
    }

    template<class Graph>
    bool present(Graph& graph) const {
        const auto live=graph.nodes();
        return !installed.empty() && std::all_of(installed.begin(),installed.end(),
            [&](const auto& n){ return contains(live,n); });
    }

    template<class Attached>
    bool allInstalledAttached(Attached attached) const {
        return !installed.empty() && std::all_of(installed.begin(),installed.end(),attached);
    }
};

// The game can retain a render-pass reference after a face child leaves the
// scene graph. Hide only previously visible parts retired by this transaction.
template<class Handle>
struct RetiredPartVisibility {
    std::vector<Handle> hidden;
    void reconcile(const std::vector<Handle>& retired) {
        std::erase_if(hidden,[&](const Handle& part) {
            if (!part->parent && std::find(retired.begin(),retired.end(),part)!=retired.end()) return false;
            if (part->GetAppCulled()) part->SetAppCulled(false);
            return true;
        });
        for (const auto& part:retired) {
            if (!part || part->parent || part->GetAppCulled()) continue;
            if (std::find(hidden.begin(),hidden.end(),part)==hidden.end()) hidden.push_back(part);
            part->SetAppCulled(true);
        }
    }
};

template<class Graph, class Apply, class Verify>
bool editReference(Graph& graph,SceneReceipt<typename Graph::Handle>& current,Apply apply,Verify verify) {
    const auto previous=graph.nodes();
    current.restore(graph);
    const auto baseline=graph.nodes();
    if (apply() && verify()) {
        current=SceneReceipt<typename Graph::Handle>::difference(graph,baseline);
        return true;
    }
    // Restores the previous equipped appearance too, if changing packs failed halfway.
    SceneReceipt<typename Graph::Handle>::difference(graph,previous).restore(graph);
    return false;
}

// Engine-faithful active child span for Skyrim's NiTArray<NiPointer<NiAVObject>>.
// Skyrim's NiNode::PerformOp, GetObjectByName, DetachChild and UpdateDownwardPass
// all bound child iteration by free_idx() (clamped by capacity()), never walking
// past free_idx().
template<class Children>
inline std::size_t activeChildSpanBound(const Children& children) noexcept {
    if (!children.begin()) return 0u;
    return std::min<std::size_t>(
        static_cast<std::size_t>(children.free_idx()),
        static_cast<std::size_t>(children.capacity()));
}

template<class Node, class Fn>
inline void forEachActiveChild(Node* node, Fn&& fn) {
    if (!node) return;
    auto& children = node->GetChildren();
    const std::size_t count = activeChildSpanBound(children);
    auto* data = children.begin();
    for (std::size_t i = 0u; i < count; ++i) {
        if (auto* child = data[i].get()) fn(child);
    }
}

// Collect all currently attached live scene objects reachable from `root` under
// Skyrim's active child bound. Dynamic physics hair bones (e.g. Faster HDT-SMP
// 2.5.0 `hdtSSEPhysics_AutoRename_Head_*` cloned bones) MUST NEVER be held via
// owning NiPointer refcounts because FSMP `cleanHead()` calls `DetachChild2(node)`
// followed by an extra `node->DecRef()`, freeing a refcount-2 bone while an
// external NiPointer still points to its fixed-pool address. Track dynamic bones
// strictly as non-owning `const Object*` identities and verify membership in the
// live attached subtree before every dereference.
template<class Node>
struct SubtreeVisit { Node* node; std::size_t depth; };

template<class Object, class Node, class AsNode>
inline void collectActiveSubtreeObjects(Node* root, std::vector<const Object*>& out, AsNode asNode,
                                        std::size_t maxDepth, std::size_t maxObjects, std::vector<SubtreeVisit<Node>>& stack) {
    out.clear();
    stack.clear();
    if (!root || maxObjects == 0u) return;
    stack.reserve(32u);
    out.push_back(static_cast<const Object*>(root));
    stack.push_back({ root, 0u });
    while (!stack.empty() && out.size() < maxObjects) {
        const auto cur = stack.back();
        stack.pop_back();
        if (cur.depth >= maxDepth) continue;
        forEachActiveChild(cur.node, [&](auto* child) {
            if (out.size() >= maxObjects) return;
            out.push_back(static_cast<const Object*>(child));
            if (auto* branch = asNode(child)) {
                stack.push_back({ branch, cur.depth + 1u });
            }
        });
    }
    stack.clear();
}

template<class Object, class Node, class AsNode>
inline void collectActiveSubtreeObjects(Node* root, std::vector<const Object*>& out, AsNode asNode,
                                        std::size_t maxDepth = 32u, std::size_t maxObjects = 2048u) {
    std::vector<SubtreeVisit<Node>> stack;
    collectActiveSubtreeObjects(root, out, asNode, maxDepth, maxObjects, stack);
}

template<class Object>
inline bool containsLiveSceneObject(const std::vector<const Object*>& liveObjects, const Object* candidate) noexcept {
    return candidate != nullptr &&
           std::find(liveObjects.begin(), liveObjects.end(), candidate) != liveObjects.end();
}

template<class Object, class Node, class AsNode>
inline bool isAttachedInActiveSubtree(Node* root, const Object* candidate, AsNode asNode,
                                      std::size_t maxDepth = 32u, std::size_t maxObjects = 2048u) {
    if (!root || !candidate) return false;
    if (static_cast<const Object*>(root) == candidate) return true;
    struct Frame { Node* node; std::size_t depth; };
    std::vector<Frame> stack;
    stack.reserve(32u);
    stack.push_back({ root, 0u });
    std::size_t visited = 1u;
    while (!stack.empty() && visited < maxObjects) {
        const auto cur = stack.back();
        stack.pop_back();
        if (cur.depth >= maxDepth) continue;
        auto& children = cur.node->GetChildren();
        const std::size_t count = activeChildSpanBound(children);
        auto* data = children.begin();
        for (std::size_t i = 0u; i < count && visited < maxObjects; ++i) {
            auto* child = data[i].get();
            if (!child) continue;
            ++visited;
            if (static_cast<const Object*>(child) == candidate) return true;
            if (auto* branch = asNode(child)) {
                stack.push_back({ branch, cur.depth + 1u });
            }
        }
    }
    return false;
}
}
