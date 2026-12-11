#pragma once
#include <array>
#include <cstdint>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>

namespace metahead {
// SSE shader flag bit numbers. FaceGen tint, skinning, model-space normals
// and all geometry-specific flags belong to the destination mesh.
struct ReceiverLightingState {
    static constexpr std::array<unsigned,7> bits{0,57,58,59,40,22,47};
    unsigned mask{};
    float emissive{};
    bool known{},black{};
    bool operator==(const ReceiverLightingState&) const = default;
    static ReceiverLightingState read(std::uint64_t raw,bool black,float multiplier) {
        ReceiverLightingState result{0,multiplier,true,black};
        for (unsigned i=0;i<bits.size();++i) if (raw&(std::uint64_t{1}<<bits[i])) result.mask|=1u<<i;
        return result;
    }
    bool matches(const ReceiverLightingState& target) const {
        return !known || (target.known && target.mask==mask && (!black || !target.black || target.emissive==emissive));
    }
    template<class SetFlag>
    void transfer(const ReceiverLightingState& current,SetFlag set,float& targetEmissive) const {
        if (!known) return;
        for (unsigned i=0;i<bits.size();++i) if ((mask^current.mask)&(1u<<i)) set(bits[i],(mask&(1u<<i))!=0);
        if (black && current.black) targetEmissive=emissive;
    }
    void assumeEquippedCharacterLighting() noexcept {
        // Unequipped BSModelDB body templates do not carry dynamic character
        // lighting (bit 40, index 4) until Skyrim equips them onto a live actor.
        if (known) mask |= (1u << 4u);
    }
    std::uint32_t cacheKey() const { return (mask<<2)|(known?2u:0u)|(black?1u:0u); }
};
// The optional character-rain pass uses bit zero on opaque skin. A missing
// tag on a verified live skin is an observation of the ordinary pass. A tag
// for another surface or an unknown renderer representation is inconclusive.
inline std::optional<bool> skinRainParticipation(bool tagged,bool integerTag,int value,
                                                float alpha,bool blended,bool excluded) noexcept {
    if (tagged && (!integerTag || (value!=0 && value!=1))) return {};
    return tagged && value==1 && std::isfinite(alpha) && alpha>=.999f && !blended && !excluded;
}
enum class SkinOverlayRegion { none, body, face, other };
enum class TorsoSkinSource { live, cached, record };

inline constexpr bool skinTokenEquals(std::string_view value, std::string_view token) noexcept {
    if (value.size() != token.size()) return false;
    for (std::size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        if ((c >= 'A' && c <= 'Z' ? c + ('a'-'A') : c) != token[i]) return false;
    }
    return true;
}

enum class HairNodeRole { surface, anatomicalCollider, helper };

inline constexpr HairNodeRole hairNodeRole(std::string_view name, bool declaredSurface) noexcept {
    if (declaredSurface) return HairNodeRole::surface;
    const auto contains = [name](std::string_view token) {
        for (std::size_t i = 0; i + token.size() <= name.size(); ++i)
            if (skinTokenEquals(name.substr(i, token.size()), token)) return true;
        return false;
    };
    for (auto part : {"colhead", "colbody", "colbreast", "colneck", "colhmini", "colwigmini", "virtualground"})
        if (contains(part)) return HairNodeRole::anatomicalCollider;
    return contains("collision") || contains("virtual") ? HairNodeRole::helper : HairNodeRole::surface;
}

// A hidden proxy weighted only to the character's skeleton belongs to the
// body even if its author calls it a hair collision mesh. Use the donor palette.
template<class BoneName>
bool bodyHairCollider(HairNodeRole role,bool visible,std::size_t count,BoneName name) {
    if (role==HairNodeRole::anatomicalCollider) return true;
    if (visible || count==0 || count>256) return false;
    for (std::size_t i=0;i<count;++i)
        if (!name(i).starts_with("NPC ")) return false;
    return true;
}

inline constexpr bool skinPathHasDirectory(std::string_view path, std::string_view token) noexcept {
    for (auto end = path.find_first_of("/\\"); end != path.npos; end = path.find_first_of("/\\")) {
        if (skinTokenEquals(path.substr(0, end), token)) return true;
        path.remove_prefix(end+1);
    }
    return false;
}

// RaceMenu / NiOverride / SexLab name regular and spell layers REGION [Ovl#] and REGION [SOvl#]
// (occasionally with clone suffixes such as `:0` or `(1)`). Their mesh, bones, neck ring and
// lighting feature can be copies of the torso or original head.
inline constexpr SkinOverlayRegion skinOverlayRegion(std::string_view name) noexcept {
    const auto bracket = name.rfind('[');
    if (bracket == name.npos) return SkinOverlayRegion::none;
    auto slot = name.substr(bracket+1);
    if (skinTokenEquals(slot.substr(0, 4), "sovl")) slot.remove_prefix(4);
    else if (skinTokenEquals(slot.substr(0, 3), "ovl")) slot.remove_prefix(3);
    else return SkinOverlayRegion::none;
    const auto end = slot.find_first_not_of("0123456789");
    if (end == 0 || end == slot.npos || slot[end] != ']') return SkinOverlayRegion::none;
    // Allow optional trailing whitespace or clone suffix (e.g. `:0`, `(1)`) after `]`.
    auto tail = slot.substr(end + 1);
    while (!tail.empty() && (tail.front() == ' ' || tail.front() == '\t')) tail.remove_prefix(1);
    if (!tail.empty() && tail.front() != ':' && tail.front() != '(') return SkinOverlayRegion::none;
    auto region = name.substr(0, bracket);
    const auto last = region.find_last_not_of(" \t");
    if (last != region.npos) region = region.substr(0, last+1);
    region.remove_prefix(region.find_last_of(" \t:/\\")+1);
    if (skinTokenEquals(region, "body")) return SkinOverlayRegion::body;
    if (skinTokenEquals(region, "face") || skinTokenEquals(region, "head") ||
        skinTokenEquals(region, "femalehead") || skinTokenEquals(region, "malehead") ||
        skinTokenEquals(region, "mouth")) return SkinOverlayRegion::face;
    return SkinOverlayRegion::other;
}

inline constexpr bool isOverlayPlaceholder(std::string_view path) noexcept {
    auto file = path.substr(path.find_last_of("/\\")+1);
    return skinTokenEquals(file, "default.dds") || skinTokenEquals(file, "blank.dds") ||
           skinTokenEquals(file, "transparent.dds") || skinTokenEquals(file, "white.dds") ||
           skinTokenEquals(file, "black.dds") || skinTokenEquals(file, "defaultwhite.dds") ||
           skinTokenEquals(file, "defaultblack.dds") || skinTokenEquals(file, "empty.dds") ||
           skinTokenEquals(file, "none.dds") || skinTokenEquals(file, "invisible.dds");
}

inline constexpr bool isOverlaySkinInput(std::string_view node, std::string_view diffuse) noexcept {
    const auto file = diffuse.substr(diffuse.find_last_of("/\\")+1);
    return skinOverlayRegion(node) != SkinOverlayRegion::none ||
           skinPathHasDirectory(diffuse, "overlays") || skinPathHasDirectory(diffuse, "overlay") ||
           skinTokenEquals(file, "blank.dds") || skinTokenEquals(file, "transparent.dds") ||
           skinTokenEquals(file, "defaultwhite.dds") || skinTokenEquals(file, "defaultblack.dds") ||
           (skinPathHasDirectory(diffuse, "effects") && isOverlayPlaceholder(diffuse));
}

inline constexpr bool isOtherBodyPartTexture(std::string_view path) noexcept {
    auto file = path.substr(path.find_last_of("/\\")+1);
    if (skinTokenEquals(file.substr(0,6),"female")) file.remove_prefix(6);
    else if (skinTokenEquals(file.substr(0,4),"male")) file.remove_prefix(4);
    constexpr std::string_view parts[]{"hand","hands","finger","nail","foot","feet","toe","head","face","eye","eyes",
        "brow","mouth","teeth","tongue","hair","beard","scar","bra","glove","boot","helmet","shield","weapon"};
    for (auto part:parts) {
        if (!skinTokenEquals(file.substr(0,part.size()),part)) continue;
        const auto separator = file.size()==part.size() ? '.' : file[part.size()];
        if (separator=='.' || separator=='_' || separator=='-' || (separator>='0' && separator<='9')) return true;
    }
    return false;
}

inline std::string nakedCollarCacheKey(std::string_view normalizedModel,std::uint32_t textureSetId,std::string_view packId) {
    std::string key(normalizedModel);
    key.push_back('\0');
    key.append(std::to_string(textureSetId));
    key.push_back('\0');
    key.append(packId);
    return key;
}

inline constexpr std::string_view relativeSkinResource(std::string_view path) noexcept {
    const auto start=path.find_first_not_of(" /\\");
    if (start==path.npos) return {};
    path.remove_prefix(start);
    for (auto prefix : {"data","textures"}) {
        const auto end=path.find_first_of("/\\");
        if (end!=path.npos && skinTokenEquals(path.substr(0,end),prefix)) path.remove_prefix(end+1);
    }
    return path;
}

inline constexpr bool sameSkinResource(std::string_view left,std::string_view right) noexcept {
    left=relativeSkinResource(left);
    right=relativeSkinResource(right);
    if (left.empty() || left.size()!=right.size()) return false;
    const auto fold=[](char c){ return c=='/' ? '\\' : c>='A' && c<='Z' ? static_cast<char>(c+32) : c; };
    for (std::size_t i=0;i<left.size();++i) if (fold(left[i])!=fold(right[i])) return false;
    return true;
}

inline constexpr bool isEquipmentSurfaceTexture(std::string_view path, bool matchesNakedSkinRecord = false) noexcept {
    bool equipment = false, skin = false;
    for (auto end = path.find_first_of("/\\"); end != path.npos; end = path.find_first_of("/\\")) {
        const auto directory = path.substr(0,end);
        if (skinTokenEquals(directory, "cubemaps") || skinTokenEquals(directory, "cubemap") ||
            skinTokenEquals(directory, "envmaps") || skinTokenEquals(directory, "environment")) return true;
        equipment |= skinTokenEquals(directory, "armor") || skinTokenEquals(directory, "armour") ||
                     skinTokenEquals(directory, "clothes") || skinTokenEquals(directory, "clothing");
        skin |= skinTokenEquals(directory, "skin") || skinTokenEquals(directory, "skins");
        path.remove_prefix(end+1);
    }
    // A garment may ship its actual exposed skin next to its own metal or cloth.
    return equipment && !skin && !matchesNakedSkinRecord && !skinTokenEquals(path.substr(0, 10), "femalebody") &&
           !skinTokenEquals(path.substr(0, 8), "malebody");
}

inline constexpr bool canSupplyTorsoMaterial(bool skinTint, bool decal, bool environmentOrRefraction) noexcept {
    return skinTint && !decal && !environmentOrRefraction;
}

inline constexpr TorsoSkinSource chooseTorsoSkinSource(bool usableLive, bool validCached) noexcept {
    if (usableLive) return TorsoSkinSource::live;
    return validCached ? TorsoSkinSource::cached : TorsoSkinSource::record;
}

// A covered torso provides no contradictory evidence. An exposed torso with
// only one available map can still prove that the previous pair belongs to
// another material. Never combine that old pair with the new visible skin.
inline constexpr bool conflictsWithCachedSkin(std::string_view visible, std::string_view cached,
                                              const void* readyView, const void* cachedView) noexcept {
    return (readyView && cachedView && readyView != cachedView) ||
           (!visible.empty() && !cached.empty() && !sameSkinResource(visible,cached));
}

struct ReceiverSkinTransition {
    bool discardInputs{}, restoreFace{};
};

struct ReceiverSkinOwner {
    std::array<std::uint32_t,5> records{};
    std::string pack;

    ReceiverSkinTransition observe(const std::array<std::uint32_t,5>& nextRecords,
                                   std::string_view nextPack, bool incompleteOtherSkin) {
        const bool discard = records != nextRecords || incompleteOtherSkin;
        const bool changedPack = pack != nextPack;
        records = nextRecords;
        if (changedPack) pack = nextPack;
        return {discard, discard || changedPack};
    }
};

template<class Left,class Right>
bool sameTorsoLighting(const Left& a,const Right& b) {
    return a.specularColor==b.specularColor && a.specularPower==b.specularPower &&
        a.specularColorScale==b.specularColorScale && a.subSurfaceLightRolloff==b.subSurfaceLightRolloff &&
        a.rimLightPower==b.rimLightPower;
}

// Face-only overrides from an external material controller can coexist with body updates.
// On an alias/texture rebind, copy the live values first and change only fields that the donor changed.
template<class Lighting,class Material>
void mergeSkinLighting(const Lighting& donor,const Lighting& previous,Material& target) {
    if (!donor.valid) return;
    if (!previous.valid || donor.specularColor!=previous.specularColor) target.specularColor=donor.specularColor;
    if (!previous.valid || donor.specularPower!=previous.specularPower) target.specularPower=donor.specularPower;
    if (!previous.valid || donor.specularColorScale!=previous.specularColorScale) target.specularColorScale=donor.specularColorScale;
    if (!previous.valid || donor.subSurfaceLightRolloff!=previous.subSurfaceLightRolloff) target.subSurfaceLightRolloff=donor.subSurfaceLightRolloff;
    if (!previous.valid || donor.rimLightPower!=previous.rimLightPower) target.rimLightPower=donor.rimLightPower;
}

// Texture-set records carry skin maps. The scalar lighting values are on the
// selected torso shape. Validate all of them before changing any destination.
template<class Material, class Destination>
bool copyTorsoLighting(const Material& source, Destination& destination) {
    for (float value : {source.specularColor.red, source.specularColor.green, source.specularColor.blue,
                        source.specularPower, source.specularColorScale, source.subSurfaceLightRolloff, source.rimLightPower}) {
        if (!std::isfinite(value) || value < 0.f) return false;
    }
    destination.specularColor = source.specularColor;
    destination.specularPower = source.specularPower;
    destination.specularColorScale = source.specularColorScale;
    destination.subSurfaceLightRolloff = source.subSurfaceLightRolloff;
    destination.rimLightPower = source.rimLightPower;
    return true;
}

// Built-in modular hairstyles attach a standalone scalp overlay (`*_Scalp` / `ScalpDiffuse.dds`)
// 0.0076u over the head skin. Shipped NIFs carry kHairTint + kCastShadows + kZBufferWrite and a
// pre-darkened 85%-opaque diffuse; under GPU hair synthesis and Community Shaders / Open Shaders
// Hair Specular (Marschner HairMode=1 squares baseColor and runs HairSelfShadow beneath hair cards),
// that renders as a solid pitch-black cap. Converting it at runtime to a matte kDefault diffuse
// overlay with cleared kHairTint/kCastShadows/kZBufferWrite keeps kDecal anti-z-fighting while
// letting the actor's real GPU-matched skin show naturally through the crown and hair part.
inline constexpr bool isScalpOverlayMesh(std::string_view nodeName, std::string_view groomScalpNode,
                                         std::string_view diffusePath) noexcept {
    if (!groomScalpNode.empty()) {
        if (nodeName.size() != groomScalpNode.size()) return false;
        bool eq = true;
        for (std::size_t i = 0; i < nodeName.size(); ++i) {
            const char a = (nodeName[i] >= 'A' && nodeName[i] <= 'Z') ? static_cast<char>(nodeName[i] + 32) : nodeName[i];
            const char b = (groomScalpNode[i] >= 'A' && groomScalpNode[i] <= 'Z') ? static_cast<char>(groomScalpNode[i] + 32) : groomScalpNode[i];
            if (a != b) { eq = false; break; }
        }
        return eq;
    }
    if (!diffusePath.empty()) {
        const auto slash = diffusePath.find_last_of("/\\");
        const auto file = (slash == diffusePath.npos) ? diffusePath : diffusePath.substr(slash + 1);
        if (skinTokenEquals(file, "scalpdiffuse.dds")) return true;
    }
    return false;
}

struct ScalpOverlayShaderPolicy {
    static constexpr std::array<unsigned, 3> kClearedFlagBits{ 9u, 18u, 32u }; // kCastShadows, kHairTint, kZBufferWrite
    static constexpr float kMaxSpecularScale = 0.08f;

    static constexpr std::uint64_t clearedFlags(std::uint64_t rawFlags) noexcept {
        for (unsigned bit : kClearedFlagBits) rawFlags &= ~(std::uint64_t{ 1 } << bit);
        return rawFlags;
    }
    static constexpr float clampSpecularScale(float specScale) noexcept {
        return (specScale < 0.0f) ? 0.0f : (specScale > kMaxSpecularScale ? kMaxSpecularScale : specScale);
    }
};

enum class ShadowSurface { face, cards, scalp, collision };

// These bits determine whether the opaque/depth and shadow passes describe the
// same surface. Other bits (character lighting, tint, renderer features) are live.
inline constexpr std::array<unsigned,7> headPassBits{3,8,9,19,31,32,36};
inline constexpr std::uint64_t headPassFlags(std::uint64_t authored, ShadowSurface role) noexcept {
    if (role==ShadowSurface::scalp) return ScalpOverlayShaderPolicy::clearedFlags(authored);
    if (role==ShadowSurface::collision)
        return authored & ~((1ull<<8)|(1ull<<9)|(1ull<<32));
    return authored;
}
}
