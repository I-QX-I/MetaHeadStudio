// Include the MSVC formatting headers first for repeatable optimized code generation.
#include "studio_pause.h"
#include "studio_safety.h"
#include "studio_draw_receipt.h"
#include <charconv>
#include <bit>
#include <RE/I/Info.h>
#include <format>
#include <fmt/ranges.h>
// ============================================================================
// MetaHeadFramework.dll (Universal pack/6 + pack/7 Runtime + Studio)
// Universal Skyrim SE (1.5.97) + AE (1.6.x) AddressLibrary Runtime:
//   - Zero Pack-Specific Hardcoding: discovers resource packs and legacy plugin-backed packs
//   - Cross-Pack Modular 3D MetaHuman Grooms (`Hair`, `3D Eyebrows`, `3D Eyelashes`,
//     `3D Beard`) with Canonical `k=4` Surface-Delta Live Conforming & Dual Tinting
//   - Per-Savegame SKSE Cosave Persistence (`'MHFW'` / `'ACT7'`, `'ACT6'`-compatible)
//     with FormID Remapping & Clean Per-Actor `origHeadPartRefs` Backup
//   - Clean Bare Skin + Live 4-Layer Pore-Preserving GPU Fine Makeup & RaceMenu Overlays
//   - Universal Seamless Neck Junction (`SO(3)` Collar Slope + AVX2 Biharmonic Welder)
//   - Closed-Armor Base Torso Skin Resolver (`TESObjectARMA` Slot 32 VFS + Cached SRVs) +
//     `Slot 31 kHair` Headgear Policy & `MH_AccSocket` 3D Accessory Fitting
//   - Custom Studio Trigger Hotkey (`StudioSettings.ini`) + 3-Point Rotating Stage Rig
// ============================================================================

#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include "skin_try_lock.h"

#include <windows.h>
#include <psapi.h>
#include <d3d11.h>
#include "studio_shader_stages.h"
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include <shlobj.h>
#include "private_diagnostics.h"

#include <imgui.h>
#include <backends/imgui_impl_dx11.h>
#include <skse_menu_framework/API.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <sstream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "framework_state.h"
#include "studio_geometry_preparation.h"
#include "asset_stream.h"
#include "gameplay_frame_window.h"
#include "actor_sync_schedule.h"
#include "collar_partitions.h"
#include "neck_pose_stream.h"
#include "fitted_collar.h"
#include "neck_vertex_upload.h"
#include "face_detail_texture.h"
#include "skin_texture_source.h"
#include "advanced_skin_cache.h"
#include "runtime_plugin_host.h"
#include "studio_luxury_ui.h"
#include "studio_pointer.h"
#include "studio_gamepad.h"
#include <SKSE/InputMap.h>
#include <REX/W32/XINPUT.h>
#include "studio_callbacks.h"
#include "stage_portrait.h"
#include "extension_catalog.h"
#include "papyrus_bridge.h"
#include <utility>

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

#include "reference_engine.h"
#include "face_membership_hint.h"
#include "portrait_light_scene.h"
#include "headwear_fit.h"
#include "neck_flight_sample.h"
#include "face_vertex_guard.h"
#include "receiver_rim.h"

namespace {

// Reverse-engineered `BetterThirdPersonSelection.dll` (`v0.9.0`) `BTPS_API` vtable
class IBtpsApiV1 {
public:
    virtual bool GetBTPS_Enabled() = 0;
    virtual bool GetWidgetShown() = 0;
    virtual void ShowSelectionWidget(std::string key) = 0;
    virtual void HideSelectionWidget(std::string key) = 0;
    virtual void GetWidgetPos2D(float& x, float& y) = 0;
    virtual void GetWidgetPos3D(double& x, double& y, double& z) = 0;
    virtual void StartFadeIn() = 0;
    virtual void StartFadeOut() = 0;
    virtual void FadeOutInstant() = 0;
    virtual void FadeInInstant() = 0;
};
using RequestBtpsApiFn = void* (*)(unsigned int a_version);

metahead::DiagnosticLog g_log;
bool g_gogDiagnosticPath=false;
const SKSE::TaskInterface*      g_tasks = nullptr;
metahead_fw::FrameworkConfig    g_cfg;
metahead_fw::MultiPackRegistry  g_registry;
metahead_fw::StudioUiStateBridge g_uiBridge;
IBtpsApiV1*                     g_btpsApi = nullptr;
bool                            g_btpsQueried = false;

metahead_sdk::StudioActions g_extensionActions;
metahead_sdk::StudioEvents g_extensionEvents;
metahead_sdk::SessionEvents g_extensionSession;
std::atomic<bool> g_cancelPendingOpen{false};
std::atomic<bool> g_renderSuspended{false};
std::atomic<bool>          g_gameReady{ false };
std::atomic<std::uint32_t> g_loadedMetaHeadCount{0};
// FaceGen can run on scene workers. These totals measure elapsed CPU-side scopes,
// including engine waits, and must not be subtracted from presented frame time.
using CrowdClock=std::chrono::steady_clock;
struct CrowdCounters {
    std::atomic<std::uint64_t> syncNs{}, nativeFaceNs{}, pluginFaceNs{};
    std::atomic<unsigned> syncs{}, mountedHits{}, facePasses{}, skinComposes{};

    metahead::CrowdWork take() {
        constexpr auto order=std::memory_order_relaxed;
        // The single main thread consumes monotonically increasing totals. Loads
        // keep idle frames from taking exclusive ownership of worker cache lines.
        auto delta=[&](const auto& counter,auto& previous) {
            const auto current=counter.load(order);
            return current-std::exchange(previous,current);
        };
        return {delta(syncNs,last.syncNs),delta(nativeFaceNs,last.nativeFaceNs),delta(pluginFaceNs,last.pluginFaceNs),
            delta(syncs,last.syncs),delta(mountedHits,last.mountedHits),delta(facePasses,last.facePasses),delta(skinComposes,last.skinComposes)};
    }
private:
    metahead::CrowdWork last{};
} g_crowdCounters;

auto CrowdNanoseconds(CrowdClock::duration duration) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
}
std::atomic<unsigned>      g_sceneRefreshFlags{0};
std::atomic<std::uint64_t> g_epoch{ 1 };
std::atomic<bool>          g_fsmpPresent{ false };
const SKSE::LoadInterface* g_skseLoad=nullptr;
bool g_fsmpExtendedPalette=false;
std::atomic<bool>          g_smfRegistered{ false };
std::uint64_t              g_nextMainWatchdogMs = 0;
std::uint64_t              g_postMenuResyncDeadlineMs = 0;
metahead_fw::RaceMenuSuspendGate g_raceMenuGate;

inline bool IsRaceSexMenuOpen(RE::UI* ui) noexcept {
    return ui && (ui->IsMenuOpen("RaceSex Menu") || ui->IsMenuOpen("RaceMenu"));
}

// Studio UI state & lock-free Main-Thread transition flags (ZERO `RE::IMenu` / `BSJobs` worker deadlocks!)
std::atomic<bool>          g_studioOpen{ false };
std::atomic<std::uint64_t> g_studioMainFrames{0};
std::atomic<std::uint64_t> g_drawnStudioSession{0};
std::atomic<std::uint64_t> g_successfulDraws{0};
metahead_fw::StudioFrameQueue g_studioFrames;
metahead::StudioOpenGate g_openGate;
metahead::StudioDrawWatch g_drawWatch;
std::uint64_t g_previousDrawCount=0;
std::atomic<bool>          g_wantToggleStudio{ false };
std::atomic<bool>          g_wantOpenStudio{ false };
std::atomic<bool>          g_wantCloseStudio{ false };
std::atomic<bool>          g_wantDiagCapture{ false };
std::atomic<bool>          g_imguiWantTextInput{ false };
std::string                g_vfsWarningZh;
std::string                g_vfsWarningEn;

// Exact SE+AE binary layout of `RE::BSFaceGenBaseMorphExtraData` (`sizeof == 0x28`)
struct BSFaceGenBaseMorphExtraDataLayout : public RE::NiExtraData {
    RE::NiPoint3* vertexData;       // 18
    std::uint32_t modelVertexCount; // 20
    std::uint32_t vertexCount;      // 24
};
static_assert(sizeof(BSFaceGenBaseMorphExtraDataLayout) == 0x28);

struct RendererLockGuard {
    RE::BSGraphics::Renderer* r;
    explicit RendererLockGuard(RE::BSGraphics::Renderer* renderer) : r(renderer) {
        if (r) r->Lock();
    }
    ~RendererLockGuard() {
        if (r) r->Unlock();
    }
    RendererLockGuard(const RendererLockGuard&) = delete;
    RendererLockGuard& operator=(const RendererLockGuard&) = delete;
};



struct ScrapFacegenMaterialDeleter {
    void operator()(RE::BSLightingShaderMaterialFacegen* p) const noexcept {
        if (p) {
            p->~BSLightingShaderMaterialFacegen();
            RE::MemoryManager::GetSingleton()->GetThreadScrapHeap()->Deallocate(p);
        }
    }
};

struct ScrapTintMaterialDeleter {
    void operator()(RE::BSLightingShaderMaterialFacegenTint* p) const noexcept {
        if (p) {
            p->~BSLightingShaderMaterialFacegenTint();
            RE::MemoryManager::GetSingleton()->GetThreadScrapHeap()->Deallocate(p);
        }
    }
};

struct ScrapEyeMaterialDeleter {
    void operator()(RE::BSLightingShaderMaterialEye* p) const noexcept {
        if (p) {
            p->~BSLightingShaderMaterialEye();
            RE::MemoryManager::GetSingleton()->GetThreadScrapHeap()->Deallocate(p);
        }
    }
};

struct ScrapGroomMaterialDeleter {
    void operator()(RE::BSLightingShaderMaterialBase* p) const noexcept {
        if (p) {
            p->~BSLightingShaderMaterialBase();
            RE::MemoryManager::GetSingleton()->GetThreadScrapHeap()->Deallocate(p);
        }
    }
};

std::string ToLowerASCII(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool ContainsCI(std::string_view hay, std::string_view needle) {
    return ToLowerASCII(hay).find(ToLowerASCII(needle)) != std::string::npos;
}

static const char* SkinTextureName(const RE::NiPointer<RE::NiSourceTexture>& texture) {
    return texture && !texture->name.empty() ? texture->name.c_str() : "";
}

static RE::BGSTextureSet* NakedTorsoTextureSet(RE::Actor* actor) {
    auto* npc=actor->GetActorBase();
    auto* race=actor->GetRace();
    if (!race && npc) race=npc->race;
    auto* armor=npc && npc->skin ? npc->skin : (race ? race->skin : nullptr);
    if (!race || !armor) return nullptr;
    const auto sex=npc && npc->GetSex()==RE::SEX::kMale ? RE::SEXES::kMale : RE::SEXES::kFemale;
    const auto slot=RE::BGSBipedObjectForm::BipedObjectSlot::kBody;
    if (auto* addon=armor->GetArmorAddonByMask(race,slot); addon && addon->skinTextures[sex]) return addon->skinTextures[sex];
    for (auto* addon:armor->armorAddons)
        if (addon && addon->HasPartOf(slot) && addon->IsValidRace(race) && addon->skinTextures[sex]) return addon->skinTextures[sex];
    return nullptr;
}

using SkinMapSlot = RE::BSTextureSet::Textures::Texture;

std::atomic_bool g_receiverSlotsObserved{false};
bool g_receiverFactoryAvailable=false;
bool HasSkinRendererModule() {
    // Character evaluation starts after SKSE plugin loading.
    static const bool present=GetModuleHandleW(L"CommunityShaders.dll") || GetModuleHandleW(L"OpenShaders.dll");
    return present;
}

bool HasAdvancedSkinRenderer() {
    if (!g_receiverFactoryAvailable) return false;
    return HasSkinRendererModule() || g_receiverSlotsObserved.load(std::memory_order_relaxed);
}

std::string DeclaredSkinPath(RE::BSTextureSet* set,SkinMapSlot slot,const char* otherwise="") {
    const char* value=set ? set->GetTexturePath(slot) : nullptr;
    return metahead::advanced::texturePath(value && *value ? value : otherwise);
}

metahead::advanced::CompanionMaps DeclaredSkinCompanions(RE::BSTextureSet* set) {
    return {DeclaredSkinPath(set,SkinMapSlot::kEnvironment),DeclaredSkinPath(set,SkinMapSlot::kMultilayer)};
}

metahead::advanced::ReadAt OpenReceiverTexture(const std::string& relative) {
    if (relative.empty()) return {};
    auto resource=std::make_shared<RE::BSResourceNiBinaryStream>(relative.c_str());
    if (!resource->good() || !resource->stream) return {};
    return [resource=std::move(resource),pos=std::uint64_t{0}](std::uint64_t offset,std::uint8_t* dst,std::size_t length) mutable {
        if (offset!=pos) {
            if (resource->stream->DoSeek(offset,RE::BSResource::SeekMode::kSet,pos)!=RE::BSResource::ErrorCode::kNone || pos!=offset) return false;
        }
        while (length) {
            std::uint64_t got=0;
            if (resource->stream->DoRead(dst,length,got)!=RE::BSResource::ErrorCode::kNone || !got || got>length) return false;
            length-=static_cast<size_t>(got); pos+=got; dst+=got;
        }
        return true;
    };
}

RE::NiPointer<RE::BSTextureSet> ReceiverTextureSet(RE::BSTextureSet* original,const std::string& alias) {
    if (alias.empty() || !g_receiverFactoryAvailable) return {};
    static const auto entry=[]()->std::uintptr_t {
        const auto file=metahead::startup::versionOf(REL::Module::get().version());
        const auto address=REL::ID(metahead::startup::textureSetService(file)).address();
        return metahead::startup::readableGameFaceCode(address,16) ? address : 0;
    }();
    if (!entry) return {};
    RE::NiPointer<RE::BSShaderTextureSet> result;
    if (REL::Module::IsSE()) {
        // The SE SDK factory zeroes memory before checking the allocation.
        auto* memory=RE::malloc<RE::BSShaderTextureSet>();
        if (!memory) return {};
        std::memset(static_cast<void*>(memory),0,sizeof(*memory));
        using Ctor=RE::BSShaderTextureSet*(*)(RE::BSShaderTextureSet*);
        result.reset(reinterpret_cast<Ctor>(entry)(memory));
    } else result.reset(RE::BSShaderTextureSet::Create());
    if (!result) return {};
    if (original) {
        for (unsigned i=0;i<SkinMapSlot::kTotal;++i) {
            auto slot=static_cast<SkinMapSlot>(i);
            if (slot==SkinMapSlot::kEnvironment || slot==SkinMapSlot::kMultilayer || slot==SkinMapSlot::kSpecular) continue;
            if (const char* path=original->GetTexturePath(slot);path && *path) result->SetTexturePath(slot,path);
        }
    }
    result->SetTexturePath(SkinMapSlot::kSpecular,alias.c_str());
    const auto prefix=alias.substr(0,alias.size()-6);
    result->SetTexturePath(SkinMapSlot::kEnvironment,(prefix+"_rfaos.dds").c_str());
    result->SetTexturePath(SkinMapSlot::kMultilayer,(prefix+"_wet.dds").c_str());
    return RE::NiPointer<RE::BSTextureSet>(result.get());
}

void BindReceiverSet(RE::BSLightingShaderMaterialFacegen& material,RE::BSTextureSet* set,const std::string& alias,RE::FormID wearer) {
    if (!set) return;
    material.textureSet.reset(set);
    // Renderers cache companion textures by material hash. Include the profile
    // in the engine's own material CRC even for otherwise identical face clones.
    const auto hash=metahead::advanced::hashBytes({reinterpret_cast<const std::uint8_t*>(alias.data()),alias.size()});
    const auto seed=static_cast<std::uint32_t>(hash^(hash>>32)) ^ (wearer*0x9E3779B1u);
    const auto crc=material.ComputeCRC32(0)^seed;
    material.hashKey=crc ? crc : (seed ? seed : 1);
}

void InstallReceiverMaterial(RE::BSLightingShaderProperty& prop,RE::BSLightingShaderMaterialFacegen& replacement,
                             RE::BSTextureSet* privateSet) {
    const auto privateHash=replacement.hashKey;
    auto* previous=prop.material;
    prop.SetMaterial(&replacement,true);
    // SetMaterial may install an engine clone. Only finish the new private material.
    if (privateSet && prop.material && prop.material!=previous &&
            prop.material->GetFeature()==RE::BSShaderMaterial::Feature::kFaceGen) {
        auto* installed=static_cast<RE::BSLightingShaderMaterialFacegen*>(prop.material);
        if (installed->textureSet.get()!=privateSet) installed->textureSet.reset(privateSet);
        installed->hashKey=privateHash;
    }
}

static const char* SkinMapName(const RE::BSLightingShaderMaterialBase& material, SkinMapSlot slot,
                               const RE::NiPointer<RE::NiSourceTexture>& texture) {
    const char* name = SkinTextureName(texture);
    if (*name || !material.textureSet) return name;
    const char* authored = material.textureSet->GetTexturePath(slot);
    return authored ? authored : "";
}

static bool IsReceiverSkinMap(std::string_view path, const RE::BGSTextureSet* record,SkinMapSlot slot) {
    return record && !record->textures[slot].textureName.empty() &&
        metahead::sameSkinResource(path,record->textures[slot].textureName.c_str());
}

static bool NonSkinMap(std::string_view path, bool fromSkinRecord = false) {
    return metahead::isOverlaySkinInput({}, path) || metahead::isEquipmentSurfaceTexture(path,fromSkinRecord);
}

static bool NonSkinDetailMap(std::string_view path, bool fromSkinRecord = false) {
    // Real skin can intentionally use a flat black or white gloss/soft-light map.
    return metahead::skinPathHasDirectory(path,"overlay") || metahead::skinPathHasDirectory(path,"overlays") ||
           metahead::isEquipmentSurfaceTexture(path,fromSkinRecord);
}

static RE::BSLightingShaderMaterialFacegenTint* TorsoSkinMaterial(RE::BSLightingShaderProperty* prop, const RE::BGSTextureSet* record) {
    if (!prop || !prop->material || !std::isfinite(prop->alpha) || prop->alpha<.999f) return nullptr;
    using Flag = RE::BSShaderProperty::EShaderPropertyFlag;
    const bool skinTint = prop->material->GetType() == RE::BSShaderMaterial::Type::kLighting &&
                          prop->material->GetFeature() == RE::BSShaderMaterial::Feature::kFaceGenRGBTint;
    if (!metahead::canSupplyTorsoMaterial(skinTint, prop->flags.any(Flag::kDecal, Flag::kDynamicDecal),
            prop->flags.any(Flag::kEnvMap, Flag::kRefraction, Flag::kTempRefraction))) return nullptr;
    auto* material = static_cast<RE::BSLightingShaderMaterialFacegenTint*>(prop->material);
    const auto* normal=SkinMapName(*material,SkinMapSlot::kNormal,material->normalTexture);
    const auto* spec=SkinMapName(*material,SkinMapSlot::kSpecular,material->specularBackLightingTexture);
    const auto* soft=SkinMapName(*material,SkinMapSlot::kSubsurfaceTint,material->rimSoftLightingTexture);
    if (NonSkinMap(normal,IsReceiverSkinMap(normal,record,SkinMapSlot::kNormal)) ||
        NonSkinDetailMap(spec,IsReceiverSkinMap(spec,record,SkinMapSlot::kSpecular)) ||
        NonSkinDetailMap(soft,IsReceiverSkinMap(soft,record,SkinMapSlot::kSubsurfaceTint))) return nullptr;
    return material;
}

const RE::BSFixedString& CharacterRainTag() {
    static const RE::BSFixedString tag("OpenShadersCharacterRainSurface");
    return tag;
}

std::optional<bool> ReadCharacterRain(RE::Actor* actor, RE::BSGeometry* skin) {
    if (!HasSkinRendererModule() || !actor || !skin || !skin->parent || skin->GetUserData()!=actor) return {};
    auto* entry=skin->GetExtraData(CharacterRainTag());
    auto* flag=entry ? netimmerse_cast<RE::NiIntegerExtraData*>(entry) : nullptr;
    auto* lighting=skin->lightingShaderProp_cast();
    if (!lighting || !lighting->material) return {};
    const auto& alpha=skin->GetGeometryRuntimeData().alphaProperty;
    using Flag=RE::BSShaderProperty::EShaderPropertyFlag;
    const bool excludesRain=lighting->flags.any(Flag::kHairTint,Flag::kRefraction,Flag::kTempRefraction) ||
        lighting->material->GetFeature()==RE::BSShaderMaterial::Feature::kHairTint;
    return metahead::skinRainParticipation(entry!=nullptr,flag!=nullptr,flag ? flag->value : 0,
        lighting->alpha,alpha && alpha->GetAlphaBlending(),excludesRain);
}

// Only the renderer classification is copied. Its per-draw wetness buffer still
// resolves the owning reference, stamina, water level and exposure itself.
void MatchCharacterRain(RE::Actor* actor, RE::BSGeometry* head, std::optional<bool> participate) {
    if (!participate || !actor || !head || !head->parent || head->GetUserData()!=actor) return;
    RendererLockGuard guard(RE::BSGraphics::Renderer::GetSingleton());
    const auto& key=CharacterRainTag();
    auto* entry=head->GetExtraData(key);
    auto* flag=entry ? netimmerse_cast<RE::NiIntegerExtraData*>(entry) : nullptr;
    const int desired=*participate ? 1 : 0;
    if ((entry && (!flag || (flag->value!=0 && flag->value!=1))) || (flag ? flag->value : 0)==desired) return;
    // Extra data may be shared by cloned NiObjects. Replace the reference-local
    // entry instead of changing the donor or the model template in place.
    RE::NiPointer<RE::NiIntegerExtraData> saved(flag);
    RE::NiPointer<RE::NiIntegerExtraData> next;
    if (desired) {
        next.reset(RE::NiIntegerExtraData::Create(key,desired));
        if (!next) return;
    }
    if (saved && !head->RemoveExtraData(saved.get())) return;
    if (next && !head->AddExtraData(next.get()) && saved) head->AddExtraData(saved.get());
}

void NotifyUser(const std::string& msg) {
    if (g_log) g_log->info("[UI] {}", msg);
    RE::SendHUDMessage::ShowHUDMessage(msg.c_str());
    if (auto* c = RE::ConsoleLog::GetSingleton()) {
        c->Print("%s", msg.c_str());
    }
}

const fs::path& GameInstallDirectory() {
    static const fs::path directory=[] {
        std::wstring name(MAX_PATH,L'\0');
        while (name.size()<=32768) {
            const auto used=GetModuleFileNameW(nullptr,name.data(),static_cast<DWORD>(name.size()));
            if (!used) break;
            if (used<name.size()) return fs::path(name.substr(0,used)).parent_path();
            if (name.size()==32768) break;
            name.resize(std::min<std::size_t>(32768,name.size()*2));
        }
        std::error_code ec;
        return fs::current_path(ec);
    }();
    return directory;
}

const fs::path& GetUserPresetDirectory() {
    static const auto directory=GameInstallDirectory() / "Data" / "SKSE" / "Plugins" / "MetaHeadUser";
    return directory;
}

const metahead_fw::StudioSettingsPaths& GetStudioSettingsPaths() {
    static const auto paths=[] {
        PWSTR local=nullptr;
        fs::path userDir;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&local))) userDir=local;
        CoTaskMemFree(local);
        return metahead_fw::StudioSettingsPaths{GetUserPresetDirectory() / L"StudioSettings.ini",
            metahead_fw::StudioUserSettingsFile(userDir,GameInstallDirectory())};
    }();
    return paths;
}

// Explicitly enabled support trace. One small file per game installation, no
// character names, paths, load order, identifiers, save contents or key history.
void TraceStudio(const char* phase, bool restart=false) noexcept {
    if (!g_cfg.traceStudioOpen) return;
    try {
        const auto dir=GetStudioSettingsPaths().user.parent_path();
        if (dir.empty()) return;
        std::error_code ec;
        fs::create_directories(dir,ec);
        if (ec) return;
        const auto path=dir / "StudioOpen.txt";
        if (!restart && fs::file_size(path,ec)>8192 && !ec) return;
        std::ofstream out(path, std::ios::binary | (restart?std::ios::trunc:std::ios::app));
        if (restart) out<<"MetaHead "<<MHS_VERSION_STRING<<" game "<<REL::Module::get().version().string(".")
                       <<" preserve_camera="<<g_cfg.preserveCamera<<" btps_opt_in="<<g_cfg.enableBtps<<" extensions="<<g_cfg.enableStudioExtensions<<'\n';
        out<<GetTickCount64()<<' '<<phase<<'\n';
    } catch (...) {} // Support output is always optional, including on read-only profiles.
}

fs::path GetUserCustomMakeupDirectory() {
    return GetUserPresetDirectory() / "CustomMakeup";
}

std::vector<fs::path> GetCustomMakeupSearchDirectories() {
    std::vector<fs::path> dirs;
    wchar_t exeBuf[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exeBuf, MAX_PATH) > 0) {
        const fs::path dataDir = fs::path(exeBuf).parent_path() / "Data";
        dirs.push_back(dataDir / "textures" / "MetaHeadMakeup");
    } else {
        dirs.emplace_back("Data/textures/MetaHeadMakeup");
    }
    dirs.push_back(GetUserCustomMakeupDirectory());
    return dirs;
}

metahead_fw::MicroSpinLock               g_vfsReadableLock;
std::unordered_map<std::string, uint8_t> g_vfsReadableCache;

bool IsVirtualAssetReadable(const std::string& relDataPath) noexcept {
    if (relDataPath.empty()) return false;
    std::string norm;
    norm.reserve(relDataPath.size());
    for (char ch : relDataPath) {
        norm.push_back(ch == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    constexpr std::string_view kDataPfx = "data\\";
    if (norm.starts_with(kDataPfx)) {
        norm.erase(0, kDataPfx.size());
    }
    {
        metahead_fw::MicroSpinLockGuard g(g_vfsReadableLock);
        auto it = g_vfsReadableCache.find(norm);
        if (it != g_vfsReadableCache.end()) {
            return it->second != 0u;
        }
    }
    RE::BSResourceNiBinaryStream stream(norm.c_str());
    const bool ok = stream.good() && stream.stream != nullptr;
    {
        metahead_fw::MicroSpinLockGuard g(g_vfsReadableLock);
        g_vfsReadableCache[norm] = ok ? 1u : 0u;
    }
    return ok;
}

bool IsHeadPartModelReadableInVfs(const RE::BGSHeadPart* part, std::string* outCheckedRelPath = nullptr) noexcept {
    if (!part) return false;
    const char* rawMdl = part->model.c_str();
    if (!rawMdl || rawMdl[0] == '\0') return false;
    std::string p(rawMdl);
    std::replace(p.begin(), p.end(), '/', '\\');
    constexpr std::string_view kDataPfx = "data\\";
    if (p.size() >= kDataPfx.size() &&
        metahead_fw::MultiPackRegistry::EqualsCI(std::string_view(p.data(), kDataPfx.size()), kDataPfx))
    {
        p.erase(0, kDataPfx.size());
    }
    constexpr std::string_view kMeshPfx = "meshes\\";
    if (p.size() < kMeshPfx.size() ||
        !metahead_fw::MultiPackRegistry::EqualsCI(std::string_view(p.data(), kMeshPfx.size()), kMeshPfx))
    {
        p.insert(0, "meshes\\");
    }
    if (outCheckedRelPath) *outCheckedRelPath = p;
    return IsVirtualAssetReadable(p);
}

fs::path GetUserPortraitsDirectory() {
    return GetUserPresetDirectory() / "Portraits";
}

fs::path GetUserHairFitsDirectory() {
    return GetUserPresetDirectory() / "HairFits";
}

metahead_fw::MicroSpinLock g_portraitReqLock;
struct PortraitRequest {
    std::string pack;
    std::uint32_t actor{};
    std::uint64_t session{};
    float stageCenter{};
};
struct PortraitResult {
    PortraitRequest request;
    metahead_fw::StagePortrait image;
};
std::optional<PortraitRequest> g_pendingPortrait;
std::optional<PortraitResult> g_completedPortrait;

template<class Receive>
bool ReadVirtualResource(const std::string& relDataPath, RE::BSResource::Stream& stream, Receive receive) {
    const std::size_t limit = relDataPath.ends_with(".ini") ? 256u*1024u :
        relDataPath.ends_with("pack.json") ? 4u*1024u*1024u : 128u*1024u*1024u;
    const auto read = [&](std::uint8_t* buffer, std::size_t request, std::uint64_t& got) {
        return stream.DoRead(buffer,request,got) == RE::BSResource::ErrorCode::kNone;
    };
    const auto result = receive(read, stream.totalSize, limit);
    if (result == metahead_fw::AssetRead::tooLarge && g_log)
        g_log->warn("ReadVirtualAssetBytes aborted: '{}' exceeded a read bound", relDataPath);
    return result == metahead_fw::AssetRead::complete;
}

bool ReadVirtualAssetBytes(const std::string& path, std::vector<std::uint8_t>& bytes) {
    bytes.clear();
    RE::BSResourceNiBinaryStream source(path.c_str());
    if (!source.good() || !source.stream) return false;
    return ReadVirtualResource(path, *source.stream, [&](auto& read, std::uint64_t hint, std::size_t limit) {
        return metahead_fw::readAssetStream(bytes, hint, read, limit);
    });
}

bool InspectVirtualAsset(const std::string& path, metahead_fw::AssetInspection& info) {
    info = {};
    RE::BSResourceNiBinaryStream source(path.c_str());
    if (!source.good() || !source.stream) return false;
    auto& stream = *source.stream;
    // Both published vtable identities belong to BSResource::LooseFileStream.
    // A wrapped or compressed provider always takes the ordinary complete-read path.
    static const auto looseTables = [] {
        std::array<std::uintptr_t,2> tables{};
        const bool ae = REL::Module::IsAE();
        const std::array<std::uint64_t,2> ids{ae ? 237050u : 285903u, ae ? 237052u : 0u};
        for (std::size_t i=0; i<ids.size(); ++i)
            if (ids[i] && metahead::startup::installedServices.has(ids[i])) tables[i]=REL::ID(ids[i]).address();
        return tables;
    }();
    const auto table = *reinterpret_cast<const std::uintptr_t*>(&stream);
    return ReadVirtualResource(path, stream, [&](auto& read, std::uint64_t, std::size_t limit) {
        auto stat = [&]() -> std::optional<metahead_fw::LooseAssetStamp> {
            RE::BSResource::Info current{};
            if (stream.DoGetInfo(current) != RE::BSResource::ErrorCode::kNone) return {};
            return metahead_fw::LooseAssetStamp{current.fileSize,std::bit_cast<std::uint64_t>(current.modifyTime)};
        };
        auto seek = [&](std::uint64_t position) {
            std::uint64_t found{};
            return stream.DoSeek(position,RE::BSResource::SeekMode::kSet,found) == RE::BSResource::ErrorCode::kNone &&
                found == position;
        };
        auto reopen = [&] {
            RE::BSResourceNiBinaryStream retry(path.c_str());
            if (!retry.good() || !retry.stream) return metahead_fw::AssetRead::error;
            return metahead_fw::inspectAssetStream(info,[&](std::uint8_t* dst,std::size_t count,std::uint64_t& got) {
                return retry.stream->DoRead(dst,count,got) == RE::BSResource::ErrorCode::kNone;
            },limit);
        };
        return metahead_fw::inspectOpenedAsset(info,table && (table==looseTables[0] || table==looseTables[1]),
            stat,read,seek,reopen,limit);
    });
}

IBtpsApiV1* EnsureBtpsApi() noexcept {
    // No versioned public ABI is available for this legacy adapter. Treat
    // presence of the DLL alone as insufficient permission to call its vtable.
    if (!g_cfg.enableBtps || g_cfg.preserveCamera) return nullptr;
    if (!g_btpsQueried) {
        g_btpsQueried = true;
        if (HMODULE hMod = GetModuleHandleW(L"BetterThirdPersonSelection.dll")) {
            if (auto fn = reinterpret_cast<RequestBtpsApiFn>(GetProcAddress(hMod, "RequestPluginAPI"))) {
                g_btpsApi = static_cast<IBtpsApiV1*>(fn(0u));
                if (g_btpsApi && g_log) {
                    g_log->info("Connected to BetterThirdPersonSelection.dll API v1!");
                }
            }
        }
    }
    return g_btpsApi;
}

agy_m3::Mat3 ToCoreMat3(const RE::NiMatrix3& r) noexcept {
    agy_m3::Mat3 out{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            out.m[i][j] = r.entry[i][j];
    return out;
}

RE::NiMatrix3 ToNiMat3(const agy_m3::Mat3& r) noexcept {
    RE::NiMatrix3 out{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            out.entry[i][j] = r.m[i][j];
    return out;
}

agy_m3::Mat4 ToCoreMat4(const RE::NiTransform& t) noexcept {
    agy_m3::Mat4 out{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            out.m[i][j] = t.rotate.entry[i][j] * t.scale;
    out.m[0][3] = t.translate.x;
    out.m[1][3] = t.translate.y;
    out.m[2][3] = t.translate.z;
    out.m[3][3] = 1.0f;
    return out;
}

BSFaceGenBaseMorphExtraDataLayout* FindBaseMorphExtraData(RE::BSGeometry* geom) noexcept {
    if (!geom || !geom->extra || geom->extraDataSize == 0) return nullptr;
    static REL::Relocation<const RE::NiRTTI*> rttiBaseMorph{ RE::NiRTTI_BSFaceGenBaseMorphExtraData };
    const RE::NiRTTI* targetRtti = rttiBaseMorph.get();
    for (std::uint16_t i = 0; i < geom->extraDataSize; ++i) {
        RE::NiExtraData* ex = geom->extra[i];
        if (ex && ex->GetRTTI() == targetRtti) {
            return static_cast<BSFaceGenBaseMorphExtraDataLayout*>(ex);
        }
    }
    return nullptr;
}

RE::NiPointer<RE::NiSourceTexture> WrapGpuTextureAsNiSourceTexture(
    const std::string& spsSafePath,
    ID3D11Texture2D* tex2D,
    ID3D11ShaderResourceView* srv,
    std::uint16_t w,
    std::uint16_t h,
    std::uint8_t mips,
    std::uint8_t dxgiFmt,
    std::unique_ptr<RE::BSGraphics::Texture>& outBsTexOwner)
{
    auto* rawMem = RE::malloc<RE::NiSourceTexture>();
    if (!rawMem) return {};
    std::memset(rawMem, 0, sizeof(RE::NiSourceTexture));

    using NiSourceTexCtorFn = RE::NiSourceTexture* (*)(RE::NiSourceTexture*);
    static REL::Relocation<NiSourceTexCtorFn> ctorFn{ RELOCATION_ID(69338, 70720) };
    RE::NiSourceTexture* niTex = ctorFn(rawMem);
    if (!niTex) {
        RE::free(rawMem);
        return {};
    }

    outBsTexOwner = std::make_unique<RE::BSGraphics::Texture>();
    std::memset(outBsTexOwner.get(), 0, sizeof(RE::BSGraphics::Texture));
    outBsTexOwner->texture = tex2D;
    outBsTexOwner->UAV = nullptr;
    outBsTexOwner->resourceView = srv;
    outBsTexOwner->width = w;
    outBsTexOwner->height = h;
    outBsTexOwner->mips = mips;
    outBsTexOwner->format = dxgiFmt;
    outBsTexOwner->refCount = 2;

    niTex->name = RE::BSFixedString(spsSafePath.c_str());
    niTex->rendererTexture = outBsTexOwner.get();
    return RE::NiPointer<RE::NiSourceTexture>(niTex);
}

ID3D11ShaderResourceView* GetSrvFromNiTex(RE::NiSourceTexture* t) noexcept {
    if (!t || !t->rendererTexture) return nullptr;
    return reinterpret_cast<ID3D11ShaderResourceView*>(t->rendererTexture->resourceView);
}

bool HasCarrierGeometryOnFace(RE::BSFaceGenNiNode* face, const std::string& name) {
    if (!face || name.empty()) return false;
    for (const auto& child:face->GetChildren()) {
        if (child && child->AsGeometry() && child->name==name.c_str()) return true;
    }
    return false;
}

std::mutex g_ownedFaceMutex;
std::unordered_map<RE::FormID, RE::BSFaceGenNiNode*> g_ownedFaces;

void SetOwnedFace(RE::FormID fid, RE::BSFaceGenNiNode* face) {
    std::lock_guard lock(g_ownedFaceMutex);
    if (face) g_ownedFaces[fid]=face;
    else g_ownedFaces.erase(fid);
}

bool HasMetaHeadGeometryInScene(RE::Actor* actor) noexcept {
    if (!actor) return false;
    std::lock_guard lock(g_ownedFaceMutex);
    auto it=g_ownedFaces.find(actor->GetFormID());
    return it!=g_ownedFaces.end() && it->second==actor->GetFaceNodeSkinned();
}

struct ActorRaceGenderInfo {
    bool        isHumanoid = false;
    bool        isChild = false;
    bool        isBeastRace = false;
    bool        canEquipAnyMetaHead = false;
    std::string genderCode = "female";
    std::string genderLabel = "女性";
    std::string raceName = "人类";
};

ActorRaceGenderInfo InspectActorRaceAndGender(RE::Actor* actor) {
    ActorRaceGenderInfo info{};
    if (!actor || !actor->IsHumanoid() || actor->IsChild()) {
        info.isHumanoid = actor ? actor->IsHumanoid() : false;
        info.isChild = actor ? actor->IsChild() : false;
        return info;
    }
    info.isHumanoid = true;
    if (auto* npc = actor->GetActorBase()) {
        if (npc->GetSex() == RE::SEX::kMale) {
            info.genderCode = "male";
            info.genderLabel = "男性";
        } else {
            info.genderCode = "female";
            info.genderLabel = "女性";
        }
    }
    if (RE::TESRace* race = actor->GetRace()) {
        const RE::FormID rfid = race->GetFormID();
        const char* edidRaw = race->GetFormEditorID();
        const std::string_view edid = edidRaw ? std::string_view(edidRaw) : std::string_view{};
        const char* fullNm = race->GetFullName();
        if (fullNm && fullNm[0] != '\0') {
            info.raceName = fullNm;
        } else if (!edid.empty()) {
            info.raceName = std::string(edid);
        }

        // Exclude ONLY Beast races (`Argonian` / `Khajiit` + Vampire variants);
        // explicitly allow ALL Humans, Elves (`HighElf`, `WoodElf`, `DarkElf`), `Orc` (`OrcRace`), Vampires & custom humanoid races!
        info.isBeastRace = metahead_fw::IsBeastHeadShape(rfid,edid);
    }
    info.canEquipAnyMetaHead = actor->GetActorBase() && actor->GetRace() &&
        metahead_fw::CanSelectHead(g_registry,info.isHumanoid,info.isChild,info.isBeastRace,info.genderCode);
    return info;
}

bool CanActorEquipMetaHead(RE::Actor* actor) noexcept {
    return InspectActorRaceAndGender(actor).canEquipAnyMetaHead;
}

// ============================================================================
// Universal Synced-Scene, OStim Standalone, Paired Animation & Furniture Guard
// Ensures 0.000 mm head/neck bone interference during OStim kissing/embracing,
// Paired Animations (`PAI`), OAR motion-driven scenes, Poser mods & Furniture!
// ============================================================================
bool IsActorInMultiActorSyncedScene(RE::Actor* actor, bool wasMovementBlockedBeforeStudio = false) noexcept {
    if (!actor) return false;
    if (actor->IsInKillMove() || actor->IsInRagdollState()) {
        return true;
    }
    const auto& rt = actor->GetActorRuntimeData();
    if (rt.boolBits.any(RE::Actor::BOOL_BITS::kParalyzed) ||
        rt.boolFlags.any(RE::Actor::BOOL_FLAGS::kInBleedoutAnimation))
    {
        return true;
    }
    if (wasMovementBlockedBeforeStudio) {
        return true; // OStim Standalone / multi-actor scene frameworks set `SetDontMove(true)` on participants
    }
    bool bIsSynced = false;
    if (actor->GetGraphVariableBool("bIsSynced", bIsSynced) && bIsSynced) {
        return true;
    }
    return false;
}

bool IsActorCurrentlySleeping(RE::Actor* actor) noexcept {
    if (!actor) return false;
    if (const auto* st = actor->AsActorState()) {
        const auto s = st->GetSitSleepState();
        return s == RE::SIT_SLEEP_STATE::kIsSleeping ||
               s == RE::SIT_SLEEP_STATE::kWaitingForSleepAnim ||
               s == RE::SIT_SLEEP_STATE::kWantToWake;
    }
    return false;
}

bool IsActorInSyncedSceneOrFurniturePose(RE::Actor* actor) noexcept {
    if (!actor) return false;
    if (IsActorInMultiActorSyncedScene(actor, !g_studioOpen.load(std::memory_order_relaxed) &&
            actor->GetActorRuntimeData().boolFlags.all(RE::Actor::BOOL_FLAGS::kMovementBlocked)))
    {
        return true;
    }
    if (actor->IsOnMount() || actor->IsAnimationDriven()) {
        return true;
    }
    if (const auto* st = actor->AsActorState()) {
        if (st->GetSitSleepState() != RE::SIT_SLEEP_STATE::kNormal) {
            return true;
        }
    }
    if (actor->GetOccupiedFurniture().get() != nullptr) {
        return true;
    }
    if (actor->GetActorRuntimeData().boolBits.any(RE::Actor::BOOL_BITS::kSwimming)) {
        return true;
    }
    bool bAnimDriven = false;
    if (actor->GetGraphVariableBool("bAnimationDriven", bAnimDriven) && bAnimDriven) {
        return true;
    }
    return false;
}

std::string GetActorDisplayString(RE::Actor* actor) {
    if (!actor) return "Unknown";
    const char* nm = actor->GetDisplayFullName();
    if (nm && nm[0] != '\0') return std::string(nm);
    if (auto* npc = actor->GetActorBase(); npc && npc->GetFullName() && npc->GetFullName()[0] != '\0') {
        return std::string(npc->GetFullName());
    }
    return actor->IsPlayerRef() ? "Player" : "NPC";
}

// ============================================================================
// Context-Sensitive `F2` Target Acquisition (`BTPS` + Vanilla `CrosshairPickData`)
//   - If HUD shows an NPC's rollover/selection name in front of player -> target NPC
//   - Otherwise -> target Player (`0x14`)!
// ============================================================================
RE::NiPointer<RE::Actor> DetectFrontSelectedNpcBeforeOpen() {
    if (g_cfg.preserveCamera) return {}; // Nearby characters remain selectable from the roster.
    auto* cam = RE::PlayerCamera::GetSingleton();
    if (!cam || !cam->cameraRoot || !cam->currentState) return {};
    const bool inFirstPerson = cam->IsInFirstPerson();

    // Helper: inspect vanilla `CrosshairPickData` safely across SE/AE
    RE::NiPointer<RE::Actor> crossActor;
    RE::NiPointer<RE::TESObjectREFR> crossNonActorRef;
    if (auto* cp = RE::CrosshairPickData::GetSingleton()) {
        if (auto refPtr = cp->GetActiveTarget().get()) {
            if (auto* a = refPtr->As<RE::Actor>()) {
                if (metahead_fw::StudioTargetAvailable(a) && !a->IsPlayerRef() && a->IsHumanoid()) {
                    crossActor.reset(a);
                }
            } else {
                crossNonActorRef = refPtr;
            }
        }
    }
    // Use only the active reference. A secondary, stale actor handle must
    // never select an NPC through a non-actor object.

    // Case 1: 3rd Person with `Better Third Person Selection` (`BTPS`) active
    IBtpsApiV1* btps = inFirstPerson ? nullptr : EnsureBtpsApi();
    if (!inFirstPerson && btps && btps->GetBTPS_Enabled()) {
        if (!btps->GetWidgetShown()) {
            return nullptr; // No BTPS selection widget on screen -> target Player (`0x14`)!
        }
        double wx = 0.0, wy = 0.0, wz = 0.0;
        btps->GetWidgetPos3D(wx, wy, wz);
        const RE::NiPoint3 wPos{ static_cast<float>(wx), static_cast<float>(wy), static_cast<float>(wz) };
        const bool hasValidWPos = metahead::FiniteStagePoint(wPos) && (std::abs(wPos.x) + std::abs(wPos.y) + std::abs(wPos.z) > 1.0f);

        auto distToActorBody = [&](RE::Actor* a) -> float {
            RE::NiPoint3 pChest = a->GetPosition();
            pChest.z += 92.0f;
            if (auto* spn2 = a->GetNodeByName("NPC Spine2 [Spn2]")) pChest = spn2->world.translate;
            RE::NiPoint3 pHead = pChest;
            pHead.z += 24.0f;
            if (auto* hd = a->GetNodeByName("NPC Head [Head]")) pHead = hd->world.translate;
            return std::min(wPos.GetDistance(pChest), wPos.GetDistance(pHead));
        };

        if (crossActor) {
            if (!hasValidWPos || distToActorBody(crossActor.get()) <= 155.0f) {
                return crossActor;
            }
        }
        if (crossNonActorRef && hasValidWPos && crossNonActorRef->GetPosition().GetDistance(wPos) <= 55.0f) {
            return nullptr; // BTPS selected a chest/door/item, NOT an NPC -> target Player (`0x14`)!
        }
        if (hasValidWPos) {
            if (auto* pl = RE::ProcessLists::GetSingleton()) {
                RE::NiPointer<RE::Actor> bestA;
                float bestDist = 92.0f;
                for (auto& h : pl->highActorHandles) {
                    auto a = h.get();
                    if (!a || a->IsPlayerRef() || !a->IsHumanoid() || a->IsDisabled() || a->IsDead() || !a->Get3D(false)) continue;
                    const float d = distToActorBody(a.get());
                    if (d < bestDist) {
                        bestDist = d;
                        bestA = a;
                    }
                }
                if (bestA) return bestA;
            }
        }
        return nullptr;
    }

    // Case 2: First Person OR Vanilla 3rd Person without BTPS
    if (!crossActor) return nullptr;
    float maxPickDist = 190.0f;
    if (auto* gs = RE::GameSettingCollection::GetSingleton()) {
        if (auto* s = gs->GetSetting("fActivatePickLength")) {
            maxPickDist = std::clamp(s->GetFloat(), 120.0f, 320.0f);
        }
    }
    const RE::NiPoint3 camPos = RE::PlayerCamera::GetActiveCameraPosition();
    RE::NiPoint3 npcAnchor = crossActor->GetPosition();
    npcAnchor.z += 96.0f;
    if (auto* spn2 = crossActor->GetNodeByName("NPC Spine2 [Spn2]")) npcAnchor = spn2->world.translate;
    const float dCam = camPos.GetDistance(npcAnchor);
    const float dPlayer = RE::PlayerCharacter::GetSingleton()
        ? RE::PlayerCharacter::GetSingleton()->GetPosition().GetDistance(crossActor->GetPosition())
        : dCam;
    if (std::min(dCam, dPlayer) <= maxPickDist + 48.0f) {
        return crossActor;
    }
    return nullptr;
}

// ============================================================================
// Spinlocked Fast Managed `BSFaceGenNiNode` Table (`< 5 ns` early-out)
// ============================================================================
// FSMP continues to animate the real skeleton. Only the actor-private skin
// palette sees the fitted pivots. Never edit a shared node, constraint or NIF.
struct HairDrawPose {
    struct Joint {
        std::uint32_t index;
        // Strictly non-owning pointer verified against `head`'s live attached subtree
        // before every dereference. Never hold an owning NiPointer on FSMP-managed
        // dynamic hair bones (`hdtSSEPhysics_AutoRename_Head_*`): FSMP 2.5.0 cleanHead()
        // executes DetachChild2(node) followed by an extra node->DecRef(), which frees a
        // refcount-2 bone while an external NiPointer still points to its reused pool slot.
        const RE::NiAVObject* bone = nullptr;
        RE::BSFixedString authoredName;
        RE::NiPoint3 headDelta,jointDelta;
        RE::NiPoint3 restTranslation;
        unsigned driver=UINT32_MAX;
    };
    // These are numeric contact samples, never owners of FSMP nodes.
    struct Driver {
        const RE::NiAVObject* bone;
        RE::BSFixedString authoredName;
        metahead_fw::HairContactProbes probes;
        agy_m3::Mat4 restToCanon{};
        std::optional<RE::NiTransform> limit;
        agy_m3::Vec3 push{};
        std::optional<RE::NiTransform> lastRelative;
    };
    std::shared_ptr<const metahead_fw::ExternalHairContact> contact;
    agy_m3::Mat4 headToCanon{},canonToHead{};
    std::vector<Driver> drivers;
    std::unordered_map<const RE::NiAVObject*,unsigned> driverIndex;
    std::vector<const RE::NiAVObject*> liveHeadObjects;
    std::vector<metahead::SubtreeVisit<RE::NiNode>> traversal;
    std::uint32_t actorID{};
    bool reportedContact=false;
    struct RestBone {
        std::uint32_t index;
        RE::NiPoint3 restTranslation;
    };
    struct Palette {
        RE::NiPointer<RE::BSGeometry> geom;
        RE::NiPointer<RE::NiSkinInstance> skin;
        RE::NiPointer<RE::NiSkinData> original,fitted;
        std::vector<Joint> joints;
    };
    RE::NiPointer<RE::NiAVObject> head;
    std::vector<Palette> palettes;
    struct Stream {
        RE::NiPointer<RE::BSDynamicTriShape> shape;
        std::vector<agy_m3::Vec3> fit;
        unsigned phase{};
    };
    std::vector<Stream> streams;
    RE::BSSpinLock guard;
    bool active=true;

    static std::vector<RestBone> ExtractRestBones(const std::vector<Joint>& joints) {
        std::vector<RestBone> out;
        out.reserve(joints.size());
        for (const auto& j : joints) out.push_back({ j.index, j.restTranslation });
        return out;
    }

    void refresh(RE::BSFaceGenNiNode* expectedFace = nullptr,bool beforeDraw=false) {
        RE::BSSpinLockGuard owner(guard);
        if (!active || (beforeDraw && drivers.empty())) return;
        if (!beforeDraw) for (auto& stream:streams) {
            if (!stream.shape || (expectedFace && stream.shape->parent!=expectedFace)) continue;
            auto& rt=stream.shape->GetDynamicTrishapeRuntimeData();
            RE::BSSpinLockGuard lock(rt.lock);
            if (rt.dynamicData && rt.dataSize>=16u*stream.fit.size() &&
                metahead::repairHairDraw(static_cast<float*>(rt.dynamicData),stream.fit,stream.phase)) rt.frameCount=0;
        }
        if (palettes.empty() || !head || !head->parent || !ValidHairTransform(head->world)) return;
        auto* headNode = head->AsNode();
        if (!headNode) return;
        // The game can publish physics after UpdateDownwardPass. For guarded
        // assemblies the final palette is evaluated where the face is submitted.
        if (!beforeDraw && !drivers.empty()) return;
        metahead::collectActiveSubtreeObjects<RE::NiAVObject>(
            headNode, liveHeadObjects,
            [](RE::NiAVObject* o) { return o ? o->AsNode() : nullptr; }, 64u, 8192u,traversal);
        std::sort(liveHeadObjects.begin(),liveHeadObjects.end(),std::less<>{});
        const auto attached=[&](const auto* bone) {
            return std::binary_search(liveHeadObjects.begin(),liveHeadObjects.end(),bone,std::less<>{});
        };
        const auto inverseHead=head->world.Invert();
        for (auto& palette:palettes) {
            auto* skin=palette.skin.get();
            SkinTryLockGuard lock(skin);
            if (!lock.acquired || !skin->bones || !skin->boneWorldTransforms || (skin->skinData!=palette.original && skin->skinData!=palette.fitted)) continue;
            const bool geomAttached = palette.geom && palette.geom->parent!=nullptr &&
                (!expectedFace || palette.geom->parent==expectedFace);
            if (!geomAttached) {
                if (skin->skinData==palette.fitted) {
                    const auto boneCount = palette.fitted->GetBoneCount();
                    for (const auto& j:palette.joints) {
                        if (j.index < boneCount) palette.fitted->GetBoneDataSkinToBone(j.index).translate=j.restTranslation;
                    }
                    skin->skinData=palette.original;
                }
                continue;
            }
            bool changed=skin->skinData!=palette.fitted;
            skin->skinData=palette.fitted;
            const auto boneCount = skin->skinData->GetBoneCount();
            for (const auto& j:palette.joints) {
                if (j.index>=boneCount) continue;
                auto* bone=skin->bones[j.index];
                auto& bind=palette.fitted->GetBoneDataSkinToBone(j.index);
                const auto prior=bind;
                const auto& original=palette.original->GetBoneDataSkinToBone(j.index);
                const bool guarded=j.driver<drivers.size();
                if ((!guarded && bone!=j.bone) || !attached(bone) || !IsAuthoredBoneName(bone->name,j.authoredName) ||
                    skin->boneWorldTransforms[j.index]!=&bone->world || !ValidHairTransform(bone->world)) {
                    changed|=prior!=original;bind=original;
                    continue;
                }
                const auto& world=bone->world;
                if (!guarded) {
                    metahead::updateFittedHairBind(bind.translate,j.restTranslation,
                        (head->world.rotate*j.headDelta)*head->world.scale,j.jointDelta,
                        [&](const auto& delta){return (world.rotate.Transpose()*delta)*(1.f/world.scale);});
                    changed|=prior!=bind;
                    continue;
                }
                auto offset=j.headDelta;
                bind=original;
                bind.translate-=j.jointDelta;
                if (guarded) {
                    auto& driver=drivers[j.driver];
                    const auto relative=inverseHead*world;
                    if (bone!=driver.bone || !driver.lastRelative || relative!=*driver.lastRelative) {
                        driver.bone=bone;driver.lastRelative=relative;
                        const auto posed=headToCanon*ToCoreMat4(relative);
                        const auto resolved=driver.probes.resolve(*contact,driver.restToCanon,posed);
                        driver.push=canonToHead.Upper3x3().Mul(resolved.push);
                        driver.limit.reset();
                        agy_m3::Mat4 inverse{};
                        if (resolved.limited && metahead::invertHairBindFrame(posed,inverse)) {
                            const auto delta=inverse*resolved.pose;
                            auto rotation=delta.Upper3x3();
                            const float scale=agy_m3::Length({rotation.m[0][0],rotation.m[1][0],rotation.m[2][0]});
                            if (std::isfinite(scale) && scale>1.e-5f) {
                                for (auto& row:rotation.m) for (auto& v:row) v/=scale;
                                RE::NiTransform limit;limit.scale=scale;limit.rotate=ToNiMat3(rotation);
                                limit.translate={delta.m[0][3],delta.m[1][3],delta.m[2][3]};
                                if (ValidHairTransform(limit)) driver.limit=limit;
                            }
                        }
                    }
                    if (driver.limit) bind=*driver.limit*bind;
                    const auto p=driver.push;
                    offset+=RE::NiPoint3{p.x,p.y,p.z};
                    if (!reportedContact && (driver.limit || agy_m3::Dot(p,p)>.01f) && g_log) {
                        reportedContact=true;
                        g_log->info("[HairGameplayContact] actor={:08X} joint={} slide={:.3f} poseLimited={} drivers={}",
                            actorID,j.authoredName.c_str(),agy_m3::Length(p),driver.limit.has_value(),drivers.size());
                    }
                }
                bind.translate+=(world.rotate.Transpose()*(head->world.rotate*offset))*(head->world.scale/world.scale);
                changed|=prior!=bind;
            }
            if (beforeDraw && changed) skin->frameID=UINT32_MAX;
        }
    }
    struct DeferredHairDataRestore {
        RE::NiPointer<RE::NiSkinInstance> skin;
        RE::NiPointer<RE::NiSkinData> original;
        RE::NiPointer<RE::NiSkinData> fitted;
        std::vector<RestBone> restBones;
    };
    static RE::BSSpinLock& DeferredLock() { static RE::BSSpinLock lk; return lk; }
    static std::vector<DeferredHairDataRestore>& DeferredQueue() { static std::vector<DeferredHairDataRestore> q; return q; }

    template<class BoneEntry>
    static bool TryRestorePalette(RE::NiSkinInstance* s, const RE::NiPointer<RE::NiSkinData>& fitted,
                                  const RE::NiPointer<RE::NiSkinData>& original, const std::vector<BoneEntry>& joints) {
        if (!s || !fitted) return true;
        SkinTryLockGuard skLk(s);
        if (!skLk.acquired) return false;
        if (s->skinData==fitted) {
            const auto boneCount = fitted->GetBoneCount();
            for (const auto& j:joints) {
                if (j.index < boneCount) fitted->GetBoneDataSkinToBone(j.index).translate=j.restTranslation;
            }
            s->skinData=original;
            s->frameID=UINT32_MAX;
        }
        return true;
    }
    static void DrainDeferred(bool clearRemaining=false) {
        std::vector<DeferredHairDataRestore> pending;
        {
            RE::BSSpinLockGuard lk(DeferredLock());
            pending.swap(DeferredQueue());
        }
        std::vector<DeferredHairDataRestore> retry;
        for (auto& item:pending) {
            if (!TryRestorePalette(item.skin.get(),item.fitted,item.original,item.restBones) && !clearRemaining)
                retry.push_back(std::move(item));
        }
        if (!retry.empty()) {
            RE::BSSpinLockGuard lk(DeferredLock());
            auto& q=DeferredQueue();
            q.insert(q.end(),std::make_move_iterator(retry.begin()),std::make_move_iterator(retry.end()));
        }
    }
    void restoreLocked() {
        if (!active) return;
        active=false;
        for (auto& palette:palettes) {
            if (!TryRestorePalette(palette.skin.get(),palette.fitted,palette.original,palette.joints)) {
                RE::BSSpinLockGuard lk(DeferredLock());
                DeferredQueue().push_back({palette.skin,palette.original,palette.fitted,ExtractRestBones(palette.joints)});
            }
        }
    }
    void restore() { RE::BSSpinLockGuard owner(guard);restoreLocked(); }
    ~HairDrawPose() { restore(); }
};

RE::BSSpinLock g_hairPoseLock;
std::unordered_map<RE::BSFaceGenNiNode*,std::weak_ptr<HairDrawPose>> g_hairPoses;

void UpdateHairDrawPose(RE::BSFaceGenNiNode* face,bool beforeDraw=false) {
    std::shared_ptr<HairDrawPose> fit;
    {
        RE::BSSpinLockGuard lock(g_hairPoseLock);
        auto it=g_hairPoses.find(face);
        if (it!=g_hairPoses.end()) {
            fit=it->second.lock();
            if (!fit) g_hairPoses.erase(it);
        }
    }
    if (fit) fit->refresh(face,beforeDraw);
}

// Canonical D3D11 device & immediate-context resolver: always prefers `ctx->GetDevice(&dev)`
// over `rdata.forwarder` when available so ENB / ReShade / DXVK proxy device pointers never
// diverge between `kDataLoaded` warm-up and runtime `ComposeActorOnGPU` / `AcquireGroomAtlas`.
inline bool AcquireCanonicalD3D11DeviceAndContext(
    RE::BSGraphics::Renderer* renderer,
    ComPtr<ID3D11Device>& outDev,
    ComPtr<ID3D11DeviceContext>& outCtx,
    ID3D11ShaderResourceView* hintSrv = nullptr) noexcept
{
    outDev.Reset();
    outCtx.Reset();
    if (hintSrv) {
        hintSrv->GetDevice(&outDev);
        if (outDev) outDev->GetImmediateContext(&outCtx);
        if (outDev && outCtx) return true;
    }
    if (!renderer) return false;
    auto& rdata = renderer->GetRuntimeData();
    if (auto* rawCtx = reinterpret_cast<ID3D11DeviceContext*>(rdata.context)) {
        outCtx = rawCtx;
        rawCtx->GetDevice(&outDev);
        if (outDev && outCtx) return true;
    }
    if (auto* rawDev = reinterpret_cast<ID3D11Device*>(rdata.forwarder)) {
        outDev = rawDev;
        rawDev->GetImmediateContext(&outCtx);
        if (outDev && outCtx) return true;
    }
    return false;
}

struct FastManagedFaceNode {
    RE::NiPointer<RE::BSDynamicTriShape> lash;
    std::shared_ptr<const metahead_fw::LashPoseBinding> lashPose;
    RE::BSFaceGenNiNode*                faceNode = nullptr;
    RE::BSDynamicTriShape*              headShape = nullptr;
    RE::Actor*                          ownerActor = nullptr;
    RE::FormID                          ownerFid = 0u;
    std::shared_ptr<const std::uint8_t> basisLease;
    const agy_m3::CanonicalGeometryPack* geomPack = nullptr;
    const agy_m3::NeckMusclePsdPack*    neckMusclePsd = nullptr;
    std::uint64_t                       neckRegistration = 0;
    const std::array<metahead_fw::StudioExpressionPreset, 7>* studioExpressions = nullptr;
    bool                                geomEnabled = true;
    bool                                cervicalEnabled = false;
    float                               cervicalStrength = 0.45f;
    float                               neckMuscleStrength = 1.0f;
    bool                                antiClipEnabled = true;
    bool                                stressDemoActive = false;
    bool                                wasStressApplied = false;
    bool                                isStudioPoseTarget = false;
    std::optional<std::array<float,6>>   portraitMuscleWeights;
    std::uint32_t                       studioPreviewExpr = 0;
    bool                                wasPreviewExprApplied = false;
    float                               lastBonePassTime = -1.0f;
    float                               observedNeckLength = -1, observedHeadLength = -1;
    unsigned                            observedJumpLogs = 0;
    agy_m3::GameplayExpressionResponsivenessState exprResponse{};
};

RE::BSSpinLock g_cleanFaceSnapLock;
std::unordered_map<std::string, std::shared_ptr<const metahead_fw::CleanFaceVertexSnapshot>> g_cleanFaceSnapshots;

static std::shared_ptr<const metahead_fw::CleanFaceVertexSnapshot> GetCleanFaceVertexSnapshot(const std::string& packId) {
    if (packId.empty()) return {};
    RE::BSSpinLockGuard lk(g_cleanFaceSnapLock);
    auto it = g_cleanFaceSnapshots.find(packId);
    return it != g_cleanFaceSnapshots.end() ? it->second : nullptr;
}

static metahead_fw::FaceStreamLayout ReadFaceStreamLayout(const RE::NiSkinPartition& p) noexcept {
    if (!p.numPartitions || !p.partitions.data() || p.numPartitions > p.partitions.size()) return {};
    const auto* record = p.partitions[0].buffData;
    if (!record || !record->vertexBuffer || !record->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_NORMAL) ||
        !record->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_TANGENT)) return {};
    metahead_fw::FaceStreamLayout result{};
    std::memcpy(&result.descriptor, &record->vertexDesc, sizeof(result.descriptor));
    result.vertices = p.vertexCount;
    result.stride = static_cast<std::uint32_t>((result.descriptor & 15u) * 4u);
    using Attribute = RE::BSGraphics::Vertex::Attribute;
    result.normal = record->vertexDesc.GetAttributeOffset(Attribute::VA_NORMAL);
    result.tangent = record->vertexDesc.GetAttributeOffset(Attribute::VA_BINORMAL);
    D3D11_BUFFER_DESC desc{};
    reinterpret_cast<ID3D11Buffer*>(record->vertexBuffer)->GetDesc(&desc);
    result.gpuBytes = desc.ByteWidth;
    return result;
}

static void CaptureCleanFaceVertexSnapshot(
    const std::string& packId,
    RE::BSGeometry* sourceGeometry,
    RE::BSGeometry* liveGeometry) noexcept try {
    if (packId.empty() || !sourceGeometry) return;
    {
        RE::BSSpinLockGuard lk(g_cleanFaceSnapLock);
        if (auto it = g_cleanFaceSnapshots.find(packId); it != g_cleanFaceSnapshots.end() && it->second && it->second->valid()) {
            return;
        }
    }
    auto srcSkin = sourceGeometry->GetGeometryRuntimeData().skinInstance;
    if (!srcSkin || !srcSkin->skinPartition || !srcSkin->skinPartition->numPartitions) return;
    const auto& srcPart = *srcSkin->skinPartition;
    const auto layout = ReadFaceStreamLayout(srcPart);
    if (!layout.valid()) return;
    auto* donor = srcPart.partitions[0].buffData;
    if (!donor || !donor->rawVertexData || !srcPart.vertexCount) return;

    std::uint64_t vdesc{};
    std::memcpy(&vdesc, &donor->vertexDesc, sizeof(vdesc));
    const std::uint32_t stride = static_cast<std::uint32_t>((vdesc & 15u) * 4u);
    using Vertex = RE::BSGraphics::Vertex::Attribute;
    const auto normal = donor->vertexDesc.GetAttributeOffset(Vertex::VA_NORMAL);
    const auto tangent = donor->vertexDesc.GetAttributeOffset(Vertex::VA_BINORMAL);
    if (!donor->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_NORMAL) ||
        !donor->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_TANGENT) ||
        normal == tangent || normal + 4u > stride || tangent + 4u > stride) return;

    const std::size_t bytes = static_cast<std::size_t>(srcPart.vertexCount) * stride;
    std::span<const std::uint8_t> rawSpan(donor->rawVertexData, bytes);
    if (!metahead_fw::ValidateFaceVertexSnapshotNormals(rawSpan, srcPart.vertexCount, stride, normal)) return;

    auto snap = std::make_shared<metahead_fw::CleanFaceVertexSnapshot>();
    snap->descriptor = layout.descriptor;
    snap->vertexCount = srcPart.vertexCount;
    snap->stride = stride;
    snap->normalOffset = normal;
    snap->tangentOffset = tangent;
    if (donor->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_UV))
        snap->uvOffset = donor->vertexDesc.GetAttributeOffset(Vertex::VA_TEXCOORD0);
    snap->bytes.assign(donor->rawVertexData, donor->rawVertexData + bytes);

    auto captureTanX = [&](RE::BSGeometry* g) {
        if (!snap->tangentX.empty() || !g) return;
        auto* dyn = g->AsDynamicTriShape();
        if (!dyn) return;
        auto& rt = dyn->GetDynamicTrishapeRuntimeData();
        RE::BSSpinLockGuard dynLk(rt.lock);
        if (!rt.dynamicData || rt.dataSize < static_cast<std::size_t>(snap->vertexCount) * 16u) return;
        const auto* f4 = static_cast<const float*>(rt.dynamicData);
        snap->tangentX.resize(snap->vertexCount);
        bool allFinite = true;
        for (std::uint32_t i = 0; i < snap->vertexCount; ++i) {
            const float tx = f4[4u * i + 3u];
            if (!std::isfinite(tx)) { allFinite = false; break; }
            snap->tangentX[i] = tx;
        }
        if (!allFinite) snap->tangentX.clear();
    };
    captureTanX(sourceGeometry);
    captureTanX(liveGeometry);

    RE::BSSpinLockGuard lk(g_cleanFaceSnapLock);
    g_cleanFaceSnapshots.try_emplace(packId, std::move(snap));
} catch (const std::bad_alloc&) {
    // Optional protection. No partially constructed snapshot is published.
}

struct DynamicNeckMuscleSlot {
    RE::NiPointer<RE::BSDynamicTriShape>          shape;
    RE::NiPointer<RE::NiSkinPartition>            origPartition;
    RE::NiPointer<RE::NiSkinPartition>            privatePartition;
    ComPtr<ID3D11Buffer>                          ownedVertexBuffer;
    std::vector<std::uint8_t>                     privateVertexBytes;
    std::vector<std::pair<RE::BSGraphics::TriShape*,std::uint8_t*>> privateStreams;
    std::uint64_t                                 descriptor{};
    std::shared_ptr<const metahead_fw::CleanFaceVertexSnapshot> cleanFaceSnapshot, baseFaceSnapshot;
    // Published only after the private draw records and dynamic tangent W are updated together.
    std::shared_ptr<const metahead_fw::CleanFaceVertexSnapshot> appliedReceiverBasis;
    metahead_fw::NeckVertexBytes                  normalUploadBytes;
    bool                                          partialNormalUpload = false;
    bool                                          faceShieldPinned = false;
    bool                                          forceFullVertexUpload = false;
    std::uint32_t                                 stride = 0u;
    std::uint32_t                                 vertexCount = 0u;
    std::uint32_t                                 normalOffset{}, tangentOffset{};
    std::shared_ptr<const std::uint8_t>             basisLease;
    const agy_m3::NeckMusclePsdPack*              psd = nullptr;
    metahead_fw::NeckPoseStream                   stream;
    metahead_fw::FittedCollar                     fittedCollar;
    bool                                          neutralCollarReset=false;
    std::array<float, 6>                          lastWeights{};
    std::vector<agy_m3::NeckNormalDeltaQuat>      pendingNormalDeltas;
    std::vector<agy_m3::PackedNeckVertexBasis>    authoredRestBasis;
    std::vector<float>                            originalTangentX, appliedTangentX;
    RE::NiPointer<RE::NiSkinInstance>             partitionOwner;
    bool activePose = false;
    std::uint32_t inactiveFrames = 0u;
    bool loggedBasis = false;
    metahead_fw::NeckNormalUpload normals;
    RE::NiPointer<RE::NiSkinPartition> unsupportedPartition;
    unsigned retryLogs = 0;
    RE::FormID actorId{};
};

RE::BSSpinLock g_neckMuscleLock;
// Registration follows the existing managed-face table. No independent 16-face
// eviction can orphan a private partition or retain an unloaded face.
metahead_fw::NeckSceneSlots<DynamicNeckMuscleSlot> g_neckScene;
struct ObservedFaceStream {
    std::span<const std::uint8_t> bytes;
    bool privateVb=false, vbReplaced=false, ownsPosedBasis=false;
};

// Caller holds the skin lock. Both original-clone and private-clone CPU data
// are accepted only at the addresses recorded while constructing those clones.
static ObservedFaceStream ObserveFaceStream(RE::FormID actor,RE::BSGeometry* shape,
    const RE::NiSkinPartition& part,const metahead_fw::FaceStreamLayout& layout,
    const metahead_fw::CleanFaceVertexSnapshot& clean,const ReferenceHeadLease* lease) {
    ObservedFaceStream out{};
    if (!layout.matches(clean)) return out;
    const auto* record=part.partitions[0].buffData;
    if (lease && lease->faceCpuPartition)
        out.bytes=layout.knownCpuBytes(clean,record->rawVertexData,lease->faceCpuData,lease->faceCpuSize);
    RE::BSSpinLockGuard lock(g_neckMuscleLock);
    for (const auto& [id,slot]:g_neckScene.active) {
        if (slot.actorId!=actor || slot.shape.get()!=shape) continue;
        out.privateVb=slot.privatePartition.get()==&part;
        out.ownsPosedBasis=out.privateVb && (slot.activePose || !slot.appliedTangentX.empty());
        out.vbReplaced=slot.ownedVertexBuffer && (!out.privateVb ||
            record->vertexBuffer!=reinterpret_cast<RE::ID3D11Buffer*>(slot.ownedVertexBuffer.Get()));
        if (out.bytes.empty() && out.privateVb && !slot.privateStreams.empty() &&
            slot.privateStreams.front().first==record)
            out.bytes=layout.knownCpuBytes(clean,record->rawVertexData,
                slot.privateStreams.front().second,slot.privateVertexBytes.size());
        break;
    }
    return out;
}
std::atomic<bool> g_neckRenderWork{false};

static float* NeckStreamData(DynamicNeckMuscleSlot& slot) {
    auto& rt=slot.shape->GetDynamicTrishapeRuntimeData();
    return rt.dynamicData && rt.dataSize>=slot.vertexCount*16u ? static_cast<float*>(rt.dynamicData) : nullptr;
}

static void StripNeckPositions(DynamicNeckMuscleSlot& slot) {
    if (!slot.stream.applied) return;
    auto& rt=slot.shape->GetDynamicTrishapeRuntimeData();
    RE::BSSpinLockGuard lock(rt.lock);
    if (auto* f=NeckStreamData(slot)) {
        slot.stream.strip(f,slot.psd->neckVertIndices,slot.psd->neckFreeMask);
        rt.frameCount=0;
    } else slot.stream.applied=false;
}

static void ForgetNeckRegistration(std::uint64_t id) {
    if (!id) return;
    RE::BSSpinLockGuard lock(g_neckMuscleLock);
    g_neckScene.remove(id,[](auto& slot) {
        StripNeckPositions(slot);
        if (!slot.privatePartition) return false;
        g_neckRenderWork.store(true,std::memory_order_release);
        return true;
    });
}

static std::uint64_t RegisterNeck(RE::FormID actor,RE::BSDynamicTriShape* head,const agy_m3::NeckMusclePsdPack* psd,const std::string& packId,
                                  const std::shared_ptr<const std::uint8_t>& basisLease) {
    const auto count=head ? head->GetTrishapeRuntimeData().vertexCount : 0u;
    if (!count) return 0;
    auto cleanSnap = GetCleanFaceVertexSnapshot(packId);
    RE::BSSpinLockGuard lock(g_neckMuscleLock);
    DynamicNeckMuscleSlot slot{};
    slot.actorId=actor;
    slot.shape.reset(head);
    slot.vertexCount=count;
    slot.basisLease=basisLease;
    slot.psd=psd && psd->loaded && count==psd->header.numHeadVerts ? psd : nullptr;
    slot.baseFaceSnapshot=cleanSnap;
    slot.cleanFaceSnapshot = std::move(cleanSnap);
    return g_neckScene.add(std::move(slot));
}

static void BeginNativeNeckPass(std::uint64_t id) {
    if (!id) return;
    RE::BSSpinLockGuard lock(g_neckMuscleLock);
    auto it=g_neckScene.active.find(id);
    if (it==g_neckScene.active.end() || !it->second.stream.begin()) return;
    auto& slot=it->second;
    StripNeckPositions(slot);
    slot.neutralCollarReset=false;
    if (!slot.fittedCollar.rim.empty()) {
        auto& rt=slot.shape->GetDynamicTrishapeRuntimeData();
        RE::BSSpinLockGuard drawLock(rt.lock);
        auto* base=FindBaseMorphExtraData(slot.shape.get());
        if (base && base->vertexData && base->vertexCount==slot.vertexCount)
            slot.neutralCollarReset=slot.fittedCollar.repairNeutral(base->vertexData);
    }
}

static void FinishNativeNeckPass(std::uint64_t id) {
    if (!id) return;
    RE::BSSpinLockGuard lock(g_neckMuscleLock);
    auto it=g_neckScene.active.find(id);
    if (it!=g_neckScene.active.end()) (void)it->second.stream.finish();
}

static void RequestNeckNormals(DynamicNeckMuscleSlot& slot) {
    slot.normals.queue();
    g_neckRenderWork.store(true,std::memory_order_release);
}

// Runs from `HookedFaceOnVisible` (`BSFaceGenNiNode::OnVisible`, vfunc 0x34),
// strictly AFTER Skyrim SE/AE's asynchronous `'Face morphing'` job and direct
// player `UpdateMorphs` have finished writing `dynamicData`, and strictly
// BEFORE GPU dynamic vertex upload. Multi-pass calls within the same frame
// (e.g. shadow pass followed by main camera pass) are O(1) idempotent.
void UpdateDynamicNeckMuscles(const FastManagedFaceNode& entry) noexcept {
    RE::BSSpinLockGuard owner(g_neckMuscleLock);
    auto it=g_neckScene.active.find(entry.neckRegistration);
    if (it==g_neckScene.active.end()) return;
    auto& slot=it->second;
    if (slot.stream.nativePasses != 0u) return;

    auto repairCollarLocked=[&](float* draw) {
        if (slot.fittedCollar.rim.empty()) return;
        auto* base=FindBaseMorphExtraData(slot.shape.get());
        const bool reset=(base && base->vertexData && base->vertexCount==slot.vertexCount &&
            slot.fittedCollar.repairNeutral(base->vertexData)) || slot.neutralCollarReset;
        slot.neutralCollarReset=false;
        if (draw && slot.fittedCollar.repairDraw(draw,reset))
            slot.shape->GetDynamicTrishapeRuntimeData().frameCount=0;
    };

    if (!slot.psd) {
        if (!slot.fittedCollar.rim.empty()) {
            auto& rt=slot.shape->GetDynamicTrishapeRuntimeData();
            RE::BSSpinLockGuard drawLock(rt.lock);
            repairCollarLocked(NeckStreamData(slot));
        }
        return;
    }

    const auto& psd=*slot.psd;
    const auto& ids=psd.neckVertIndices;
    bool nearby=true;
    if (auto* pc=RE::PlayerCharacter::GetSingleton(); pc && pc!=entry.ownerActor) {
        const auto d=entry.ownerActor->GetPosition()-pc->GetPosition();
        nearby=d.x*d.x+d.y*d.y+d.z*d.z <= 900.0f*900.0f;
    }
    auto skin=slot.shape->GetGeometryRuntimeData().skinInstance;
    std::array<float,6> weights{};
    bool ownsBasis=false;
    if (nearby && entry.neckMuscleStrength>0 && skin) {
        SkinTryLockGuard skinLock(skin.get());
        if (!skinLock.acquired) {
            if (slot.activePose) weights=slot.lastWeights;
        } else {
            ownsBasis=slot.partitionOwner==skin && skin->skinPartition==slot.privatePartition;
            if (skin->skinData && skin->skinData->GetBoneCount()>=3u && skin->bones && skin->bones[0] && skin->bones[2]) {
                const auto spine=ToCoreMat3(skin->bones[0]->world.rotate);
                const auto head=ToCoreMat3(skin->bones[2]->world.rotate);
                if (metahead::UsablePoseRotation(spine) && metahead::UsablePoseRotation(head))
                    weights=agy_m3::EvaluateNeckMusclePoseWeights(*entry.geomPack,spine,head,entry.neckMuscleStrength).w;
            }
        }
    }
    if (entry.isStudioPoseTarget && entry.portraitMuscleWeights && nearby) {
        weights=*entry.portraitMuscleWeights;
        for (auto& w:weights) w*=agy_m3::NeckMuscleGain(entry.neckMuscleStrength);
    }
    // A bad frame during an animation transition must not poison future
    // vertex deltas, culling bounds or the cached neutral stream.
    for (float w:weights) if (!std::isfinite(w)) {weights={};break;}
    const bool active=std::any_of(weights.begin(),weights.end(),[](float w){return std::abs(w)>1.e-4f;});
    float weightChange=0;
    for (std::size_t i=0;i<weights.size();++i)
        weightChange=std::max(weightChange,std::abs(weights[i]-slot.lastWeights[i]));

    auto& rt=slot.shape->GetDynamicTrishapeRuntimeData();
    RE::BSSpinLockGuard lock(rt.lock);
    auto* f=NeckStreamData(slot);
    if (!f) return;

    if (slot.stream.applied) {
        if (active && slot.activePose && weightChange < 0.005f && slot.stream.matchesDrawn(f,ids,psd.neckFreeMask)) {
            // Same-frame second OnVisible pass (shadow + main) or steady paused frame:
            // positions are already post-FaceGen + fitted + PSD; keep tangent X synced and return.
            if (ownsBasis && slot.appliedTangentX.size()==ids.size()) {
                bool tanChanged=false;
                for (std::size_t i=0;i<ids.size();++i) if (psd.neckFreeMask[i]) {
                    auto& current=f[ids[i]*4u+3];
                    if (current!=slot.appliedTangentX[i]) {
                        slot.originalTangentX[i]=current;
                        current=slot.appliedTangentX[i];
                        tanChanged=true;
                    }
                }
                if (tanChanged) rt.frameCount=0;
            }
            return;
        }
        // A native update may have refreshed only part of the face. Remove our
        // previous contribution from coordinates we still own before recapture.
        slot.stream.strip(f,ids,psd.neckFreeMask);
        rt.frameCount=0;
    }

    repairCollarLocked(f);

    if (!active) {
        if (slot.activePose) {
            if (slot.inactiveFrames == 0u) {
                // Immediately relax displaced vertices and normal deltas back to exact authored rest basis
                // (0.000 deg difference from origPartition), clearing cached `drawn` so a subtle sway back
                // into the `(1e-4, 0.005)` band during the 15-frame hysteresis window never re-stamps an
                // older large-turn pose.
                slot.stream.clearDrawn();
                slot.lastWeights.fill(0.0f);
                slot.pendingNormalDeltas.assign(psd.header.numNeckVerts, agy_m3::NeckNormalDeltaQuat{});
                RequestNeckNormals(slot);
                rt.frameCount=0;
            }
            if (++slot.inactiveFrames >= 15u) {
                slot.activePose=false;
                slot.inactiveFrames=0u;
                RequestNeckNormals(slot);
            }
        }
        return;
    }
    slot.inactiveFrames = 0u;
    const bool nativeChanged=slot.stream.capture(f,ids);
    if (!slot.activePose || slot.stream.drawn.size()!=ids.size() || nativeChanged || weightChange>=0.005f) {
        thread_local std::vector<agy_m3::Vec3> native,deltas;
        native.resize(ids.size());
        for (std::size_t i=0;i<ids.size();++i) {
            const auto& p=slot.stream.native[i];
            native[i]={p[0],p[1],p[2]};
        }
        agy_m3::EvaluateNeckMuscleDeltasAndDeltaQuats(psd,weights,native.data(),deltas,slot.pendingNormalDeltas);
        slot.stream.drawn.resize(ids.size());
        for (std::size_t i=0;i<ids.size();++i) {
            const auto p=native[i]+deltas[i];
            slot.stream.drawn[i]={p.x,p.y,p.z};
        }
        slot.lastWeights=weights;
        slot.activePose=true;
        RequestNeckNormals(slot);
    }
    slot.stream.apply(f,ids,psd.neckFreeMask);
    // The other tangent components live in a partition. Keep using only the
    // generation that was successfully committed for this skin.
    if (ownsBasis && slot.appliedTangentX.size()==ids.size())
        for (std::size_t i=0;i<ids.size();++i) if (psd.neckFreeMask[i]) {
            auto& current=f[ids[i]*4u+3];
            if (current!=slot.appliedTangentX[i]) slot.originalTangentX[i]=current;
            current=slot.appliedTangentX[i];
        }
    rt.frameCount=0;
}

static bool ReceiverPartitionInstalled(const DynamicNeckMuscleSlot& slot) {
    if (!slot.privatePartition || !slot.partitionOwner) return false;
    auto skin=slot.shape->GetGeometryRuntimeData().skinInstance;
    return skin==slot.partitionOwner && skin->skinPartition==slot.privatePartition;
}

// The caller holds the renderer and neck locks. A busy skin remains queued.
static bool RestoreNeckPartition(DynamicNeckMuscleSlot& slot) {
    if (!slot.privatePartition || !slot.partitionOwner) return true;
    auto* skin=slot.partitionOwner.get();
    SkinTryLockGuard guard(skin);
    if (!guard.acquired) return false;
    const bool owns=skin->skinPartition==slot.privatePartition;
    if (owns) skin->skinPartition=slot.origPartition;
    if (owns && slot.psd && !slot.appliedTangentX.empty() && slot.shape->GetGeometryRuntimeData().skinInstance.get()==skin) {
        auto& rt=slot.shape->GetDynamicTrishapeRuntimeData();
        RE::BSSpinLockGuard lock(rt.lock);
        if (auto* f=NeckStreamData(slot)) {
            const auto& ids=slot.psd->neckVertIndices;
            for (std::size_t i=0;i<slot.appliedTangentX.size();++i) {
                auto& current=f[4u*ids[i]+3];
                if (slot.psd->neckFreeMask[i] && current==slot.appliedTangentX[i]) current=slot.originalTangentX[i];
            }
            rt.frameCount=0;
        }
    }
    if (owns && slot.appliedReceiverBasis && slot.shape->GetGeometryRuntimeData().skinInstance.get()==skin) {
        auto& rt=slot.shape->GetDynamicTrishapeRuntimeData();
        RE::BSSpinLockGuard lock(rt.lock);
        if (auto* f=NeckStreamData(slot); f && slot.baseFaceSnapshot) {
            for (auto v:slot.appliedReceiverBasis->receiverVertices)
                if (f[4u*v+3]==slot.appliedReceiverBasis->tangentX[v])
                    f[4u*v+3]=slot.baseFaceSnapshot->tangentX[v];
            rt.frameCount=0;
        }
    }
    slot.appliedReceiverBasis.reset();
    slot.cleanFaceSnapshot=slot.baseFaceSnapshot;
    slot.privatePartition.reset();
    slot.ownedVertexBuffer.Reset();
    slot.origPartition.reset();
    slot.partitionOwner.reset();
    slot.appliedTangentX.clear();
    slot.originalTangentX.clear();
    slot.authoredRestBasis.clear();
    if (!slot.activePose) slot.pendingNormalDeltas.clear();
    slot.privateVertexBytes.clear();
    slot.privateStreams.clear();
    slot.inactiveFrames = 0u;
    slot.faceShieldPinned = false;
    slot.forceFullVertexUpload = false;
    return true;
}

void FlushPendingNeckNormalBuffers(bool rendererLocked=false) noexcept try {
    if (!g_neckRenderWork.load(std::memory_order_acquire)) return;
    auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
    RendererLockGuard renderLock(rendererLocked ? nullptr : renderer);
    RE::BSSpinLockGuard slotLk(g_neckMuscleLock);
    g_neckScene.drain([](auto& slot){return RestoreNeckPartition(slot);});
    if (!renderer) return;
    ComPtr<ID3D11Device> devHolder;
    ComPtr<ID3D11DeviceContext> ctxHolder;
    if (!AcquireCanonicalD3D11DeviceAndContext(renderer, devHolder, ctxHolder) || !devHolder || !ctxHolder) return;
    ID3D11Device* dev = devHolder.Get();
    ID3D11DeviceContext* ctx = ctxHolder.Get();
    for (auto& [id,slot] : g_neckScene.active) {
        if (!slot.normals.pending()) continue;
        const auto generation=slot.normals.requested;
        const bool shieldUpload = slot.forceFullVertexUpload && slot.cleanFaceSnapshot && slot.cleanFaceSnapshot->valid();
        const bool hasReceiver=slot.cleanFaceSnapshot && !slot.cleanFaceSnapshot->receiverVertices.empty();
        const bool pinned=slot.faceShieldPinned || hasReceiver;
        const auto desiredBasis=hasReceiver ? slot.cleanFaceSnapshot : nullptr;
        const bool changeBasis=desiredBasis!=slot.appliedReceiverBasis || (hasReceiver && !ReceiverPartitionInstalled(slot));
        if (!slot.activePose && !pinned && !shieldUpload) {
            if (RestoreNeckPartition(slot)) slot.normals.finish(generation);
            continue;
        }
        if (slot.stream.nativePasses) continue;
        if (changeBasis) {
            auto& rt=slot.shape->GetDynamicTrishapeRuntimeData();
            RE::BSSpinLockGuard dynamicLock(rt.lock);
            if (!NeckStreamData(slot)) continue;
        }
        const bool hasNeckDeltas = slot.activePose && slot.psd &&
            slot.pendingNormalDeltas.size() == slot.psd->header.numNeckVerts;
        const bool restorePinnedBasis=metahead_fw::NeckNormalUpload::needsPinnedRest(slot.activePose,pinned,!slot.appliedTangentX.empty());
        if (!hasNeckDeltas && !shieldUpload && !restorePinnedBasis) {
            if (!slot.activePose && pinned) {
                // Keep clean private partition pinned with authored rest neck normals.
                slot.normals.finish(generation);
            }
            continue;
        }
        auto skin=slot.shape->GetGeometryRuntimeData().skinInstance;
        if (!skin || !skin->skinPartition) continue;
        if (slot.partitionOwner && slot.partitionOwner!=skin) {
            // Ownership changed during a queued upload. Re-evaluate layout and
            // pending work on the next pass after releasing the old partition.
            (void)RestoreNeckPartition(slot);
            continue;
        }
        SkinTryLockGuard skinLk(skin.get());
        if (!skinLk.acquired) {
            if (slot.retryLogs++<2 && g_log) g_log->info("[NeckStream] actor={:08X} normalUpload=retry skinBusy",slot.actorId);
            continue;
        }

        if (skin->skinPartition==slot.unsupportedPartition) {
            slot.forceFullVertexUpload = false;
            slot.normals.finish(generation);
            continue;
        }
        auto unsupported=[&] {
            slot.unsupportedPartition=skin->skinPartition;
            slot.forceFullVertexUpload = false;
            slot.normals.finish(generation);
            if (g_log && slot.retryLogs++<2) g_log->info("[NeckStream] actor={:08X} normalUpload=original unsupportedPartition",slot.actorId);
        };
        // Lazily deep-copy NiSkinPartition with a private GPU vertex buffer (mirrors PrivateHairPartition pattern!)
        bool freshlyCloned = false;
        if (!slot.privatePartition || skin->skinPartition.get() != slot.privatePartition.get()) {
            const auto& src = *skin->skinPartition;
            const auto layout = ReadFaceStreamLayout(src);
            if (!layout.valid() || src.vertexCount != slot.vertexCount ||
                (slot.cleanFaceSnapshot && !layout.matches(*slot.cleanFaceSnapshot))) {unsupported();continue;}
            auto* donor = src.partitions[0].buffData;
            if (!donor || !donor->vertexBuffer) continue;
            std::uint64_t vdesc{};
            std::memcpy(&vdesc, &donor->vertexDesc, sizeof(vdesc));
            const std::uint32_t stride = static_cast<std::uint32_t>((vdesc & 15u) * 4u);
            metahead_fw::NeckVertexBytes writableBytes{};
            if (slot.psd) {
                const auto writable=metahead_fw::NeckVertexBytes::fromMask(src.vertexCount,stride,
                    slot.psd->neckVertIndices,slot.psd->neckFreeMask);
                if (!writable) {unsupported();continue;}
                writableBytes = *writable;
            }
            using Vertex=RE::BSGraphics::Vertex::Attribute;
            const auto normal=donor->vertexDesc.GetAttributeOffset(Vertex::VA_NORMAL);
            const auto tangent=donor->vertexDesc.GetAttributeOffset(Vertex::VA_BINORMAL);
            if (!donor->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_NORMAL) ||
                !donor->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_TANGENT) ||
                normal==tangent || normal+4u>stride || tangent+4u>stride) {unsupported();continue;}
            const std::size_t bytes = static_cast<std::size_t>(src.vertexCount) * stride;
            auto* vb = reinterpret_cast<ID3D11Buffer*>(donor->vertexBuffer);
            D3D11_BUFFER_DESC gpuDesc{};
            vb->GetDesc(&gpuDesc);
            if (gpuDesc.ByteWidth < bytes) continue;

            RE::NiPointer<RE::NiObject> copy;
            skin->skinPartition->CreateDeepCopy(copy);
            if (!copy || copy.get() == skin->skinPartition.get()) continue;
            auto* dstPart = static_cast<RE::NiSkinPartition*>(copy.get());
            if (dstPart->numPartitions != src.numPartitions || dstPart->numPartitions > dstPart->partitions.size() ||
                !dstPart->partitions[0].buffData) continue;

            // Some engine copies retain source draw records or CPU vertex storage.
            // Only mutate private records with the same full-head vertex layout.
            bool privateRecords=true;
            for (std::uint32_t i=0;privateRecords && i<src.numPartitions;++i) {
                const auto* original=src.partitions[i].buffData;
                const auto* local=dstPart->partitions[i].buffData;
                if (!original || !local || original->vertexBuffer!=donor->vertexBuffer ||
                    std::memcmp(&original->vertexDesc,&donor->vertexDesc,sizeof(vdesc)) ||
                    std::memcmp(&local->vertexDesc,&donor->vertexDesc,sizeof(vdesc))) {privateRecords=false;break;}
                for (std::uint32_t j=0;j<src.numPartitions;++j) {
                    const auto* other=src.partitions[j].buffData;
                    if (local==other) {
                        privateRecords=false;break;
                    }
                }
            }
            if (!privateRecords) {unsupported();continue;}
            std::vector<std::pair<RE::BSGraphics::TriShape*,std::uint8_t*>> streams;
            streams.reserve(dstPart->numPartitions);
            for (std::uint32_t i=0;i<dstPart->numPartitions;++i) {
                auto* record=dstPart->partitions[i].buffData;
                streams.emplace_back(record,record->rawVertexData);
            }
            slot.unsupportedPartition.reset();
            slot.privateVertexBytes.resize(bytes);
            if (slot.cleanFaceSnapshot && slot.cleanFaceSnapshot->valid() &&
                slot.cleanFaceSnapshot->vertexCount == src.vertexCount &&
                slot.cleanFaceSnapshot->stride == stride &&
                slot.cleanFaceSnapshot->bytes.size() == bytes)
            {
                // Seed from immutable pack NIF bytes so an earlier external normal overwrite
                // on the shared donor partition can never poison this actor's private buffer.
                std::memcpy(slot.privateVertexBytes.data(), slot.cleanFaceSnapshot->bytes.data(), bytes);
            } else {
                D3D11_BUFFER_DESC staging{};
                staging.ByteWidth = gpuDesc.ByteWidth;
                staging.Usage = D3D11_USAGE_STAGING;
                staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                ComPtr<ID3D11Buffer> readable;
                if (FAILED(dev->CreateBuffer(&staging, nullptr, readable.GetAddressOf()))) continue;
                ctx->CopyResource(readable.Get(), vb);
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (FAILED(ctx->Map(readable.Get(), 0, D3D11_MAP_READ, 0, &mapped))) continue;
                std::memcpy(slot.privateVertexBytes.data(), mapped.pData, bytes);
                ctx->Unmap(readable.Get(), 0);
            }

            D3D11_BUFFER_DESC own{};
            own.ByteWidth = static_cast<UINT>(bytes);
            own.Usage = D3D11_USAGE_DEFAULT;
            own.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA init{};
            init.pSysMem = slot.privateVertexBytes.data();
            ComPtr<ID3D11Buffer> ownVB;
            if (FAILED(dev->CreateBuffer(&own, &init, ownVB.GetAddressOf()))) continue;

            ID3D11Buffer* rawOwn = ownVB.Get();
            for (std::uint32_t pi = 0; pi < dstPart->numPartitions; ++pi) {
                auto* bd = dstPart->partitions[pi].buffData;
                if (!bd) continue;
                if (bd->vertexBuffer) reinterpret_cast<ID3D11Buffer*>(bd->vertexBuffer)->Release();
                rawOwn->AddRef();
                bd->vertexBuffer = reinterpret_cast<RE::ID3D11Buffer*>(rawOwn);
            }
            slot.partitionOwner=skin;
            slot.appliedTangentX.clear();
            slot.originalTangentX.clear();
            slot.authoredRestBasis.clear();
            slot.origPartition = skin->skinPartition;
            slot.privatePartition.reset(dstPart);
            slot.ownedVertexBuffer = ownVB;
            slot.privateStreams=std::move(streams);
            slot.descriptor=vdesc;
            slot.normalUploadBytes = writableBytes;
            slot.partialNormalUpload = dev->GetFeatureLevel()>=D3D_FEATURE_LEVEL_10_0 &&
                ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE;
            slot.normalOffset=normal;
            slot.tangentOffset=tangent;
            slot.stride = stride;
            skin->skinPartition = slot.privatePartition;
            freshlyCloned = true;
        }

        if (!slot.privatePartition || slot.privateVertexBytes.empty() || slot.stride < 8u) continue;
        const auto& active=*slot.privatePartition;
        const auto& original=*slot.origPartition;
        if (active.numPartitions != slot.privateStreams.size() || active.numPartitions > active.partitions.size() ||
            original.numPartitions > original.partitions.size()) {unsupported();continue;}
        bool validRecords=true;
        for (std::uint32_t i=0;i<active.numPartitions;++i) {
            const auto* record=active.partitions[i].buffData;
            if (!record || record!=slot.privateStreams[i].first ||
                std::memcmp(&record->vertexDesc,&slot.descriptor,sizeof(slot.descriptor))) {validRecords=false;break;}
        }
        if (!validRecords) {unsupported();continue;}
        auto* dstBuff = slot.privatePartition->partitions[0].buffData;
        if (!dstBuff || !dstBuff->vertexBuffer) continue;

        auto& patched = slot.privateVertexBytes;
        const bool fullRestore = shieldUpload || freshlyCloned;
        if (fullRestore && slot.cleanFaceSnapshot && slot.cleanFaceSnapshot->valid() &&
            slot.cleanFaceSnapshot->bytes.size() == patched.size() &&
            slot.cleanFaceSnapshot->stride == slot.stride)
        {
            if (slot.psd && slot.activePose && !changeBasis) {
                metahead_fw::RestoreNonNeckFaceVertices(
                    patched, *slot.cleanFaceSnapshot,
                    slot.psd->neckVertIndices, slot.psd->neckFreeMask);
            } else {
                std::memcpy(patched.data(), slot.cleanFaceSnapshot->bytes.data(), patched.size());
            }
        }

        auto& rt=slot.shape->GetDynamicTrishapeRuntimeData();
        RE::BSSpinLockGuard dynamicLock(rt.lock);
        auto* f=NeckStreamData(slot);

        if ((hasNeckDeltas || restorePinnedBasis || changeBasis) && !f) continue;
        if (changeBasis) {
            // A re-fit starts from the immutable donor. Write only the tangent component of
            // the actor's dynamic float4, leaving posed positions and expressions intact.
            const auto& affected=desiredBasis ? desiredBasis->receiverVertices : slot.appliedReceiverBasis->receiverVertices;
            for (auto v:affected) f[4u*v+3]=slot.cleanFaceSnapshot->tangentX[v];
            slot.authoredRestBasis.clear();
            rt.frameCount=0;
        }
        const auto authoredX=slot.cleanFaceSnapshot ? std::span<const float>(slot.cleanFaceSnapshot->tangentX) : std::span<const float>{};
        bool first = freshlyCloned;
        if (hasNeckDeltas || restorePinnedBasis) {
            const auto& psd = *slot.psd;
            const std::size_t nV = psd.header.numNeckVerts;
            first = first || slot.originalTangentX.empty() || slot.authoredRestBasis.size() != nV;
            slot.originalTangentX.resize(nV);
            slot.appliedTangentX.resize(nV);
            if (first) {
                slot.authoredRestBasis.resize(nV);
                for (std::size_t i = 0; i < nV; ++i) {
                    const std::size_t gi = psd.neckVertIndices[i];
                    const std::size_t off = gi * slot.stride;
                    auto& rest = slot.authoredRestBasis[i];
                    std::memcpy(rest.nrmAndTuY, patched.data() + off + slot.normalOffset, 4u);
                    std::memcpy(rest.bitAndTuZ, patched.data() + off + slot.tangentOffset, 4u);
                    const float origW = f[4u * gi + 3];
                    slot.originalTangentX[i] = origW;
                    rest.tuX = metahead_fw::neckRestTangentX(authoredX,gi,origW);
                }
            } else {
                for (std::size_t i = 0; i < nV; ++i) if (psd.neckFreeMask[i]) {
                    const float w = f[4u * psd.neckVertIndices[i] + 3];
                    if (w != slot.appliedTangentX[i]) {
                        slot.originalTangentX[i] = w;
                        slot.authoredRestBasis[i].tuX = metahead_fw::neckRestTangentX(authoredX,psd.neckVertIndices[i],w);
                    }
                }
            }
            for (std::size_t i = 0; i < nV; ++i) {
                if (psd.neckFreeMask[i] == 0u) continue; // Keep exact welded cranial border & body collar normals!
                agy_m3::PackedNeckVertexBasis rotated{};
                // A delayed identity upload may arrive after the pose retires.
                // The private buffer and dynamic W must still return to rest together.
                if (restorePinnedBasis) rotated=slot.authoredRestBasis[i];
                else agy_m3::ApplyNeckBasisDeltaRotation(slot.authoredRestBasis[i],slot.pendingNormalDeltas[i],rotated);
                const std::size_t gi = psd.neckVertIndices[i];
                const std::size_t off = gi * slot.stride;
                std::memcpy(patched.data()+off+slot.normalOffset,rotated.nrmAndTuY,4u);
                std::memcpy(patched.data()+off+slot.tangentOffset,rotated.bitAndTuZ,4u);
                slot.appliedTangentX[i] = rotated.tuX;
            }
        }
        // Ensure all partitions stay bound to our single private GPU vertex buffer
        // (guards against external SKSE plugins swapping `buffData->vertexBuffer`, e.g. bBodyMorphRebind=1).
        auto* canonicalVb = slot.ownedVertexBuffer
            ? slot.ownedVertexBuffer.Get()
            : reinterpret_cast<ID3D11Buffer*>(dstBuff->vertexBuffer);
        auto* canonicalReVb = reinterpret_cast<RE::ID3D11Buffer*>(canonicalVb);
        for (std::uint32_t i=0;i<slot.privatePartition->numPartitions;++i) {
            auto* target=slot.privatePartition->partitions[i].buffData;
            if (!target) continue;
            if (target->vertexBuffer != canonicalReVb) {
                if (target->vertexBuffer) reinterpret_cast<ID3D11Buffer*>(target->vertexBuffer)->Release();
                canonicalVb->AddRef();
                target->vertexBuffer = canonicalReVb;
            }
            if (!target->rawVertexData || target->rawVertexData!=slot.privateStreams[i].second ||
                (i && target->rawVertexData==dstBuff->rawVertexData)) continue;
            bool shared=false;
            for (std::uint32_t j=0;j<original.numPartitions;++j) {
                const auto* donor=original.partitions[j].buffData;
                if (donor && donor->rawVertexData==target->rawVertexData) {shared=true;break;}
            }
            // A deep-copy may retain read-only donor CPU data. Its actor-private
            // D3D buffer still receives every normal update below.
            if (!shared) {
                const auto begin = (first || fullRestore) ? 0u : slot.normalUploadBytes.begin;
                const auto end = (first || fullRestore) ? patched.size() : slot.normalUploadBytes.end;
                if (begin < end && end <= patched.size()) {
                    std::memcpy(target->rawVertexData+begin,patched.data()+begin,end-begin);
                }
            }
        }
        if (fullRestore) {
            ctx->UpdateSubresource(canonicalVb, 0, nullptr, patched.data(), 0, 0);
        } else {
            slot.normalUploadBytes.submit(ctx, canonicalVb, patched, slot.partialNormalUpload);
        }
        if (hasNeckDeltas || restorePinnedBasis) {
            const auto& psd = *slot.psd;
            for (std::size_t i=0;i<psd.header.numNeckVerts;++i) if (psd.neckFreeMask[i]) {
                f[4u*psd.neckVertIndices[i]+3] = slot.appliedTangentX[i];
            }
            rt.frameCount=0;
            if (restorePinnedBasis) {
                slot.appliedTangentX.clear();
                slot.originalTangentX.clear();
                slot.authoredRestBasis.clear();
            }
        }
        slot.appliedReceiverBasis=desiredBasis;
        slot.forceFullVertexUpload = false;
        slot.normals.finish(generation);
        if (!slot.loggedBasis && g_log) {
            slot.loggedBasis=true;
            g_log->info("[NeckStream] actor={:08X} normalUpload=committed generation={} neckVertices={} stride={} normalOffset={} tangentOffset={}",
                slot.actorId,generation,slot.psd ? slot.psd->header.numNeckVerts : 0u,slot.stride,slot.normalOffset,slot.tangentOffset);
        }
    }
    g_neckRenderWork.store(!g_neckScene.retired.empty() || std::any_of(g_neckScene.active.begin(),g_neckScene.active.end(),
        [](const auto& pair){return pair.second.normals.pending();}),std::memory_order_release);
} catch (const std::bad_alloc&) {
    // The generation stays pending; RAII releases both locks and temporary buffers.
}

using FaceBasis = std::shared_ptr<const metahead_fw::CleanFaceVertexSnapshot>;

static DynamicNeckMuscleSlot* FindReceiverNeckLocked(RE::FormID actor, RE::BSGeometry* head) {
    for (auto& [id,slot]:g_neckScene.active)
        if (slot.actorId==actor && slot.shape.get()==head) return &slot;
    return nullptr;
}

static bool CanFitReceiverRim(RE::FormID actor,RE::BSGeometry* head) {
    RE::BSSpinLockGuard lock(g_neckMuscleLock);
    const auto* s=FindReceiverNeckLocked(actor,head);
    if (!s || !s->baseFaceSnapshot || s->baseFaceSnapshot->tangentX.empty()) return false;
    auto skin=head->GetGeometryRuntimeData().skinInstance;
    return skin && skin->skinPartition && skin->skinPartition!=s->unsupportedPartition;
}

static FaceBasis ActiveReceiverBasis(RE::FormID actor,RE::BSGeometry* head) {
    RE::BSSpinLockGuard lock(g_neckMuscleLock);
    const auto* s=FindReceiverNeckLocked(actor,head);
    return s && s->appliedReceiverBasis && ReceiverPartitionInstalled(*s) ? s->appliedReceiverBasis : nullptr;
}

static FaceBasis CleanReceiverFace(RE::FormID actor,RE::BSGeometry* head,const std::string& pack) {
    if (auto active=ActiveReceiverBasis(actor,head)) return active;
    return GetCleanFaceVertexSnapshot(pack);
}

// Caller owns the renderer lock. A busy partition keeps its previous geometry/texture
// pair. Never leave a request for a new frame queued after declining its texture.
static bool SetReceiverBasis(RE::FormID actor,RE::BSGeometry* head,const FaceBasis& desired) {
    {
        RE::BSSpinLockGuard lock(g_neckMuscleLock);
        auto* s=FindReceiverNeckLocked(actor,head);
        if (!s || !s->baseFaceSnapshot) return !desired;
        if (s->appliedReceiverBasis==desired && (!desired || ReceiverPartitionInstalled(*s))) return true;
        s->cleanFaceSnapshot=desired ? desired : s->baseFaceSnapshot;
        s->forceFullVertexUpload=true;
        RequestNeckNormals(*s);
    }
    FlushPendingNeckNormalBuffers(true);
    RE::BSSpinLockGuard lock(g_neckMuscleLock);
    auto* s=FindReceiverNeckLocked(actor,head);
    if (!s) return !desired;
    if (s->appliedReceiverBasis==desired && (!desired || ReceiverPartitionInstalled(*s))) return true;
    s->cleanFaceSnapshot=s->appliedReceiverBasis ? s->appliedReceiverBasis : s->baseFaceSnapshot;
    s->forceFullVertexUpload=true;
    RequestNeckNormals(*s);
    return false;
}

RE::BSSpinLock                      g_fastTableLock;
std::array<FastManagedFaceNode, 64> g_fastTable{};
std::atomic<std::uint64_t>          g_managedFaceBits{0};
std::size_t                         g_fastTableEvictCursor = 0u;

inline void PublishManagedFacesLocked() noexcept {
    const auto bits=metahead_fw::FaceMembershipBits(g_fastTable,[](const auto& slot) {
        return reinterpret_cast<std::uintptr_t>(slot.faceNode);
    });
    g_managedFaceBits.store(bits,std::memory_order_release);
}

inline bool MayManageFace(const RE::BSFaceGenNiNode* face) noexcept {
    return (g_managedFaceBits.load(std::memory_order_acquire) &
        metahead_fw::FaceAddressBit(reinterpret_cast<std::uintptr_t>(face)))!=0;
}
RE::BSSpinLock                      g_telemetryLock;
metahead_fw::StudioTelemetryView    g_telemetry{};
std::atomic<std::uint32_t>          g_anticlipCounter{ 0 };

bool UpsertFastManagedNode(
    RE::BSFaceGenNiNode* fn,
    RE::BSDynamicTriShape* head,
    RE::Actor* actor,
    const agy_m3::CanonicalGeometryPack* gpack, const std::shared_ptr<const std::uint8_t>& basisLease,
    const agy_m3::NeckMusclePsdPack* neckPsd,
    const std::array<metahead_fw::StudioExpressionPreset, 7>* studioExprs,
    const metahead_fw::ActorCustomizationState& st,
    RE::BSDynamicTriShape* lash, std::shared_ptr<const metahead_fw::LashPoseBinding> lashPose,
    bool isStudioPoseTarget = false,
    std::uint32_t studioPreviewExpr = 0u) noexcept
{
    if (!fn || !head || !actor || !gpack) return false;
    const RE::FormID fid = actor->GetFormID();
    RE::BSSpinLockGuard guard(g_fastTableLock);
    // Match by `faceNode` OR `ownerActor` / `ownerFid` so `DoReset3D` replaces the actor's old `faceNode`
    // in-place instead of leaving zombie entries that eventually exhaust `g_fastTable`!
    FastManagedFaceNode* targetSlot = nullptr;
    for (auto& slot : g_fastTable) {
        if (slot.faceNode == fn || slot.ownerActor == actor || (fid != 0u && slot.ownerFid == fid)) {
            if (!targetSlot) {
                targetSlot = &slot;
            } else {
                ForgetNeckRegistration(slot.neckRegistration);
                slot = {};
            }
        }
    }
    if (targetSlot) {
        const std::uint32_t nextExpr = isStudioPoseTarget ? studioPreviewExpr : 0u;

        if (targetSlot->ownerActor != actor || targetSlot->faceNode != fn) {
            targetSlot->observedNeckLength = targetSlot->observedHeadLength = -1;
            targetSlot->observedJumpLogs = 0;
            targetSlot->lastBonePassTime = -1.0f;
            targetSlot->wasStressApplied = false;
            targetSlot->wasPreviewExprApplied = false;
            targetSlot->exprResponse.Reset();
        }
        const bool registerNeck=targetSlot->ownerActor!=actor || targetSlot->ownerFid!=fid || targetSlot->faceNode!=fn ||
            targetSlot->headShape!=head || targetSlot->neckMusclePsd!=neckPsd || targetSlot->geomEnabled!=st.geometryEngineEnabled;
        if (registerNeck) {
            ForgetNeckRegistration(targetSlot->neckRegistration);
            targetSlot->neckRegistration=st.geometryEngineEnabled ? RegisterNeck(fid,head,neckPsd,st.packId,basisLease) : 0;
        }
        targetSlot->lash.reset(lash);
        targetSlot->lashPose=lashPose;
        targetSlot->faceNode = fn;
        targetSlot->headShape = head;
        targetSlot->ownerActor = actor;
        targetSlot->ownerFid = fid;
        targetSlot->basisLease = basisLease;
        targetSlot->geomPack = gpack;
        targetSlot->neckMusclePsd = neckPsd;
        targetSlot->studioExpressions = studioExprs;
        targetSlot->geomEnabled = st.geometryEngineEnabled;
        targetSlot->cervicalEnabled = st.cervicalPoiseEnabled;
        targetSlot->cervicalStrength = st.cervicalPoiseStrength;
        targetSlot->neckMuscleStrength = st.neckMuscleStrength;
        targetSlot->antiClipEnabled = st.antiClipEnabled;
        targetSlot->stressDemoActive = st.stressBlinkHappyDemo;
        if (registerNeck || !isStudioPoseTarget) targetSlot->portraitMuscleWeights.reset();
        targetSlot->isStudioPoseTarget = isStudioPoseTarget;
        targetSlot->studioPreviewExpr = nextExpr;
        PublishManagedFacesLocked();
        return registerNeck && targetSlot->neckRegistration!=0;
    }

    auto fillFreshSlot = [&](FastManagedFaceNode& slot) noexcept {
        ForgetNeckRegistration(slot.neckRegistration);
        slot = {};
        slot.neckRegistration=st.geometryEngineEnabled ? RegisterNeck(fid,head,neckPsd,st.packId,basisLease) : 0;
        slot.lash.reset(lash);
        slot.lashPose=lashPose;
        slot.faceNode = fn;
        slot.headShape = head;
        slot.ownerActor = actor;
        slot.ownerFid = fid;
        slot.basisLease = basisLease;
        slot.geomPack = gpack;
        slot.neckMusclePsd = neckPsd;
        slot.studioExpressions = studioExprs;
        slot.geomEnabled = st.geometryEngineEnabled;
        slot.cervicalEnabled = st.cervicalPoiseEnabled;
        slot.cervicalStrength = st.cervicalPoiseStrength;
        slot.neckMuscleStrength = st.neckMuscleStrength;
        slot.antiClipEnabled = st.antiClipEnabled;
        slot.stressDemoActive = st.stressBlinkHappyDemo;
        slot.isStudioPoseTarget = isStudioPoseTarget;
        slot.studioPreviewExpr = isStudioPoseTarget ? studioPreviewExpr : 0u;
    };

    for (auto& slot : g_fastTable) {
        if (slot.faceNode == nullptr) {
            fillFreshSlot(slot);
            PublishManagedFacesLocked();
            return slot.neckRegistration!=0;
        }
    }
    // Round-robin fallback eviction (never evict the active Studio pose target)
    for (std::size_t n = 0u; n < g_fastTable.size(); ++n) {
        const std::size_t idx = (g_fastTableEvictCursor + n) % g_fastTable.size();
        if (!g_fastTable[idx].isStudioPoseTarget) {
            g_fastTableEvictCursor = (idx + 1u) % g_fastTable.size();
            fillFreshSlot(g_fastTable[idx]);
            PublishManagedFacesLocked();
            return g_fastTable[idx].neckRegistration!=0;
        }
    }
    return false;
}

struct StudioFallbackPoseState {
    RE::BSFaceGenNiNode* faceNode = nullptr;
    RE::Actor*           ownerActor = nullptr;
    std::uint64_t        session = 0;
    float                actorBaseHeading = 0.0f;
    float                yawRad = 0.0f;
    float                pitchRad = 0.0f;
    agy_m3::StudioTurnBasis turnBasis{};
    std::uint32_t        previewExpr = 0u;
    bool                 wasPreviewApplied = false;
};

RE::BSSpinLock          g_studioFallbackLock;
StudioFallbackPoseState g_studioFallbackPose{};
std::atomic<RE::BSFaceGenNiNode*> g_studioFallbackFace{nullptr};

void UpdateFastStudioPoseTarget(
    RE::Actor* targetActor,
    bool active,
    float yawRad,
    float pitchRad,
    std::uint32_t previewExpr = 0u,
    float actorBaseHeading = 0.0f,
    bool allowTurn = true, std::uint64_t session = 0) noexcept
{
    {
        RE::BSSpinLockGuard guard(g_fastTableLock);
        for (auto& slot : g_fastTable) {
            if (!slot.faceNode) continue;
            if (active && targetActor && slot.ownerActor == targetActor) {

                if (!allowTurn || (std::abs(yawRad)<=.001f && std::abs(pitchRad)<=.001f)) slot.portraitMuscleWeights.reset();
                slot.isStudioPoseTarget = true;
                slot.studioPreviewExpr = previewExpr;
            } else {

                slot.portraitMuscleWeights.reset();
                slot.isStudioPoseTarget = false;
                slot.studioPreviewExpr = 0u;
            }
        }
    }
    {
        RE::BSFaceGenNiNode* fn = (active && targetActor) ? targetActor->GetFaceNodeSkinned() : nullptr;
        RE::BSSpinLockGuard fg(g_studioFallbackLock);
        if (active && targetActor && fn) {

            if (g_studioFallbackPose.faceNode != fn || g_studioFallbackPose.ownerActor != targetActor) {
                g_studioFallbackPose.wasPreviewApplied = false;
                g_studioFallbackPose.turnBasis = {};
            }
            g_studioFallbackPose.faceNode = fn;
            g_studioFallbackPose.ownerActor = targetActor;
            g_studioFallbackPose.session = session;
            g_studioFallbackPose.actorBaseHeading = actorBaseHeading;
            if (!allowTurn) g_studioFallbackPose.turnBasis = {};
            g_studioFallbackPose.yawRad = allowTurn ? yawRad : 0.f;
            g_studioFallbackPose.pitchRad = allowTurn ? pitchRad : 0.f;
            g_studioFallbackPose.previewExpr = previewExpr;
        } else {
            g_studioFallbackPose = {};
        }
        g_studioFallbackFace.store(g_studioFallbackPose.faceNode,std::memory_order_release);
    }
}

// SkyrimSE `BSFaceGenKeyframeMultiple::isUpdated` (+0x1C) means `isZeroed / isClean`:
//   - `Reset(true)` (`0x1403D14B0`) returns immediately when `isUpdated == true` (already zeroed)
//   - `TransitionUpdate` (`0x1403D17D0`) sets `isUpdated = false` whenever non-zero weights exist
// Always mark non-zero writes with `isUpdated = false` and fully-zeroed buffers with `isUpdated = true`.
inline void MarkFaceGenKeyframeActive(RE::BSFaceGenKeyframeMultiple& kf) noexcept {
    kf.isUpdated = false;
}

inline void MarkFaceGenKeyframeZeroed(RE::BSFaceGenKeyframeMultiple& kf) noexcept {
    kf.isUpdated = true;
}

inline void RefreshFaceGenKeyframeZeroState(RE::BSFaceGenKeyframeMultiple& kf) noexcept {
    if (!kf.values || kf.count == 0u) {
        kf.isUpdated = true;
        return;
    }
    for (std::uint32_t i = 0; i < kf.count; ++i) {
        if (std::abs(kf.values[i]) > 1e-6f) {
            kf.isUpdated = false;
            return;
        }
    }
    kf.isUpdated = true;
}

// Only the synchronous, main-thread portrait pass can write preview weights.
thread_local RE::BSFaceGenNiNode* g_portraitPass = nullptr;

struct PortraitExpression {
    RE::NiPointer<RE::BSFaceGenAnimationData> source;
    RE::FormID actor = 0;
    std::array<metahead::PortraitChannel, 6> channels{};
    bool beforeOverride = false, appliedOverride = false;

    static auto Keys(RE::BSFaceGenAnimationData& a) noexcept {
        return std::array{&a.expressionKeyFrame, &a.expression3, &a.modifierKeyFrame,
                          &a.modifier3, &a.phenomeKeyFrame, &a.phoneme3};
    }

    bool Begin(RE::FormID fid, RE::BSFaceGenAnimationData& a) noexcept {
        const auto keys = Keys(a);
        for (auto* k : keys) if (k->count > channels.front().before.size() || (k->count && !k->values)) return false;
        if (!source) {
            source.reset(&a);
            actor = fid;
            beforeOverride = a.exprOverride;
            for (size_t i=0; i<keys.size(); ++i) {
                auto& c = channels[i];
                c.count = keys[i]->count;
                c.storage = keys[i]->values;
                if (c.count) std::copy_n(c.storage, c.count, c.before.begin());
            }
        }
        if (actor != fid || source.get() != &a) return false;
        for (size_t i=0; i<keys.size(); ++i)
            if (keys[i]->values != channels[i].storage || keys[i]->count != channels[i].count) return false;
        for (auto* k : keys) {
            if (k->count) std::fill_n(k->values, k->count, 0.f);
            MarkFaceGenKeyframeZeroed(*k);
        }
        a.exprOverride = false;
        return true;
    }

    void Remember(RE::BSFaceGenAnimationData& a) noexcept {
        const auto keys = Keys(a);
        for (size_t i=0; i<keys.size(); ++i)
            if (keys[i]->count) std::copy_n(keys[i]->values, keys[i]->count, channels[i].applied.begin());
        appliedOverride = a.exprOverride;
    }

    void Release() noexcept {
        if (source) {
            RE::BSSpinLockGuard guard(source->lock);
            const auto keys = Keys(*source);
            for (size_t i=0; i<keys.size(); ++i) {
                auto& c = channels[i];
                auto& k = *keys[i];
                if (k.count != c.count || k.values != c.storage) continue;
                c.Restore(k.values, k.count);
                RefreshFaceGenKeyframeZeroState(k);
            }
            if (source->exprOverride == appliedOverride) source->exprOverride = beforeOverride;
        }
        source = nullptr;
        actor = 0;
    }
};

PortraitExpression g_portraitExpression;

void ClearStudioPreviewExpressionOnActor(RE::Actor* actor) noexcept {
    if (!actor || actor->GetFormID() != g_portraitExpression.actor) return;
    g_portraitExpression.Release();
    if (auto* face = actor->GetFaceNodeSkinned(); face && face->GetUserData() == actor) {
        face->GetRuntimeData().lastTime = -1.f;
        face->GetRuntimeData().flags |= 1u;
    }
}

void RemoveFastManagedActor(RE::Actor* actor) noexcept {
    if (!actor) return;
    const RE::FormID fid = actor->GetFormID();
    RE::BSSpinLockGuard guard(g_fastTableLock);
    for (auto& slot : g_fastTable) {
        if (slot.ownerActor == actor || (fid != 0u && slot.ownerFid == fid)) {
            ForgetNeckRegistration(slot.neckRegistration);
            slot = {};
        }
    }
    PublishManagedFacesLocked();
}

void RemoveFastManagedActorByFid(RE::FormID fid) noexcept {
    if (fid == 0u) return;
    RE::BSSpinLockGuard guard(g_fastTableLock);
    for (auto& slot : g_fastTable) {
        if (slot.ownerFid == fid) {
            ForgetNeckRegistration(slot.neckRegistration);
            slot = {};
        }
    }
    PublishManagedFacesLocked();
}

void ClearAllFastManagedNodes() noexcept {
    {
        RE::BSSpinLockGuard guard(g_fastTableLock);
        for (auto& slot : g_fastTable) { ForgetNeckRegistration(slot.neckRegistration);slot = {}; }
        g_managedFaceBits.store(0u, std::memory_order_release);
    }
    {
        RE::BSSpinLockGuard vg(g_studioFallbackLock);
        g_studioFallbackPose = {};
        g_studioFallbackFace.store(nullptr,std::memory_order_release);
    }
}

void PropagateHeadChildWorldDelta(
    RE::NiAVObject* obj,
    const agy_m3::Mat3& rotDelta,
    const agy_m3::Vec3& oldHeadPos,
    const agy_m3::Vec3& newHeadPos,
    int depth) noexcept
{
    if (!obj || depth > 8 || !metahead::FiniteStagePoint(obj->world.translate) ||
        !metahead::UsablePoseRotation(ToCoreMat3(obj->world.rotate))) return;
    const agy_m3::Vec3 rel = {
        obj->world.translate.x - oldHeadPos.x,
        obj->world.translate.y - oldHeadPos.y,
        obj->world.translate.z - oldHeadPos.z
    };
    const agy_m3::Vec3 newPos = newHeadPos + rotDelta.Mul(rel);
    if (!metahead::FiniteStagePoint(newPos)) return;
    obj->world.translate = { newPos.x, newPos.y, newPos.z };
    obj->world.rotate = ToNiMat3(rotDelta * ToCoreMat3(obj->world.rotate));

    if (auto* node = obj->AsNode()) {
        for (auto& ch : node->GetChildren()) {
            if (ch) PropagateHeadChildWorldDelta(ch.get(), rotDelta, oldHeadPos, newHeadPos, depth + 1);
        }
    }
}

// Pure rotational Neck + Head pose applier (`0.000000` mutation to `neck->local.translate` or `head->local.translate`,
// and `writeLocalRot == false` during gameplay so TDM / Havok / partial-body AnimObject blends never fight persistent `local.rotate`!)
void ApplyPureRotationalNeckHeadPose(
    RE::NiAVObject* neck,
    RE::NiAVObject* head,
    const agy_m3::Mat3& newNeckWorldRot,
    const agy_m3::Mat3& newHeadWorldRot,
    bool rotateNeck,
    bool writeLocalRot = false) noexcept
{
    if (!neck || !head || neck==head || !metahead::FiniteStagePoint(neck->world.translate) ||
        !metahead::FiniteStagePoint(head->world.translate) ||
        !metahead::UsablePoseRotation(newNeckWorldRot) || !metahead::UsablePoseRotation(newHeadWorldRot) ||
        !metahead::UsablePoseRotation(ToCoreMat3(neck->world.rotate)) ||
        !metahead::UsablePoseRotation(ToCoreMat3(head->world.rotate))) return;

    const auto oldNeckRot = ToCoreMat3(neck->world.rotate);
    if (rotateNeck && (writeLocalRot || agy_m3::PoseRotationChanged(oldNeckRot, newNeckWorldRot))) {
        const agy_m3::Mat3 neckRotDelta = newNeckWorldRot * oldNeckRot.Transpose();
        const agy_m3::Vec3 neckWPos = { neck->world.translate.x, neck->world.translate.y, neck->world.translate.z };

        neck->world.rotate = ToNiMat3(newNeckWorldRot);
        if (writeLocalRot && neck->parent) {
            const agy_m3::Mat3 pInv = ToCoreMat3(neck->parent->world.rotate).Transpose();
            neck->local.rotate = ToNiMat3(pInv * newNeckWorldRot);
        }
        if (auto* neckNode = neck->AsNode()) {
            for (auto& ch : neckNode->GetChildren()) {
                if (ch) PropagateHeadChildWorldDelta(ch.get(), neckRotDelta, neckWPos, neckWPos, 1);
            }
        }
    }

    const agy_m3::Mat3 curHeadRot = ToCoreMat3(head->world.rotate);
    if (!writeLocalRot && !agy_m3::PoseRotationChanged(curHeadRot, newHeadWorldRot)) return;
    const agy_m3::Mat3 remHeadRotDelta = newHeadWorldRot * curHeadRot.Transpose();
    const agy_m3::Vec3 curHeadWPos = { head->world.translate.x, head->world.translate.y, head->world.translate.z };

    head->world.rotate = ToNiMat3(newHeadWorldRot);
    if (writeLocalRot && head->parent) {
        const agy_m3::Mat3 hpInv = ToCoreMat3(head->parent->world.rotate).Transpose();
        head->local.rotate = ToNiMat3(hpInv * newHeadWorldRot);
    }
    if (auto* headNode = head->AsNode()) {
        for (auto& ch : headNode->GetChildren()) {
            if (ch) PropagateHeadChildWorldDelta(ch.get(), remHeadRotDelta, curHeadWPos, curHeadWPos, 1);
        }
    }
}

using UpdateDownwardPassFn = void (*)(RE::BSFaceGenNiNode*, RE::NiUpdateData&, std::uint32_t);
REL::Relocation<UpdateDownwardPassFn> g_origUpdateDownwardPass;
using FaceOnVisibleFn = void (*)(RE::BSFaceGenNiNode*, RE::NiCullingProcess&, std::int32_t);
REL::Relocation<FaceOnVisibleFn> g_origFaceOnVisible;

bool IsLiveChildOfFaceNode(RE::BSFaceGenNiNode* faceNode, const RE::BSGeometry* candidateGeom) noexcept {
    if (!faceNode || !candidateGeom) return false;
    for (const auto& ch : faceNode->GetChildren()) {
        if (ch.get() == candidateGeom) {
            return true;
        }
    }
    return false;
}

// FaceGen has applied the donor TRI by this point. Translate each lash
// column onto the actual receiving lid while retaining that column's curl.
void ConformAnimatedLash(RE::BSFaceGenNiNode* face,const FastManagedFaceNode& entry) {
    if (!entry.lashPose || !entry.lash || !IsLiveChildOfFaceNode(face,entry.lash.get()) ||
        !IsLiveChildOfFaceNode(face,entry.headShape)) return;
    const auto& pose=*entry.lashPose;
    if (entry.lash->GetTrishapeRuntimeData().vertexCount!=pose.column.size() ||
        entry.headShape->GetTrishapeRuntimeData().vertexCount!=pose.faceVertices) return;
    thread_local std::vector<agy_m3::Vec3> targets;
    auto read=[](const float* stream,size_t i) { return agy_m3::Vec3{stream[4*i],stream[4*i+1],stream[4*i+2]}; };
    {
        auto& rt=entry.headShape->GetDynamicTrishapeRuntimeData();
        RE::BSSpinLockGuard guard(rt.lock);
        if (!rt.dynamicData || rt.dataSize<16*pose.faceVertices) return;
        pose.SampleTargets([&](size_t i){return read(static_cast<const float*>(rt.dynamicData),i);},targets);
    }
    auto& rt=entry.lash->GetDynamicTrishapeRuntimeData();
    RE::BSSpinLockGuard guard(rt.lock);
    if (!rt.dynamicData || rt.dataSize<16*pose.column.size()) return;
    auto* stream=static_cast<float*>(rt.dynamicData);
    if (pose.CorrectColumns(targets,[&](size_t i){return read(stream,i);},[&](size_t i,agy_m3::Vec3 d){
        stream[4*i]+=d.x; stream[4*i+1]+=d.y; stream[4*i+2]+=d.z;
    })) rt.frameCount=0;
}

void ApplyStudioTurnToSkeleton(RE::BSFaceGenNiNode* face, const StudioFallbackPoseState& fallback, bool isManaged) {
    if (!fallback.ownerActor || face->GetUserData() != fallback.ownerActor || IsActorCurrentlySleeping(fallback.ownerActor)) return;
    const bool turning = std::abs(fallback.yawRad) > 1e-3f || std::abs(fallback.pitchRad) > 1e-3f;
    if (turning || fallback.turnBasis.active) {
        RE::NiAVObject* body3D = fallback.ownerActor->Get3D(false);
        auto* neck = body3D ? body3D->GetObjectByName("NPC Neck [Neck]") : fallback.ownerActor->GetNodeByName("NPC Neck [Neck]");
        auto* head = body3D ? body3D->GetObjectByName("NPC Head [Head]") : fallback.ownerActor->GetNodeByName("NPC Head [Head]");
        if (neck && head && neck->parent) {
            // Include helper bones on extended skeletons. These local rotations still belong to the animation.
            auto headLocal = agy_m3::Mat3::Identity();
            auto* parent = head;
            for (unsigned depth = 0; parent && parent != neck && depth < 24; ++depth) {
                headLocal = ToCoreMat3(parent->local.rotate) * headLocal;
                parent = parent->parent;
            }
            auto neckLocal = ToCoreMat3(neck->local.rotate);
            bool valid = false;
            bool changed = false;
            if (parent == neck) {
                RE::BSSpinLockGuard guard(g_studioFallbackLock);
                auto& target = g_studioFallbackPose;
                valid = target.ownerActor == fallback.ownerActor && target.faceNode == face && target.session == fallback.session;
                if (valid) {
                    changed = turning != target.turnBasis.active;
                    target.turnBasis.Sample(turning, neckLocal, headLocal);
                }
            }
            if (valid) {
                const auto neckBase = ToCoreMat3(neck->parent->world.rotate) * neckLocal;
                const auto& n = neck->world.translate;
                const auto& h = head->world.translate;
                const auto pose = agy_m3::StudioTurnFromAnimation(neckBase, neckBase * headLocal,
                    {n.x,n.y,n.z}, {h.x,h.y,h.z}, turning ? fallback.yawRad : 0.f,
                    turning ? fallback.pitchRad : 0.f, fallback.actorBaseHeading);
                ApplyPureRotationalNeckHeadPose(neck, head, pose.newNeckWorldRot, pose.newHeadWorldRot, true, false);
                if (turning && isManaged) {
                    auto* spine=neck->parent;
                    for (unsigned depth=0; spine && spine->name!="NPC Spine2 [Spn2]" && depth<24; ++depth) spine=spine->parent;
                    if (spine && spine->name=="NPC Spine2 [Spn2]") {
                        RE::BSSpinLockGuard guard(g_fastTableLock);
                        for (auto& slot:g_fastTable) if (slot.faceNode==face && slot.ownerActor==fallback.ownerActor &&
                            slot.isStudioPoseTarget && slot.geomPack && slot.neckMusclePsd) {
                            slot.portraitMuscleWeights=agy_m3::EvaluateNeckMusclePoseWeights(
                                *slot.geomPack,ToCoreMat3(spine->world.rotate),pose.newHeadWorldRot,1.f).w;
                            break;
                        }
                    }
                }
                if (changed && g_log) {
                    g_log->info("[StudioTurn] actor={:08X} head={} active={} yawRad={:.3f} pitchRad={:.3f} session={}",
                        fallback.ownerActor->GetFormID(), isManaged ? "meta" : "original", turning, fallback.yawRad, fallback.pitchRad,
                        fallback.session);
                }
            }
        }
    }
}

void HookedUpdateDownwardPass(RE::BSFaceGenNiNode* a_this, RE::NiUpdateData& a_data, std::uint32_t a_arg2) {
    const bool studioOpenFast = g_studioOpen.load(std::memory_order_relaxed);
    const bool maybeManaged=MayManageFace(a_this);
    const bool maybePreview=studioOpenFast && g_studioFallbackFace.load(std::memory_order_acquire)==a_this;
    if (!a_this || !g_gameReady.load(std::memory_order_relaxed) ||
        (!maybeManaged && !maybePreview))
    {
        g_origUpdateDownwardPass(a_this, a_data, a_arg2);
        return;
    }
    FastManagedFaceNode entry{};
    bool isManaged = false;
    StudioFallbackPoseState fallback{};
    bool isVanillaStudioTarget = false;
    {
        if (maybeManaged) {
            RE::BSSpinLockGuard guard(g_fastTableLock);
            for (auto& slot : g_fastTable) {
                if (slot.faceNode == a_this && slot.geomPack && slot.geomPack->loaded) {
                    entry = slot;
                    isManaged = true;
                    break;
                }
            }
        }
        if (isManaged) {
            if (!entry.ownerActor ||
                !IsLiveChildOfFaceNode(a_this, entry.headShape) ||
                entry.headShape->GetUserData() != entry.ownerActor)
            {
                RE::BSSpinLockGuard guard(g_fastTableLock);
                for (auto& slot : g_fastTable) {
                    if (slot.faceNode == a_this && slot.headShape == entry.headShape) {
                        ForgetNeckRegistration(slot.neckRegistration);
                        slot = {};
                    }
                }
                PublishManagedFacesLocked();
                entry = {};
                isManaged = false;
            }
        }
        if (maybePreview) {
            RE::BSSpinLockGuard vg(g_studioFallbackLock);
            if (g_studioFallbackPose.faceNode == a_this && g_studioFallbackPose.ownerActor != nullptr) {
                fallback = g_studioFallbackPose;
                isVanillaStudioTarget = !isManaged;
            }
        }
        if (fallback.ownerActor && a_this->GetUserData() != fallback.ownerActor) {
            fallback = {};
            isVanillaStudioTarget = false;
        }
    }

    const bool timeFace=isManaged && g_log && g_loadedMetaHeadCount.load(std::memory_order_relaxed)>=2;
    const auto faceStart=timeFace ? CrowdClock::now() : CrowdClock::time_point{};
    // Sample animation-owned local translations without rewriting the actor's skeleton.
    // A changed bind collar and a jump in the source animation are separate signals.
    if (g_log && isManaged && entry.geomEnabled && entry.observedJumpLogs < 6) {
        auto skin = entry.headShape->GetGeometryRuntimeData().skinInstance;
        if (skin && skin->skinData && skin->skinData->GetBoneCount()>=3u && skin->bones && skin->numMatrices >= 3 && skin->bones[1] && skin->bones[2] &&
            skin->bones[1]->name == "NPC Neck [Neck]" && skin->bones[2]->name == "NPC Head [Head]") {
            const float n = skin->bones[1]->local.translate.Length(), h = skin->bones[2]->local.translate.Length();
            if (std::isfinite(n) && std::isfinite(h) &&
                (entry.observedNeckLength < 0 || std::abs(n-entry.observedNeckLength) + std::abs(h-entry.observedHeadLength) > .04f)) {
                bool log = false;
                {
                    RE::BSSpinLockGuard guard(g_fastTableLock);
                    for (auto& slot : g_fastTable) {
                        if (slot.faceNode != a_this || slot.ownerActor != entry.ownerActor || slot.headShape != entry.headShape) continue;
                        log = slot.observedNeckLength >= 0 && std::abs(n-slot.observedNeckLength) +
                            std::abs(h-slot.observedHeadLength) > .55f && slot.observedJumpLogs < 6;
                        if (log) ++slot.observedJumpLogs;
                        slot.observedNeckLength=n; slot.observedHeadLength=h; break;
                    }
                }
                if (log && g_log) g_log->info("[AnimationNeck] step actor={:08X} localNeck={:.3f}->{:.3f} localHead={:.3f}->{:.3f}",
                    entry.ownerFid,entry.observedNeckLength,n,entry.observedHeadLength,h);
            }
        }
    }

    // 1. Pre-Pass: Explicit Studio Head Pose / Optional Cervical Sharing (with live NiPointer child verification before dereferencing `entry.headShape`)
    const bool runCervical = !g_cfg.preserveCamera && isManaged && entry.geomEnabled && !entry.isStudioPoseTarget &&
        entry.cervicalEnabled && entry.cervicalStrength > 1e-4f;
    if (runCervical && std::abs(a_data.time - entry.lastBonePassTime) > 1e-6f &&
        !IsActorInSyncedSceneOrFurniturePose(entry.ownerActor) &&
        IsLiveChildOfFaceNode(a_this, entry.headShape) &&
        entry.headShape->GetUserData() == entry.ownerActor)
    {
        {
            RE::BSSpinLockGuard fg(g_fastTableLock);
            for (auto& slot : g_fastTable) {
                if (slot.faceNode == a_this) slot.lastBonePassTime = a_data.time;
            }
        }
        auto skin = entry.headShape->GetGeometryRuntimeData().skinInstance;
        if (skin && skin->skinData && skin->skinData->GetBoneCount()>=3u && skin->bones && skin->numMatrices >= 3u) {
            RE::NiAVObject* spn2 = skin->bones[0];
            RE::NiAVObject* neck = skin->bones[1];
            RE::NiAVObject* head = skin->bones[2];
            // Third-party skeletons may remap the palette. Never apply a
            // head rotation to an arbitrary parent or root by array index.
            if (spn2 && neck && head && spn2->name=="NPC Spine2 [Spn2]" &&
                neck->name=="NPC Neck [Neck]" && head->name=="NPC Head [Head]" &&
                metahead::UsablePoseRotation(ToCoreMat3(spn2->world.rotate)) &&
                metahead::UsablePoseRotation(ToCoreMat3(neck->world.rotate)) &&
                metahead::UsablePoseRotation(ToCoreMat3(head->world.rotate)) &&
                metahead::FiniteStagePoint(neck->world.translate) && metahead::FiniteStagePoint(head->world.translate)) {

                const agy_m3::Vec3 neckWPos1 = { neck->world.translate.x, neck->world.translate.y, neck->world.translate.z };
                const agy_m3::Vec3 headWPos1 = { head->world.translate.x, head->world.translate.y, head->world.translate.z };
                const auto bio = agy_m3::SolveNaturalCervicalBiomechanics(
                    *entry.geomPack,
                    ToCoreMat3(spn2->world.rotate),
                    ToCoreMat3(neck->world.rotate),
                    neckWPos1,
                    ToCoreMat3(head->world.rotate),
                    headWPos1,
                    entry.cervicalStrength);
                {
                    RE::BSSpinLockGuard tl(g_telemetryLock);
                    g_telemetry.lastHorizonRollInDeg = bio.inputHorizonRollDeg;
                    g_telemetry.lastHorizonRollOutDeg = bio.outputHorizonRollDeg;
                    g_telemetry.lastNeckSharedYawDeg = bio.neckSharedYawDeg;
                    g_telemetry.lastUprightWeight = bio.uprightWeight;
                }
                if (bio.modified) {
                    ApplyPureRotationalNeckHeadPose(neck, head, bio.newNeckWorldRot, bio.newHeadWorldRot, false, false);
                }
            }
        }
    } else {
        ApplyStudioTurnToSkeleton(a_this, fallback, isManaged);
    }

    // 1A. P3 Data-Driven Studio Expression Preview (`1..6`, read from `pack.json` `studio_expressions` + universal fallback)
    bool applyPreviewPostPass = false;
    
    std::uint32_t activePreviewExpr = 0u;
    static const std::array<metahead_fw::StudioExpressionPreset, 7> kDefaultStudioExprTable = metahead_fw::MakeDefaultStudioExpressions();
    auto writeFullFacePreviewUnlocked = [&](RE::BSFaceGenAnimationData* animExp, std::uint32_t exprId) noexcept {
        if (exprId == 0u || exprId >= 7u) return;
        if (a_this != g_portraitPass || !fallback.ownerActor ||
            !g_portraitExpression.Begin(fallback.ownerActor->GetFormID(), *animExp)) return;
        const auto& table = (isManaged && entry.studioExpressions) ? *entry.studioExpressions : kDefaultStudioExprTable;
        const auto& preset = table[exprId];

        for (const auto& cw : preset.exp) {
            const float w = std::clamp(cw.weight, 0.0f, 1.0f);
            if (animExp->expressionKeyFrame.values && cw.idx < animExp->expressionKeyFrame.count) {
                animExp->expressionKeyFrame.values[cw.idx] = w;
                MarkFaceGenKeyframeActive(animExp->expressionKeyFrame);
                animExp->exprOverride = true;
            }
            if (animExp->expression3.values && cw.idx < animExp->expression3.count) {
                animExp->expression3.values[cw.idx] = w;
                MarkFaceGenKeyframeActive(animExp->expression3);
            }
        }
        for (const auto& cw : preset.mod) {
            const float w = std::clamp(cw.weight, 0.0f, 1.0f);
            if (animExp->modifierKeyFrame.values && cw.idx < animExp->modifierKeyFrame.count) {
                animExp->modifierKeyFrame.values[cw.idx] = w;
                MarkFaceGenKeyframeActive(animExp->modifierKeyFrame);
            }
            if (animExp->modifier3.values && cw.idx < animExp->modifier3.count) {
                animExp->modifier3.values[cw.idx] = w;
                MarkFaceGenKeyframeActive(animExp->modifier3);
            }
        }
        for (const auto& cw : preset.phon) {
            const float w = std::clamp(cw.weight, 0.0f, 1.0f);
            if (animExp->phenomeKeyFrame.values && cw.idx < animExp->phenomeKeyFrame.count) {
                animExp->phenomeKeyFrame.values[cw.idx] = w;
                MarkFaceGenKeyframeActive(animExp->phenomeKeyFrame);
            }
            if (animExp->phoneme3.values && cw.idx < animExp->phoneme3.count) {
                animExp->phoneme3.values[cw.idx] = w;
                MarkFaceGenKeyframeActive(animExp->phoneme3);
            }
        }
        g_portraitExpression.Remember(*animExp);
    };

    RE::Actor* exprOwnerActor = isManaged ? entry.ownerActor : fallback.ownerActor;
    const bool actorSleepingNow = isManaged && entry.ownerActor && IsActorCurrentlySleeping(entry.ownerActor);
    const bool studioOpen = studioOpenFast;
    const std::uint32_t pExpr = studioOpen && g_portraitPass == a_this ? (isManaged ?
        (entry.isStudioPoseTarget ? entry.studioPreviewExpr : 0u) : fallback.previewExpr) : 0u;
    const bool wasPrev = isManaged ? entry.wasPreviewExprApplied : fallback.wasPreviewApplied;
    if ((isManaged || isVanillaStudioTarget) && (pExpr || actorSleepingNow) &&
        !IsActorInMultiActorSyncedScene(exprOwnerActor,false)) {
        if (auto animExp = a_this->GetRuntimeData().animationData) {

            if (pExpr >= 1u && pExpr <= 6u) {
                activePreviewExpr = pExpr;
                applyPreviewPostPass = true;
                {
                    RE::BSSpinLockGuard animGuard(animExp->lock);
                    writeFullFacePreviewUnlocked(animExp.get(), pExpr);
                }
                a_this->GetRuntimeData().lastTime = -1.0f;
                a_this->GetRuntimeData().flags |= 1u;
                if (!wasPrev || entry.exprResponse.active) {
                    if (isManaged) {
                        RE::BSSpinLockGuard fg(g_fastTableLock);
                        for (auto& slot : g_fastTable) {
                            if (slot.faceNode == a_this) {
                                slot.wasPreviewExprApplied = true;
                                slot.exprResponse.Reset();
                            }
                        }
                        entry.exprResponse.Reset();
                    } else {
                        RE::BSSpinLockGuard vg(g_studioFallbackLock);
                        if (g_studioFallbackPose.faceNode == a_this) {
                            g_studioFallbackPose.wasPreviewApplied = true;
                        }
                    }
                }
            }

            // Guarantee sleeping NPCs keep peaceful closed eyelids (`BlinkLeft=1, BlinkRight=1`) even right after `DoReset3D`!
            if (actorSleepingNow && pExpr == 0u) {
                RE::BSSpinLockGuard animGuard(animExp->lock);
                if (animExp->modifier1.values && animExp->modifier1.count > 1u) {
                    animExp->modifier1.values[0] = 1.0f;
                    animExp->modifier1.values[1] = 1.0f;
                    MarkFaceGenKeyframeActive(animExp->modifier1);
                }
                if (animExp->modifier3.values && animExp->modifier3.count > 1u) {
                    animExp->modifier3.values[0] = 1.0f;
                    animExp->modifier3.values[1] = 1.0f;
                    MarkFaceGenKeyframeActive(animExp->modifier3);
                }
            }
        }
    }

    // 1B. Subtle Eyelid-Follows-Gaze + Pre-Morph Anti-Clip on OStim/MfgFix (`expressionKeyFrame, modifierKeyFrame, phenomeKeyFrame`)
    //     AND Dialogue (`modifier1, phoneme1`) BEFORE `BSFaceGenNiNode::UpdateDownwardPass`
    //     so OStim / MfgFix / EFA / Dialogue blinks & climax expressions NEVER pass through eyelids even for 1 frame!
    if (isManaged && entry.geomPack && entry.geomEnabled && entry.antiClipEnabled) {
        if (auto animPre = a_this->GetRuntimeData().animationData) {
            RE::BSSpinLockGuard animGuard(animPre->lock);
            if (!actorSleepingNow && pExpr == 0u &&
                agy_m3::ApplyEyelidFollowsGaze(animPre->modifier1.values, animPre->modifier1.count))
            {
                MarkFaceGenKeyframeActive(animPre->modifier1);
            }
            const float* expSrc = animPre->exprOverride ? animPre->expressionKeyFrame.values : animPre->expression3.values;
            const std::uint32_t expCnt = animPre->exprOverride ? animPre->expressionKeyFrame.count : animPre->expression3.count;
            if (agy_m3::SoftClampCompoundExpressions(
                    *entry.geomPack,
                    expSrc, expCnt,
                    animPre->modifierKeyFrame.values, animPre->modifierKeyFrame.count,
                    animPre->phenomeKeyFrame.values,  animPre->phenomeKeyFrame.count))
            {
                RefreshFaceGenKeyframeZeroState(animPre->modifierKeyFrame);
                RefreshFaceGenKeyframeZeroState(animPre->phenomeKeyFrame);
            }
            if (agy_m3::SoftClampCompoundExpressions(
                    *entry.geomPack,
                    expSrc, expCnt,
                    animPre->modifier1.values, animPre->modifier1.count,
                    animPre->phoneme1.values,  animPre->phoneme1.count))
            {
                RefreshFaceGenKeyframeZeroState(animPre->modifier1);
                RefreshFaceGenKeyframeZeroState(animPre->phoneme1);
            }
        }
    }

    // 2. Native Skyrim `BSFaceGenNiNode::UpdateDownwardPass` (updates bone transforms and enqueues
    //    asynchronous `'Face morphing'` job `0x140640F00` — actual `.tri` morph evaluation runs AFTER
    //    this function returns! Strip previous PSD and repair neutral base here before `'Face morphing'`,
    //    then apply post-morph PSD, collar draw guard, and lash conformity inside `HookedFaceOnVisible`).
    const auto nativeStart=timeFace ? CrowdClock::now() : CrowdClock::time_point{};
    BeginNativeNeckPass(entry.neckRegistration);
    g_origUpdateDownwardPass(a_this, a_data, a_arg2);
    const auto nativeEnd=timeFace ? CrowdClock::now() : CrowdClock::time_point{};
    UpdateHairDrawPose(a_this);
    FinishNativeNeckPass(entry.neckRegistration);

    // 3. Post-Pass: Studio preview sync, idempotent gameplay expression responsiveness, optional stress demo, & Anti-Clip
    if (isManaged && entry.geomPack) {
        auto animPtr = a_this->GetRuntimeData().animationData;
        if (animPtr) {
            const bool prevRespActive = entry.exprResponse.active;
            bool syncRespToTable = false;
            {
                RE::BSSpinLockGuard animGuard(animPtr->lock);
                if (applyPreviewPostPass && activePreviewExpr >= 1u && activePreviewExpr <= 6u) {
                    // Keep `expression3 / modifier3 / phoneme3` synced for next pass while world is paused in Studio!
                    writeFullFacePreviewUnlocked(animPtr.get(), activePreviewExpr);
                    entry.exprResponse.Reset();
                    syncRespToTable = prevRespActive;
                } else if (actorSleepingNow && animPtr->modifier3.values && animPtr->modifier3.count > 1u) {
                    animPtr->modifier3.values[0] = 1.0f;
                    animPtr->modifier3.values[1] = 1.0f;
                    MarkFaceGenKeyframeActive(animPtr->modifier3);
                    entry.exprResponse.Reset();
                    syncRespToTable = prevRespActive;
                } else if (!entry.stressDemoActive && !entry.wasStressApplied) {
                    const auto enh = agy_m3::EnhanceGameplayExpressionVisibility(
                        entry.exprResponse,
                        animPtr->expression3.values, animPtr->expression3.count,
                        animPtr->modifier3.values,   animPtr->modifier3.count);
                    if (enh.exprChanged) RefreshFaceGenKeyframeZeroState(animPtr->expression3);
                    if (enh.modChanged)  RefreshFaceGenKeyframeZeroState(animPtr->modifier3);
                    syncRespToTable = enh.exprChanged || enh.modChanged || (entry.exprResponse.active != prevRespActive);
                }

                if (entry.stressDemoActive) {
                    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count();
                    const double cycle = std::fmod(static_cast<double>(nowMs) * 0.001, 2.2) / 2.2;
                    float blinkPulse = 0.0f;
                    if (cycle < 0.22) {
                        const double s = std::sin(std::numbers::pi * (cycle / 0.22));
                        blinkPulse = static_cast<float>(s * s);
                    }
                    if (animPtr->expression3.values && animPtr->expression3.count > 10u) {
                        animPtr->expression3.values[10] = 0.75f;
                        MarkFaceGenKeyframeActive(animPtr->expression3);
                    }
                    if (animPtr->modifier3.values && animPtr->modifier3.count > 13u) {
                        animPtr->modifier3.values[12] = 0.55f;
                        animPtr->modifier3.values[13] = 0.55f;
                        animPtr->modifier3.values[0] = std::max(animPtr->modifier3.values[0], blinkPulse);
                        animPtr->modifier3.values[1] = std::max(animPtr->modifier3.values[1], blinkPulse);
                        MarkFaceGenKeyframeActive(animPtr->modifier3);
                    }
                    if (!entry.wasStressApplied) {
                        RE::BSSpinLockGuard fg(g_fastTableLock);
                        for (auto& slot : g_fastTable) {
                            if (slot.faceNode == a_this) {
                                slot.wasStressApplied = true;
                                slot.exprResponse.Reset();
                            }
                        }
                    }
                } else if (entry.wasStressApplied) {
                    if (animPtr->expression3.values && animPtr->expression3.count > 10u) {
                        animPtr->expression3.values[10] = 0.0f;
                        RefreshFaceGenKeyframeZeroState(animPtr->expression3);
                    }
                    if (animPtr->modifier3.values && animPtr->modifier3.count > 13u) {
                        animPtr->modifier3.values[12] = 0.0f;
                        animPtr->modifier3.values[13] = 0.0f;
                        RefreshFaceGenKeyframeZeroState(animPtr->modifier3);
                    }
                    RE::BSSpinLockGuard fg(g_fastTableLock);
                    for (auto& slot : g_fastTable) {
                        if (slot.faceNode == a_this) {
                            slot.wasStressApplied = false;
                            slot.exprResponse.Reset();
                        }
                    }
                }

                if (entry.geomEnabled && entry.antiClipEnabled) {
                    const bool clamped = agy_m3::SoftClampCompoundExpressions(
                        *entry.geomPack,
                        animPtr->expression3.values, animPtr->expression3.count,
                        animPtr->modifier3.values,   animPtr->modifier3.count,
                        animPtr->phoneme3.values,    animPtr->phoneme3.count
                    );
                    if (clamped) {
                        RefreshFaceGenKeyframeZeroState(animPtr->modifier3);
                        RefreshFaceGenKeyframeZeroState(animPtr->phoneme3);
                        g_anticlipCounter.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
            if (syncRespToTable) {
                RE::BSSpinLockGuard fg(g_fastTableLock);
                for (auto& slot : g_fastTable) {
                    if (slot.faceNode == a_this && slot.headShape == entry.headShape) {
                        slot.exprResponse = entry.exprResponse;
                        break;
                    }
                }
            }
        }
    } else if (isVanillaStudioTarget && applyPreviewPostPass) {
        if (auto animPtr = a_this->GetRuntimeData().animationData) {
            RE::BSSpinLockGuard animGuard(animPtr->lock);
            if (applyPreviewPostPass && activePreviewExpr >= 1u && activePreviewExpr <= 6u) {
                writeFullFacePreviewUnlocked(animPtr.get(), activePreviewExpr);
            }
        }
    }
    if (timeFace) {
        const auto nativeTime=nativeEnd-nativeStart;
        g_crowdCounters.nativeFaceNs.fetch_add(CrowdNanoseconds(nativeTime),std::memory_order_relaxed);
        g_crowdCounters.pluginFaceNs.fetch_add(CrowdNanoseconds((nativeStart-faceStart)+(CrowdClock::now()-nativeEnd)),std::memory_order_relaxed);
        g_crowdCounters.facePasses.fetch_add(1,std::memory_order_relaxed);
    }
}

void ApplyStudioHairBeforeDraw(RE::BSFaceGenNiNode* face);

void HookedFaceOnVisible(RE::BSFaceGenNiNode* a_this, RE::NiCullingProcess& a_process, std::int32_t a_alphaGroupIndex) {
    if (a_this && g_gameReady.load(std::memory_order_relaxed) &&
        MayManageFace(a_this))
    {
        FastManagedFaceNode entry{};
        bool isManaged = false;
        {
            RE::BSSpinLockGuard guard(g_fastTableLock);
            for (const auto& slot : g_fastTable) {
                if (slot.faceNode == a_this && slot.geomPack && slot.geomPack->loaded) {
                    entry = slot;
                    isManaged = true;
                    break;
                }
            }
        }
        if (isManaged && entry.ownerActor &&
            IsLiveChildOfFaceNode(a_this, entry.headShape) &&
            entry.headShape->GetUserData() == entry.ownerActor)
        {
            if (entry.neckRegistration) UpdateDynamicNeckMuscles(entry);
            if (entry.geomEnabled && entry.lashPose) ConformAnimatedLash(a_this, entry);
        }
    }
    if (a_this && g_studioOpen.load(std::memory_order_acquire) && g_studioFallbackFace.load()==a_this)
        ApplyStudioHairBeforeDraw(a_this);
    else if (a_this && g_gameReady.load(std::memory_order_relaxed) && MayManageFace(a_this))
        UpdateHairDrawPose(a_this,true);
    g_origFaceOnVisible(a_this, a_process, a_alphaGroupIndex);
}

// ============================================================================
// RaceMenu-Style World Freeze, Standing-Still Pose, Head-Orientation & Camera
// Runs strictly on the Main Thread (`Main::Update`)
// ============================================================================
bool StudioCombatOrKnockdown(RE::Actor* actor) {
    return actor && (actor->IsInCombat() || actor->IsInKillMove() || actor->IsInRagdollState());
}

std::atomic<bool> g_studioEnglish{false};
bool g_gameHasChineseLanguage = false; // DataLoaded and HUD notifications run on the game thread.

// Each caller passes two string literals with static storage duration.
std::atomic<const char*> g_pendingStudioNotice{nullptr};

void StudioGuardMessage(const char* zh, const char* en) {
    const char* message = g_studioEnglish.load(std::memory_order_relaxed) ? en : zh;
    if (g_studioOpen.load(std::memory_order_relaxed)) {
        if (g_log) g_log->info("[UI] {}", message);
        g_pendingStudioNotice.store(message, std::memory_order_release);
    } else {
        NotifyUser(message);
    }
}

constexpr char kStudioOverlayMenu[] = "MetaHeadStudio Overlay";

std::atomic<std::uint64_t> g_cursorPacket{0};
extern std::atomic<std::uint64_t> g_pointerEpoch;

class StudioOverlayMenuToken final : public RE::IMenu {
public:
    StudioOverlayMenuToken() {
        depthPriority = 3;
        menuFlags.reset();
        menuFlags.set(Flag::kPausesGame, Flag::kUsesCursor, Flag::kDontHideCursorWhenTopmost, Flag::kRequiresUpdate);
        inputContext = Context::kNone;
        uiMovie = nullptr;
    }

    void Accept(RE::FxDelegateHandler::CallbackProcessor*) override {}
    void PostCreate() override {}
    void Unk_03() override {}
    RE::UI_MESSAGE_RESULTS ProcessMessage(RE::UIMessage&) override {
        return RE::UI_MESSAGE_RESULTS::kPassOn;
    }
    void AdvanceMovie(float, std::uint32_t) override {
        if (!g_studioOpen.load(std::memory_order_acquire) || g_wantCloseStudio.load()) return;
        const auto packet = g_cursorPacket.load(std::memory_order_acquire);
        if (!packet || packet == lastCursorPacket || (packet >> 32) != std::uint32_t(g_pointerEpoch.load())) return;
        auto* ui = RE::UI::GetSingleton();
        if (!ui || ui->numPausesGame != 1 || !ui->IsMenuOpen(kStudioOverlayMenu)) return;
        auto cursor = ui->GetMenu(RE::CursorMenu::MENU_NAME);
        auto* engine = RE::MenuCursor::GetSingleton();
        if (!cursor || !cursor->uiMovie || !engine || !cursor->uiMovie->GetVisible()) return;
        RE::GViewport viewport{};
        cursor->uiMovie->GetViewport(&viewport);
        if (viewport.width <= 0 || viewport.height <= 0) return;
        const float x = float(packet & 65535u)/65535.f;
        const float y = float((packet >> 16) & 65535u)/65535.f;
        auto& pos = engine->GetRuntimeData();
        pos.cursorPosX = x * pos.screenWidthX;
        pos.cursorPosY = y * pos.screenWidthY;
        cursor->uiMovie->NotifyMouseState(viewport.left + x * viewport.width, viewport.top + y * viewport.height, 0, 0);
        lastCursorPacket = packet;
    }
    std::uint64_t lastCursorPacket = 0;
    void PostDisplay() override {}
    void PreDisplay() override {}
    void RefreshPlatform() override {}
#ifdef ENABLE_SKYRIM_VR
    void Unk_09(RE::UI_MENU_Unk09) override {}
    void Unk_0A() override {}
#endif
};

// Preview only the selected reference's render binds. A paused SMP provider can still
// publish its last joint transforms between the main update and visibility traversal.
struct StudioHairPreview {
    struct Joint {
        unsigned index;
        const RE::NiAVObject* identity; // never dereferenced before checking the current actor tree
        RE::NiTransform relative, draw;
        RE::NiPoint3 tipLocal, tip, speed{};
    };
    struct Part {
        RE::NiPointer<RE::BSGeometry> shape;
        RE::NiPointer<RE::NiSkinInstance> skin;
        RE::NiPointer<RE::NiSkinData> base, preview;
        std::vector<Joint> joints;
    };
    std::mutex lock;
    std::vector<Part> parts;
    std::vector<const RE::NiAVObject*> live;
    std::vector<metahead::SubtreeVisit<RE::NiNode>> traversal;
    RE::NiPointer<RE::NiNode> root;
    RE::BSFaceGenNiNode* faceIdentity = nullptr;
    std::uint64_t nextScan = 0, lastMainFrame = UINT64_MAX;
    std::optional<std::uint32_t> lastGraphicsFrame;
    unsigned drawPasses=0;
    std::uint64_t bindWrites=0;
    void GatherLive() {
        metahead::collectActiveSubtreeObjects<RE::NiAVObject>(root.get(),live,
            [](auto* n){return n->AsNode();},64u,8192u,traversal);
        std::sort(live.begin(),live.end(),std::less<>{});
    }
    bool Contains(const RE::NiAVObject* p) const {
        return p && std::binary_search(live.begin(),live.end(),p,std::less<>{});
    }
    static void ReleasePart(Part& p) {
        // Same retry queue as fitted hair; retain numeric bind data only.
        if (!HairDrawPose::TryRestorePalette(p.skin.get(),p.preview,p.base,std::vector<HairDrawPose::RestBone>{})) {
            RE::BSSpinLockGuard guard(HairDrawPose::DeferredLock());
            HairDrawPose::DeferredQueue().push_back({p.skin,p.base,p.preview,{}});
        }
    }
    void ResetLocked() {
        if (!parts.empty() && g_log) g_log->info("[StudioHair] released parts={} drawPasses={} bindWrites={}",parts.size(),drawPasses,bindWrites);
        drawPasses=0; bindWrites=0; lastMainFrame=UINT64_MAX; lastGraphicsFrame.reset();
        for (auto& p:parts) ReleasePart(p);
        parts.clear(); root=nullptr; faceIdentity=nullptr; nextScan=0;
    }
    void Reset() { std::lock_guard guard(lock); ResetLocked(); }

    // Called with lock held through publication. A fit made while dragging a
    // slider must never clone the paused portrait pose as its gameplay rest.
    bool HandBackForFit(RE::BSFaceGenNiNode* face) {
        if (face!=faceIdentity || parts.empty()) return true;
        for (auto& p:parts) {
            SkinTryLockGuard hold(p.skin.get());
            if (!hold.acquired) return false;
            if (p.skin->skinData==p.preview) {
                p.skin->skinData=p.base;p.skin->frameID=UINT32_MAX;
            }
        }
        parts.clear();nextScan=0;lastGraphicsFrame.reset();lastMainFrame=UINT64_MAX;
        return true;
    }

    // Read a donor joint's authored local chain even when the live physics world is paused.
    static std::optional<RE::NiTransform> DonorPose(RE::NiAVObject* donorHead, RE::NiAVObject* bone) {
        if (!donorHead || !bone || bone == donorHead) return {};
        RE::NiTransform result{};
        for (unsigned depth=0; bone && depth<64; ++depth, bone=bone->parent) {
            if (bone==donorHead) return result;
            result=bone->local*result;
        }
        return {};
    }
    void Discover(RE::Actor* actor, RE::BSFaceGenNiNode* face, RE::NiAVObject* head) {
        std::vector<RE::BSGeometry*> candidates;
        const auto hair=OriginalPartRecords(actor->GetActorBase(),metahead_fw::ActorCustomizationState::originalHair);
        auto add=[&](RE::BSGeometry* g) {
            if (g && Contains(g) && std::find(candidates.begin(),candidates.end(),g)==candidates.end()) candidates.push_back(g);
        };
        for (auto& child:face->GetChildren()) {
            auto* g=child ? child->AsGeometry() : nullptr;
            if (!g) continue;
            const auto* prop=g->lightingShaderProp_cast();
            auto* fmd=GetHeadPartSource(g);
            auto* data=fmd && fmd->m_model ? fmd->m_model->modelMeshData.get() : nullptr;
            const bool physics=data && data->faceNode && data->faceNode->GetExtraData("HDT Skinned Mesh Physics Object");
            if (physics || (prop && prop->material && prop->material->GetFeature()==RE::BSShaderMaterial::Feature::kHairTint) ||
                std::any_of(hair.begin(),hair.end(),[&](auto* h){return MatchesPartRecord(g,h);})) add(g);
        }
        if (const auto& biped=actor->GetBiped(false)) {
            for (auto slot:{RE::BIPED_OBJECTS::kHair,RE::BIPED_OBJECTS::kLongHair}) {
                auto* obj=biped->objects[slot].partClone.get();
                if (!Contains(obj) || obj==root.get() || obj==biped->root) continue;
                add(obj->AsGeometry());
                std::vector<const RE::NiAVObject*> children;
                metahead::collectActiveSubtreeObjects<RE::NiAVObject>(obj->AsNode(),children,[](auto* n){return n->AsNode();},32u,512u);
                for (auto* ch:children) add(const_cast<RE::NiAVObject*>(ch)->AsGeometry());
            }
        }
        std::erase_if(parts,[&](Part& p){
            if (std::find(candidates.begin(),candidates.end(),p.shape.get())!=candidates.end() &&
                p.shape->GetGeometryRuntimeData().skinInstance==p.skin && p.skin->skinData==p.preview) return false;
            ReleasePart(p); return true;
        });
        for (auto* geom:candidates) {
            auto skin=geom->GetGeometryRuntimeData().skinInstance;
            if (!skin || std::any_of(parts.begin(),parts.end(),[&](auto& p){return p.skin==skin;})) continue;
            SkinTryLockGuard hold(skin.get());
            if (!hold.acquired || !skin->skinData || !skin->bones || !skin->boneWorldTransforms) continue;
            if (!Contains(skin->rootParent) && geom->GetUserData()!=actor) continue;
            const auto count=skin->skinData->GetBoneCount();
            if (!count || count>256) continue;
            Part p{}; p.skin=skin; p.base=skin->skinData; p.shape.reset(geom);
            std::optional<RE::NiTransform> meshToHead;
            for (unsigned i=0;i<count;++i)
                if (skin->bones[i]==head && ValidHairTransform(p.base->GetBoneDataSkinToBone(i)))
                    meshToHead=p.base->GetBoneDataSkinToBone(i);
            auto* source=GetHeadPartSource(geom);
            auto* model=source && source->m_model ? source->m_model->modelMeshData.get() : nullptr;
            auto* donor=model ? model->faceNode.get() : nullptr;
            auto* donorHead=donor ? donor->GetObjectByName("NPC Head [Head]") : nullptr;
            unsigned authored=0, anchored=0;
            for (unsigned i=0;i<count;++i) {
                auto* j=skin->bones[i];
                if (!Contains(j) || j==head || j==root.get() || j->name.empty() ||
                    std::string_view(j->name.c_str()).starts_with("NPC ") || skin->boneWorldTransforms[i]!=&j->world ||
                    !std::isfinite(j->world.scale) || std::abs(j->world.scale)<0.0001f) continue;
                RE::NiTransform relative;
                const auto& bind=p.base->GetBoneDataSkinToBone(i);
                if (meshToHead && ValidHairTransform(bind)) {
                    relative=metahead::PortraitJointFromBind(*meshToHead,bind.Invert());
                    ++anchored;
                } else if (auto pose=DonorPose(donorHead,donorHead ? donorHead->GetObjectByName(j->name) : nullptr)) {
                    relative=*pose;
                    ++authored;
                } else {
                    relative=head->world.Invert()*j->world;
                }
                if (!ValidHairTransform(relative)) continue;
                const auto rest=head->world*relative;
                // A distal point gives head turns angular inertia even near the crown.
                auto radial=relative.translate;
                const float radius=radial.Unitize();
                if (radius<.001f) radial={0.f,0.f,-1.f};
                const auto tipLocal=relative.rotate.Transpose()*radial*std::clamp(radius,4.f,14.f);
                p.joints.push_back({i,j,relative,rest,tipLocal,rest*tipLocal,{}});

            }
            if (p.joints.empty()) continue;
            RE::NiPointer<RE::NiObject> clone;
            p.base->CreateDeepCopy(clone);
            if (!clone || clone.get()==p.base.get() || clone->GetRTTI()!=p.base->GetRTTI()) continue;
            p.preview.reset(static_cast<RE::NiSkinData*>(clone.get()));
            if (p.preview->GetBoneCount()!=count ||
                &p.preview->GetBoneDataSkinToBone(0)==&p.base->GetBoneDataSkinToBone(0)) continue;
            skin->skinData=p.preview;
            if (g_log) g_log->info("[StudioHair] actor={:08X} mesh={} previewJoints={} skinAnchors={} donorAnchors={}",actor->GetFormID(),geom->name.c_str(),p.joints.size(),anchored,authored);
            parts.push_back(std::move(p));
        }
    }
    void WriteBinds() {
        for (auto& p:parts) {
            if (!Contains(p.shape.get()) || p.shape->GetGeometryRuntimeData().skinInstance!=p.skin) continue;
            SkinTryLockGuard hold(p.skin.get());
            if (!hold.acquired || p.skin->skinData!=p.preview || !p.skin->bones || !p.skin->boneWorldTransforms) continue;
            for (const auto& j:p.joints) {
                auto* bone=p.skin->bones[j.index];
                auto& bind=p.preview->GetBoneDataSkinToBone(j.index);
                const auto& original=p.base->GetBoneDataSkinToBone(j.index);
                if (bone!=j.identity || !Contains(bone) || p.skin->boneWorldTransforms[j.index]!=&bone->world ||
                    !std::isfinite(bone->world.scale) || std::abs(bone->world.scale)<0.0001f) {bind=original; continue;}
                const auto next=metahead::PortraitHairBind(bone->world.Invert(),j.draw,original);
                if (next!=bind) { bind=next; ++bindWrites; }
            }
        }
    }
    void Update(RE::Actor* actor,float dt,bool restore=false) {
        std::lock_guard guard(lock);
        auto* body=actor ? actor->Get3D(false) : nullptr;
        auto* skeleton=body ? body->AsNode() : nullptr;
        auto* face=actor ? actor->GetFaceNodeSkinned() : nullptr;
        if (restore || root.get()!=skeleton || faceIdentity!=face) ResetLocked();
        if (restore || !skeleton || !face || face->GetUserData()!=actor) return;
        root.reset(skeleton); faceIdentity=face;
        auto* head=root->GetObjectByName("NPC Head [Head]");
        if (!head || !std::isfinite(head->world.scale) || std::abs(head->world.scale)<0.0001f) return;
        const auto now=GetTickCount64();
        if (now>=nextScan) { GatherLive(); Discover(actor,face,head); nextScan=now+500; }
        const metahead::HairSpringStep spring(dt);
        for (auto& p:parts) for (auto& j:p.joints) {
            const auto goal=head->world*j.relative;
            const auto tip=goal*j.tipLocal;
            auto axis=tip-goal.translate;
            const float length=axis.Unitize();
            j.draw=goal;
            if (length<.001f || (tip-j.tip).SqrLength()>64.f*length*length || dt<=0.f) {
                j.tip=tip; j.speed={}; continue;
            }
            spring.Follow(j.tip,j.speed,tip);
            auto bent=j.tip-goal.translate;
            if (bent.Unitize()<.001f) continue;
            auto normal=axis.Cross(bent);
            const float sine=normal.Unitize();
            if (sine>.0001f) {
                RE::NiMatrix3 swing;
                swing.MakeRotation(metahead::PortraitHairSwingAngle(sine,axis.Dot(bent)),normal);
                j.draw.rotate=swing*goal.rotate;
            }
            auto offset=j.tip-tip;
            const float distance=offset.Unitize();
            j.draw.translate+=offset*std::min(distance*.3f,length*.15f);
        }
    }
    void BeforeDraw(RE::BSFaceGenNiNode* face) {
        std::unique_lock guard(lock, std::try_to_lock);
        if (!guard.owns_lock() || face!=faceIdentity || !root || parts.empty()) return;
        const auto frame=g_studioMainFrames.load(std::memory_order_relaxed);
        const auto graphics=metahead::scene_lighting::GraphicsStateFrameCount();
        if (frame==lastMainFrame && graphics==lastGraphicsFrame) return;
        lastMainFrame=frame; lastGraphicsFrame=graphics;
        ++drawPasses;
        GatherLive(); WriteBinds();
    }
};

// Use engine camera states directly. The console free-camera toggle also owns a
// gameplay return stack. The portrait menu already owns its pause and input.
struct StudioCameraView {
    RE::PlayerCamera& camera;
    using View = RE::BSTSmartPointer<RE::TESCameraState>;
    View Current() const { return camera.currentState; }
    View Free() const { return camera.GetRuntimeData().cameraStates[RE::CameraStates::kFree]; }
    View Third() const { return camera.GetRuntimeData().cameraStates[RE::CameraStates::kThirdPerson]; }
    View First() const { return camera.GetRuntimeData().cameraStates[RE::CameraStates::kFirstPerson]; }
    bool Restorable(const View& state) const {
        return !REL::Module::IsVR() && camera.cameraRoot && Current() && state && metahead::MayRestoreView(state,First(),Third(),Free());
    }
    bool Available() const { return !REL::Module::IsVR() && camera.cameraRoot && Current() && Free() && Third() &&
        Free()!=Third() && Restorable(Current()); }
    bool IsInFirstPerson() const { return Current()==First(); }
    bool IsInFreeCameraMode() const { return Current()==Free(); }
    void Select(const View& state) { if (state) camera.SetState(state.get()); }
};

struct StudioCameraController {
    bool            sessionActive = false;
    metahead::StudioPreviewCamera<RE::NiPointer<RE::NiAVObject>, StudioCameraView::View> previewCamera;
    RE::NiPoint3    savedFreePosition{};
    RE::BSTPoint2<float> savedFreeRotation{};
    RE::FormID      observedPreviewTarget = 0;
    unsigned        cameraVisibilityRepairs = 0;
    float           savedWorldFOV = 80.0f;
    bool            requestedOverlay = false;

    bool poseLocked = false;
    unsigned reportedTurnModes = 0;
    std::uint64_t sessionId = 0;

    RE::FormID   trackedFid = 0;
    metahead::StudioPortraitPivot<RE::NiPoint3> portraitPivot{};
    float        actorBaseHeading = 0.0f;
    RE::NiPoint3 smoothedHeadAnchor{};
    RE::NiPoint3 anchorOrigin{};
    bool         anchorValid = false;

    // Default framing = 2 (头肩 / head + neck + shoulders): shows the neck seam & proportions on open (user decision 2026-11-17)
    static constexpr int kDefaultStudioCameraPreset = 2;
    int          activePreset = kDefaultStudioCameraPreset; // 0=特写, 1=头部, 2=头肩(Default), 3=半身
    bool         leftDragTurnsHead = true;
    std::uint32_t studioPreviewExpr = 0;

    float        targetOrbitYaw = 0.0f;
    float        targetOrbitPitch = 0.025f;
    float        targetDist = 72.0f;
    float        targetZBias = +3.8f;
    float        targetFov = 28.0f;
    float        targetPanRight = 0.0f;
    float        targetPanUp = 0.0f;

    float        curOrbitYaw = 0.0f;
    float        curOrbitPitch = 0.025f;
    float        curDist = 72.0f;
    float        curZBias = +3.8f;
    float        curFov = 28.0f;
    float        curPanRight = 0.0f;
    float        curPanUp = 0.0f;

    // Interactive Studio Head Orientation (`yaw` + `pitch` in radians) & Dynamic Open Viewport Center
    float        targetHeadYaw = 0.0f;
    float        targetHeadPitch = 0.0f;
    float        curHeadYaw = 0.0f;
    float        curHeadPitch = 0.0f;
    float        stageCenterXNorm = 0.35f;

    void ApplyPresetTargets(int presetIdx, bool resetOrbitAndPan) noexcept {
        activePreset = std::clamp(presetIdx, 0, 3);
        switch (activePreset) {
            case 0: targetDist =  52.0f; targetZBias = +4.2f;  targetFov = 26.0f; break; // 近景 (85mm portrait telephoto facial close-up)
            case 1: targetDist =  72.0f; targetZBias = +3.8f;  targetFov = 28.0f; break; // 标准头部 (Default: 85mm telephoto full hair crown + head + upper neck!)
            case 2: targetDist =  92.0f; targetZBias = +0.6f;  targetFov = 30.0f; break; // 头颈肩 (Full hair crown + head + smooth neck + collar)
            case 3: targetDist = 138.0f; targetZBias = -11.5f; targetFov = 33.0f; break; // 半身 (Full head-to-waist 8-head proportion view)
        }
        if (resetOrbitAndPan) {
            targetOrbitYaw = 0.0f;
            targetOrbitPitch = 0.025f;
            targetPanRight = 0.0f;
            targetPanUp = 0.0f;
        }
    }

    static RE::NiPoint3 QueryActorHeadAnchor(RE::Actor* actor, RE::NiAVObject** measured = nullptr) noexcept {
        if (!actor) return {};
        // The portrait always displays the third-person model, including when F2 was opened in first person.
        auto* body = actor->Get3D(false);
        auto* head = body ? body->GetObjectByName("NPC Head [Head]") : nullptr;
        if (head) {
            const auto& p = head->world.translate;
            if (metahead::UsablePortraitBone(actor->GetPosition(),p,actor->GetScale()) && std::abs(p.x)+std::abs(p.y)+std::abs(p.z) > 1.f) {
                if (measured) *measured = head;
                return p;
            }
        }
        RE::NiPoint3 fallback = actor->GetPosition();
        fallback.z += 116.0f * actor->GetScale();
        return fallback;
    }

    RE::NiPoint3 PortraitAnchor(RE::Actor* actor) {
        RE::NiAVObject* head = nullptr;
        const auto sampled = QueryActorHeadAnchor(actor, &head);
        const auto* state = actor->AsActorState();
        const unsigned posture = state ? static_cast<unsigned>(state->GetSitSleepState()) : 0;
        return portraitPivot.Resolve(actor->GetPosition(), head, sampled, posture, actor->GetScale());
    }

    metahead::StudioPoseMode PortraitMode(RE::Actor* actor) const {
        using Flag = RE::Actor::BOOL_FLAGS;
        const auto& rt = actor->GetActorRuntimeData();
        const bool externallyHeld = rt.boolFlags.all(Flag::kMovementBlocked);
        auto* scene = actor->GetCurrentScene();
        const auto role = metahead::ClassifyStudioScene(scene && scene->isPlaying, scene && scene->isShuttingDown,
            rt.boolFlags.all(Flag::kScenePackage), rt.boolFlags.all(Flag::kSceneHeadTrackRotation));
        const auto* state = actor->AsActorState();
        const bool protectedPosture = (state && state->GetSitSleepState() != RE::SIT_SLEEP_STATE::kNormal) ||
            actor->IsOnMount() || rt.boolBits.any(RE::Actor::BOOL_BITS::kSwimming) || actor->GetOccupiedFurniture().get();
        bool graphDriven = false;
        const bool animated = role == metahead::StudioSceneRole::Member || actor->IsAnimationDriven() ||
            (actor->GetGraphVariableBool("bAnimationDriven", graphDriven) && graphDriven);
        return metahead::ClassifyStudioPose(actor->IsDead() || actor->IsInCombat(),
            IsActorInMultiActorSyncedScene(actor, externallyHeld), role == metahead::StudioSceneRole::ControlsActor,
            protectedPosture, animated);
    }

    void ReportTurnRequest(metahead::StudioPoseMode mode, RE::Actor* target) {
        const auto bit = 1u << static_cast<unsigned>(mode);
        if (reportedTurnModes & bit) return;
        reportedTurnModes |= bit;
        using Mode = metahead::StudioPoseMode;
        const char* reason = "free";
        switch (mode) {
        case Mode::Animated: reason = "animation"; break;
        case Mode::Scene: reason = "active_scene"; break;
        case Mode::Paired: reason = "synchronized_or_held"; break;
        case Mode::Posture: reason = "furniture_mount_or_swim"; break;
        case Mode::Unavailable: reason = "unavailable"; break;
        case Mode::Free: break;
        }
        if (g_log) g_log->info("[StudioDrag] actor={:08X} headTurn={} reason={} faceReady={} processReady={} session={}",
            target->GetFormID(), metahead::StudioCanTurn(mode), reason, target->GetFaceNodeSkinned() != nullptr,
            target->GetActorRuntimeData().currentProcess != nullptr, sessionId);

    }

    RE::BSFaceGenNiNode* lastPreviewFace = nullptr; // compared with the current face before use
    float lastYaw = 0.f, lastPitch = 0.f;
    unsigned lastExpr = 0;
    RE::FormID pendingPortraitSurface = 0;
    metahead::NeckStrengthPreview neckStrengthPreview;
    unsigned portraitPasses = 0;
    std::uint64_t pauseRequestedAt = 0;
    bool observedPause = false;
    bool firstPortraitFrame = false;
    StudioHairPreview portraitHair;

    void DrawPortraitPose(RE::Actor* actor, bool force = false, bool animated = false) {
        auto* face = actor ? actor->GetFaceNodeSkinned() : nullptr;
        if (!face || face->GetUserData() != actor || g_portraitPass) return;
        if (!force && !(animated && (std::abs(curHeadYaw)+std::abs(curHeadPitch)>1e-3f)) && face == lastPreviewFace && studioPreviewExpr == lastExpr &&
            (!g_portraitExpression.source || g_portraitExpression.source == face->GetRuntimeData().animationData) &&
            std::abs(curHeadYaw-lastYaw) < 0.0001f && std::abs(curHeadPitch-lastPitch) < 0.0001f) return;
        const bool expressionChanged = force || studioPreviewExpr != lastExpr ||
            (studioPreviewExpr && (face != lastPreviewFace ||
                g_portraitExpression.source != face->GetRuntimeData().animationData));
        lastPreviewFace = face;
        lastExpr = studioPreviewExpr;
        lastYaw = curHeadYaw;
        lastPitch = curHeadPitch;
        if (g_portraitExpression.source && g_portraitExpression.source != face->GetRuntimeData().animationData)
            g_portraitExpression.Release();
        if (!expressionChanged) {
            StudioFallbackPoseState pose{};
            {
                RE::BSSpinLockGuard guard(g_studioFallbackLock);
                if (g_studioFallbackPose.session != sessionId || g_studioFallbackPose.faceNode != face ||
                    g_studioFallbackPose.ownerActor != actor) return;
                pose = g_studioFallbackPose;
            }
            ApplyStudioTurnToSkeleton(face, pose, MayManageFace(face));
            return;
        }
        // Only a changed facial expression needs a native morph evaluation. Dragging rotates bones in place.
        RE::NiUpdateData update{};
        update.flags.set(RE::NiUpdateData::Flag::kDirty, RE::NiUpdateData::Flag::kDisableCollision);
        face->GetRuntimeData().lastTime = -1.f;
        face->GetRuntimeData().flags |= 1u;
        g_portraitPass = face;
        face->Update(update);
        g_portraitPass = nullptr;
        ++portraitPasses;
    }

    void ReleasePortraitOnMain(bool refresh = false) {
        neckStrengthPreview = {};
        pendingPortraitSurface = 0;
        auto* actor = trackedFid ? RE::TESForm::LookupByID<RE::Actor>(trackedFid) : nullptr;
        const bool turned = std::abs(lastYaw) + std::abs(lastPitch) > 0.0001f;
        const bool expressed = g_portraitExpression.source.get() != nullptr;
        g_portraitExpression.Release();
        studioPreviewExpr = 0;
        curHeadYaw = curHeadPitch = 0.f;
        if (actor && lastPreviewFace && actor->GetFaceNodeSkinned() == lastPreviewFace &&
            lastPreviewFace->GetUserData() == actor && (turned || expressed)) {
            if (turned) {
                // Restore only world rotations changed by Studio from animation-owned local transforms.
                auto* body = actor->Get3D(false);
                auto* neck = body ? body->GetObjectByName("NPC Neck [Neck]") : nullptr;
                auto* head = body ? body->GetObjectByName("NPC Head [Head]") : nullptr;
                if (neck && neck->parent && head) {
                    auto chain = agy_m3::Mat3::Identity();
                    auto* node = head;
                    for (unsigned depth=0; node && node != neck && depth<24; ++depth) {
                        chain = ToCoreMat3(node->local.rotate) * chain;
                        node = node->parent;
                    }
                    if (node == neck) {
                        const auto base = ToCoreMat3(neck->parent->world.rotate) * ToCoreMat3(neck->local.rotate);
                        ApplyPureRotationalNeckHeadPose(neck, head, base, base * chain, true, false);
                    }
                }
            }
            if (expressed) {
                lastPreviewFace->GetRuntimeData().lastTime = -1.f;
                lastPreviewFace->GetRuntimeData().flags |= 1u;
            }
        }
        portraitHair.Update(actor, 0.f, true);
        UpdateFastStudioPoseTarget(nullptr, false, 0.f, 0.f, 0u);
        if (refresh && expressed && actor && actor->GetFaceNodeSkinned() == lastPreviewFace)
            DrawPortraitPose(actor, true);
        lastPreviewFace = nullptr;
        lastExpr = 0;
        lastYaw = lastPitch = 0.f;
        trackedFid = 0;
    }

    void RetargetActor(RE::Actor* actor, bool snapImmediately) {
        if (!actor || g_cfg.preserveCamera) return;
        if (trackedFid && trackedFid != actor->GetFormID()) ReleasePortraitOnMain(true);
        trackedFid = actor->GetFormID();
        reportedTurnModes = 0;
        poseLocked = false;
        anchorOrigin = actor->GetPosition();
        portraitPivot = {};
        actorBaseHeading = actor->GetAngleZ();

        const RE::NiPoint3 headPos = PortraitAnchor(actor);
        if (!anchorValid || snapImmediately) {
            smoothedHeadAnchor = headPos;
            anchorValid = true;
        }
        targetOrbitYaw = 0.0f;
        targetOrbitPitch = 0.025f;
        targetPanRight = 0.0f;
        targetPanUp = 0.0f;
        targetHeadYaw = 0.0f;
        targetHeadPitch = 0.0f;
        curHeadYaw = 0.0f;
        curHeadPitch = 0.0f;
        if (snapImmediately) {
            curOrbitYaw = targetOrbitYaw;
            curOrbitPitch = targetOrbitPitch;
            curDist = targetDist;
            curZBias = targetZBias;
            curFov = targetFov;
            curPanRight = 0.0f;
            curPanUp = 0.0f;
        }
    }

    void BeginSessionOnMain(RE::Actor* initialTarget, std::uint64_t id) {
        auto* cam = RE::PlayerCamera::GetSingleton();
        if (!cam) return;
        sessionId = id;

        if (!sessionActive) {
            StudioCameraView view{*cam};
            if (!g_cfg.preserveCamera) previewCamera.Open(view);
            if (!g_cfg.preserveCamera && previewCamera.openedFree && view.Current()==view.Free()) {
                auto* free = static_cast<RE::FreeCameraState*>(cam->currentState.get());
                savedFreePosition = free->translation;
                savedFreeRotation = free->rotation;
            }
            portraitPasses = 0;
            pauseRequestedAt = GetTickCount64();
            observedPause = false;
            firstPortraitFrame = true;
            observedPreviewTarget = 0;
            cameraVisibilityRepairs = 0;
            const float fov = cam->GetRuntimeData2().worldFOV;
            savedWorldFOV = (fov >= 30.0f && fov <= 140.0f) ? fov : 80.0f;

            if (auto* messages = RE::UIMessageQueue::GetSingleton()) {
                messages->AddMessage(kStudioOverlayMenu, RE::UI_MESSAGE_TYPE::kShow, nullptr);
                requestedOverlay = true;
            }
            sessionActive = true;
        }

        ApplyPresetTargets(kDefaultStudioCameraPreset, true); // Open on head + neck + shoulders framing
        curDist = targetDist + 12.0f;
        curZBias = targetZBias;
        curFov = targetFov;
        curOrbitYaw = 0.0f;
        curOrbitPitch = 0.025f;
        curPanRight = 0.0f;
        curPanUp = 0.0f;
        targetHeadYaw = 0.0f;
        targetHeadPitch = 0.0f;
        curHeadYaw = 0.0f;
        curHeadPitch = 0.0f;
        studioPreviewExpr = 0u;
        anchorValid = false;
        // The menu must own the pause before we touch visibility, animation or POV.
        trackedFid=0;
        poseLocked=g_cfg.preserveCamera;
    }

    void StepFrameOnMain(RE::Actor* activeActor, float dt, bool receivedTurn = false) {
        if (!sessionActive || !observedPause || g_cfg.preserveCamera) return;
        auto* cam = RE::PlayerCamera::GetSingleton();
        auto* pc = RE::PlayerCharacter::GetSingleton();
        RE::Actor* target = activeActor ? activeActor : pc;
        if (!cam || !pc || !metahead_fw::StudioTargetAvailable(target) ||
            !metahead::UsableStageSubject(target->GetPosition(),target->GetAngleZ(),target->GetScale())) {
            g_wantCloseStudio.store(true,std::memory_order_release);
            return;
        }
        const bool viewingPlayer = target->IsPlayerRef();
        StudioCameraView view{*cam};
        if (!previewCamera.StartFrame(view, pc, viewingPlayer)) {
            g_wantCloseStudio.store(true, std::memory_order_release);
            return;
        }
        if (target->GetFormID() != trackedFid) {
            RetargetActor(target, false);
        }

        const auto poseMode = PortraitMode(target);
        poseLocked = !metahead::StudioCanTurn(poseMode);
        if (receivedTurn) ReportTurnRequest(poseMode, target);
        if (!metahead::StudioCanTurn(poseMode)) {
            // A drag during a scripted pose must not suddenly turn the head when the scene ends.
            targetHeadYaw = targetHeadPitch = curHeadYaw = curHeadPitch = 0.f;
        }

        const float clampedDt = std::clamp(dt, 0.001f, 0.10f);
        auto* scene = target->GetCurrentScene();
        const bool animatePortrait = observedPause && metahead::StudioCanTurn(poseMode) &&
            !(scene && (scene->isPlaying || scene->isShuttingDown));
        if (animatePortrait) {
            if (!portraitHair.faceIdentity) portraitHair.Update(target, 0.f);
            target->UpdateAnimation(clampedDt);
            // An animation event can unload the actor or hand off the camera.
            if (!sessionActive || !metahead_fw::StudioTargetAvailable(target) ||
                !metahead::UsableStageSubject(target->GetPosition(),target->GetAngleZ(),target->GetScale()) ||
                !view.Available() || view.Current()!=previewCamera.expected) {
                g_wantCloseStudio.store(true,std::memory_order_release);
                return;
            }
        }
        const float alphaCam  = 1.0f - std::exp(-14.0f * clampedDt);
        const float alphaAnc  = 1.0f - std::exp(-10.5f * clampedDt);
        const float alphaPose = 1.0f - std::exp(-16.0f * clampedDt);

        const RE::NiPoint3 rawHead = PortraitAnchor(target);
        const auto origin = target->GetPosition();
        if (!anchorValid) {
            smoothedHeadAnchor = rawHead;
            anchorValid = true;
        } else {
            smoothedHeadAnchor = metahead::FollowPortraitAnchor(smoothedHeadAnchor, anchorOrigin, origin, rawHead, alphaAnc);
        }
        anchorOrigin = origin;

        curOrbitYaw   += (targetOrbitYaw   - curOrbitYaw)   * alphaCam;
        curOrbitPitch += (targetOrbitPitch - curOrbitPitch) * alphaCam;
        curDist       += (targetDist       - curDist)       * alphaCam;
        curZBias      += (targetZBias      - curZBias)      * alphaCam;
        curFov        += (targetFov        - curFov)        * alphaCam;
        curPanRight   += (targetPanRight   - curPanRight)   * alphaCam;
        curPanUp      += (targetPanUp      - curPanUp)      * alphaCam;

        const float previewYaw = neckStrengthPreview.TargetYaw(GetTickCount64(), targetHeadYaw,
            metahead::StudioCanTurn(poseMode) && !receivedTurn);
        curHeadYaw    += (previewYaw       - curHeadYaw)    * alphaPose;
        curHeadPitch  += (targetHeadPitch  - curHeadPitch)  * alphaPose;

        const bool canTurn = metahead::StudioCanTurn(poseMode);
        if (!canTurn) studioPreviewExpr = 0;
        if (!studioPreviewExpr && g_portraitExpression.source) ClearStudioPreviewExpressionOnActor(target);
        UpdateFastStudioPoseTarget(target, true, curHeadYaw, curHeadPitch, studioPreviewExpr,
            target->GetAngleZ(), canTurn, sessionId);
        // The owned menu pauses simulation. Re-evaluate only the selected face when the visible pose changes.
        if (auto* ui = RE::UI::GetSingleton(); ui && ui->GameIsPaused() && ui->IsMenuOpen(kStudioOverlayMenu))
        {
            if (animatePortrait) {
                // Apply the current actor animation to its own model while other actors and AI remain paused.
                if (auto* body = target->Get3D(false)) {
                    RE::NiUpdateData update{};
                    update.time = clampedDt;
                    update.flags.set(RE::NiUpdateData::Flag::kDirty, RE::NiUpdateData::Flag::kDisableCollision);
                    g_portraitPass = studioPreviewExpr ? target->GetFaceNodeSkinned() : nullptr;
                    body->Update(update);
                    g_portraitPass = nullptr;
                }
            }
            const auto dirtyActor = std::exchange(pendingPortraitSurface, 0u);
            DrawPortraitPose(target, canTurn && dirtyActor == target->GetFormID(), animatePortrait);
            if (canTurn) portraitHair.Update(target, clampedDt);
            else portraitHair.Reset();
        }

        const float az = actorBaseHeading + curOrbitYaw;
        const float el = std::clamp(curOrbitPitch, -0.75f, 0.85f);
        const float cosEl = std::cos(el);
        const RE::NiPoint3 anchor{
            smoothedHeadAnchor.x,
            smoothedHeadAnchor.y,
            smoothedHeadAnchor.z + curZBias
        };
        const RE::NiPoint3 camOrigin{
            anchor.x + curDist * std::sin(az) * cosEl,
            anchor.y + curDist * std::cos(az) * cosEl,
            anchor.z + curDist * std::sin(el)
        };

        // Frame the portrait cleanly in the center of the open left viewport!
        const float lookYaw = std::atan2(anchor.x - camOrigin.x, anchor.y - camOrigin.y);
        const RE::NiPoint3 camRight{ std::cos(lookYaw), -std::sin(lookYaw), 0.0f };
        const float fovRad = curFov * (std::numbers::pi_v<float> / 180.0f);
        const float stageBias = std::clamp(1.0f - 2.0f * stageCenterXNorm, -0.50f, 0.65f);
        const float stageShiftRight = curDist * std::tan(fovRad * 0.5f) * stageBias + curPanRight;

        const RE::NiPoint3 lookTarget{
            anchor.x + camRight.x * stageShiftRight,
            anchor.y + camRight.y * stageShiftRight,
            anchor.z + curPanUp
        };
        const RE::NiPoint3 d{
            lookTarget.x - camOrigin.x,
            lookTarget.y - camOrigin.y,
            lookTarget.z - camOrigin.z
        };
        const float dXY = std::sqrt(d.x * d.x + d.y * d.y);
        const float finalYaw   = std::atan2(d.x, d.y);
        const float finalPitch = std::atan2(-d.z, std::max(1e-4f, dXY));

        if (!sessionActive || !view.Available() || view.Current()!=previewCamera.expected ||
            !metahead::FiniteStagePoint(camOrigin) || !std::isfinite(finalYaw) || !std::isfinite(finalPitch) ||
            !(curFov>1.f && curFov<179.f)) {
            g_wantCloseStudio.store(true,std::memory_order_release);
            return;
        }
        if (view.Current()==view.Free()) {
            auto freePtr = cam->GetRuntimeData().cameraStates[RE::CameraStates::kFree];
            if (freePtr) {
                auto* freeState = static_cast<RE::FreeCameraState*>(freePtr.get());
                freeState->translation = camOrigin;
                freeState->rotation.x = finalPitch;
                freeState->rotation.y = finalYaw;
            }
            cam->GetRuntimeData2().worldFOV = curFov;
        }
        if (previewCamera.FinishFrame(pc, viewingPlayer)) ++cameraVisibilityRepairs;
        if (g_log && observedPreviewTarget != target->GetFormID()) {
            const auto* body = previewCamera.models.body.node.get();
            const auto* arms = previewCamera.models.arms.node.get();
            g_log->info("[StudioCamera] target={:08X} openedFirst={} free={} bodyPresent={} bodyHidden={} separateArms={} armsHidden={}",
                target->GetFormID(), previewCamera.openedFirst, cam->IsInFreeCameraMode(), body != nullptr,
                body && body->GetAppCulled(), arms != nullptr, arms && arms->GetAppCulled());
            observedPreviewTarget = target->GetFormID();
        }
    }

    void EndSessionOnMain(bool handingOffToSystemMenu = false) {
        if (!sessionActive) return;
        sessionActive = false;
        anchorValid = false;
        // Restore visibility even if pose cleanup or a menu allocation fails.
        previewCamera.models.Restore();
        if (requestedOverlay) {
            if (auto* messages = RE::UIMessageQueue::GetSingleton())
                messages->AddMessage(kStudioOverlayMenu, RE::UI_MESSAGE_TYPE::kHide, nullptr);
            requestedOverlay = false;
        }
        auto* ui = RE::UI::GetSingleton();
        const bool raceMenuActive = ui && (ui->IsMenuOpen("RaceSex Menu") || ui->IsMenuOpen("RaceMenu"));
        auto* cam = RE::PlayerCamera::GetSingleton();
        if (!g_cfg.preserveCamera && cam && cam->currentState == previewCamera.expected && cam->currentState) {
            if (!raceMenuActive) cam->GetRuntimeData2().worldFOV = savedWorldFOV;
            if (previewCamera.openedFree && StudioCameraView{*cam}.Free()==cam->currentState) {
                auto* free = static_cast<RE::FreeCameraState*>(cam->currentState.get());
                free->translation = savedFreePosition;
                free->rotation = savedFreeRotation;
            }
        }
        if (cam && !g_cfg.preserveCamera) {
            StudioCameraView view{*cam};
            previewCamera.Close(&view);
        } else previewCamera.Close(static_cast<StudioCameraView*>(nullptr));
        ReleasePortraitOnMain();
        if (g_log) g_log->info("[StudioPause] release requested session={} selectedFaceUpdates={}", sessionId, portraitPasses);
        if (g_log && cam) g_log->info("[StudioCamera] closed openedFirst={} restoredFirst={} restoredFree={} postUpdateReculls={} handoff={}",
            previewCamera.openedFirst, cam->IsInFirstPerson(), cam->IsInFreeCameraMode(), cameraVisibilityRepairs, handingOffToSystemMenu);
    }


};

StudioCameraController g_studioCam;
void ApplyStudioHairBeforeDraw(RE::BSFaceGenNiNode* face) { g_studioCam.portraitHair.BeforeDraw(face); }

// ============================================================================
// Unified Scene Harvest, GPU AutoSkin + 11-Part Geometry + Live MetaHead Graft
// ============================================================================
struct DiscoveredOverlayGeom {
    RE::BSGeometry*           geom = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    float                     tintRGB[3] = { 1.0f, 1.0f, 1.0f };
    float                     emissiveGlow[3] = { 0.0f, 0.0f, 0.0f };
    float                     opacity = 0.0f;
    bool                      isFaceGenRGBTint = false;
};

struct HarvestedModularDynRef {
    RE::BSDynamicTriShape* shape = nullptr;
    std::string            ownerPackId;
};

struct HarvestedExternalGroomRef {
    RE::BSDynamicTriShape* shape = nullptr;
    bool                   isEyebrow = false;
};

struct UnifiedActorHarvest {
    RE::Actor* actor{};
    RE::BGSTextureSet* nakedTorsoTextures{};
    const std::vector<RE::BSGeometry*>* fittedHairParts{};
    const std::vector<RE::BSGeometry*>* fittedBrowParts{};
    RE::BSFaceGenNiNode*                                      faceNode = nullptr;
    std::array<RE::BSDynamicTriShape*, agy_m3::kMaxHeadParts> headParts{};
    std::array<RE::BSDynamicTriShape*, agy_m3::kMaxHeadParts> headPartsSoft{};
    RE::BSGeometry*                                           headGeom = nullptr;
    RE::BSLightingShaderProperty*                             headProp = nullptr;
    RE::BSGeometry*                                           eyeGeom = nullptr;
    RE::BSLightingShaderProperty*                             eyeProp = nullptr;
    RE::BSGeometry*                                           primaryBodyGeom = nullptr;
    RE::BSLightingShaderProperty*                             primaryBodyProp = nullptr;
    std::vector<RE::BSGeometry*>                              bodySkinCandidates;
    std::vector<RE::NiPointer<RE::BSGeometry>>                accessoryCandidates;
    std::vector<RE::BSGeometry*>                              unlabelledSkinCandidates;
    std::vector<RE::NiAVObject*>                              vanillaBrowNodes;
    std::vector<RE::NiAVObject*>                              metaHairAndScalpNodes;
    std::vector<RE::BSGeometry*>                              hairTintGeoms;
    std::vector<RE::BSGeometry*>                              facialHairTintGeoms;
    std::vector<HarvestedModularDynRef>                       conformedGroomDynShapes;
    std::vector<RE::BSGeometry*>                              externalHairGeoms;
    std::vector<HarvestedExternalGroomRef>                    externalBrowAndBeardDynShapes;
    std::vector<DiscoveredOverlayGeom>                        bodyOverlays;
    std::vector<DiscoveredOverlayGeom>                        faceOverlays;
    std::vector<RE::NiAVObject*>                              vanillaFaceOvlNodes;
};

struct ReceiverLightingFlags : metahead::ReceiverLightingState {
    using Flag=RE::BSShaderProperty::EShaderPropertyFlag8;
    static_assert(bits==std::array{static_cast<unsigned>(Flag::kSpecular),static_cast<unsigned>(Flag::kSoftLighting),
        static_cast<unsigned>(Flag::kRimLighting),static_cast<unsigned>(Flag::kBackLighting),
        static_cast<unsigned>(Flag::kCharacterLighting),static_cast<unsigned>(Flag::kOwnEmit),static_cast<unsigned>(Flag::kEnvmapLightFade)});
    static ReceiverLightingFlags Read(const RE::BSLightingShaderProperty* prop) {
        if (!prop) return {};
        const auto* color=prop->emissiveColor;
        return {read(prop->flags.underlying(),!color || color->red+color->green+color->blue<1.e-4f,prop->emissiveMult)};
    }
    void apply(RE::BSLightingShaderProperty* dst) const {
        if (dst) transfer(Read(dst),[&](unsigned bit,bool set){dst->SetFlags(static_cast<Flag>(bit),set);},dst->emissiveMult);
    }
};

struct SavedSecondaryMatBackup {
    ReceiverLightingFlags originalLighting;
    RE::NiPointer<RE::BSGeometry>             geom;
    RE::BSLightingShaderProperty*             prop = nullptr;
    RE::BSTSmartPointer<RE::BSShaderMaterial> origMat;
    RE::BSShaderMaterial*                     installedMat = nullptr;
    std::uint64_t                             origFlags = 0u;
    bool                                      hasOrigFlags = false;
};

struct RedirectedAccessoryBone {
    RE::NiPointer<RE::BSGeometry> geom;
    std::uint32_t                 boneIdx = 0;
    RE::NiPointer<RE::NiAVObject> origHeadBone;
    RE::NiPointer<RE::NiNode>     accSocket;
};

struct BodySurfaceShaderParams {
    ReceiverLightingFlags flags;
    bool        valid = false;
    RE::NiColor specularColor{ 1.0f, 1.0f, 1.0f };
    float       specularPower = 30.0f;
    float       specularColorScale = 3.0f;
    float       subSurfaceLightRolloff = 0.30f;
    float       rimLightPower = 2.0f;

    [[nodiscard]] std::uint32_t ComputeHash32() const noexcept {
        if (!valid && !flags.known) return 0u;
        std::uint32_t h = (2166136261u ^ flags.cacheKey())*16777619u;
        auto mixF = [&](float v) noexcept {
            const auto q = static_cast<std::uint32_t>(std::bit_cast<std::int32_t>(std::round(v * 1024.0f) / 1024.0f));
            h ^= q;
            h *= 16777619u;
        };
        mixF(specularColor.red);
        mixF(specularColor.green);
        mixF(specularColor.blue);
        mixF(specularPower);
        mixF(specularColorScale);
        if (flags.known && flags.black) mixF(flags.emissive);
        mixF(subSurfaceLightRolloff);
        mixF(rimLightPower);
        return h ? h : 1u;
    }
};

struct SavedHairTintBackup {
    RE::NiPointer<RE::BSGeometry>             geom;
    RE::BSLightingShaderProperty*             prop = nullptr;
    RE::BSTSmartPointer<RE::BSShaderMaterial> origMat;
    RE::BSShaderMaterial*                     installedMat = nullptr;
    std::uint64_t                             origFlags = 0u;
    bool                                      hasOrigFlags = false;
};

struct ConformedModularGroomState {
    RE::NiPointer<RE::BSDynamicTriShape> shapeHold;
    RE::BSDynamicTriShape*               shape = nullptr;
    std::string                          ownerPackId;
    metahead_fw::CanonicalGroomBinding   binding{};
    std::vector<agy_m3::Vec3>            origBase;
    std::vector<agy_m3::Vec3>            prevApplied;
    bool                                 hasOrig = false;
};

struct PrivateHairPartition {
    struct Stream {
        RE::BSGraphics::TriShape* shape{};
        std::vector<std::uint8_t> rest;
        std::uint32_t stride{};
        std::size_t firstVertex{};
    };
    struct DeferredRestore {
        RE::NiPointer<RE::NiSkinInstance> skin;
        RE::NiPointer<RE::NiSkinPartition> original;
        RE::NiPointer<RE::NiSkinPartition> fitted;
    };
    static RE::BSSpinLock& DeferredLock() { static RE::BSSpinLock lk; return lk; }
    static std::vector<DeferredRestore>& DeferredQueue() { static std::vector<DeferredRestore> q; return q; }

    static bool TrySwapBack(RE::NiSkinInstance* s, const RE::NiPointer<RE::NiSkinPartition>& fitted,
                            const RE::NiPointer<RE::NiSkinPartition>& original) {
        if (!s || !fitted) return true;
        SkinTryLockGuard skLk(s);
        if (!skLk.acquired) return false;
        if (s->skinPartition==fitted) s->skinPartition=original;
        return true;
    }
    static void DrainDeferred(bool clearRemaining=false) {
        std::vector<DeferredRestore> pending;
        {
            RE::BSSpinLockGuard lk(DeferredLock());
            pending.swap(DeferredQueue());
        }
        if (pending.empty()) return;
        RendererLockGuard renderer(RE::BSGraphics::Renderer::GetSingleton());
        std::vector<DeferredRestore> retry;
        for (auto& item:pending) {
            if (!TrySwapBack(item.skin.get(),item.fitted,item.original) && !clearRemaining)
                retry.push_back(std::move(item));
        }
        if (!retry.empty()) {
            RE::BSSpinLockGuard lk(DeferredLock());
            auto& q=DeferredQueue();
            q.insert(q.end(),std::make_move_iterator(retry.begin()),std::make_move_iterator(retry.end()));
        }
    }

    RE::NiPointer<RE::NiSkinInstance> skin;
    RE::NiPointer<RE::NiSkinPartition> original;
    RE::NiPointer<RE::NiSkinPartition> fitted;
    std::vector<Stream> streams;

    ~PrivateHairPartition() {
        if (!skin || !fitted) return;
        // Avoid blocking on the skin critical section while holding the renderer lock
        // (and respect VR's NiSkinInstance layout via SkinTryLockGuard).
        RendererLockGuard renderer(RE::BSGraphics::Renderer::GetSingleton());
        if (!TrySwapBack(skin.get(),fitted,original)) {
            RE::BSSpinLockGuard lk(DeferredLock());
            DeferredQueue().push_back({std::move(skin),std::move(original),std::move(fitted)});
        }
    }
};

// Use the authored shape's visibility. Helmet hiding and Studio previews
// may temporarily cull every live drawable without changing the hairstyle.
static std::pair<bool,bool> HairSurfaceRole(RE::BSGeometry* geom, RE::BSGeometry* source = nullptr) {
    if (!source) {
        auto* fmd = GetHeadPartSource(geom);
        auto* root = fmd && fmd->m_model && fmd->m_model->modelMeshData ?
            fmd->m_model->modelMeshData->faceNode.get() : nullptr;
        if (root) source=AuthoredHairShape(root,geom->name);
        if (!source) source = geom;
    }
    const std::string_view name=source->name.empty() ? "" : source->name.c_str();
    const bool declared = !geom->name.empty() && g_registry.FindModularGroomByGeometryNode(geom->name.c_str());
    const auto role = metahead::hairNodeRole(name, declared);
    const bool visible = role == metahead::HairNodeRole::surface && !source->GetAppCulled() &&
                         source->GetGeometryRuntimeData().shaderProperty;
    if (visible) return {true,false};
    // Unknown hidden geometry stays attached to its author. Only read an
    // immutable donor skin here, never a live FSMP-owned bone pointer.
    auto* skin=source!=geom ? source->GetGeometryRuntimeData().skinInstance.get() : nullptr;
    if (!skin || !skin->skinData || !skin->bones) return {false,true};
    const bool body=metahead::bodyHairCollider(role,false,skin->skinData->GetBoneCount(),[&](std::size_t i) {
        const auto* bone=skin->bones[i];
        return bone && !bone->name.empty() ? std::string_view(bone->name.c_str()) : std::string_view{};
    });
    return {false,body};
}

struct ExternalHairShapeState {
    RE::NiPointer<RE::BSGeometry> geom;
    RE::BSDynamicTriShape* dynShape{};
    RE::BSTriShape* triShape{};
    std::vector<agy_m3::Vec3> origBase;
    std::weak_ptr<const metahead_fw::CanonicalHairSurface> fittedSurface;
    std::shared_ptr<const std::vector<agy_m3::Vec3>> fittedBase;
    std::unique_ptr<PrivateHairPartition> partition;
    bool hasOrig{};
    bool wasModified{};
    bool reportedFit{};
    bool writeMorphBase = true;
    bool surface{}, anatomicalCollider{};
    void ResetStaticFit() {
        partition.reset();
        hasOrig=false;
        wasModified=false;
        origBase.clear();
        fittedSurface.reset();
        fittedBase.reset();
    }
};

struct MountedBrowPart {
    ExternalHairShapeState stream;
    metahead_fw::CanonicalGroomBinding binding;
    agy_m3::Mat4 toMesh{};
    std::vector<agy_m3::Vec3> restCanon, previousNeutral;
};

struct ExternalBrowBeardShapeState {
    RE::NiPointer<RE::BSDynamicTriShape> shapeHold;
    RE::BSDynamicTriShape*               shape = nullptr;
    bool                                 isEyebrow = false;
    metahead_fw::CanonicalGroomBinding   binding{};
    std::vector<agy_m3::Vec3>            origBase;
    std::vector<agy_m3::Vec3>            origCanon;
    std::vector<agy_m3::Vec3>            prevApplied;
    agy_m3::Mat4                         canonToMesh{};
    bool                                 hasOrig = false;
};

struct SavedBrowVisibility {
    RE::NiPointer<RE::NiAVObject> node;
    bool                          wasCulled = false;
};

struct PendingReset3DGuard {
    std::uint64_t desiredSigHash = 0;
    std::uint64_t lastResetTickMs = 0;
    std::uint32_t retryCount = 0;
};

struct LiveBodyTopology {
    RE::NiPointer<RE::NiSkinPartition> owner;
    metahead_fw::CollarSkinTopology collar;
    std::uint64_t validatedRevision = 0u;
    bool torsoWeightsValid = true;
    bool hasCachedUv = false;
    float cachedUvScaleOffset[4] = { 1.0f, 1.0f, 0.0f, 0.0f };
    bool hasCustomCollarUv = false;
    std::vector<std::array<float, 2>> customBotBodyUV;
    std::vector<std::array<float, 2>> customTopBodyUV;
    std::uint64_t customUvHash = 0u;
};

using BodyTopologyCache = std::unordered_map<RE::BSGeometry*, LiveBodyTopology>;

struct PerSourceGroomGpuEntry {
    agy_m2::AssetAtlasRef                     atlas;
    std::unique_ptr<RE::BSGraphics::Texture>  bsTex;
    RE::NiPointer<RE::NiSourceTexture>        niTex;
    std::uint64_t                             lastParamHash = 0;
};

// Only immutable identity maps are shared. Each actor keeps its own composed skin.
struct FaceIdentityMaps {
    ComPtr<ID3D11Texture2D> neutralTintTex,neutralDetailTex;
    ComPtr<ID3D11ShaderResourceView> neutralTintSrv,neutralDetailSrv;
    std::unique_ptr<RE::BSGraphics::Texture> bsTint,bsDetail;
    RE::NiPointer<RE::NiSourceTexture> tint,detail;

    ~FaceIdentityMaps() {
        if (tint) tint->rendererTexture=nullptr;
        if (detail) detail->rendererTexture=nullptr;
    }

    bool ensure(ID3D11Device* dev) {
        if (tint && detail) return true;
        auto makeSolid = [dev](ComPtr<ID3D11Texture2D>& texture, ComPtr<ID3D11ShaderResourceView>& view, std::uint8_t value) {
            if (view) return true;
            const std::uint8_t pixel[]{value, value, value, 255u};
            D3D11_TEXTURE2D_DESC td{};
            td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd{pixel, 4u, 4u};
            return SUCCEEDED(dev->CreateTexture2D(&td, &sd, texture.ReleaseAndGetAddressOf())) &&
                   SUCCEEDED(dev->CreateShaderResourceView(texture.Get(), nullptr, view.ReleaseAndGetAddressOf()));
        };
        if (!makeSolid(neutralTintTex,neutralTintSrv,128u) ||
            !metahead::ensureFaceDetailTexture(dev,neutralDetailTex,neutralDetailSrv)) return false;
        if (!tint) tint=WrapGpuTextureAsNiSourceTexture("textures\\MetaHeadStudio\\identity_t.dds",
            neutralTintTex.Get(),neutralTintSrv.Get(),1,1,1,28,bsTint);
        if (!detail) detail=WrapGpuTextureAsNiSourceTexture("textures\\MetaHeadStudio\\identity_detail.dds",
            neutralDetailTex.Get(),neutralDetailSrv.Get(),1,1,1,metahead::kFaceDetailFormat,bsDetail);
        return tint && detail;
    }
};

struct ReceiverRimState {
    RE::NiPointer<RE::BSGeometry> face;
    ComPtr<ID3D11ShaderResourceView> source;
    std::uint32_t uvHash{}, size{};
    std::string pack;
    ComPtr<ID3D11Texture2D> pending;
    metahead_fw::ReceiverRimField field{};
    FaceBasis target;
    bool attempted=false;
};

struct UnifiedActorSlot {
    ReceiverRimState rim;
    FaceBasis composedRim;
    RE::FormID                                                    actorFormID = 0;
    agy_m2::ComposedActorTexturesGPU                              gpuTex;
    agy_m2::AssetAtlasRef                                         eyeAtlas;
    std::uint64_t                                                 lastEyeOpticsHash = 0;
    std::uint64_t                                                 lastEyePlacementHash = 0;
    std::uint64_t                                                 currentEyePlacementHash = 0;
    std::unordered_map<std::string, PerSourceGroomGpuEntry>       groomGpuMap;
    std::unique_ptr<RE::BSGraphics::Texture>                      bsBase, bsNorm, bsSpec, bsSoft, bsTint;
    RE::NiPointer<RE::NiSourceTexture>                            niBase, niNorm, niSpec, niSoft, niTint, niNeutralTint, niNeutralDetail;

    std::string                                                   wrappedEyePackId;
    std::unique_ptr<RE::BSGraphics::Texture>                      bsEyeCol, bsEyeNrm;
    RE::NiPointer<RE::NiSourceTexture>                            niEyeCol, niEyeNrm;

    RE::NiPointer<RE::BSGeometry>                                 boundHeadGeom;
    RE::BSLightingShaderProperty*                                 boundHeadProp = nullptr;
    RE::BSTSmartPointer<RE::BSShaderMaterial>                     origHeadMat;
    RE::BSShaderMaterial*                                         installedHeadMat = nullptr;
    std::uint32_t                                                 appliedBodyShaderHash = 0;

    RE::NiPointer<RE::BSGeometry>                                 boundEyeGeom;
    RE::BSLightingShaderProperty*                                 boundEyeProp = nullptr;
    RE::BSTSmartPointer<RE::BSShaderMaterial>                     origEyeMat;
    RE::BSShaderMaterial*                                         installedEyeMat = nullptr;
    std::string                                                   installedEyePackId;

    std::vector<SavedBrowVisibility>                              savedVanillaBrows;
    std::vector<SavedHairTintBackup>                              hairTintBackups;
    float                                                         appliedHairTintRGB[3] = { -1.0f, -1.0f, -1.0f };
    std::uint64_t                                                 appliedHairParamSig = 0;
    bool                                                          hairTintActive = false;
    std::vector<SavedHairTintBackup>                              facialHairTintBackups;
    float                                                         appliedFacialHairTintRGB[3] = { -1.0f, -1.0f, -1.0f };
    std::uint64_t                                                 appliedFacialParamSig = 0;
    bool                                                          facialHairTintActive = false;
    std::array<std::uintptr_t, 16>                                lastVisualStamp{};
    bool                                                          gpuActive = false;
    float lastReportedLipGloss = -1.f;

    // Cached live torso skin inputs & body surface shader uniforms so collar specular/subsurface & closed armor match 100%!
    ComPtr<ID3D11ShaderResourceView>                              cachedBodyDiffSrv;
    ComPtr<ID3D11ShaderResourceView>                              cachedBodyNormSrv;
    ComPtr<ID3D11ShaderResourceView>                              cachedBodySpecSrv;
    ComPtr<ID3D11ShaderResourceView>                              cachedBodySoftSrv;
    bool                                                          cachedBodyIsMSN = true;
    float                                                         cachedBodyTintRGB[3] = { 1.0f, 1.0f, 1.0f };
    BodySurfaceShaderParams                                       cachedBodyShaderParams{};
    BodySurfaceShaderParams lastAppliedLighting{};
    bool hadVisibleTorso=false;
    std::uint64_t receiverEdit=0;
    bool reloadDeclaredSkinFiles=false;
    int lastRainTrace = -2;
    ReceiverLightingFlags                                         originalHeadLighting;
    bool                                                          hasCachedLiveTorsoSkin = false;
    const char*                                                   cachedBodyOrigin = "naked-body";
    std::string                                                   cachedBodyDiffusePath, cachedBodyNormalPath;
    std::string                                                   auxiliaryBodyNormal,auxiliaryBodySpec;
    std::string                                                   observedBodyNormal,observedBodySpec,observedFaceSpec,observedFaceNormal;
    metahead::advanced::CompanionMaps                             bodyCompanions,observedBodySlots,observedHeadSlots;
    std::string                                                   observedAuthorSpec,observedPack;
    std::uint64_t                                                 observedChart=0,observedRim=0,receiverRetryAt=0;
    std::array<int,4>                                             observedUv{};
    std::string                                                   receiverRequestKey,receiverAlias,receiverStatus,appliedReceiverAlias;
    RE::NiPointer<RE::BSTextureSet>                               appliedReceiverSet;
    metahead::ReceiverSkinOwner                                   torsoSkinOwner;
    std::uint64_t                                                 retryTorsoSourceAt = 0;

    std::array<agy_m3::Vec3, 26>                                  cachedCollar26{};
    std::array<agy_m3::Vec3, 26>                                  cachedInward26{};
    std::uint64_t                                                 cachedCollarHash = 0;
    RE::NiPointer<RE::BSGeometry>                                 preferredCollarSkin;
    BodyTopologyCache                                             bodyTopologies;
    agy_m3::Vec3                                                  accessoryBridgeOffset{};
    unsigned                                                      collarTraceCount = 0, lightingTraceCount = 0;
    float                                                         cachedBodyUvScaleOffset[4] = { 1.0f, 1.0f, 0.0f, 0.0f };
    std::vector<std::array<float, 2>>                             cachedCustomBotBodyUV;
    std::vector<std::array<float, 2>>                             cachedCustomTopBodyUV;
    std::uint64_t                                                 cachedCustomCollarUvHash = 0u;
    bool                                                          hasCachedLiveCollar = false;
    metahead_fw::CollarSourceIdentity                             collarIdentity{};
    std::array<RE::NiPointer<RE::NiAVObject>, 2>                  wornHeadMeshes{};
    std::string                                                   wornHeadPack;
    metahead_fw::HeadwearShell                                    headwearShell;
    std::uint64_t                                                 retryHeadwearAfter = 0;
    metahead_fw::LiveCollarHistory                                   collarHistory{};

    RE::NiPointer<RE::BSFaceGenNiNode>                            lastFaceNode;
    std::array<RE::NiPointer<RE::BSDynamicTriShape>, agy_m3::kMaxHeadParts> lastShapes{};
    std::array<std::vector<agy_m3::Vec3>, agy_m3::kMaxHeadParts>  origBaseVertices{};
    std::array<std::vector<agy_m3::Vec3>, agy_m3::kMaxHeadParts>  prevAppliedBase{};
    std::array<bool, agy_m3::kMaxHeadParts>                       hasOrigSnapshot{};
    std::array<RE::NiPointer<RE::BSDynamicTriShape>, agy_m3::kMaxHeadParts> lastShapesSoft{};
    std::array<std::vector<agy_m3::Vec3>, agy_m3::kMaxHeadParts>  origBaseVerticesSoft{};
    std::array<std::vector<agy_m3::Vec3>, agy_m3::kMaxHeadParts>  prevAppliedBaseSoft{};
    std::array<bool, agy_m3::kMaxHeadParts>                       hasOrigSnapshotSoft{};
    std::vector<ConformedModularGroomState>                       conformedGroomStates;
    std::vector<ExternalHairShapeState>                           extHairStates;
    std::unique_ptr<metahead_fw::LoadedHeadPack>                  originalFitReference;
    std::optional<std::uint64_t>                                 originalFitHash;
    agy_m3::NeckHairSupport                                       fittedNeckSupport{};
    std::shared_ptr<HairDrawPose>                             hairJoints;
    std::shared_ptr<const metahead_fw::CanonicalHairSurface>  crossHairSurface;
    std::vector<MountedBrowPart>                                  mountedBrows;
    std::vector<ExternalBrowBeardShapeState>                      extBrowBeardStates;
    std::vector<RE::NiPointer<RE::NiAVObject>>                    helmetCulledNodes;
    std::vector<SavedBrowVisibility>                              culledVanillaFaceOverlays;
    std::vector<SavedSecondaryMatBackup>                          secondaryCloneBackups;
    std::vector<RedirectedAccessoryBone>                          redirectedAccessoryBones;
    std::uint64_t                                                 lastCollarHash = 0;
    const char*                                                   lastCollarSource = "pending";
    std::uint64_t                                                 lastGeomHash = 0;
    std::array<std::size_t,3>                                     proportionRefreshProbes{};
    std::optional<std::array<float, 14>>                          lastReportedProportions;
    RE::FormID                                                    lastProportionOutfit = 0;
    bool                                                          lastHelmetCulled = false;
    std::uint8_t                                                  postNodeUpdateShieldPasses = 0;
    const std::uint8_t*                                           lastForeignFaceStream = nullptr;
    std::uint64_t                                                 lastAccessorySig = 0u;

    void DetachWrappedRendererTextures() noexcept {
        auto detach = [](RE::NiPointer<RE::NiSourceTexture>& niTex,
                         std::unique_ptr<RE::BSGraphics::Texture>& bsTexOwner) noexcept {
            if (niTex) {
                niTex->rendererTexture = nullptr;
                niTex.reset();
            }
            bsTexOwner.reset();
        };
        detach(niBase, bsBase);
        detach(niNorm, bsNorm);
        detach(niSpec, bsSpec);
        detach(niSoft, bsSoft);
        detach(niTint, bsTint);
        niNeutralTint.reset();
        niNeutralDetail.reset();
        detach(niEyeCol, bsEyeCol);
        detach(niEyeNrm, bsEyeNrm);
        for (auto& [k, ge] : groomGpuMap) {
            detach(ge.niTex, ge.bsTex);
        }
        groomGpuMap.clear();
        wrappedEyePackId.clear();
        lastEyeOpticsHash = 0;
    }

    ~UnifiedActorSlot() {
        DetachWrappedRendererTextures();
    }

    bool EnsureWrappedTextures(ID3D11Device* dev, const FaceIdentityMaps& identity, std::string& err, std::uint32_t requestedBaseDim = 2048u) {
        const std::uint32_t prevDim = gpuTex.baseDim;
        const bool hadBase = (gpuTex.basecolorBC7Tex != nullptr);
        if (!gpuTex.AllocateIfNeeded(dev, err, requestedBaseDim)) return false;
        if (hadBase && prevDim != gpuTex.baseDim) {
            auto detachSkin = [](RE::NiPointer<RE::NiSourceTexture>& niTex,
                                 std::unique_ptr<RE::BSGraphics::Texture>& bsTexOwner) noexcept {
                if (niTex) { niTex->rendererTexture = nullptr; niTex.reset(); }
                bsTexOwner.reset();
            };
            detachSkin(niBase, bsBase);
            detachSkin(niNorm, bsNorm);
            detachSkin(niSoft, bsSoft);
        }
        niNeutralTint=identity.tint;
        niNeutralDetail=identity.detail;
        if (niBase && niNorm && niSpec && niSoft && niTint && niNeutralTint && niNeutralDetail) return true;

        const auto bw = static_cast<std::uint16_t>(gpuTex.baseDim);
        const auto bm = static_cast<std::uint8_t>(gpuTex.baseMips);
        const auto sw = static_cast<std::uint16_t>(gpuTex.softDim);
        const auto sm = static_cast<std::uint8_t>(gpuTex.softMips);
        char prefix[96]{};
        std::snprintf(prefix, sizeof(prefix), "textures\\actors\\character\\effects\\mh_fw_%08x", actorFormID);
        // A later wrapper can fail to allocate. Preserve every successful pair on retry.
        if (!niBase) niBase = WrapGpuTextureAsNiSourceTexture(std::string(prefix) + "_d.dds",
            gpuTex.basecolorBC7Tex.Get(), gpuTex.basecolorBC7Srv.Get(), bw, bw, bm, 98, bsBase);
        if (!niNorm) niNorm = WrapGpuTextureAsNiSourceTexture(std::string(prefix) + "_n.dds",
            gpuTex.normalGlossBC7Tex.Get(), gpuTex.normalGlossBC7Srv.Get(), bw, bw, bm, 98, bsNorm);
        if (!niSpec) niSpec = WrapGpuTextureAsNiSourceTexture(std::string(prefix) + "_s.dds",
            gpuTex.specularBC7Tex.Get(), gpuTex.specularBC7Srv.Get(), 512, 512, 10, 98, bsSpec);
        if (!niSoft) niSoft = WrapGpuTextureAsNiSourceTexture(std::string(prefix) + "_sk.dds",
            gpuTex.softBC7Tex.Get(), gpuTex.softBC7Srv.Get(), sw, sw, sm, 98, bsSoft);
        if (!niTint) niTint = WrapGpuTextureAsNiSourceTexture(std::string(prefix) + "_t.dds",
            gpuTex.tint4x4Tex.Get(), gpuTex.tint4x4Srv.Get(), 4, 4, 1, 28, bsTint);
        return niBase && niNorm && niSpec && niSoft && niTint && niNeutralTint && niNeutralDetail;
    }

    bool EnsureWrappedPackEyes(const std::string& packId, const metahead_fw::LoadedHeadPack& lpack) {
        if (!lpack.eyeColorTex || !lpack.eyeColorSrv || !lpack.eyeNormalTex || !lpack.eyeNormalSrv) {
            return false;
        }
        D3D11_TEXTURE2D_DESC dCol{}, dNrm{};
        lpack.eyeColorTex->GetDesc(&dCol);
        lpack.eyeNormalTex->GetDesc(&dNrm);
        const auto colW = static_cast<std::uint16_t>(dCol.Width);
        const auto colH = static_cast<std::uint16_t>(dCol.Height);
        const auto colM = static_cast<std::uint8_t>(std::max<UINT>(1u, dCol.MipLevels));
        const auto colF = static_cast<std::uint8_t>(dCol.Format & 0xFFu);
        const auto nrmW = static_cast<std::uint16_t>(dNrm.Width);
        const auto nrmH = static_cast<std::uint16_t>(dNrm.Height);
        const auto nrmM = static_cast<std::uint8_t>(std::max<UINT>(1u, dNrm.MipLevels));
        const auto nrmF = static_cast<std::uint8_t>(dNrm.Format & 0xFFu);

        if (!niEyeCol || !bsEyeCol || !niEyeNrm || !bsEyeNrm) {
            // Detach any half-built wrapper before replacing the backing BSGraphics::Texture.
            if (niEyeCol) { niEyeCol->rendererTexture = nullptr; niEyeCol.reset(); }
            if (niEyeNrm) { niEyeNrm->rendererTexture = nullptr; niEyeNrm.reset(); }
            bsEyeCol.reset();
            bsEyeNrm.reset();
            char prefix[96]{};
            std::snprintf(prefix, sizeof(prefix), "textures\\actors\\character\\eyes\\mh_fw_%08x", actorFormID);
            niEyeCol = WrapGpuTextureAsNiSourceTexture(
                std::string(prefix) + "_ec.dds",
                lpack.eyeColorTex.Get(), lpack.eyeColorSrv.Get(),
                colW, colH, colM, colF, bsEyeCol);
            niEyeNrm = WrapGpuTextureAsNiSourceTexture(
                std::string(prefix) + "_en.dds",
                lpack.eyeNormalTex.Get(), lpack.eyeNormalSrv.Get(),
                nrmW, nrmH, nrmM, nrmF, bsEyeNrm);
        } else if (wrappedEyePackId != packId) {
            bsEyeCol->texture = lpack.eyeColorTex.Get();
            bsEyeCol->resourceView = lpack.eyeColorSrv.Get();
            bsEyeCol->width = colW;
            bsEyeCol->height = colH;
            bsEyeCol->mips = colM;
            bsEyeCol->format = colF;

            bsEyeNrm->texture = lpack.eyeNormalTex.Get();
            bsEyeNrm->resourceView = lpack.eyeNormalSrv.Get();
            bsEyeNrm->width = nrmW;
            bsEyeNrm->height = nrmH;
            bsEyeNrm->mips = nrmM;
            bsEyeNrm->format = nrmF;
        }
        if (niEyeCol && niEyeNrm) {
            wrappedEyePackId = packId;
            return true;
        }
        return false;
    }
};

struct CachedNakedBodyCollarPair {
    struct Surface {
        BodySurfaceShaderParams lighting;
        std::string diffuse, normal, gloss, soft;
        metahead::advanced::CompanionMaps companions;
        bool modelSpaceNormals = true;
    } surface;
    std::array<agy_m3::Vec3, 26> collar0{};
    std::array<agy_m3::Vec3, 26> inward0{};
    std::array<agy_m3::Vec3, 26> collar1{};
    std::array<agy_m3::Vec3, 26> inward1{};
    float                        uvScaleOffset[4] = { 1.0f, 1.0f, 0.0f, 0.0f };
    bool                         valid = false;
    bool                         attempted = false;
    std::uint64_t                retryMissingModelAt = 0;
};

class UnifiedFrameworkRuntime {
public:
    // The renderer lock and framework lock protect this per-device cache. It
    // outlives scene leases and actor slots, including the authored fallback.
    std::unordered_map<ID3D11Device*,std::unique_ptr<FaceIdentityMaps>> faceIdentities;
    FaceIdentityMaps* identityFor(ID3D11Device* dev) {
        if (!dev) return nullptr;
        auto& maps=faceIdentities[dev];
        if (!maps) maps=std::make_unique<FaceIdentityMaps>();
        return maps->ensure(dev) ? maps.get() : nullptr;
    }

    std::mutex                                                                mtx;
    agy_m2::MetaHeadGpuComposerEngine                                         gpuEngine;
    bool                                                                      gpuInitialized = false;
    bool                                                                      gpuInitFailed = false;
    bool                                                                      hardwareBudgetDetected = false;
    std::uint32_t                                                             effectiveSkinDim = 2048u;
    std::uint64_t                                                             lastGpuComposeMs = 0u;
    std::uint64_t                                                             studioClosedAtMs = 0u;
    std::unordered_map<std::string, std::uint8_t>                             headPartEditorKindCache; // 0=none, 1=hair, 2=extraNonFace, 3=otherHeadPart

    std::unordered_map<std::string, CachedNakedBodyCollarPair>                vfsBodyCollarCache;
    std::unordered_map<RE::FormID, std::unique_ptr<UnifiedActorSlot>>         slots;
    std::unordered_map<RE::FormID, metahead_fw::ActorCustomizationState>      actorStates;
    // Exact states read from the co-save, kept until the player edits that actor.
    // Load-time repairs (missing pack, donor groom, carrier plugin, gender check)
    // only change the runtime copy; an untouched actor is saved as it was loaded,
    // so re-enabling the missing content brings the customization back.
    std::unordered_map<RE::FormID, metahead_fw::ActorCustomizationState>      persistedBaseline;
    std::vector<RedirectedAccessoryBone>                                      deferredAccessoryRestores;
    std::optional<bool> raceMenuEntryMale;
    void MarkUserEditLocked(RE::FormID fid) { persistedBaseline.erase(fid); }

    static bool TryRestoreAccessoryBone(const RedirectedAccessoryBone& rb) {
        if (!rb.geom || !rb.origHeadBone) return true;
        auto skin = rb.geom->GetGeometryRuntimeData().skinInstance;
        if (!skin || !skin->bones || rb.boneIdx >= skin->numMatrices) return true;
        SkinTryLockGuard skLk(skin.get());
        if (!skLk.acquired) return false;
        if (!rb.accSocket || skin->bones[rb.boneIdx] == rb.accSocket.get()) {
            skin->bones[rb.boneIdx] = rb.origHeadBone.get();
            if (skin->boneWorldTransforms) skin->boneWorldTransforms[rb.boneIdx] = &rb.origHeadBone->world;
        }
        return true;
    }

    void DrainDeferredAccessoryRestoresLocked(bool clearRemaining = false) {
        std::vector<RedirectedAccessoryBone> retry;
        for (auto& rb : deferredAccessoryRestores) {
            if (!TryRestoreAccessoryBone(rb) && !clearRemaining) retry.push_back(std::move(rb));
        }
        deferredAccessoryRestores = std::move(retry);
    }
    std::unordered_map<RE::FormID, ReferenceHeadLease>                      graftedBackups;
    // Engine events may fire from inside a graft while mtx is held.
    // Event callbacks only enter this independent ID-only schedule.
    std::mutex actorScheduleMutex;
    metahead_fw::StudioGeometryPreparation geometryPreparation;
    std::string queuedNpcGeometry;
    std::atomic<bool> pumpNpcGeometry{false};
    bool deferActorGeometry=false;
    metahead_fw::ActorSyncSchedule actorSchedule;
    std::vector<RE::FormID> loadedSyncIds;
    std::atomic<RE::FormID> postCloseHairActor{0};
    std::unordered_map<RE::FormID, PendingReset3DGuard>                       reset3DGuards;
    std::unordered_map<std::string, ComPtr<ID3D11ShaderResourceView>>         vfsSkinSrvCache;
    metahead::MissingSkinPaths                                                vfsMissingPaths;
    std::unordered_map<std::string, metahead_fw::CanonicalGroomBinding>       groomBindingCache;
    std::unordered_map<std::string, std::vector<RE::BGSHeadPart*>>            modularExpandedPartsCache;
    std::vector<metahead_fw::ExternalGroomOption>                             cachedExternalHairs;
    std::vector<metahead_fw::ExternalGroomOption>                             cachedExternalEyebrows;
    std::vector<metahead_fw::ExternalGroomOption>                             cachedExternalBeards;
    bool                                                                      externalGroomsScanned = false;

    std::vector<metahead_fw::CustomMakeupCatalogEntry>                        customMakeupCatalog;
    std::unordered_map<std::string, ComPtr<ID3D11ShaderResourceView>>         customMakeupSrvCache;
    bool                                                                      customMakeupScanned = false;
    std::uint64_t                                                             customMakeupRevision = 0;

    std::uint64_t                                                             catalogRevision = 1;
    std::uint64_t                                                             cachedStaticCatalogRev = 0;
    std::shared_ptr<const metahead_fw::StudioStaticCatalog>                   cachedStaticCatalog;
    std::shared_ptr<const std::vector<metahead_fw::StudioPackCardView>>       cachedCards;
    std::vector<metahead_fw::StudioActorSummary>                              cachedNearbyNpcRoster;
    std::uint64_t                                                             lastNearbyRosterScanMs = 0;
    metahead_fw::StudioSnapshotCadence                                        snapshotCadence;

    RE::FormID                                                                selectedStudioActor = 0;
    RE::ActorHandle selectedStudioHandle;
    void SetStudioTargetLocked(RE::Actor* actor) {
        selectedStudioActor=actor ? actor->GetFormID() : 0;
        selectedStudioHandle=actor ? actor->GetHandle() : RE::ActorHandle{};
    }
    RE::ActorHandle sessionFrontNpc;
    RE::FormID                                                                spawnedFemaleShowcaseFid = 0;
    RE::FormID                                                                spawnedMaleShowcaseFid = 0;
    RE::FormID                                                                persistentFemaleShowcaseFid = 0;
    RE::FormID                                                                persistentMaleShowcaseFid = 0;
    std::uint64_t                                                             lastShowcaseActionTickMs = 0;
    std::uint64_t                                                             uiStateRevision = 1;
    RE::FormID                                                                originalPreviewActor = 0;

    // 3-Point Multi-Directional Multi-Color Studio Lighting (`Key + Fill + Rim`)
    metahead_fw::StudioLightConfig                                            lightCfg{};
    struct ActorLightProfile : metahead_fw::StudioLightConfig { std::uint64_t acknowledged=0; };
    std::unordered_map<RE::FormID,ActorLightProfile> actorLights;
    std::optional<std::uint32_t> lastGameplayLightFrame;
    std::unordered_set<RE::FormID> pinnedLights;
    std::unordered_map<RE::FormID,uint64_t> nextUnloadedLightCheck;
    std::atomic<bool> hasPinnedLights{false};
    uint64_t lightRequest=0, stateEditRequest=0;
    struct ActorLightRig {
        RE::NiPointer<RE::ShadowSceneNode> scene;
        RE::NiPointer<RE::NiAVObject> root;
        const void* space=nullptr;
        metahead::portrait::GameplayLightFollow<RE::NiPoint3> follow;
        std::array<RE::NiPointer<RE::NiPointLight>,3> nodes;
        std::array<RE::NiPointer<RE::BSLight>,3> handles;
        std::array<metahead_fw::PortraitLamp,3> lamps{};
        bool applyProfile=true;
        unsigned activeNativeLamps=0;
        uint64_t createdAt=0, nextCheck=0, lastModel=0;

        void configure(const metahead_fw::StudioLightConfig& cfg) {
            lamps=metahead_fw::EvaluatePortraitLights(cfg);
            applyProfile=true;
        }

        void release() {
            for (std::size_t i=0;i<handles.size();++i) {
                metahead::portrait::RemoveSceneLamp(scene.get(),nodes[i].get(),handles[i]);
                nodes[i].reset();
            }
            scene.reset();
            root.reset();
            space=nullptr;
            follow={};
            activeNativeLamps=0;
            createdAt=nextCheck=lastModel=0;
        }
    };
    std::unordered_map<RE::FormID,ActorLightRig> lightRigs;
    void ForgetLightLocked(RE::FormID id) {
        auto rig=lightRigs.find(id);
        if (rig!=lightRigs.end()) { rig->second.release(); lightRigs.erase(rig); }
        actorLights.erase(id); pinnedLights.erase(id); nextUnloadedLightCheck.erase(id);
        hasPinnedLights.store(!pinnedLights.empty(),std::memory_order_relaxed);
    }
    void CommitLightLocked(const metahead_fw::StudioLightEdits& changes) {
        changes.ForEachLight([&](const metahead_fw::StudioLightEdit& c) {
            if (c.lightSession!=studioSession) return;
            auto* owner=RE::TESForm::LookupByID<RE::Actor>(c.lightActor);
            if (!owner || owner->IsDeleted()) return;
            metahead_fw::StudioLightConfig checked;
            if (!c.ReadForReference(studioSession,owner->GetFormID(),owner->GetHandle().native_handle(),checked)) return;
            auto& profile=actorLights[c.lightActor];
            if (c.lightRequest<=profile.acknowledged) return;
            profile={checked,c.lightRequest};
            if (auto it=lightRigs.find(c.lightActor); it!=lightRigs.end()) {
                if (checked.EmitsLight()) it->second.configure(checked);
                else { it->second.release(); lightRigs.erase(it); }
            }
            if (checked.keepInGame && checked.EmitsLight()) pinnedLights.insert(c.lightActor); else pinnedLights.erase(c.lightActor);
            nextUnloadedLightCheck.erase(c.lightActor);
            hasPinnedLights.store(!pinnedLights.empty(),std::memory_order_relaxed);
            lightRequest=std::max(lightRequest,c.lightRequest);
            ++uiStateRevision;
        });
    }

    static void CollectExpandedHeadPartsRecursive(
        RE::BGSHeadPart* part,
        std::vector<RE::BGSHeadPart*>& out,
        int depth = 0)
    {
        metahead::collectFaceParts(part,out,depth);
    }

    static void SanitizeModularGroomSelectionsLocked(
        const metahead_fw::PackRegistryEntry& pEntry,
        metahead_fw::ActorCustomizationState& st)
    {
        metahead_fw::SanitizeModularGroomSelectionsAgainstRegistry(g_registry, pEntry, st);
    }

    static std::string ActorRaceEditorId(RE::Actor* actor) {
        if (!actor) return {};
        auto* race = actor->GetRace();
        if (!race && actor->GetActorBase()) race = actor->GetActorBase()->race;
        const char* edid = race ? race->GetFormEditorID() : nullptr;
        return (edid && *edid) ? std::string(edid) : std::string{};
    }

    bool ReconcileOriginalAnatomyProvenanceLocked(RE::Actor* actor, metahead_fw::ActorCustomizationState& st) {
        if (!actor || !actor->GetActorBase() || !st.hasCapturedOrigHeadMetrics) return false;
        auto* npc = actor->GetActorBase();
        const bool isMale = (npc->GetSex() == RE::SEX::kMale);
        const std::string raceId = ActorRaceEditorId(actor);
        const float weight01 = std::clamp(npc->weight * 0.01f, 0.0f, 1.0f);
        if (metahead_fw::OriginalAnatomyMatchesActor(st.origHeadMetrics, isMale, raceId, weight01)) return false;
        if (g_log) {
            g_log->info("[HeadMeasurements] invalidated stale anatomy actor={:08X} prevSex={} curSex={} prevRace='{}' curRace='{}' prevWeight={:.2f} curWeight={:.2f}",
                actor->GetFormID(), static_cast<int>(st.origHeadMetrics.capturedSex), isMale ? 0 : 1,
                st.origHeadMetrics.capturedRaceId, raceId, st.origHeadMetrics.capturedWeight, weight01);
        }
        const bool sexOrRaceChanged =
            (st.origHeadMetrics.capturedSex >= 0 && st.origHeadMetrics.capturedSex != (isMale ? 0 : 1)) ||
            (!st.origHeadMetrics.capturedRaceId.empty() && !raceId.empty() && st.origHeadMetrics.capturedRaceId != raceId);
        st.hasCapturedOrigHeadMetrics = false;
        st.origHeadMetrics = {};
        if (sexOrRaceChanged) {
            st.hasCapturedOrigHeadParts = false;
            st.origHeadPartRefs.clear();
            st.origWasChargenPreset = false;
        }
        if (auto git = graftedBackups.find(actor->GetFormID()); git != graftedBackups.end()) {
            git->second.nextAnatomyAttempt = 0;
        }
        return true;
    }

    void EnsurePackGenderCoherenceLocked(RE::Actor* actor, metahead_fw::ActorCustomizationState& st) {
        if (!actor || !actor->GetActorBase()) return;
        const std::string wantGender = (actor->GetActorBase()->GetSex() == RE::SEX::kMale) ? "male" : "female";
        const std::string prevPackId = st.packId;
        metahead_fw::ReconcileActorStateAgainstRegistry(g_registry, wantGender, st, actor->IsPlayerRef());
        if (st.packId != prevPackId) {
            if (auto git = graftedBackups.find(actor->GetFormID()); git != graftedBackups.end()) {
                git->second.nextAnatomyAttempt = 0;
            }
        }
        ReconcileOriginalAnatomyProvenanceLocked(actor, st);
    }

    metahead_fw::ActorCustomizationState& EnsureActorStateLocked(RE::FormID fid, bool defaultEnabled = true) {
        auto it = actorStates.find(fid);
        if (it == actorStates.end()) {
            metahead_fw::ActorCustomizationState st{};
            std::string wantGender = "female";
            if (auto* act = RE::TESForm::LookupByID<RE::Actor>(fid); act && act->GetActorBase()) {
                if (act->GetActorBase()->GetSex() == RE::SEX::kMale) wantGender = "male";
            }
            if (const auto* defEntry = g_registry.FindDefaultEntryForGender(wantGender)) {
                st.ApplyPackDefaults(*defEntry, true);
            }
            st.metaHeadEnabled = defaultEnabled && !g_registry.entries.empty();
            it = actorStates.emplace(fid, std::move(st)).first;
        }
        return it->second;
    }

    std::size_t nextGalleryThumbnail = 0;

    void AdvanceStudioGalleryLocked() {
        if (nextGalleryThumbnail >= g_registry.entries.size() || pendingStudioHead ||
            g_drawnStudioSession.load(std::memory_order_acquire) != studioSession) return;
        const auto* pack = g_registry.FindLoadedExact(g_registry.entries[nextGalleryThumbnail].packId);
        if (!pack || pack->previewThumbSrv) {
            ++nextGalleryThumbnail;
            return;
        }
        auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
        ComPtr<ID3D11Device> dev;
        ComPtr<ID3D11DeviceContext> ctx;
        if (!AcquireCanonicalD3D11DeviceAndContext(renderer, dev, ctx) || !dev) return;
        g_registry.AdvanceGalleryThumbnail(nextGalleryThumbnail, dev.Get(), ReadVirtualAssetBytes, GetUserPortraitsDirectory());
    }

    void EnsureExternalGroomsScannedLocked() {
        if (externalGroomsScanned) return;
        auto* dh = RE::TESDataHandler::GetSingleton();
        if (!dh) return;
        externalGroomsScanned = true;
        cachedExternalHairs.clear();
        cachedExternalEyebrows.clear();
        cachedExternalBeards.clear();

        for (RE::BGSHeadPart* part : dh->GetFormArray<RE::BGSHeadPart>()) {
            if (!part || part->IsDeleted() || part->IsIgnored()) continue;
            if (!part->flags.any(RE::BGSHeadPart::Flag::kPlayable) || part->IsExtraPart()) continue;

            const auto tp = part->type.get();
            if (tp != RE::BGSHeadPart::HeadPartType::kHair &&
                tp != RE::BGSHeadPart::HeadPartType::kEyebrows &&
                tp != RE::BGSHeadPart::HeadPartType::kFacialHair)
            {
                continue;
            }

            const std::string edid = part->formEditorID.c_str() ? part->formEditorID.c_str() : "";
            RE::TESFile* srcFile = part->GetFile(0);
            const std::string pluginNm = (srcFile && !srcFile->GetFilename().empty())
                ? std::string(srcFile->GetFilename())
                : std::string("Skyrim.esm");
            const std::uint32_t localFid = (srcFile && srcFile->IsLight())
                ? (part->GetFormID() & 0x00000FFFu)
                : (part->GetFormID() & 0x00FFFFFFu);

            if (g_registry.IsRegisteredCarrierHeadPartForm(pluginNm, localFid, edid)) {
                continue;
            }

            metahead_fw::ExternalGroomOption opt{};
            opt.pluginName = pluginNm;
            opt.localFormID = localFid;
            opt.editorID = edid;
            const char* fn = part->GetFullName();
            const char* fallbackLbl =
                (tp == RE::BGSHeadPart::HeadPartType::kHair) ? "Hair" :
                ((tp == RE::BGSHeadPart::HeadPartType::kEyebrows) ? "Eyebrow" : "Beard");
            opt.displayName = (fn && fn[0] != '\0') ? std::string(fn) : (!edid.empty() ? edid : std::string(fallbackLbl));
            opt.isMale = part->flags.any(RE::BGSHeadPart::Flag::kMale);
            opt.isFemale = part->flags.any(RE::BGSHeadPart::Flag::kFemale);
            if (!opt.isMale && !opt.isFemale) {
                opt.isMale = true;
                opt.isFemale = true;
            }

            if (tp == RE::BGSHeadPart::HeadPartType::kHair) {
                cachedExternalHairs.push_back(std::move(opt));
            } else if (tp == RE::BGSHeadPart::HeadPartType::kEyebrows) {
                cachedExternalEyebrows.push_back(std::move(opt));
            } else {
                cachedExternalBeards.push_back(std::move(opt));
            }
        }

        auto isBaseEsm = [](const std::string& p) noexcept {
            return ContainsCI(p, "Skyrim.esm") || ContainsCI(p, "Dawnguard.esm") ||
                   ContainsCI(p, "HearthFires.esm") || ContainsCI(p, "Dragonborn.esm");
        };
        auto sortList = [&](std::vector<metahead_fw::ExternalGroomOption>& vec) {
            std::sort(vec.begin(), vec.end(),
                [&](const metahead_fw::ExternalGroomOption& a, const metahead_fw::ExternalGroomOption& b) {
                    const bool aBase = isBaseEsm(a.pluginName);
                    const bool bBase = isBaseEsm(b.pluginName);
                    if (aBase != bBase) return !aBase; // Custom mod packs first, then base ESMs!
                    if (a.pluginName != b.pluginName) return a.pluginName < b.pluginName;
                    if (a.displayName != b.displayName) return a.displayName < b.displayName;
                    return a.localFormID < b.localFormID;
                });
        };
        sortList(cachedExternalHairs);
        sortList(cachedExternalEyebrows);
        sortList(cachedExternalBeards);
        ++catalogRevision;

        if (g_log) {
            g_log->info(
                "Scanned external playable grooms across load order: {} hairs, {} eyebrows, {} beards",
                cachedExternalHairs.size(), cachedExternalEyebrows.size(), cachedExternalBeards.size());
        }
    }

    static RE::BGSHeadPart* LookupHeadPartByPluginOrEditorId(
        RE::TESDataHandler* dh,
        std::uint32_t localFid,
        const std::string& pluginName,
        std::string_view editorIdFallback)
    {
        if (!dh) return nullptr;
        if (!pluginName.empty() && localFid != 0u) {
            auto* hp=dh->LookupForm<RE::BGSHeadPart>(localFid, pluginName);
            return hp && !hp->IsIgnored() && !hp->IsDeleted() ? hp : nullptr;
        }
        if (!editorIdFallback.empty()) {
            if (auto* hp = RE::TESForm::LookupByEditorID<RE::BGSHeadPart>(editorIdFallback)) {
                return hp;
            }
            for (RE::BGSHeadPart* part : dh->GetFormArray<RE::BGSHeadPart>()) {
                if (!part) continue;
                const std::string_view edid = part->formEditorID.c_str() ? part->formEditorID.c_str() : "";
                const std::string_view mdl  = part->model.c_str() ? part->model.c_str() : "";
                if (metahead_fw::MultiPackRegistry::EqualsCI(edid, editorIdFallback) ||
                    ContainsCI(mdl, editorIdFallback))
                {
                    return part;
                }
            }
        }
        return nullptr;
    }

    metahead_fw::ResourcePartPool resourceCarriers;
    std::string resourcePartFailure;
    void ReportResourceSlotFailure() {
        g_vfsWarningZh="框架的共享头件不可用或余量不足，请核对 MO2 中的 MetaHeadStudioParts.esp。已用 + 所需 / 总量："+resourcePartFailure;
        g_vfsWarningEn="Framework head records unavailable. Check MetaHeadStudioParts.esp in MO2. Used + required / capacity: "+resourcePartFailure;
    }

    bool PrepareSelectedResourceParts(RE::TESDataHandler* dh, const metahead_fw::PackRegistryEntry& head,
                                      const metahead_fw::ModularGroomEntry* hair, const metahead_fw::ModularGroomEntry* brow,
                                      const metahead_fw::ModularGroomEntry* lash, const metahead_fw::ModularGroomEntry* beard,
                                      bool physics) {
        std::vector<metahead_fw::ResourcePartRequest> requests;
        auto request=[&](const metahead_fw::PackRegistryEntry* owner,std::uint32_t key) {
            if (owner && !owner->resourceParts.empty() && !resourceCarriers.Slot(owner->packId,key))
                requests.push_back({owner->packId,owner->gender,owner->resourceParts,key});
        };
        request(&head,head.faceLocalFormID);
        request(&head,head.eyesLocalFormID);
        for (const auto* part:{hair,brow,lash,beard}) {
            if (part) request(g_registry.FindEntry(part->ownerPackId),part==hair ? part->FormForPhysics(physics) : part->localFormID);
        }
        std::uint32_t needed=0;
        const bool ready=resourceCarriers.Materialize(requests,needed,[&](const auto& records) {
            struct Binding {
                RE::BGSHeadPart* part{};
                RE::BSFixedString name, model, morph;
                RE::BSTArray<RE::BGSHeadPart*> children;
            };
            std::map<std::uint32_t,Binding> bindings;
            for (const auto& row:records) {
                const auto slot=row.slot;
                auto* part=dh->LookupForm<RE::BGSHeadPart>(slot,metahead_fw::kResourceCarrier);
                if (!part || part->IsDeleted() || part->IsIgnored() || !part->GetFile(0) ||
                    part->GetFile()!=part->GetFile(0) || !part->formEditorID.c_str() ||
                    std::string_view(part->formEditorID.c_str())!=fmt::format("MHS_Reserved_{:03X}",slot) ||
                    !part->extraParts.empty() || !part->model.empty()) return false;
                auto& b=bindings[slot];
                b.part=part;
                b.name=row.node;
                b.model=row.mesh;
                if (!row.morph.empty()) b.morph=row.morph;
            }
            for (const auto& row:records) {
                auto& children=bindings.at(row.slot).children;
                children.reserve(static_cast<std::uint32_t>(row.children.size()));
                for (auto child:row.children) {
                    // A shared scalp or collision part can already belong to an earlier selection.
                    const auto fresh=bindings.find(child);
                    auto* part=fresh!=bindings.end() ? fresh->second.part :
                        dh->LookupForm<RE::BGSHeadPart>(child,metahead_fw::kResourceCarrier);
                    if (!part || part->IsDeleted() || part->IsIgnored()) return false;
                    children.push_back(part);
                }
            }
            // Only these never-reused, non-playable records belong to the framework. The
            // engine formID and validRaces from the shipped carrier are left intact.
            for (const auto& row:records) {
                auto& b=bindings.at(row.slot);
                b.part->formEditorID=b.name;
                b.part->fullName=b.name;
                b.part->model=b.model;
                b.part->morphs[RE::BGSHeadPart::MorphIndices::kDefaultMorph].model=b.morph;
                b.part->type=static_cast<RE::BGSHeadPart::HeadPartType>(row.kind);
                b.part->flags=static_cast<RE::BGSHeadPart::Flag>(row.flags);
                b.part->extraParts=std::move(b.children);
            }
            return true;
        });
        if (!ready) {
            resourcePartFailure=fmt::format("{}: {} + {} / {}",head.packId,resourceCarriers.Used(),needed,metahead_fw::kResourceCapacity);
            if (g_log) g_log->warn("[ResourceParts] Unable to bind selection {}",resourcePartFailure);
        }
        return ready;
    }

    RE::BGSHeadPart* LookupPackPart(RE::TESDataHandler* dh, const std::string& owner, std::uint32_t key,
                                   const std::string& plugin, std::string_view fallback) {
        const auto* entry=g_registry.FindEntry(owner);
        if (!entry || !dh) return nullptr;
        if (entry->resourceParts.empty()) return LookupHeadPartByPluginOrEditorId(dh,key,plugin,fallback);
        const auto slot=resourceCarriers.Slot(owner,key);
        return slot ? dh->LookupForm<RE::BGSHeadPart>(slot,metahead_fw::kResourceCarrier) : nullptr;
    }

    void ExpandModularGroomParts(
        RE::TESDataHandler* dh,
        const metahead_fw::ModularGroomEntry* modGroom,
        RE::BGSHeadPart* rootPart,
        std::vector<RE::BGSHeadPart*>& out)
    {
        if (!rootPart) return;
        if (modGroom && !modGroom->groomKey.empty()) {
            const std::string cacheKey = modGroom->groomKey + "|" + std::to_string(rootPart->GetFormID());
            if (auto it = modularExpandedPartsCache.find(cacheKey); it != modularExpandedPartsCache.end()) {
                for (RE::BGSHeadPart* cp : it->second) {
                    if (cp && std::find(out.begin(), out.end(), cp) == out.end()) out.push_back(cp);
                }
                return;
            }
            std::vector<RE::BGSHeadPart*> built;
            built.reserve(8u);
            CollectExpandedHeadPartsRecursive(rootPart, built);
            if (dh && modGroom->plugin != metahead_fw::kResourceCarrier) {
                for (RE::BGSHeadPart* part : dh->GetFormArray<RE::BGSHeadPart>()) {
                    if (!part || part->IsDeleted() || part->IsIgnored()) continue;
                    const auto* f0 = part->GetFile(0);
                    const std::string_view plug = f0 ? f0->GetFilename() : std::string_view{};
                    if (!modGroom->plugin.empty() && !metahead_fw::MultiPackRegistry::EqualsCI(plug, modGroom->plugin)) {
                        continue;
                    }
                    const std::string_view edid = part->formEditorID.c_str() ? part->formEditorID.c_str() : "";
                    const std::string_view mdl  = part->model.c_str() ? part->model.c_str() : "";
                    auto matchesTargetNode = [&](std::string_view target) noexcept -> bool {
                        if (target.empty()) return false;
                        if (metahead_fw::MultiPackRegistry::EqualsCI(edid, target)) return true;
                        const auto slash = mdl.find_last_of("\\/");
                        std::string_view stem = (slash == std::string_view::npos) ? mdl : mdl.substr(slash + 1u);
                        if (stem.size() > 4u && ContainsCI(stem.substr(stem.size() - 4u), ".nif")) {
                            stem = stem.substr(0, stem.size() - 4u);
                        }
                        return metahead_fw::MultiPackRegistry::EqualsCI(stem, target);
                    };
                    bool want = (!modGroom->scalpNode.empty() && matchesTargetNode(modGroom->scalpNode));
                    if (!want) {
                        for (const std::string& gn : modGroom->NodesForPhysics(g_fsmpPresent.load(std::memory_order_relaxed))) {
                            if (matchesTargetNode(gn)) {
                                want = true;
                                break;
                            }
                        }
                    }
                    if (want) {
                        CollectExpandedHeadPartsRecursive(part, built);
                    }
                }
            }
            for (RE::BGSHeadPart* cp : built) {
                if (cp && std::find(out.begin(), out.end(), cp) == out.end()) out.push_back(cp);
            }
            modularExpandedPartsCache.emplace(std::move(cacheKey), std::move(built));
            return;
        }
        CollectExpandedHeadPartsRecursive(rootPart, out);
    }

    bool AreExpandedPartsReadableInVfs(
        RE::TESDataHandler* dh,
        RE::BGSHeadPart* rootPart,
        const metahead_fw::ModularGroomEntry* modGroom,
        std::string* outMissingRelPath)
    {
        if (!rootPart) return false;
        std::vector<RE::BGSHeadPart*> expanded;
        expanded.reserve(16u);
        ExpandModularGroomParts(dh, modGroom, rootPart, expanded);
        bool drawable=false;
        for (const RE::BGSHeadPart* p : expanded) {
            if (!p) continue;
            const char* rawMdl = p->model.c_str();
            if (!rawMdl || rawMdl[0] == '\0') continue;
            if (!IsHeadPartModelReadableInVfs(p, outMissingRelPath)) {
                return false;
            }
            drawable=true;
        }
        if (!drawable && outMissingRelPath) *outMissingRelPath="<no drawable model in selected part or children>";
        return drawable;
    }

    void CaptureOriginalPartIdentity(RE::TESNPC* npc,metahead_fw::ActorCustomizationState& state) {
        if (!npc || state.hasCapturedOrigHeadParts) return;
        std::vector<RE::TESNPC*> visited;
        for (auto* base=npc;base && std::find(visited.begin(),visited.end(),base)==visited.end();base=base->faceNPC) {
            visited.push_back(base);
            auto** parts=base->headParts;
            std::size_t count=base->numHeadParts>0 ? static_cast<std::size_t>(base->numHeadParts) : 0;
            if (base->HasOverlays() && base->GetBaseOverlays() && base->GetNumBaseOverlays()) {
                parts=base->GetBaseOverlays();
                count=base->GetNumBaseOverlays();
            }
            if (!parts || !count) continue;
            std::vector<metahead_fw::OrigHeadPartRef> refs;
            for (std::size_t i=0;i<count;++i) {
                auto* part=parts[i];
                if (!part || part->IsExtraPart()) continue;
                const auto* file=part->GetFile(0);
                if (!file) continue;
                const char* editor=part->formEditorID.c_str();
                if (g_registry.IsRegisteredCarrierHeadPartForm(file->GetFilename(),part->GetLocalFormID(),editor ? editor : "")) return;
                refs.push_back({std::string(file->GetFilename()),part->GetLocalFormID(),editor ? editor : ""});
            }
            if (refs.empty()) continue;
            state.origWasChargenPreset=npc->IsPreset();
            state.origHeadPartRefs=std::move(refs);
            state.hasCapturedOrigHeadParts=true;
            ++uiStateRevision;
            return;
        }
    }

    // A dynamic draw stream on a live actor may already contain phonemes or a
    // smile. Only an NPC's own exported, never animated FaceGeom may supply
    // dynamic positions when its neutral FaceGen base is unavailable.
    static bool MeasureExportedNpcFace(RE::TESNPC* npc,RE::BSGeometry* live,const agy_m3::CanonicalGeometryPack& pack,
                                       bool requireNeckSkin,metahead_fw::HeadAnatomyMetrics& metrics,const char*& source) {
        if (!npc || npc->IsPlayer() || live->name.empty()) return false;
        std::vector<RE::TESNPC*> visited;
        for (auto* base=npc;base && std::find(visited.begin(),visited.end(),base)==visited.end();base=base->faceNPC) {
            visited.push_back(base);
            auto* file=base->GetFile(0);
            if (!file || base->IsDynamicForm()) continue;
            const auto path=fmt::format("Actors\\Character\\FaceGenData\\FaceGeom\\{}\\{:08X}.nif",
                file->GetFilename(),base->GetLocalFormID());
            RE::NiPointer<RE::NiNode> root;
            RE::BSModelDB::DBTraits::ArgsType args{};
            args.postProcess=true;
            if (RE::BSModelDB::Demand(path.c_str(),root,args)!=RE::BSResource::ErrorCode::kNone || !root) continue;
            auto* node=root->GetObjectByName(live->name);
            auto* mesh=node ? node->AsGeometry() : nullptr;
            if (!mesh || mesh==live || !mesh->AsTriShape()) continue;
            const auto& expected=live->AsTriShape()->GetTrishapeRuntimeData();
            const auto& found=mesh->AsTriShape()->GetTrishapeRuntimeData();
            if (found.vertexCount!=expected.vertexCount || found.triangleCount!=expected.triangleCount) continue;
            // Use the exported mesh's own bind transform and partition indices.
            // Equal vertex counts alone do not imply equal vertex numbering.
            if (MeasureOriginalFace(npc,mesh,pack,requireNeckSkin,metrics,source,true)) return true;
        }
        return false;
    }

    static bool MeasureOriginalFace(RE::TESNPC* npc,RE::BSGeometry* face,const agy_m3::CanonicalGeometryPack& pack,
                                    bool requireNeckSkin,metahead_fw::HeadAnatomyMetrics& metrics,const char*& source,bool exported=false) {
        auto* tri=face->AsTriShape();
        auto skin=face->GetGeometryRuntimeData().skinInstance;
        if (!tri || !skin) return false;
        const unsigned nv=tri->GetTrishapeRuntimeData().vertexCount;
        if (nv<120 || nv>65535) return false;
        std::vector<agy_m3::Vec3> points;
        std::vector<std::uint16_t> indices;
        agy_m3::Mat4 frame{};
        {
            RendererLockGuard renderer(RE::BSGraphics::Renderer::GetSingleton());
            SkinTryLockGuard lock(skin.get());
            if (!lock.acquired || !skin->skinData || !skin->bones) return false;
            const auto nb=skin->skinData->GetBoneCount();
            if (!nb || nb>256) return false;
            const auto count=exported ? nb : std::min<unsigned>(nb,skin->numMatrices);
            unsigned head=count;
            bool neck=false;
            for (unsigned i=0;i<count;++i) if (const auto* bone=skin->bones[i]) {
                if (bone->name=="NPC Head [Head]") head=i;
                if (bone->name=="NPC Neck [Neck]" || bone->name=="NPC Spine2 [Spn2]") neck=true;
            }
            if (head==count || (requireNeckSkin && !neck)) return false;
            frame=pack.restBones[2]*ToCoreMat4(skin->skinData->GetBoneDataSkinToBone(head));

            auto readMorph=[&] {
                auto* base=FindBaseMorphExtraData(face);
                if (!base || !base->vertexData || base->vertexCount!=nv) return;
                points.resize(nv);
                for (unsigned i=0;i<nv;++i) {
                    const auto& p=base->vertexData[i];
                    points[i]={p.x,p.y,p.z};
                }
                source="base_morph";
            };
            if (auto* dyn=face->AsDynamicTriShape()) {
                auto& rt=dyn->GetDynamicTrishapeRuntimeData();
                RE::BSSpinLockGuard dl(rt.lock);
                readMorph();
                if (exported && points.empty() && rt.dynamicData && rt.dataSize>=nv*16u) {
                    const auto* stream=static_cast<const float*>(rt.dynamicData);
                    points.resize(nv);
                    for (unsigned i=0;i<nv;++i) points[i]={stream[4*i],stream[4*i+1],stream[4*i+2]};
                    source="dynamic_rest";
                }
            } else readMorph();

            auto part=skin->skinPartition;
            if (part && part->vertexCount==nv && part->numPartitions<=64 && part->partitions.data()) {
                bool complete=true;
                for (unsigned pi=0;pi<part->numPartitions;++pi) {
                    const auto& sub=part->partitions[pi];
                    const auto* buf=sub.buffData;
                    if (points.empty() && !face->AsDynamicTriShape() && buf && buf->rawVertexData && buf->vertexBuffer) {
                        std::uint64_t desc{};
                        std::memcpy(&desc,&buf->vertexDesc,sizeof(desc));
                        const auto stride=(desc&15u)*4u;
                        D3D11_BUFFER_DESC bytes{};
                        reinterpret_cast<ID3D11Buffer*>(buf->vertexBuffer)->GetDesc(&bytes);
                        if (metahead::hasSseHairPositions(desc) && bytes.ByteWidth>=nv*stride) {
                            points.resize(nv);
                            for (unsigned i=0;i<nv;++i) std::memcpy(&points[i],buf->rawVertexData+i*stride,12);
                            source="static_bind";
                        }
                    }
                    if (!complete || !sub.triangles) continue;
                    const auto* global=buf ? buf->rawIndexData : nullptr;
                    const auto* src=global ? global : sub.triList;
                    if (!src || sub.strips) { complete=false; continue; }
                    if (global && buf->indexBuffer) {
                        D3D11_BUFFER_DESC bytes{};
                        reinterpret_cast<ID3D11Buffer*>(buf->indexBuffer)->GetDesc(&bytes);
                        if (bytes.ByteWidth<6u*sub.triangles) { complete=false; continue; }
                    }
                    complete=agy_m3::AppendSkinPartitionIndices(indices,src,3u*sub.triangles,nv,
                        global ? nullptr : sub.vertexMap,sub.vertices);
                }
                if (!complete) indices.clear();
            }
        }
        if (points.empty()) return !exported && MeasureExportedNpcFace(npc,face,pack,requireNeckSkin,metrics,source);
        for (auto& p:points) {
            p=frame.TransformPoint(p);
            if (!(std::abs(p.x)<100000 && std::abs(p.y)<100000 && std::abs(p.z)<100000)) return false;
        }
        agy_m3::CachedCollarTopology collar{};
        metahead_fw::ExtractOriginalHeadCollar(points,indices,collar);
        return metahead_fw::ComputeBindSpaceHeadMetrics(points.data(),points.size(),collar.valid ? &collar : nullptr,metrics,nullptr,nullptr,indices);
    }

    void CaptureOriginalAnatomy(RE::Actor* actor,const std::string& packId,metahead_fw::ActorCustomizationState& state,
                                const std::vector<ActorFaceGraph::Handle>* restoredParts=nullptr) {
        const auto* pack=g_registry.FindLoadedExact(packId);
        auto* face=actor->GetFaceNodeSkinned();
        if (!pack || !pack->geomLoaded || !face) return;
        const auto fid=actor->GetFormID();
        auto it=graftedBackups.find(fid);
        auto* lease=it!=graftedBackups.end() && it->second.face.get()==face ? &it->second : nullptr;
        const auto now=GetTickCount64();
        if (lease && state.metaHeadEnabled && now<lease->nextAnatomyAttempt) return;

        auto* npc=actor->GetActorBase();
        const auto records=ActorFacePartRecords(npc);
        auto candidates=restoredParts ? *restoredParts : ActorFaceGraph{face}.nodes();
        if (lease) {
            // The receipt retains this exact actor's detached original face. A
            // hair-only selection can also leave the original face attached.
            std::erase_if(candidates,[&](const auto& h){return lease->changes.contains(lease->changes.installed,h);});
            candidates.insert(candidates.end(),lease->changes.original.begin(),lease->changes.original.end());
            lease->nextAnatomyAttempt=now+5000;
        }
        // Identity by head-part record takes precedence. Heads with renamed
        // shapes or custom shaders must prove that they contain a real jaw
        // and collar; a high-density wig, beard or skin overlay cannot supply them.
        std::vector<std::pair<int,RE::BSGeometry*>> ranked;
        for (const auto& node:candidates) {
            auto* mesh=node ? node->AsGeometry() : nullptr;
            if (!mesh || !mesh->AsTriShape() || (mesh->parent && mesh->parent!=face) ||
                !mesh->GetGeometryRuntimeData().skinInstance) continue;
            if (restoredParts && mesh->parent!=face) continue;
            if (!mesh->name.empty() && metahead::skinOverlayRegion(mesh->name.c_str())!=metahead::SkinOverlayRegion::none) continue;
            if (!mesh->name.empty() && g_registry.IsRegisteredCoreGeometryName(mesh->name.c_str())) continue;
            const bool matchesFace=std::any_of(records.begin(),records.end(),[&](auto* record) {
                return record->type.get()==RE::BGSHeadPart::HeadPartType::kFace && MatchesPartRecord(mesh,record);
            });
            if (!matchesFace && std::any_of(records.begin(),records.end(),[&](auto* record){return MatchesPartRecord(mesh,record);})) continue;
            auto* shader=mesh->lightingShaderProp_cast();
            using Feature=RE::BSShaderMaterial::Feature;
            const auto feature=shader && shader->material ? shader->material->GetFeature() : Feature::kDefault;
            if (!matchesFace && (feature==Feature::kEye || feature==Feature::kHairTint)) continue;
            const bool faceMaterial=feature==Feature::kFaceGen || feature==Feature::kFaceGenRGBTint;
            ranked.emplace_back((matchesFace?2:0)+(faceMaterial?1:0),mesh);
        }
        std::stable_sort(ranked.begin(),ranked.end(),[](const auto& a,const auto& b){return a.first>b.first;});
        metahead_fw::HeadAnatomyMetrics measured{};
        const char* source=nullptr;
        for (const auto& [rank,mesh]:ranked) {
            metahead_fw::HeadAnatomyMetrics found{};
            const char* origin=nullptr;
            if (!MeasureOriginalFace(npc,mesh,pack->geomPack,rank<2,found,origin)) continue;
            if (rank<2 && (!found.measuredCollar || found.neckLength<=0.f)) continue;
            if (!measured.valid || found.neckLength>0.f) {measured=found;source=origin;}
            if (found.neckLength>0.f) break;
        }
        if (!measured.valid) return;
        if (npc) {
            measured.capturedSex = (npc->GetSex() == RE::SEX::kMale) ? 0 : 1;
            measured.capturedWeight = std::clamp(npc->weight * 0.01f, 0.0f, 1.0f);
        }
        measured.capturedRaceId = ActorRaceEditorId(actor);
        // If a legacy save already has an exact collar, keep it until the new
        // neutral measurement is at least as reliable.
        if (lease) lease->nextAnatomyAttempt=measured.neckLength>0.f ? std::numeric_limits<std::uint64_t>::max() : now+30000;
        const auto& previous=state.origHeadMetrics;
        if (!metahead_fw::CanAdoptOriginalAnatomy(state.hasCapturedOrigHeadMetrics ? &previous : nullptr,measured,
                                                  restoredParts!=nullptr)) return;
        if (state.hasCapturedOrigHeadMetrics && previous.measuredCollar==measured.measuredCollar &&
            previous.headWidth==measured.headWidth && previous.headHeight==measured.headHeight &&
            previous.collarRadius==measured.collarRadius && previous.collarZ==measured.collarZ &&
            previous.neckLength==measured.neckLength && previous.midNeckWidth==measured.midNeckWidth &&
            previous.widthFromTriangles==measured.widthFromTriangles &&
            previous.independentCollarContour==measured.independentCollarContour &&
            previous.capturedSex==measured.capturedSex &&
            previous.capturedRaceId==measured.capturedRaceId &&
            std::abs(previous.capturedWeight-measured.capturedWeight)<=0.005f) return;
        state.origHeadMetrics=measured;
        state.hasCapturedOrigHeadMetrics=true;
        if (g_log) g_log->info("[HeadMeasurements] actor={:08X} width={:.3f} height={:.3f} collarRadius={:.3f} exactCollar={} neckLength={:.3f} source={} collarZ={:.3f} midNeckWidth={:.3f} sex={} race='{}' weight={:.2f}",
            fid,measured.headWidth,measured.headHeight,measured.collarRadius,measured.measuredCollar,measured.neckLength,source,measured.collarZ,measured.midNeckWidth,
            measured.capturedSex == 0 ? "male" : measured.capturedSex == 1 ? "female" : "unknown",
            measured.capturedRaceId, measured.capturedWeight);
        ++uiStateRevision;
    }

    bool PreparePackGeometryLocked(const std::string& id) {
        const auto it=g_registry.loadedPacks.find(id);
        if (it==g_registry.loadedPacks.end()) return false;
        auto& pack=it->second;
        const auto now=GetTickCount64();
        if (now<pack.geometryRetryAfterMs) return false;
        if (deferActorGeometry && !pack.geomLoaded) {
            if (queuedNpcGeometry.empty()) {
                queuedNpcGeometry=id;
                pumpNpcGeometry.store(true,std::memory_order_release);
            }
            return false;
        }
        std::string error;
        try {
            if (g_registry.EnsureGeometryLoaded(id,ReadVirtualAssetBytes,error)) {
                pack.geometryRetryAfterMs=0;
                return true;
            }
        } catch (const std::exception& ex) { error=ex.what(); }
        pack.geometryRetryAfterMs=now+5000;
        g_vfsWarningZh=fmt::format("头模 {} 的几何数据无法读取或已改变。请检查头包后重试。",id);
        g_vfsWarningEn=fmt::format("Geometry for '{}' is unavailable or has changed. Check the head pack and try again.",id);
        if (g_log) g_log->warn("[HeadGeometry] pack={} reason={}",id,error);
        ++uiStateRevision;
        return false;
    }

    bool EnsureActorHeadPartsAndHairLocked(RE::Actor* actor, const metahead_fw::ActorCustomizationState& stIn,
        StudioFaceModelPreparation* collectSources=nullptr,const StudioFaceModelPreparation* readySources=nullptr) {
        if (!actor || g_registry.entries.empty() || !CanActorEquipMetaHead(actor)) return false;
        if (originalPreviewActor==actor->GetFormID()) return false;
        auto* dh = RE::TESDataHandler::GetSingleton();
        auto* npc = actor->GetActorBase();
        if (!dh || !npc) return false;

        metahead_fw::ActorCustomizationState st = stIn;
        EnsurePackGenderCoherenceLocked(actor, st);

        const auto* pEntry = g_registry.FindEntry(st.packId);
        auto requireGeometry=[&](const std::string& id) {
            if (!collectSources) return PreparePackGeometryLocked(id);
            const auto* pack=g_registry.FindLoadedExact(id);
            if (!pack) return false;
            auto& needs=collectSources->geometryPacks;
            if (!pack->geomLoaded && std::find(needs.begin(),needs.end(),id)==needs.end()) needs.push_back(id);
            return true;
        };
        if (!pEntry || !requireGeometry(pEntry->packId)) return false;

        const RE::FormID fid = actor->GetFormID();
        if (!collectSources) {
            auto& storedSt = EnsureActorStateLocked(fid, false);
            EnsurePackGenderCoherenceLocked(actor, storedSt);
            CaptureOriginalPartIdentity(npc,storedSt);
            if (!storedSt.metaHeadEnabled || !storedSt.hasCapturedOrigHeadMetrics || storedSt.origHeadMetrics.neckLength<=0.f)
                CaptureOriginalAnatomy(actor,st.packId,storedSt);
        }

        const bool isMale = (npc->GetSex() == RE::SEX::kMale);

        resourcePartFailure.clear();
        using metahead_fw::GroomCategory;
        auto selected=[&](std::uint32_t mode,GroomCategory category,const std::string& key) {
            return mode==0u ? g_registry.FindModularGroom(category,key) : nullptr;
        };
        const auto* modHair=selected(st.hairMode,GroomCategory::kHair,st.selectedModularHairKey);
        const auto* modBrow=selected(st.eyebrowMode,GroomCategory::kEyebrow,st.selectedModularEyebrowKey);
        const auto* modLash=selected(st.eyelashMode,GroomCategory::kEyelash,st.selectedModularEyelashKey);
        const auto* modBeard=selected(st.beardMode,GroomCategory::kBeard,st.selectedModularBeardKey);
        const bool physics=g_fsmpPresent.load(std::memory_order_relaxed);
        if (!PrepareSelectedResourceParts(dh,*pEntry,modHair,modBrow,modLash,modBeard,physics)) {
            ReportResourceSlotFailure();
            ++uiStateRevision;
            return false;
        }
        auto* hpFace = LookupPackPart(
            dh, pEntry->packId,pEntry->faceLocalFormID, pEntry->corePlugin, pEntry->faceGeometryNodeName);
        auto* hpEyes = LookupPackPart(
            dh, pEntry->packId,pEntry->eyesLocalFormID, pEntry->corePlugin, pEntry->eyesGeometryNodeName);

        if (!hpFace || !hpEyes) {
            g_vfsWarningZh=fmt::format("头模包 {} 缺少核心 HDPT 记录 {} / {}。",pEntry->packId,pEntry->faceGeometryNodeName,pEntry->eyesGeometryNodeName);
            g_vfsWarningEn=fmt::format("Missing core HDPT in {} ({} / {}).",pEntry->packId,pEntry->faceGeometryNodeName,pEntry->eyesGeometryNodeName);
            if (!resourcePartFailure.empty()) ReportResourceSlotFailure();
            ++uiStateRevision;
            if (g_log) {
                g_log->warn("Could not resolve core BGSHeadParts ('{}' / '{}') for pack '{}' in '{}'",
                            pEntry->faceGeometryNodeName, pEntry->eyesGeometryNodeName, pEntry->packId, pEntry->corePlugin);
            }
            return false;
        }

        // Pre-graft VFS asset readability guard on core Face + Oral + Eyes + EyeSubparts
        std::string missingRelPath;
        if (!AreExpandedPartsReadableInVfs(dh, hpFace, nullptr, &missingRelPath) ||
            !AreExpandedPartsReadableInVfs(dh, hpEyes, nullptr, &missingRelPath))
        {
            g_vfsWarningZh = fmt::format(
                "VFS 读取标准头模核心网格失败：{}。请检查头模包 '{}' 是否完整安装并已在 MO2 启用。",
                missingRelPath, pEntry->packId);
            g_vfsWarningEn = fmt::format(
                "VFS could not open core head mesh '{}' for pack '{}'. Verify the HeadPack is fully installed and enabled.",
                missingRelPath, pEntry->packId);
            ++uiStateRevision;
            if (g_log) {
                g_log->error("Pre-graft VFS guard aborted on actor {:08X} ('{}'): missing '{}'",
                    fid, GetActorDisplayString(actor), missingRelPath);
            }
            return false;
        }

        EnsureExternalGroomsScannedLocked();

        auto resolveExternalOption = [&](
            const std::string& plug,
            std::uint32_t locFid,
            const std::string& edid,
            const std::vector<metahead_fw::ExternalGroomOption>& pool) -> RE::BGSHeadPart*
        {
            RE::BGSHeadPart* ext = LookupHeadPartByPluginOrEditorId(dh, locFid, plug, edid);
            if (!ext && (!plug.empty() || !edid.empty() || locFid)) return nullptr;
            if (!ext && !pool.empty()) {
                for (const auto& opt : pool) {
                    if (isMale ? opt.isMale : opt.isFemale) {
                        ext = LookupHeadPartByPluginOrEditorId(dh, opt.localFormID, opt.pluginName, opt.editorID);
                        if (ext) break;
                    }
                }
            }
            return ext;
        };

        RE::BGSHeadPart* hpHair = nullptr;
        if (st.hairMode == 0u) {
            if (modHair) {
                const auto id=modHair->FormForPhysics(physics);
                hpHair=LookupPackPart(dh,modHair->ownerPackId,id,modHair->plugin,{});
                if (!hpHair) {
                    g_vfsWarningZh=fmt::format("发型 {} 指定的头件 {:06X} 未在 {} 中找到。请更新该头模包。",modHair->groomKey,id,modHair->plugin);
                    g_vfsWarningEn=fmt::format("Groom {} requires HDPT {:06X} in {}. Update the head pack.",modHair->groomKey,id,modHair->plugin);
                    if (!resourcePartFailure.empty()) ReportResourceSlotFailure();
                    ++uiStateRevision;
                    return false;
                }
            }
        } else if (st.hairMode == 1u) {
            hpHair = resolveExternalOption(
                st.externalHairPlugin, st.externalHairLocalFormID, st.externalHairEditorID, cachedExternalHairs);
        }

        RE::BGSHeadPart* hpEyebrow = nullptr;
        if (st.eyebrowMode == 0u) {
            if (modBrow) {
                const std::string_view fb = modBrow->geometryNodes.empty() ? std::string_view{} : std::string_view(modBrow->geometryNodes.front());
                hpEyebrow = LookupPackPart(dh,modBrow->ownerPackId,modBrow->localFormID,modBrow->plugin,fb);
            }
        } else if (st.eyebrowMode == 1u) {
            hpEyebrow = resolveExternalOption(
                st.externalEyebrowPlugin, st.externalEyebrowLocalFormID, st.externalEyebrowEditorID, cachedExternalEyebrows);
        }

        RE::BGSHeadPart* hpEyelash = nullptr;
        if (st.eyelashMode == 0u) {
            if (modLash) {
                const std::string_view fb = modLash->geometryNodes.empty() ? std::string_view{} : std::string_view(modLash->geometryNodes.front());
                hpEyelash = LookupPackPart(dh,modLash->ownerPackId,modLash->localFormID,modLash->plugin,fb);
            }
        }

        RE::BGSHeadPart* hpBeard = nullptr;
        if (st.beardMode == 0u) {
            if (modBeard) {
                const std::string_view fb = modBeard->geometryNodes.empty() ? std::string_view{} : std::string_view(modBeard->geometryNodes.front());
                hpBeard = LookupPackPart(dh,modBeard->ownerPackId,modBeard->localFormID,modBeard->plugin,fb);
            }
        } else if (st.beardMode == 1u) {
            hpBeard = resolveExternalOption(
                st.externalBeardPlugin, st.externalBeardLocalFormID, st.externalBeardEditorID, cachedExternalBeards);
        }

        auto selectedGroomReadable=[&](RE::BGSHeadPart* part, const metahead_fw::ModularGroomEntry* groom, const char* zh, const char* en) {
            if (!part && !groom) return true;
            if (groom && groom->ownerPackId!=pEntry->packId && !requireGeometry(groom->ownerPackId)) return false;
            std::string missing;
            if (part && AreExpandedPartsReadableInVfs(dh,part,groom,&missing)) return true;
            if (missing == "<no drawable model in selected part or children>") {
                g_vfsWarningZh=fmt::format("所选{}是一个空占位条目（不含任何可显示的 3D 模型），无法直接装配，已保留原有外观。",zh);
                g_vfsWarningEn=fmt::format("Selected {} is an empty placeholder entry with no drawable 3D mesh; previous appearance retained.",en);
            } else {
                if (missing.empty()) missing=groom ? groom->plugin : "<unresolved HDPT>";
                g_vfsWarningZh=fmt::format("所选{}缺少头件或网格 {}。请检查对应模组或头模包。",zh,missing);
                g_vfsWarningEn=fmt::format("Selected {} is missing a head part or mesh ({}). Check the mod or head pack.",en,missing);
            }
            if (!resourcePartFailure.empty()) ReportResourceSlotFailure();
            ++uiStateRevision;
            if (g_log) g_log->warn("Groom preflight rejected actor {:08X}, pack '{}': {} {}",fid,st.packId,en,missing);
            return false;
        };
        if (st.hairMode==1u && !hpHair) {
            g_vfsWarningZh="当前启用的插件中找不到这款发型。请检查提供它的插件是否启用。";
            g_vfsWarningEn="The selected external hairstyle could not be found. Check that its mod is enabled.";
            ++uiStateRevision;
            return false;
        }
        if (!selectedGroomReadable(hpHair,modHair,"发型","hair") ||
            !selectedGroomReadable(hpEyebrow,modBrow,"眉毛","brow") ||
            !selectedGroomReadable(hpEyelash,modLash,"睫毛","lash") ||
            !selectedGroomReadable(hpBeard,modBeard,"胡须","beard")) return false;

        std::vector<RE::BGSHeadPart*> desiredExpanded;
        desiredExpanded.reserve(48u);
        CollectExpandedHeadPartsRecursive(hpFace, desiredExpanded);
        CollectExpandedHeadPartsRecursive(hpEyes, desiredExpanded);
        if (hpEyelash) ExpandModularGroomParts(dh, modLash,  hpEyelash, desiredExpanded);
        if (hpEyebrow) ExpandModularGroomParts(dh, modBrow,  hpEyebrow, desiredExpanded);
        if (hpHair)    ExpandModularGroomParts(dh, modHair,  hpHair,    desiredExpanded);
        if (hpBeard)   ExpandModularGroomParts(dh, modBeard, hpBeard,   desiredExpanded);
        if (collectSources) {
            for (const auto* part:desiredExpanded) {
                if (!part->model.empty() && !studioDemandedModels.contains(part->model.c_str()))
                    collectSources->Add(part->model.c_str());
            }
            return true;
        }
        std::vector<RE::BGSHeadPart*> hairParts;
        if (hpHair) ExpandModularGroomParts(dh,modHair,hpHair,hairParts);
        return AssembleFaceSelectionLocked(actor,st,pEntry,desiredExpanded,hairParts,modHair,{modHair,modBrow,modLash,modBeard},readySources);
    }

    bool EnsureOriginalPartsLocked(RE::Actor* actor,const metahead_fw::ActorCustomizationState& st) {
        using State=metahead_fw::ActorCustomizationState;
        const auto rg=InspectActorRaceAndGender(actor);
        if (!actor || !rg.isHumanoid || rg.isChild || rg.isBeastRace || !st.originalPartMask) return false;
        auto* dh=RE::TESDataHandler::GetSingleton();
        if (!dh || !actor->GetActorBase()) return false;
        CaptureOriginalPartIdentity(actor->GetActorBase(),EnsureActorStateLocked(actor->GetFormID(),false));
        std::vector<RE::BGSHeadPart*> desired,hair;
        auto add=[&](State::OriginalPart slot,const std::string& plugin,std::uint32_t local,RE::BGSHeadPart::HeadPartType type) {
            if (!(st.originalPartMask&slot)) return true;
            auto* root=local && !plugin.empty() ? dh->LookupForm<RE::BGSHeadPart>(local,plugin) : nullptr;
            if (!root || root->type.get()!=type || !AreExpandedPartsReadableInVfs(dh,root,nullptr,nullptr)) {
                g_vfsWarningZh=fmt::format("部件 {} / {:06X} 或其网格不可用。",plugin,local);
                g_vfsWarningEn=fmt::format("Unavailable head part or mesh {} / {:06X}.",plugin,local);
                ++uiStateRevision;
                return false;
            }
            CollectExpandedHeadPartsRecursive(root,desired);
            if (slot==State::originalHair) CollectExpandedHeadPartsRecursive(root,hair);
            return true;
        };
        using Type=RE::BGSHeadPart::HeadPartType;
        if (!add(State::originalHair,st.externalHairPlugin,st.externalHairLocalFormID,Type::kHair) ||
            !add(State::originalBrow,st.externalEyebrowPlugin,st.externalEyebrowLocalFormID,Type::kEyebrows) ||
            !add(State::originalBeard,st.externalBeardPlugin,st.externalBeardLocalFormID,Type::kFacialHair)) return false;
        return AssembleFaceSelectionLocked(actor,st,nullptr,desired,hair,nullptr,{});
    }

    bool AssembleFaceSelectionLocked(RE::Actor* actor,const metahead_fw::ActorCustomizationState& st,
        const metahead_fw::PackRegistryEntry* pEntry,const std::vector<RE::BGSHeadPart*>& desiredExpanded,
        const std::vector<RE::BGSHeadPart*>& hairParts,const metahead_fw::ModularGroomEntry* modHair,
        std::initializer_list<const metahead_fw::ModularGroomEntry*> grooms,const StudioFaceModelPreparation* readySources=nullptr) {
        auto* npc=actor->GetActorBase();
        const auto fid=actor->GetFormID();
        auto* face=actor->GetFaceNodeSkinned();
        if (!face || desiredExpanded.empty()) {
            g_vfsWarningZh="当前角色的 FaceGen 头部节点或头件尚未就绪。请等角色完全载入后重试。";
            g_vfsWarningEn="The actor's FaceGen node or head parts are not ready. Retry after their 3D finishes loading.";
            ++uiStateRevision;
            return false;
        }
        auto recordSelection=[&](ReferenceHeadLease& lease) {
            lease.verifiedSelection=metahead_fw::CopyStudioHeadParts(st);
            lease.geometryLeases={};
            if (!pEntry) return;
            lease.geometryLeases[0]=g_registry.loadedPacks.at(pEntry->packId).geometryLease;
            std::size_t next=1;
            for (const auto* groom:grooms) {
                if (groom && groom->ownerPackId!=pEntry->packId && next<lease.geometryLeases.size())
                    lease.geometryLeases[next++]=g_registry.loadedPacks.at(groom->ownerPackId).geometryLease;
            }
        };
        ActorFaceGraph graph{face};
        std::uint64_t signature=14695981039346656037ull;
        signature ^= pEntry ? 0u : st.originalPartMask;
        for (auto* part:desiredExpanded) signature=(signature^part->GetFormID())*1099511628211ull;
        auto existing=graftedBackups.find(fid);
        if (existing!=graftedBackups.end() && existing->second.face.get()==face &&
            existing->second.signature==signature && existing->second.changes.present(graph)) {
            recordSelection(existing->second);
            return true;
        }
        auto& retry=reset3DGuards[fid];
        const auto now=GetTickCount64();
        if (retry.desiredSigHash==signature && now-retry.lastResetTickMs<1500) return false;
        retry.desiredSigHash=signature;
        retry.lastResetTickMs=now;
        auto* skeleton3D=actor->Get3D(false);
        auto* skeleton=skeleton3D ? skeleton3D->AsNode() : nullptr;
        auto* manager=RE::BSFaceGenManager::GetSingleton();
        const auto functions=ResolveFacePartFunctions();
        const char* unavailable=!npc || !npc->race || !skeleton || !manager ?
            "actor skeleton, race or FaceGen manager unavailable" : functions.unavailable;
        if (unavailable) {
            g_vfsWarningZh="本次未能确认角色的头部装配接口，已保留当前外观。可在设置中手动录制诊断。";
            g_vfsWarningEn=fmt::format("Head assembly is unavailable. The current appearance was kept. {}",unavailable);
            ++uiStateRevision;
            if (g_log) g_log->warn("[FaceAssembly] actor={:08X} skipped before changing actor nodes: {}",fid,unavailable);
            return false;
        }
        auto& lease=graftedBackups[fid];
        // Release active HairDrawPose / HairMotionWatch BEFORE detaching old parts or
        // invoking FixSkinInstances / face->Update, so old skinData is restored cleanly
        // and no stale hair-pose hook runs during re-skinning.
        lease.hairWatch={};
        bool clearedHairJointsBeforeEdit = false;
        if (auto existingSlot=slots.find(fid); existingSlot!=slots.end() && existingSlot->second && existingSlot->second->hairJoints) {
            SetHairJoints(*existingSlot->second,
                          existingSlot->second->lastFaceNode ? existingSlot->second->lastFaceNode.get() : face,
                          nullptr);
            clearedHairJointsBeforeEdit = true;
        }
        if (lease.face.get()!=face) {
            lease.restore();
            SetOwnedFace(fid,nullptr);
            lease.face.reset(face);
            lease.owner=fid;
        }
        std::string reason;
        const char* failedStage="preflight";
        RE::BGSHeadPart* failedPart=nullptr;
        bool dispatchedSkin=false;
        unsigned hairCasters=0, cutoutCasters=0, faceReceivers=0;
        RE::NiPointer<RE::NiSkinPartition> faceCpuPartition;
        const std::uint8_t* faceCpuData = nullptr;
        std::size_t faceCpuSize = 0;
        std::vector<PreparedFacePart> prepared;
        std::vector<ExternalHairShapeState> mountedExternalHair;
        prepared.reserve(desiredExpanded.size());
        const auto stageStart=CrowdClock::now();
        auto preflightEnd=stageStart;
        auto meshEnd=stageStart;
        auto shaderEnd=stageStart;
        const auto stage=[&] {
            for (auto* part:desiredExpanded) {
                failedPart=part;
                // A grouping HDPT can have an empty model and drawable HNAM children.
                if (part->model.empty()) continue;
                auto& entry=prepared.emplace_back();
                entry.part=part;
                if (readySources) entry.source=readySources->Find(part->model.c_str());
                entry.modularPhysicsHair=st.hairMode==0u && g_fsmpPresent.load(std::memory_order_relaxed) &&
                    metahead::isSelectedHairPart(hairParts,part);
                const bool externalHair=st.hairMode==1u && metahead::isSelectedHairPart(hairParts,part);
                if (const char* error=InspectFacePart(entry,externalHair,g_fsmpExtendedPalette)) {
                    reason=error;
                    return false;
                }
            }
            preflightEnd=CrowdClock::now();
            // Hold the original references in the scene receipt. Every new part is
            // constructed once from its own model; kMisc parts use no slot selector.
            const auto originalParts=pEntry ? ActorFacePartRecords(npc) : OriginalPartRecords(npc,st.originalPartMask);
            std::optional<bool> originalRainClass;
            for (const auto& node:graph.nodes()) {
                auto* geometry=node->AsGeometry();
                if (pEntry && geometry && geometry->GetUserData()==actor && std::any_of(originalParts.begin(),originalParts.end(),[&](auto* hp){
                    return hp && hp->type.get()==RE::BGSHeadPart::HeadPartType::kFace && MatchesPartRecord(geometry,hp);
                })) {
                    auto* prop=geometry->lightingShaderProp_cast();
                    if (prop && prop->material && (prop->material->GetFeature()==RE::BSShaderMaterial::Feature::kFaceGen ||
                            prop->material->GetFeature()==RE::BSShaderMaterial::Feature::kFaceGenRGBTint)) {
                        auto* mat=static_cast<RE::BSLightingShaderMaterialBase*>(prop->material);
                        lease.originalSkinFace.reset(geometry);
                        lease.originalSkinNormal=DeclaredSkinPath(mat->textureSet.get(),SkinMapSlot::kNormal,SkinTextureName(mat->normalTexture));
                        lease.originalSkinSpec=mat->specularBackLightingTexture ?
                            DeclaredSkinPath(mat->textureSet.get(),SkinMapSlot::kSpecular,SkinTextureName(mat->specularBackLightingTexture)) : "";
                    }
                    originalRainClass=ReadCharacterRain(actor,geometry);
                    lease.originalRainPass=originalRainClass;
                }
                if (geometry && (pEntry ? IsReplaceableFaceGeometry(geometry,originalParts,FindBaseMorphExtraData(geometry)!=nullptr) :
                    std::any_of(originalParts.begin(),originalParts.end(),[&](auto* hp){return MatchesPartRecord(geometry,hp); })))
                    graph.removeIfAttached(node);
            }
            failedStage="FaceGen";
            for (auto& entry:prepared) {
                failedPart=entry.part;
                if (face->GetObjectByName(entry.part->formEditorID)) {
                    reason="a retained scene object already uses this head-part name";
                    return false;
                }
                functions.build(manager,face,entry.part,npc,false);
                auto* obj=face->GetObjectByName(entry.part->formEditorID);
                entry.geometry=obj ? obj->AsGeometry() : nullptr;
                if (!entry.geometry || entry.geometry->parent!=face || entry.geometry==entry.sourceGeometry) {
                    reason="engine did not create the named, reference-local geometry";
                    return false;
                }
                auto skin=entry.geometry->GetGeometryRuntimeData().skinInstance;
                auto sourceSkin=entry.sourceGeometry->GetGeometryRuntimeData().skinInstance;
                if (!skin || !skin->skinData || !skin->bones || !skin->boneWorldTransforms ||
                    skin==sourceSkin || skin->bones==sourceSkin->bones ||
                    (entry.externalHair && skin->boneWorldTransforms==sourceSkin->boneWorldTransforms) ||
                    skin->skinData->GetBoneCount()!=sourceSkin->skinData->GetBoneCount()) {
                    reason="missing or shared live skin instance";
                    return false;
                }
                if (pEntry && pEntry->faceGeometryNodeName==entry.geometry->name.c_str()) {
                    CaptureCleanFaceVertexSnapshot(pEntry->packId, entry.sourceGeometry, entry.geometry);
                    if (auto clean = GetCleanFaceVertexSnapshot(pEntry->packId); clean && skin->skinPartition &&
                        ReadFaceStreamLayout(*skin->skinPartition).matches(*clean)) {
                        faceCpuPartition = skin->skinPartition;
                        faceCpuData = faceCpuPartition->partitions[0].buffData->rawVertexData;
                        faceCpuSize = faceCpuData ? clean->bytes.size() : 0;
                    }
                    auto* local=netimmerse_cast<RE::BSDismemberSkinInstance*>(skin.get());
                    auto* original=netimmerse_cast<RE::BSDismemberSkinInstance*>(sourceSkin.get());
                    if (local && original) {
                        auto& instance=local->GetRuntimeData();
                        const auto& model=original->GetRuntimeData();
                        const auto changed=metahead_fw::BindLegacyEarPartitionsToFace(instance.partitions,model.partitions,instance.numPartitions);
                        if (changed && g_log) g_log->info("[Headwear] actor={:08X} legacyEarGroupsBoundToFace={}",fid,changed);
                    }
                }
                auto* fmd=GetHeadPartSource(entry.geometry);
                if (!fmd || !fmd->m_model || !fmd->m_model->modelMeshData ||
                    !fmd->m_model->modelMeshData->faceNode) {
                    reason="missing FaceGen source model (FMD)";
                    return false;
                }
                const auto count=skin->skinData->GetBoneCount();
                if (count>std::size(fmd->bones) && !HasMatchingPhysicsModel(fmd,sourceSkin.get())) {
                    reason="FSMP source model does not match the selected hair palette";
                    return false;
                }
                if (count>std::size(fmd->bones) && skin->boneWorldTransforms==sourceSkin->boneWorldTransforms) {
                    reason="shared world transforms in extended skin palette";
                    return false;
                }
                for (std::uint32_t b=0; b<count; ++b) {
                    if (b>=std::size(fmd->bones)) {
                        // FSMP resolves these indices by original model bone name. FaceGen only fills
                        // the first eight names. Seed the private arrays until skin dispatch rebinds them.
                        skin->bones[b]=sourceSkin->bones[b];
                        skin->boneWorldTransforms[b]=&sourceSkin->bones[b]->world;
                    } else if (!skin->bones[b] && fmd->bones[b].empty()) {
                        reason="FaceGen could not resolve a bone name or source node";
                        return false;
                    }
                }
                if ((!entry.externalHair || entry.geometry->AsDynamicTriShape()) &&
                    !entry.part->morphs[RE::BGSHeadPart::MorphIndex::kDefaultMorph].model.empty() &&
                    !FindBaseMorphExtraData(entry.geometry)) {
                    reason="FaceGen could not initialize the declared expression TRI";
                    return false;
                }
            }
            failedPart=nullptr;
            failedStage="manifest";
            auto require=[&](const std::string& name) {
                if (HasCarrierGeometryOnFace(face,name)) return true;
                reason="missing declared geometry "+name;
                return false;
            };
            if (pEntry) for (const auto& name:pEntry->coreGeometryNodes) if (!require(name)) return false;
            for (auto* groom:grooms) {
                if (!groom) continue;
                for (const auto& name:groom->NodesForPhysics(g_fsmpPresent.load(std::memory_order_relaxed)))
                    if (!require(name)) return false;
                if (!groom->scalpNode.empty() && !require(groom->scalpNode)) return false;
            }
            failedStage="skin";
            meshEnd=CrowdClock::now();
            const bool batch=REL::Module::IsSE() && g_fsmpExtendedPalette;
            for (auto& entry:prepared) {
                failedPart=entry.part;
                manager->PrepareHeadPartForShaders(face,entry.part,npc);
            }
            if (pEntry && st.hairMode==1u && g_fsmpPresent.load(std::memory_order_relaxed)) {
                if (const auto* receiver=g_registry.FindLoadedExact(pEntry->packId)) {
                    // FSMP reads CPU vertices during skin dispatch. A change to a later
                    // draw buffer alone cannot move a collider already copied by Bullet.
                    auto contact=NeutralExternalContact(*receiver);
                    const auto previous=slots.find(fid);
                    if (lease.geometryLeases[0] && lease.geometryLeases[0]==receiver->geometryLease &&
                        previous!=slots.end() && previous->second && previous->second->lastFaceNode.get()==face) {
                        const auto& current=previous->second->prevAppliedBase[0];
                        if (!current.empty() && current.size()==receiver->geomPack.parts.front().restPos.size())
                            contact=metahead_fw::ExternalHairContact::build(current,receiver->cranialTriangles,receiver->lowerHairContactTriangles);
                    }
                    if (contact) PrepareExternalHairForPhysics(prepared,*receiver,*contact,mountedExternalHair);
                }
            }
            shaderEnd=CrowdClock::now();
            // FSMP's SE whole-head callback visits every live shape, merges all
            // required rigs and creates physics once for the complete outfit.
            // Its AE player callback enumerates base HDPTs and cannot see every
            // reference-local part, so dispatch those explicitly on AE.
            if (batch) {
                dispatchedSkin=true;
                face->FixSkinInstances(skeleton,true);
            }
            // AE's single-part event lets FSMP look up named collision partners
            // anywhere on this face. Keep not-yet-skinned siblings out of that
            // search. A retained handle owns each pending part until reattachment.
            const bool staged=!batch && g_fsmpPresent.load(std::memory_order_relaxed);
            std::vector<RE::NiPointer<RE::BSGeometry>> pendingSkins;
            if (staged) {
                // A single-part callback may immediately construct the XML system.
                // Make its accessory layers and collision partners available first.
                std::stable_partition(prepared.begin(),prepared.end(),[](const auto& entry) {
                    return !entry.externalHair || !entry.source->GetExtraData("HDT Skinned Mesh Physics Object");
                });
                pendingSkins.reserve(prepared.size());
                for (const auto& entry:prepared) {
                    pendingSkins.emplace_back(entry.geometry);
                    face->DetachChild(entry.geometry);
                }
            }
            for (auto& entry:prepared) {
                failedPart=entry.part;
                if (!batch) {
                    if (staged) face->AttachChild(entry.geometry,true);
                    dispatchedSkin=true;
                    functions.skin(face,skeleton,entry.geometry,true);
                }
                if (!BindReferenceRestBones(entry,face,skeleton)) {
                    reason="could not bind the part to this actor's skeleton";
                    return false;
                }
                if (pEntry && pEntry->faceGeometryNodeName==entry.geometry->name.c_str()) {
                    // A private face beneath the verified actor must inherit the
                    // same owner as the body even if a template carried userData.
                    if (face->GetUserData()==actor && entry.geometry->GetUserData()!=actor)
                        entry.geometry->SetUserData(nullptr);
                    MatchCharacterRain(actor,entry.geometry,originalRainClass);
                }
                if (pEntry && pEntry->faceContactNode==entry.geometry->name.c_str()) {
                    entry.geometry->SetAppCulled(true);
                    if (g_log) g_log->info("[FaceSurface] actor={:08X} physicsShellHidden={}",fid,entry.geometry->GetAppCulled());
                }
                if (auto* shader=entry.geometry->GetGeometryRuntimeData().shaderProperty.get()) {
                    // FaceGen can install a different property from the source NIF. Restore the author's
                    // shadow participation on the private instance before the first pass is built.
                    auto* source = entry.sourceGeometry->GetGeometryRuntimeData().shaderProperty.get();
                    const bool isHair=metahead::isSelectedHairPart(hairParts,entry.part);
                    const bool isFace=pEntry && pEntry->faceGeometryNodeName==entry.geometry->name.c_str();
                    // The shadow pass reads the hair card's alpha property as well as
                    // the lighting property. A rebuilt FaceGen shape may carry a different pair.
                    if (source && shader==source) {
                        RE::NiPointer<RE::NiObject> copy(shader->Clone());
                        if (!copy || copy.get()==source || copy->GetRTTI()!=source->GetRTTI()) {
                            reason="could not isolate the lighting property for this actor";
                            return false;
                        }
                        shader=static_cast<RE::BSShaderProperty*>(copy.get());
                        entry.geometry->GetGeometryRuntimeData().shaderProperty.reset(shader);
                    }
                    using Flag=RE::BSShaderProperty::EShaderPropertyFlag;
                    using Index=RE::BSShaderProperty::EShaderPropertyFlag8;
                    const bool visibleHair=isHair && HairSurfaceRole(entry.geometry,entry.sourceGeometry).first;
                    const bool contact=pEntry && pEntry->faceContactNode==entry.geometry->name.c_str();
                    bool passesChanged=false;
                    if (source && (visibleHair || isFace || contact)) {
                        bool scalp=false;
                        if (visibleHair && modHair) {
                            auto* lighting=entry.sourceGeometry->lightingShaderProp_cast();
                            auto* material=lighting ? static_cast<RE::BSLightingShaderMaterialBase*>(lighting->material) : nullptr;
                            const char* path=material && material->textureSet ? material->textureSet->GetTexturePath(SkinMapSlot::kDiffuse) : nullptr;
                            scalp=metahead::isScalpOverlayMesh(entry.geometry->name.c_str(),modHair->scalpNode,path ? path : "");
                        }
                        using Role=metahead::ShadowSurface;
                        const auto role=contact ? Role::collision : (scalp ? Role::scalp : (isFace ? Role::face : Role::cards));
                        const auto target=metahead::headPassFlags(source->flags.underlying(),role);
                        for (const unsigned bit:metahead::headPassBits) {
                            const auto mask=std::uint64_t{1}<<bit;
                            if ((shader->flags.underlying()^target)&mask) {
                                shader->SetFlags(static_cast<Index>(bit),bool(target&mask));
                                passesChanged=true;
                            }
                        }
                        const auto& authored=entry.sourceGeometry->GetGeometryRuntimeData().alphaProperty;
                        auto& liveAlpha=entry.geometry->GetGeometryRuntimeData().alphaProperty;
                        if (!authored && liveAlpha) {
                            liveAlpha.reset();
                            passesChanged=true;
                        } else if (authored && (!liveAlpha || liveAlpha->alphaFlags!=authored->alphaFlags ||
                                   liveAlpha->alphaThreshold!=authored->alphaThreshold)) {
                            RE::NiPointer<RE::NiObject> copy(authored->Clone());
                            if (!copy || copy->GetRTTI()!=authored->GetRTTI()) {
                                reason="could not restore the authored opacity mask";
                                return false;
                            }
                            liveAlpha.reset(static_cast<RE::NiAlphaProperty*>(copy.get()));
                            passesChanged=true;
                        }
                        if (role==Role::cards && shader->flags.any(Flag::kCastShadows)) {
                            ++hairCasters;
                            if (liveAlpha && liveAlpha->GetAlphaTesting()) ++cutoutCasters;
                        }
                        if (isFace) {
                            // FaceGen's rebuilt face can carry a blank detail and
                            // empty tint before the body's texture pair is available.
                            // Set the same linear identities as the compositor before
                            // the newly attached private shape gets its first render pass.
                            auto* lighting=entry.geometry->lightingShaderProp_cast();
                            if (lighting && lighting->material && lighting->material->GetFeature()==RE::BSShaderMaterial::Feature::kFaceGen) {
                                auto* renderer=RE::BSGraphics::Renderer::GetSingleton();
                                RendererLockGuard renderLock(renderer);
                                ComPtr<ID3D11Device> dev;
                                ComPtr<ID3D11DeviceContext> ctx;
                                auto* base=static_cast<RE::BSLightingShaderMaterialFacegen*>(lighting->material);
                                auto* maps=AcquireCanonicalD3D11DeviceAndContext(renderer,dev,ctx,GetSrvFromNiTex(base->diffuseTexture.get())) ?
                                    identityFor(dev.Get()) : nullptr;
                                std::unique_ptr<RE::BSLightingShaderMaterialFacegen,ScrapFacegenMaterialDeleter> fallback(
                                    RE::BSLightingShaderMaterialBase::CreateMaterial<RE::BSLightingShaderMaterialFacegen>());
                                if (!maps || !fallback) {
                                    reason="initial face tint and detail unavailable";
                                    return false;
                                }
                                fallback->CopyMembers(base);
                                fallback->tintTexture=maps->tint;
                                fallback->detailTexture=maps->detail;
                                lighting->SetMaterial(fallback.get(),true);
                                auto* installed=lighting->material;
                                if (!installed || installed->GetFeature()!=RE::BSShaderMaterial::Feature::kFaceGen ||
                                    static_cast<RE::BSLightingShaderMaterialFacegen*>(installed)->detailTexture!=maps->detail ||
                                    static_cast<RE::BSLightingShaderMaterialFacegen*>(installed)->tintTexture!=maps->tint) {
                                    reason="initial neutral face material was not installed";
                                    return false;
                                }
                                passesChanged=true;
                            }
                            faceReceivers+=shader->flags.any(Flag::kReceiveShadows);
                            if (g_log) g_log->info("[HeadShadow] actor={:08X} casts={} receives={} depthTest={} depthWrite={} alphaProperty={} screenDoor={}",
                                fid,shader->flags.any(Flag::kCastShadows),shader->flags.any(Flag::kReceiveShadows),
                                shader->flags.any(Flag::kZBufferTest),shader->flags.any(Flag::kZBufferWrite),
                                bool(liveAlpha),shader->flags.any(Flag::kScreendoorAlphaFade));
                        }
                    }
                    if (passesChanged) shader->DoClearRenderPasses();
                    shader->SetupGeometry(entry.geometry);
                    if (shader->material) shader->FinishSetupGeometry(entry.geometry);
                }
            }
            RE::NiUpdateData update{};
            face->Update(update);
            return true;
        };
        const auto verified=[&] {
            if (actor->GetFaceNodeSkinned()==face && actor->Get3D(false)==skeleton) return true;
            reason="actor replaced its 3D during assembly";
            return false;
        };
        const bool committed=metahead::editReference(graph,lease.changes,stage,verified);
        lease.retiredVisibility.reconcile(lease.changes.original);
        if (!committed) {
            if (dispatchedSkin) lease.refreshRestoredSkin();
            if (clearedHairJointsBeforeEdit) {
                if (auto existingSlot=slots.find(fid); existingSlot!=slots.end() && existingSlot->second) {
                    existingSlot->second->lastGeomHash = 0;
                    existingSlot->second->originalFitHash.reset();
                }
            }
            const auto* name=failedPart ? failedPart->formEditorID.c_str() : "";
            const auto* model=failedPart ? failedPart->model.c_str() : "";
            g_vfsWarningZh=fmt::format("头部装配在 {} 阶段失败。{} {}（{}）",failedStage,name,model,reason);
            if (reason.starts_with("external hair needs")) {
                g_vfsWarningZh=fmt::format("发型 {} 需要 Faster HDT-SMP 2.5.0 或更新版本处理多骨骼。请启用对应版本后重试，原有外观已保留。",name);
            }
            g_vfsWarningEn=fmt::format("Head assembly failed at {}. {} {} ({})",failedStage,name,model,reason);
            ++uiStateRevision;
            if (lease.changes.installed.empty()) {
                graftedBackups.erase(fid);
                SetOwnedFace(fid,nullptr);
            }
            if (g_log) g_log->warn("Reference face replacement rolled back for {:08X}, pack '{}', stage='{}', part='{}', model='{}', reason='{}'",fid,st.packId,failedStage,name,model,reason);
            return false;
        }
        // A rejected candidate resumes the previous receipt with its exact materials and pose.
        // Release its shader bindings only once the candidate owns the face.
        if (auto slot=slots.find(fid);slot!=slots.end() && slot->second) {
            RestoreGpuMaterialOnSlot(*slot->second,true);
            slot->second->DetachWrappedRendererTextures();
            slots.erase(slot);
        }
        RemoveFastManagedActor(actor);
        if (!mountedExternalHair.empty()) {
            auto& mounted=slots[fid];
            mounted=std::make_unique<UnifiedActorSlot>();
            mounted->actorFormID=fid;
            mounted->extHairStates=std::move(mountedExternalHair);
        }
        if (g_log) g_log->info("[HairShadow] actor={:08X} visibleCasters={} alphaTestCasters={} faceReceivers={} retiredVisibleParts={}",
            fid,hairCasters,cutoutCasters,faceReceivers,lease.retiredVisibility.hidden.size());
        lease.signature=signature;
        lease.faceCpuPartition=std::move(faceCpuPartition);
        lease.faceCpuData=faceCpuData;
        lease.faceCpuSize=faceCpuSize;
        recordSelection(lease);
        lease.hairAssembly.clear();
        lease.browAssembly.clear();
        std::vector<RE::BGSHeadPart*> browParts;
        if (st.eyebrowMode==1u) {
            for (auto* part:desiredExpanded) {
                if (part->type.get()==RE::BGSHeadPart::HeadPartType::kEyebrows)
                    CollectExpandedHeadPartsRecursive(part,browParts);
            }
        }
        for (const auto& entry:prepared) {
            if (metahead::isSelectedHairPart(browParts,entry.part))
                lease.browAssembly.push_back(entry.geometry);
            if (metahead::isSelectedHairPart(hairParts,entry.part))
                lease.hairAssembly.push_back(entry.geometry);
        }
        lease.hairWatch={};
        lease.hairRecovery={};
        lease.physicsStyle.clear();
        if (g_fsmpPresent.load(std::memory_order_relaxed)) {
            if (st.hairMode==0u && modHair) lease.physicsStyle=modHair->groomKey;
            else if (st.hairMode==1u) lease.physicsStyle=fmt::format("external:{}:{}",st.externalHairPlugin,st.externalHairLocalFormID);
        }
        g_vfsWarningZh.clear();
        g_vfsWarningEn.clear();
        SetOwnedFace(fid,pEntry ? face : nullptr);
        {
            // Detach any previously tracked parts from ShadowSceneNode immediately, then
            // finish the engine's post-attach steps for every rebuilt part so hair can
            // shade the face and the head follows the body's shadows.
            metahead::scene_lighting::Sweep();
            std::vector<RE::BSGeometry*> builtParts;
            builtParts.reserve(prepared.size());
            for (const auto& entry:prepared) builtParts.push_back(entry.geometry);
            const auto lit=metahead::scene_lighting::Register(fid,face,skeleton3D,builtParts,g_cfg.enableSceneLightRegistration);
            if (g_log) {
                const auto& services=metahead::scene_lighting::Resolve();
                g_log->info("[SceneLighting] actor={:08X} parts={} registered={} hiddenPending={} fadeRoots={} tracked={} enabled={} attach={} detach={}",
                    fid,builtParts.size(),lit.registered,lit.pendingHidden,lit.fadeRoots,metahead::scene_lighting::Count(),
                    g_cfg.enableSceneLightRegistration,services.attachUnavailable ? services.attachUnavailable : "ready",
                    services.detachUnavailable ? services.detachUnavailable : "ready");
            }
        }
        if (g_log) {
            g_log->info("Reference face equipped actor={:08X} pack='{}' verifiedParts={} face={}",fid,st.packId,prepared.size(),fmt::ptr(face));
            const auto ms=[](CrowdClock::duration d){return std::chrono::duration<double,std::milli>(d).count();};
            g_log->info("[FaceBuildTiming] actor={:08X} parts={} preflightMs={:.2f} meshMs={:.2f} shadersMs={:.2f} bindAndRegisterMs={:.2f}",
                fid,prepared.size(),ms(preflightEnd-stageStart),ms(meshEnd-preflightEnd),
                ms(shaderEnd-meshEnd),ms(CrowdClock::now()-shaderEnd));
            for (const auto& entry:prepared) {
                const auto count=entry.sourceGeometry->GetGeometryRuntimeData().skinInstance->skinData->GetBoneCount();
                if (entry.externalHair) g_log->info("External hair palette actor={:08X} part='{}' bones={} skinBatch={} restFallbackBones={}",fid,entry.part->formEditorID.c_str(),count,REL::Module::IsSE() && g_fsmpExtendedPalette,entry.restFallbackBones);
            }
        }
        ++uiStateRevision;
        return true;
    }

    uint64_t fitNoticeSerial=0;
    RE::FormID fitNoticeActor=0;
    metahead_fw::HairFitCommand fitNotice=metahead_fw::HairFitCommand::none;
    bool fitSucceeded=false, legacyFitAvailable=false;
    std::string checkedLegacyStyle;
    std::uint64_t portraitSerial=0;
    bool portraitUpdated=false;
    std::uint64_t headActionSerial=0;
    std::uint64_t headActionRequest=0;
    std::uint64_t studioSession=0;
    std::string headActionDetailZh,headActionDetailEn;
    RE::FormID materialRetryActor=0;
    ULONGLONG nextMaterialRetry=0;
    RE::FormID headActionActor=0;
    int headActionResult=0;

    struct StudioHeadRequest {
        RE::FormID actor{};
        RE::ActorHandle handle;
        RE::BSFaceGenNiNode* faceIdentity{}; // comparison only; no delayed access through this pointer
        std::uint64_t session{}, headSerial{}, requestId{};
        metahead_fw::ActorCustomizationState candidate;
        StudioFaceModelPreparation models;
    };
    std::optional<StudioHeadRequest> pendingStudioHead;
    std::unordered_set<std::string> studioDemandedModels;
    bool cancelStudioHeadAfterSave=false;

    void ReportHeadAction(RE::FormID fid,bool accepted,bool equip,std::uint64_t request=0,bool materialPending=false) {
        headActionActor=fid;
        headActionRequest=request;
        headActionDetailZh=accepted ? std::string{} : g_vfsWarningZh;
        headActionDetailEn=accepted ? std::string{} : g_vfsWarningEn;
        headActionResult=accepted ? (equip ? (materialPending ? 4 : 1) : 2) : 3;
        ++headActionSerial;
        ++uiStateRevision;
    }

    bool GraftMetaHeadOntoActorLocked(RE::Actor* actor) {
        if (!actor) return false;
        auto& st = EnsureActorStateLocked(actor->GetFormID(), true);
        EnsurePackGenderCoherenceLocked(actor, st);
        return EnsureActorHeadPartsAndHairLocked(actor, st);
    }

    bool UnequipMetaHeadToVanillaLocked(RE::Actor* actor, const char* reason="restore") {
        if (!actor) return false;
        const RE::FormID fid = actor->GetFormID();
        reset3DGuards.erase(fid);

        if (auto sit = slots.find(fid); sit != slots.end() && sit->second) {
            RestoreGpuMaterialOnSlot(*sit->second, true);
            sit->second->DetachWrappedRendererTextures();
            slots.erase(sit);
        }
        RemoveFastManagedActor(actor);
        ClearStudioPreviewExpressionOnActor(actor);
        {
            RE::BSSpinLockGuard vg(g_studioFallbackLock);
            if (g_studioFallbackPose.ownerActor == actor) {
                g_studioFallbackPose = {};
                g_studioFallbackFace.store(nullptr,std::memory_order_release);
            }
        }
        if (auto* proc = actor->GetActorRuntimeData().currentProcess) {
            proc->ClearActionHeadtrackTarget(false);
        }
        DrainDeferredAccessoryRestoresLocked();
        if (auto* hdObj = actor->GetNodeByName("NPC Head [Head]")) {
            if (auto* hdNode = hdObj->AsNode()) {
                for (auto& ch : hdNode->GetChildren()) {
                    if (ch && ch->name.c_str() && std::strcmp(ch->name.c_str(), "MH_AccSocket") == 0) {
                        const bool stillReferenced = std::any_of(deferredAccessoryRestores.begin(), deferredAccessoryRestores.end(),
                            [&](const RedirectedAccessoryBone& rb) { return rb.accSocket.get() == ch.get(); });
                        if (!stillReferenced) hdNode->DetachChild(ch.get());
                        break;
                    }
                }
            }
        }

        if (auto it=graftedBackups.find(fid);it!=graftedBackups.end()) {
            auto original=it->second.changes.original;
            auto installed=it->second.changes.installed;
            auto face=it->second.face;
            it->second.restore();
            metahead::scene_lighting::Sweep();
            if (face && actor->GetFaceNodeSkinned()==face.get()) {
                metahead::scene_lighting::ReattachRestored(face.get(),actor->Get3D(false),original,g_cfg.enableSceneLightRegistration);
            }
            const auto attached=[&](const auto& part){return part && part->parent==face.get();};
            if (face && g_log) {
                g_log->info("[HeadRestore] actor={:08X} reason={} originalAttached={}/{} ownedStillAttached={}/{} liveFace={}",
                    fid,reason,std::count_if(original.begin(),original.end(),attached),original.size(),
                    std::count_if(installed.begin(),installed.end(),attached),installed.size(),actor->GetFaceNodeSkinned()==face.get());
            }
            graftedBackups.erase(it);
            // A previously equipped legacy save can upgrade its width when the
            // original head comes back. Read only nodes from this actor's receipt.
            auto state=actorStates.find(fid);
            if (state!=actorStates.end() && state->second.hasCapturedOrigHeadMetrics &&
                !state->second.origHeadMetrics.widthFromTriangles && face && actor->GetFaceNodeSkinned()==face.get() &&
                std::none_of(installed.begin(),installed.end(),attached) &&
                std::any_of(original.begin(),original.end(),attached)) {
                CaptureOriginalAnatomy(actor,state->second.packId,state->second,&original);
            }
        }
        SetOwnedFace(fid,nullptr);
        ++uiStateRevision;
        return true;
    }

    bool CommitAppearanceLocked(RE::Actor* actor, metahead_fw::ActorCustomizationState candidate,
        const std::string& packId, bool equip, const char* reason, bool& materialPending,const StudioFaceModelPreparation* readySources=nullptr) {
        if (!actor || !actor->GetFaceNodeSkinned()) return false;
        const auto fid=actor->GetFormID();
        if (originalPreviewActor==fid) EndOriginalPreviewLocked();
        const auto started=CrowdClock::now();
        auto mountedAt=started;
        bool accepted=false;
        if (equip) {
            if (g_registry.FindEntry(candidate.packId) && CanActorEquipMetaHead(actor) &&
                candidate.packId==packId) {
                EnsurePackGenderCoherenceLocked(actor,candidate);
                accepted=candidate.metaHeadEnabled && candidate.packId==packId &&
                    EnsureActorHeadPartsAndHairLocked(actor,candidate,nullptr,readySources);
            }
        } else {
            accepted=!candidate.metaHeadEnabled && (candidate.originalPartMask ?
                EnsureOriginalPartsLocked(actor,candidate) :
                (!graftedBackups.contains(fid) || UnequipMetaHeadToVanillaLocked(actor)));
        }
        if (accepted) {
            mountedAt=CrowdClock::now();
            MarkUserEditLocked(fid);
            auto& stored=EnsureActorStateLocked(fid,false);
            candidate.hasCapturedOrigHeadMetrics=stored.hasCapturedOrigHeadMetrics;
            candidate.origHeadMetrics=stored.origHeadMetrics;
            candidate.hasCapturedOrigHeadParts=stored.hasCapturedOrigHeadParts;
            candidate.origHeadPartRefs=stored.origHeadPartRefs;
            candidate.origWasChargenPreset=stored.origWasChargenPreset;
            stored=std::move(candidate);
            if (!equip && stored.originalPartMask) SyncActorLocked(actor,true,reason);
            if (equip) {
                if (g_studioOpen.load() && fid == selectedStudioActor) {
                    std::lock_guard scheduleLock(actorScheduleMutex);
                    actorSchedule.portraitEquipped(fid,GetTickCount64());
                }
                if (g_log) g_log->info("[Parts] actor={:08X} hair={}:{} brow={}:{} lash={} beard={}:{}",
                    fid,stored.hairMode,stored.hairMode==1?stored.externalHairEditorID:stored.selectedModularHairKey,
                    stored.eyebrowMode,stored.selectedModularEyebrowKey,stored.selectedModularEyelashKey,
                    stored.beardMode,stored.selectedModularBeardKey);
                // The mount just passed full FaceGen and VFS validation on this thread.
                // Still verify the receipt against the live scene after state reconciliation.
                SyncActorLocked(actor,true,reason,false,true);
                const auto slot=slots.find(fid);
                materialPending=slot==slots.end() || !slot->second || !slot->second->gpuActive;
                if (!materialPending && g_studioOpen.load() && fid==selectedStudioActor) g_studioCam.pendingPortraitSurface=fid;
                if (materialPending) {
                    materialRetryActor=fid;
                    nextMaterialRetry=GetTickCount64()+750;
                }
            }
        }
        const auto originalMask=accepted ? actorStates.at(fid).originalPartMask : 0u;
        if (g_log && equip && accepted) {
            const auto end=CrowdClock::now();
            g_log->info("[EquipTiming] actor={:08X} pack='{}' mountMs={:.2f} syncMs={:.2f} materialPending={}",
                fid,packId,std::chrono::duration<double,std::milli>(mountedAt-started).count(),
                std::chrono::duration<double,std::milli>(end-mountedAt).count(),materialPending);
        }
        if (g_log) g_log->info("[Appearance] actor={:08X} action={} pack='{}' accepted={} materialPending={} via={} originalParts={}",
            fid,equip ? "equip" : originalMask ? "original_parts" : "restore",packId,accepted,materialPending,reason,originalMask);
        return accepted;
    }

    void AdvanceStudioHeadLocked(bool cancel) {
        if (!pendingStudioHead) return;
        auto& request=*pendingStudioHead;
        const auto held=request.handle.get();
        auto* actor=held.get();
        if (cancel || cancelStudioHeadAfterSave || request.session!=studioSession || request.headSerial!=headActionSerial ||
            request.actor!=selectedStudioActor || !actor || actor->GetFaceNodeSkinned()!=request.faceIdentity ||
            actor->IsDeleted() || actor->IsDisabled() || actor->IsDead() || StudioCombatOrKnockdown(actor)) {
            g_vfsWarningZh="这次装配准备已取消，角色保留先前外观。";
            g_vfsWarningEn="Head preparation cancelled. The previous appearance was kept.";
            ReportHeadAction(request.actor,false,true,request.requestId);
            pendingStudioHead.reset();
            cancelStudioHeadAfterSave=false;
            return;
        }
        if (request.models.nextGeometry<request.models.geometryPacks.size()) {
            using Result=metahead_fw::StudioGeometryPreparation::Result;
            const auto& id=request.models.geometryPacks[request.models.nextGeometry];
            std::string error;
            const auto step=geometryPreparation.Advance(id,g_registry,ReadVirtualAssetBytes,error);
            if (step==Result::failed) {
                g_vfsWarningZh=fmt::format("头包 {} 的几何数据无法读取，已保留先前外观。",id);
                g_vfsWarningEn=fmt::format("Could not prepare geometry from '{}'. The previous appearance was kept.",id);
                if (g_log) g_log->warn("[HeadGeometry] pack={} reason={}",id,error);
                ReportHeadAction(request.actor,false,true,request.requestId);
                pendingStudioHead.reset();
            } else if (step==Result::ready) ++request.models.nextGeometry;
            return;
        }
        if (request.models.next<request.models.assets.size()) {
            const auto state=request.models.Advance(DemandFaceSource,CrowdClock::now);
            if (state==StudioFaceModelPreparation::Result::failed) {
                const auto& path=request.models.assets[request.models.next].path;
                g_vfsWarningZh=fmt::format("无法读取头件模型 {}，已保留先前外观。",path);
                g_vfsWarningEn=fmt::format("Could not load head part {}. The previous appearance was kept.",path);
                ReportHeadAction(request.actor,false,true,request.requestId);
                pendingStudioHead.reset();
            }
            return; // Render even the last preparation slice before doing the atomic FaceGen commit.
        }
        const auto pack=request.candidate.packId;
        bool materialPending=false;
        const bool accepted=CommitAppearanceLocked(actor,std::move(request.candidate),pack,true,"studio_pack_accepted",materialPending,&request.models);
        if (accepted) for (const auto& model:request.models.assets) studioDemandedModels.insert(model.path);
        if (g_log) g_log->info("[StudioModelPrep] actor={:08X} pack='{}' models={} frames={} peakSliceMs={:.2f} accepted={}",
            request.actor,pack,request.models.assets.size(),request.models.frames,request.models.peakMs,accepted);
        ReportHeadAction(request.actor,accepted,true,request.requestId,materialPending);
        pendingStudioHead.reset();
    }

    void EndOriginalPreviewLocked() {
        auto fid=std::exchange(originalPreviewActor,0u);
        if (!fid) return;
        auto actor=selectedStudioHandle.get();
        if (metahead_fw::StudioTargetAvailable(actor.get()) && actor->GetFormID()==fid)
            SyncActorLocked(actor.get(),true,"original_preview_end");
        ++uiStateRevision;
    }

    bool RestoreOriginalHeadOnActorLocked(RE::Actor* actor) {
        return UnequipMetaHeadToVanillaLocked(actor);
    }

    void ReloadCustomMakeupCatalogLocked(bool forceRescan = false) {
        if (customMakeupScanned && !forceRescan) return;
        customMakeupSrvCache.clear();
        customMakeupCatalog = metahead_fw::ScanCustomMakeupDirectories(GetCustomMakeupSearchDirectories());
        customMakeupScanned = true;
        if (forceRescan) ++customMakeupRevision;
        ++catalogRevision;
        if (g_log && forceRescan) {
            g_log->info("[CustomMakeup] Reloaded {} custom makeup layer(s)", customMakeupCatalog.size());
        }
    }

    ID3D11ShaderResourceView* ResolveCustomMakeupSrvLocked(ID3D11Device* dev, const std::string& texId) {
        if (!dev || texId.empty()) return nullptr;
        ReloadCustomMakeupCatalogLocked(false);
        std::string keyLow = ToLowerASCII(texId);
        if (auto it = customMakeupSrvCache.find(keyLow); it != customMakeupSrvCache.end()) {
            return it->second.Get();
        }
        for (auto& entry : customMakeupCatalog) {
            if (!metahead_fw::MultiPackRegistry::EqualsCI(entry.id, texId)) continue;
            std::vector<std::uint8_t> bytes;
            std::ifstream ifs(entry.filePath, std::ios::binary | std::ios::ate);
            if (ifs) {
                const auto sz = ifs.tellg();
                if (sz > 0 && sz <= 64 * 1024 * 1024) {
                    bytes.resize(static_cast<std::size_t>(sz));
                    ifs.seekg(0, std::ios::beg);
                    if (!ifs.read(reinterpret_cast<char*>(bytes.data()), sz)) bytes.clear();
                }
            }
            if (bytes.empty()) {
                // Also try BSResource VFS lookup (`textures\MetaHeadMakeup\<filename>`)
                ReadVirtualAssetBytes(std::string("textures\\MetaHeadMakeup\\") + metahead_fw::FsPathToUtf8(entry.filePath.filename()), bytes);
            }
            if (!bytes.empty()) {
                ComPtr<ID3D11ShaderResourceView> srv;
                std::string err;
                if (agy_m2::CreateSrvFromImageOrDdsBytes(dev, bytes.data(), bytes.size(), srv, err) && srv) {
                    entry.srv = srv.Get();
                    customMakeupSrvCache[keyLow] = srv;
                    return srv.Get();
                } else if (g_log) {
                    g_log->warn("[CustomMakeup] Failed to decode '{}': {}", metahead_fw::FsPathToUtf8(entry.filePath), err);
                }
            }
            break;
        }
        customMakeupSrvCache.try_emplace(keyLow);  // A refresh retries unavailable or replaced layers.
        return nullptr;
    }

    bool EnsureGpuEngineReady(ID3D11Device* dev, const std::string& packId) {
        if (gpuInitFailed || !dev) return false;
        std::string err;
        if (!hardwareBudgetDetected) {
            hardwareBudgetDetected = true;
            std::uint64_t ramMiB = 0u;
            MEMORYSTATUSEX ms{};
            ms.dwLength = sizeof(ms);
            if (::GlobalMemoryStatusEx(&ms)) {
                ramMiB = static_cast<std::uint64_t>(ms.ullTotalPhys / (1024ull * 1024ull));
            }
            std::uint64_t vramMiB = 0u;
            ComPtr<IDXGIDevice> dxgiDev;
            if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(dxgiDev.GetAddressOf()))) && dxgiDev) {
                ComPtr<IDXGIAdapter> adapter;
                if (SUCCEEDED(dxgiDev->GetAdapter(adapter.GetAddressOf())) && adapter) {
                    DXGI_ADAPTER_DESC desc{};
                    if (SUCCEEDED(adapter->GetDesc(&desc))) {
                        vramMiB = static_cast<std::uint64_t>(desc.DedicatedVideoMemory / (1024ull * 1024ull));
                    }
                }
            }
            effectiveSkinDim = metahead_fw::FrameworkConfig::ChooseSkinComposeDimension(
                g_cfg.skinComposeResolution, ramMiB, vramMiB);
            if (g_log) {
                g_log->info("[MemoryBudget] ramMiB={} dedicatedVramMiB={} configuredMode={} effectiveSkinDim={}",
                    ramMiB, vramMiB, g_cfg.skinComposeResolution, effectiveSkinDim);
            }
        }
        if (!gpuInitialized) {
            if (!gpuEngine.EnsureInitialized(dev, err)) {
                if (g_log) g_log->error("MetaHeadGpuComposerEngine init failed: {}", err);
                gpuInitFailed = true;
                return false;
            }
            gpuInitialized = true;
        }
        if (!g_registry.EnsureGpuPackLoaded(packId, dev, ReadVirtualAssetBytes, err, HasAdvancedSkinRenderer())) {
            if (g_log) g_log->error("EnsureGpuPackLoaded('{}') failed: {}", packId, err);
            return false;
        }
        return true;
    }

    static void UpdateProjectedFaceVisibility(UnifiedActorSlot& slot, const UnifiedActorHarvest& harvest) {
        const auto& visibleNodes = harvest.vanillaFaceOvlNodes;
        auto& saved = slot.culledVanillaFaceOverlays;
        std::erase_if(saved,[&](const auto& entry) {
            if (std::find(visibleNodes.begin(),visibleNodes.end(),entry.node.get())!=visibleNodes.end()) return false;
            if (entry.node && entry.node->GetAppCulled()) entry.node->SetAppCulled(entry.wasCulled);
            return true;
        });
        for (auto* node : visibleNodes) {
            if (!node) continue;
            if (std::none_of(saved.begin(),saved.end(),[node](const auto& entry){return entry.node.get()==node;}))
                saved.push_back({RE::NiPointer<RE::NiAVObject>(node),node->GetAppCulled()});
            if (!node->GetAppCulled()) node->SetAppCulled(true);
        }
    }

    void HarvestUnifiedScene(
        RE::NiAVObject* obj,
        bool inFaceSub,
        int& budget,
        int& bestBodyScore,
        const metahead_fw::LoadedHeadPack& pack,
        const metahead_fw::ActorCustomizationState& evalSt,
        const UnifiedActorSlot* prevSlot,
        UnifiedActorHarvest& out)
    {
        if (!obj || budget <= 0) return;
        --budget;

        const char* rawName = obj->name.c_str();
        const std::string_view sv = rawName ? std::string_view(rawName) : std::string_view{};
        const bool nextInFace = inFaceSub || (sv == "BSFaceGenNiNodeSkinned");

        if (sv == "BSFaceGenNiNodeSkinned" && obj->AsNode()) {
            if (auto* owner=obj->GetUserData(); owner && owner!=out.actor) return;
            out.faceNode = static_cast<RE::BSFaceGenNiNode*>(obj);
        }

        if (auto* geom = obj->AsGeometry()) {
            if (auto* owner=geom->GetUserData(); owner && owner!=out.actor) return;
            if (!nextInFace && !geom->GetAppCulled()) {
                const auto skin = geom->GetGeometryRuntimeData().skinInstance;
                if (skin && skin->numMatrices > 0 && skin->numMatrices <= 4) {
                    out.accessoryCandidates.emplace_back(geom);
                }
            }
            const auto overlayRegion = metahead::skinOverlayRegion(sv);
            const bool isBodyOvl = overlayRegion == metahead::SkinOverlayRegion::body;
            const bool isFaceOvl = overlayRegion == metahead::SkinOverlayRegion::face;
            if (nextInFace && overlayRegion==metahead::SkinOverlayRegion::none) {
                using Registry = metahead_fw::MultiPackRegistry;
                const auto receiver = Registry::HeadSurfaceFor(pack.meta, sv);
                const auto& gpack = pack.geomPack;
                const bool isRegisteredCore     = g_registry.IsRegisteredCoreGeometryName(sv);
                const auto* modGroom            = g_registry.FindModularGroomByGeometryNode(sv);

                if (receiver == Registry::HeadSurface::face) {
                    if (auto* lp = geom->lightingShaderProp_cast()) {
                        if (lp->material && lp->material->GetFeature() == RE::BSShaderMaterial::Feature::kFaceGen) {
                            out.headGeom = geom;
                            out.headProp = lp;
                        }
                    }
                }
                if (receiver == Registry::HeadSurface::eyes) {
                    if (auto* lp = geom->lightingShaderProp_cast();
                        lp && lp->material && lp->material->GetFeature() == RE::BSShaderMaterial::Feature::kEye)
                    {
                        out.eyeGeom = geom;
                        out.eyeProp = lp;
                    }
                }

                const bool selectedHair=out.fittedHairParts &&
                    metahead::isSelectedHairPart(*out.fittedHairParts,geom);
                bool matchedInCanonicalParts = false;
                auto* dyn = geom->AsDynamicTriShape();
                if (dyn && !selectedHair) {
                    for (std::size_t p = 0; p < gpack.parts.size() && p < agy_m3::kMaxHeadParts; ++p) {
                        const std::string_view pName(gpack.parts[p].name);
                        if (dyn->GetTrishapeRuntimeData().vertexCount != gpack.parts[p].restPos.size()) {
                            continue;
                        }
                        if (sv == pName) {
                            out.headParts[p] = dyn;
                            matchedInCanonicalParts = true;
                            break;
                        }
                        if (sv.size() == pName.size() + 5u && sv.starts_with(pName) && sv.ends_with("_Soft")) {
                            out.headPartsSoft[p] = dyn;
                            matchedInCanonicalParts = true;
                            break;
                        }
                    }
                }

                const bool isPhysicsHelper =
                    (geom->lightingShaderProp_cast() == nullptr) ||
                    metahead::hairNodeRole(sv, modGroom != nullptr) != metahead::HairNodeRole::surface;
                const bool hasHairTintShader = [&]() noexcept {
                    if (isPhysicsHelper) return false;
                    const auto* lp = geom->lightingShaderProp_cast();
                    return lp && lp->material && lp->material->GetFeature() == RE::BSShaderMaterial::Feature::kHairTint;
                }();

                // The reference owns the expanded HDPT set, including extra parts
                // whose editor ID, material or name says nothing about hair.
                if (selectedHair) {
                    out.externalHairGeoms.push_back(geom);
                    // A private runtime part can lack a donor model handle. A layer
                    // hidden at the previous distance is still eligible on approach.
                    const bool authoredDetail = modGroom && modGroom->DetailCutoff(sv)>0.f;
                    const bool isScalpNode = modGroom && !modGroom->scalpNode.empty() &&
                        metahead_fw::MultiPackRegistry::EqualsCI(sv, modGroom->scalpNode);
                    if (!isPhysicsHelper && (authoredDetail || HairSurfaceRole(geom).first)) {
                        out.metaHairAndScalpNodes.push_back(geom);
                        if (hasHairTintShader || isScalpNode) out.hairTintGeoms.push_back(geom);
                    }
                } else if (modGroom != nullptr && !isPhysicsHelper) {
                    switch (modGroom->category) {
                        case metahead_fw::GroomCategory::kHair:
                            break;
                        case metahead_fw::GroomCategory::kEyebrow:
                        case metahead_fw::GroomCategory::kBeard: {
                            if (hasHairTintShader || (modGroom->matteFiber && geom->lightingShaderProp_cast()->material &&
                                geom->lightingShaderProp_cast()->material->GetFeature()==RE::BSShaderMaterial::Feature::kDefault)) {
                                out.facialHairTintGeoms.push_back(geom);
                            }
                            if (dyn && !matchedInCanonicalParts) {
                                out.conformedGroomDynShapes.push_back({ dyn, modGroom->ownerPackId });
                            }
                            break;
                        }
                        case metahead_fw::GroomCategory::kEyelash: {
                            if (dyn && !matchedInCanonicalParts) {
                                out.conformedGroomDynShapes.push_back({ dyn, modGroom->ownerPackId });
                            }
                            break;
                        }
                    }
                } else if (!isRegisteredCore && !isPhysicsHelper) {
                    // Check exact `BGSHeadPart` type first (cached per session so steady-state polls avoid
                    // Skyrim's global EditorID map lock) so external hair sub-meshes are NEVER culled!
                    std::uint8_t hpKind = 0u;
                    if (!sv.empty()) {
                        std::string key(sv);
                        auto kit = headPartEditorKindCache.find(key);
                        if (kit != headPartEditorKindCache.end()) {
                            hpKind = kit->second;
                        } else {
                            auto* matchedHP = RE::TESForm::LookupByEditorID<RE::BGSHeadPart>(sv);
                            if (matchedHP) {
                                if (matchedHP->type == RE::BGSHeadPart::HeadPartType::kHair) {
                                    hpKind = 1u;
                                } else if (matchedHP->IsExtraPart() &&
                                           matchedHP->type != RE::BGSHeadPart::HeadPartType::kEyebrows &&
                                           matchedHP->type != RE::BGSHeadPart::HeadPartType::kFacialHair &&
                                           matchedHP->type != RE::BGSHeadPart::HeadPartType::kEyes &&
                                           matchedHP->type != RE::BGSHeadPart::HeadPartType::kFace &&
                                           matchedHP->type != RE::BGSHeadPart::HeadPartType::kScar) {
                                    hpKind = 2u;
                                } else {
                                    hpKind = 3u;
                                }
                            }
                            if (headPartEditorKindCache.size() < 4096u) {
                                headPartEditorKindCache.emplace(std::move(key), hpKind);
                            }
                        }
                    }
                    const bool isKnownHairHP = (hpKind == 1u) || (evalSt.hairMode == 1u && hpKind == 2u);

                    const bool selectedBrow=out.fittedBrowParts &&
                        std::find(out.fittedBrowParts->begin(),out.fittedBrowParts->end(),geom)!=out.fittedBrowParts->end();
                    const bool isExtBrow = selectedBrow || (!isKnownHairHP && ContainsCI(sv, "Brow"));
                    const bool isExtBeard = !isKnownHairHP && (ContainsCI(sv, "Beard") || ContainsCI(sv, "Mustache"));
                    const bool isExtLash = !isKnownHairHP && ContainsCI(sv, "Lash");
                    const bool isVanillaScar = !isKnownHairHP && ContainsCI(sv, "Scar");
                    const auto strayFeature = [&]() noexcept {
                        const auto* lp = geom->lightingShaderProp_cast();
                        return (lp && lp->material) ? lp->material->GetFeature() : RE::BSShaderMaterial::Feature::kDefault;
                    }();
                    const bool isStrayHeadOrEyeShader =
                        !isKnownHairHP && !hasHairTintShader && !isExtBrow && !isExtBeard && !isExtLash &&
                        (strayFeature == RE::BSShaderMaterial::Feature::kFaceGen ||
                         strayFeature == RE::BSShaderMaterial::Feature::kEye);
                    const bool isStrayVanillaFaceSubpart =
                        isStrayHeadOrEyeShader ||
                        (!isKnownHairHP && !hasHairTintShader && !isExtBrow && !isExtBeard &&
                         ((ContainsCI(sv, "Eye") && !isExtLash) ||
                          ContainsCI(sv, "Teeth") || ContainsCI(sv, "Mouth") ||
                          ContainsCI(sv, "Saliva") || ContainsCI(sv, "MaleHead") ||
                          ContainsCI(sv, "FemaleHead") || isVanillaScar ||
                          (isExtLash && evalSt.eyelashMode != 1u)));
                    if (isStrayVanillaFaceSubpart) {
                        out.vanillaFaceOvlNodes.push_back(geom);
                    } else if (isExtBrow) {
                        if (evalSt.eyebrowMode != 1u) {
                            out.vanillaBrowNodes.push_back(geom);
                        } else {
                            if (geom->GetAppCulled()) geom->SetAppCulled(false);
                            if (dyn && !selectedBrow) out.externalBrowAndBeardDynShapes.push_back({ dyn, true });
                            if (hasHairTintShader) out.facialHairTintGeoms.push_back(geom);
                        }
                    } else if (isExtBeard) {
                        if (evalSt.beardMode == 1u) {
                            if (geom->GetAppCulled()) geom->SetAppCulled(false);
                            if (dyn) out.externalBrowAndBeardDynShapes.push_back({ dyn, false });
                        }
                        if (hasHairTintShader && evalSt.beardMode == 1u && evalSt.customFacialHairColorEnabled) {
                            out.facialHairTintGeoms.push_back(geom);
                        }
                    } else if (isExtLash && evalSt.eyelashMode == 1u) {
                        if (geom->GetAppCulled()) geom->SetAppCulled(false);
                    }
                }
            }

            if (overlayRegion != metahead::SkinOverlayRegion::none) {
                if (!isBodyOvl && !isFaceOvl) return;
                // Even a blank Face overlay can retain the original head's
                // silhouette in a depth pass. Restore its prior visibility on detach.
                if (isFaceOvl) out.vanillaFaceOvlNodes.push_back(geom);
                bool culledByUs = false;
                if (isFaceOvl && prevSlot) {
                    for (const auto& cf : prevSlot->culledVanillaFaceOverlays) {
                        if (cf.node.get() == geom && !cf.wasCulled) {
                            culledByUs = true;
                            break;
                        }
                    }
                }
                if (!geom->GetAppCulled() || culledByUs) {
                    if (auto* lp = geom->lightingShaderProp_cast()) {
                        if (lp->material && lp->material->GetType() == RE::BSShaderMaterial::Type::kLighting) {
                            auto* bmat = static_cast<RE::BSLightingShaderMaterialBase*>(lp->material);
                            ID3D11ShaderResourceView* srv = metahead::flatSkinView(GetSrvFromNiTex(bmat->diffuseTexture.get()));
                            const char* dname = (bmat->diffuseTexture && bmat->diffuseTexture->name.c_str()) ? bmat->diffuseTexture->name.c_str() : "";
                            const float op = std::clamp(bmat->materialAlpha * lp->alpha, 0.0f, 1.0f);
                            if (srv && op > 0.01f && !metahead::isOverlayPlaceholder(dname)) {
                                DiscoveredOverlayGeom ov{};
                                ov.geom = geom;
                                ov.srv = srv;
                                if (lp->material->GetFeature() == RE::BSShaderMaterial::Feature::kFaceGenRGBTint) {
                                    const auto* fgTint = static_cast<const RE::BSLightingShaderMaterialFacegenTint*>(lp->material);
                                    ov.tintRGB[0] = std::clamp(fgTint->tintColor.red,   0.0f, 1.0f);
                                    ov.tintRGB[1] = std::clamp(fgTint->tintColor.green, 0.0f, 1.0f);
                                    ov.tintRGB[2] = std::clamp(fgTint->tintColor.blue,  0.0f, 1.0f);
                                    ov.isFaceGenRGBTint = true;
                                }
                                // Emissive black means zero emitted light. Albedo is still sampled at full strength.
                                if (lp->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kOwnEmit) &&
                                    lp->emissiveColor && lp->emissiveMult > 0.01f)
                                {
                                    const float em = std::clamp(lp->emissiveMult, 0.0f, 4.0f);
                                    ov.emissiveGlow[0] = std::clamp(lp->emissiveColor->red   * em, 0.0f, 4.0f);
                                    ov.emissiveGlow[1] = std::clamp(lp->emissiveColor->green * em, 0.0f, 4.0f);
                                    ov.emissiveGlow[2] = std::clamp(lp->emissiveColor->blue  * em, 0.0f, 4.0f);
                                }
                                ov.opacity = op;
                                if (isBodyOvl && out.bodyOverlays.size() < 4) out.bodyOverlays.push_back(ov);
                                if (isFaceOvl) {
                                    if (out.faceOverlays.size() < 4) out.faceOverlays.push_back(ov);
                                }
                            }
                        }
                    }
                }
                return;
            }

            if (!nextInFace) {
                if (auto* lp = geom->lightingShaderProp_cast()) {
                    if (auto* bmat = TorsoSkinMaterial(lp,out.nakedTorsoTextures)) {
                        const auto& alpha=geom->GetGeometryRuntimeData().alphaProperty;
                        if (!geom->GetAppCulled() && (!alpha || !alpha->GetAlphaBlending())) {
                            const std::string_view dpSV = SkinMapName(*bmat,SkinMapSlot::kDiffuse,bmat->diffuseTexture);
                            const auto vertexCount = geom->AsTriShape() ? geom->AsTriShape()->GetTrishapeRuntimeData().vertexCount : 0;
                            const bool fromRecord=IsReceiverSkinMap(dpSV,out.nakedTorsoTextures,SkinMapSlot::kDiffuse);
                            const int score = metahead_fw::TorsoSkinMaterialScore(sv, dpSV, vertexCount,fromRecord);
                            const bool namedTorso = score >= 0;
                            if (!geom->AsDynamicTriShape() && geom->AsTriShape() &&
                                (namedTorso || metahead_fw::IsGenuineTorsoSkinGeometry(sv, dpSV, true))) {
                                auto skin = geom->GetGeometryRuntimeData().skinInstance;
                                if (skin && skin->skinData && skin->skinPartition && skin->bones) {
                                    auto& candidates = namedTorso ? out.bodySkinCandidates : out.unlabelledSkinCandidates;
                                    candidates.push_back(geom);
                                }
                            }
                            const bool complete = GetSrvFromNiTex(bmat->diffuseTexture.get()) && GetSrvFromNiTex(bmat->normalTexture.get());
                            // A known torso with unfinished uploads still supplies collar geometry
                            // and source identity. Prefer a complete pair among eligible materials.
                            const int materialScore = score < 0 ? -1 : score + (complete ? 4096 : 0);
                            if (materialScore > bestBodyScore) {
                                bestBodyScore = materialScore;
                                out.primaryBodyGeom = geom;
                                out.primaryBodyProp = lp;
                            }
                        }
                    }
                }
            }
            return;
        }

        if (auto* node = obj->AsNode()) {
            metahead::forEachActiveChild(node, [&](RE::NiAVObject* ch) {
                HarvestUnifiedScene(ch, nextInFace, budget, bestBodyScore, pack, evalSt, prevSlot, out);
            });
        }
    }

    // Biped slot roots for worn solid headgear that must stay anchored on
    // `NPC Head [Head]` (never redirected onto `MH_AccSocket`, which would
    // lift the helmet along with `AlignVisor` and undo eye-slit alignment).
    static std::vector<RE::NiAVObject*> CollectHeadwearExclusionRoots(RE::Actor* actor) {
        std::vector<RE::NiAVObject*> roots;
        if (!actor) return roots;
        const auto& biped = actor->GetBiped(false);
        if (!biped) return roots;
        const auto* actor3D = actor->Get3D(false);
        for (auto index : {RE::BIPED_OBJECTS::kHead, RE::BIPED_OBJECTS::kHair, RE::BIPED_OBJECTS::kLongHair}) {
            if (!metahead_fw::IsHeadwearBipedSlotExcludedFromAccessorySocket(static_cast<std::uint32_t>(index))) continue;
            const auto& obj = biped->objects[index];
            auto* armor = obj.item ? obj.item->As<RE::TESObjectARMO>() : nullptr;
            if (!armor || !obj.addon || !obj.partClone) continue;
            const char* ed = armor->GetFormEditorID();
            if (ed && (ContainsCI(ed, "wig") || ContainsCI(ed, "collision") ||
                       ContainsCI(ed, "helper") || ContainsCI(ed, "virtual"))) continue;
            if (obj.partClone.get() == biped->root || obj.partClone.get() == actor3D) continue;
            if (std::find(roots.begin(), roots.end(), obj.partClone.get()) == roots.end()) {
                roots.push_back(obj.partClone.get());
            }
        }
        return roots;
    }

    static bool IsDescendantOfAnyRoot(const RE::NiAVObject* obj, const std::vector<RE::NiAVObject*>& roots) noexcept {
        if (!obj || roots.empty()) return false;
        const RE::NiAVObject* cur = obj;
        for (unsigned depth = 0; cur && depth < 32u; ++depth, cur = cur->parent) {
            for (const auto* root : roots) {
                if (cur == root) return true;
            }
        }
        return false;
    }

    // Biped slot roots are the worn armor's own third-person objects. Never traverse
    // the actor's entire skeleton (which also owns eyes, hair, body and other actors' FX).
    std::array<RE::NiPointer<RE::NiAVObject>,2> FindHeadwearMeshes(RE::Actor* actor) {
        std::array<RE::NiPointer<RE::NiAVObject>,2> roots{};
        const auto& biped = actor->GetBiped(false);
        if (!biped) return roots;
        for (auto index : {RE::BIPED_OBJECTS::kHead, RE::BIPED_OBJECTS::kHair}) {
            const auto& obj = biped->objects[index];
            auto* armor = obj.item ? obj.item->As<RE::TESObjectARMO>() : nullptr;
            if (!armor || !obj.addon || !obj.partClone || obj.partClone->GetAppCulled()) continue;
            // Helpers and SMP wigs can occupy slot 31. Only solid wearable headgear
            // with a rendered armor-addon mesh is a candidate.
            const char* ed = armor->GetFormEditorID();
            if (ed && (ContainsCI(ed, "wig") || ContainsCI(ed, "collision") ||
                       ContainsCI(ed, "helper") || ContainsCI(ed, "virtual"))) continue;
            if (obj.partClone.get() == biped->root || obj.partClone.get() == actor->Get3D(false)) continue;
            if (index == RE::BIPED_OBJECTS::kHair && roots[0] == obj.partClone) continue;
            roots[index] = obj.partClone;
        }
        return roots;
    }

    bool ReadHeadwearShell(RE::Actor* actor,const std::array<RE::NiPointer<RE::NiAVObject>,2>& roots,
        const agy_m3::CanonicalGeometryPack& pack, metahead_fw::HeadwearShell& shell) {
        shell.Prepare(pack);
        if (!shell.hasEyes) return true;
        auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
        if (!renderer) return false;
        RendererLockGuard drawLock(renderer);
        bool retry = false, hadGeometry = false;
        auto appendTriangles = [&](const RE::BSGraphics::TriShape* buf,const std::uint16_t* indices,
            unsigned count,unsigned vertices,const agy_m3::Mat4& frame,const std::uint16_t* remap,unsigned mapSize,bool rigid) {
            if (!count || !vertices || vertices > 65535) return;
            if (!buf || !indices || !buf->rawVertexData) { retry = true; return; }
            std::uint64_t desc = 0;
            std::memcpy(&desc,&buf->vertexDesc,sizeof(desc));
            const auto stride = (desc & 15u)*4u;
            if (stride < 16 || stride > 128 || !buf->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_VERTEX)) return;
            if (rigid && !metahead::hasSseHairPositions(desc)) return;
            const auto read = [&](unsigned i, agy_m3::Vec3& outPt) -> bool {
                agy_m3::Vec3 point{};
                std::memcpy(&point,buf->rawVertexData+i*stride,12);
                if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) return false;
                outPt = frame.TransformPoint(point);
                return true;
            };
            for (unsigned t=0; t<3u*count;t+=3) {
                unsigned ids[3] = {indices[t],indices[t+1],indices[t+2]};
                if (remap) {
                    if (*std::max_element(ids,ids+3) >= mapSize) continue;
                    for (auto& i : ids) i = remap[i];
                }
                if (*std::max_element(ids,ids+3) < vertices) {
                    agy_m3::Vec3 p0{}, p1{}, p2{};
                    if (read(ids[0], p0) && read(ids[1], p1) && read(ids[2], p2))
                        shell.Add(p0, p1, p2);
                }
            }
        };
        auto visit = [&](auto&& self, RE::NiAVObject* obj, unsigned depth) -> void {
            if (!obj || depth > 24 || obj->GetAppCulled()) return;
            if (auto* node = obj->AsNode()) {
                for (const auto& child : node->GetChildren()) self(self,child.get(),depth+1);
                return;
            }
            auto* geom = obj->AsGeometry();
            auto* tri = geom ? geom->AsTriShape() : nullptr;
            if (!tri) return;
            hadGeometry = true;
            auto& geo = geom->GetGeometryRuntimeData();
            if (geo.alphaProperty && metahead_fw::IsHeadwearAlphaBlended(geo.alphaProperty->alphaFlags)) return;
            auto skin = geo.skinInstance;
            if (!skin) {
                // Rigid custom headgear can be a child of a real head-bone socket.
                // Compose only the local path to this actor's head, including socket scale.
                auto* anchor = actor->GetNodeByName("NPC Head [Head]");
                RE::NiTransform toHead;
                auto* node = obj;
                for (unsigned i=0; node && node!=anchor && i<64; ++i,node=node->parent) toHead=node->local*toHead;
                if (!anchor || node!=anchor) return;
                const auto& counts = tri->GetTrishapeRuntimeData();
                appendTriangles(geo.rendererData,geo.rendererData ? geo.rendererData->rawIndexData : nullptr,
                    counts.triangleCount,counts.vertexCount,pack.restBones[2]*ToCoreMat4(toHead),nullptr,0,true);
                return;
            }
            SkinTryLockGuard lock(skin.get());
            if (!lock.acquired) { retry = true; return; }
            auto part = skin->skinPartition;
            if (!part || !skin->skinData || !skin->bones || !part->vertexCount || part->vertexCount > 65535 ||
                part->numPartitions > 64 || !part->numPartitions) return;
            if (skin->skinData->GetBoneCount() > skin->numMatrices) { retry=true; return; }
            agy_m3::Mat4 transform;
            bool bound = false;
            for (unsigned b=0; b<skin->skinData->GetBoneCount(); ++b) {
                auto* bone = skin->bones[b];
                if (bone && (bone->name == "NPC Head [Head]" ||
                    (bone->name == "MH_AccSocket" && bone->parent && bone->parent->name == "NPC Head [Head]"))) {
                    transform = pack.restBones[2] * ToCoreMat4(skin->skinData->GetBoneDataSkinToBone(b));
                    bound = true; break;
                }
            }
            if (!bound) return;
            for (unsigned pi=0;pi<part->numPartitions;++pi) {
                const auto& pt = part->partitions[pi];
                if (!pt.triangles || pt.strips) continue;
                const auto* buf = pt.buffData;
                const auto* global = buf ? buf->rawIndexData : nullptr;
                appendTriangles(buf,global ? global : pt.triList,pt.triangles,part->vertexCount,
                    transform,global ? nullptr : pt.vertexMap,pt.vertices,false);
            }
        };
        for (const auto& root : roots) visit(visit,root.get(),0);
        return hadGeometry && !retry;
    }

    bool ReadLiveBodyCollarInHeadSpace(
        RE::Actor* actor,
        const agy_m3::CanonicalGeometryPack& gpack,
        const std::vector<RE::BSGeometry*>& candidates,
        std::vector<agy_m3::Vec3>& outRingPos,
        std::vector<agy_m3::Vec3>& outInward,
        float (&outBodyUvScaleOffset)[4],
        std::uint64_t& outHash,
        std::string& outBodyName,
        bool allowTemplateUnallocatedMatrices = false,
        RE::BSGeometry** selectedSkin = nullptr,
        const RE::BGSTextureSet* record = nullptr, RE::BSGeometry* preferred = nullptr, bool* preferredBusy = nullptr,
        BodyTopologyCache* liveTopologies = nullptr,
        const LiveBodyTopology** outCustomUvTopology = nullptr)
    {
        outBodyUvScaleOffset[0] = 1.0f;
        outBodyUvScaleOffset[1] = 1.0f;
        outBodyUvScaleOffset[2] = 0.0f;
        outBodyUvScaleOffset[3] = 0.0f;
        if (outCustomUvTopology) *outCustomUvTopology = nullptr;

        if (liveTopologies) {
            // Release old outfit partitions before testing their replacements.
            std::erase_if(*liveTopologies, [&](const auto& entry) {
                return std::find(candidates.begin(), candidates.end(), entry.first) == candidates.end();
            });
        }
        if (candidates.empty()) return false;

        // CPU-only NiSkinPartition read (protected per-mesh by SkinTryLockGuard below):
        // never acquire BSGraphics::Renderer::lock here so steady-state polls never stall
        // behind Community Shaders / ENB render-thread GPU submission!

        for (RE::BSGeometry* g : candidates) {
            if (!g) continue;
            // Includes VFS templates, whose children do not pass through the
            // live scene harvest. An overlay can carry a perfect copy of the ring.
            auto* prop = g->lightingShaderProp_cast();
            if (!allowTemplateUnallocatedMatrices && !TorsoSkinMaterial(prop,record)) continue;
            using Flag = RE::BSShaderProperty::EShaderPropertyFlag;
            if (prop && prop->flags.any(Flag::kDecal, Flag::kDynamicDecal, Flag::kEnvMap, Flag::kRefraction, Flag::kTempRefraction)) continue;
            const auto* material = prop && prop->material && prop->material->GetType()==RE::BSShaderMaterial::Type::kLighting
                ? static_cast<RE::BSLightingShaderMaterialBase*>(prop->material) : nullptr;
            const auto* diffuse=material ? SkinMapName(*material,SkinMapSlot::kDiffuse,material->diffuseTexture) : "";
            if (!metahead_fw::IsGenuineTorsoSkinGeometry(g->name.empty() ? "" : g->name.c_str(),
                    diffuse, true, IsReceiverSkinMap(diffuse,record,SkinMapSlot::kDiffuse))) continue;
            if (!allowTemplateUnallocatedMatrices) {
                if (auto* ud = g->GetUserData(); ud != nullptr && ud != actor) continue;
            }
            auto skin = g->GetGeometryRuntimeData().skinInstance;
            if (!skin) continue;
            SkinTryLockGuard sLock(skin.get());
            if (!sLock.acquired) {
                if (g!=preferred) continue;
                if (preferredBusy) *preferredBusy=true;
                return false;
            }

            auto part = skin->skinPartition;
            auto data = skin->skinData;
            if (!part || !data || !skin->bones) continue;

            const std::uint32_t nv = part->vertexCount;
            const std::uint32_t nb = data->GetBoneCount();
            const std::uint32_t np = part->numPartitions;
            if (nv < 26u || nv > 65535u || nb == 0u || nb > 256u || np == 0u || np > 64u) continue;
            if (!allowTemplateUnallocatedMatrices && skin->numMatrices != nb) continue;

            bool foundSpn2 = false;
            agy_m3::Mat4 bodySpn2Bind{};
            for (std::uint32_t b = 0; b < nb; ++b) {
                RE::NiAVObject* bn = skin->bones[b];
                if (bn && bn->name.c_str() && std::strcmp(bn->name.c_str(), "NPC Spine2 [Spn2]") == 0) {
                    bodySpn2Bind = ToCoreMat4(data->GetBoneDataSkinToBone(b));
                    foundSpn2 = true;
                    break;
                }
            }
            if (!foundSpn2) continue;

            RE::BSGraphics::TriShape* vtxBuf = nullptr;
            for (std::uint32_t pi = 0; pi < np; ++pi) {
                if (part->partitions[pi].buffData && part->partitions[pi].buffData->rawVertexData) {
                    vtxBuf = part->partitions[pi].buffData;
                    break;
                }
            }
            if (!vtxBuf) continue;

            std::uint64_t desc0 = 0;
            std::memcpy(&desc0, &vtxBuf->vertexDesc, 8);
            const std::uint32_t stride = static_cast<std::uint32_t>((desc0 & 15u) * 4u);
            if (stride < 16u || stride > 128u) continue;

            std::array<metahead_fw::CollarPartitionIndices,64> indices{};
            bool validBuffers = true;
            for (std::uint32_t pi = 0; pi < np; ++pi) {
                const auto& pt = part->partitions[pi];
                if (!pt.triangles) continue;
                const auto* global = pt.buffData ? pt.buffData->rawIndexData : nullptr;
                if (pt.strips || (!global && !pt.triList)) {
                    validBuffers = false;
                    break;
                }
                indices[pi] = {global ? global : pt.triList, global ? nullptr : pt.vertexMap,
                    static_cast<std::size_t>(pt.triangles) * 3u, pt.vertices};
            }
            if (!validBuffers) continue;
            const std::span partitionIndices(indices.data(),np);
            const agy_m3::Mat4 M = gpack.headBindSpine2Inv * bodySpn2Bind;
            const auto* rawV = vtxBuf->rawVertexData;
            auto readPosHS = [&](std::uint32_t vi) noexcept -> agy_m3::Vec3 {
                agy_m3::Vec3 point{};
                std::memcpy(&point, rawV + static_cast<std::size_t>(vi) * stride, 12);
                return M.TransformPoint(point);
            };
            LiveBodyTopology scratch;
            auto& entry = liveTopologies ? (*liveTopologies)[g] : scratch;
            entry.owner = part;
            entry.collar.update(part.get(),rawV,nv,stride,M,partitionIndices,GetTickCount64(),readPosHS);
            const auto& topo = entry.collar.mesh;
            if (!topo.valid || topo.cycleVertices.size() < 12u) continue;

            const std::size_t ringN = topo.cycleVertices.size();
            outRingPos.resize(ringN);
            outInward.resize(ringN);

            std::uint64_t fnv = 14695981039346656037ull;
            auto hashFloat = [&](float x) noexcept {
                const auto q = static_cast<std::int32_t>(std::lround(x * 4096.0f));
                const auto u = static_cast<std::uint32_t>(q);
                for (int b = 0; b < 4; ++b) {
                    fnv ^= static_cast<std::uint64_t>((u >> (b * 8)) & 0xFFu);
                    fnv *= 1099511628211ull;
                }
            };

            for (std::size_t i = 0; i < ringN; ++i) {
                const agy_m3::Vec3 colP = readPosHS(topo.cycleVertices[i]);
                outRingPos[i] = colP;
                hashFloat(colP.x); hashFloat(colP.y); hashFloat(colP.z);

                agy_m3::Vec3 acc{};
                const auto& nbs = topo.interiorNeighbors[i];
                for (std::uint16_t nbIdx : nbs) acc += readPosHS(nbIdx);
                outInward[i] = !nbs.empty() ? (acc * (1.0f / static_cast<float>(nbs.size())) - colP) : agy_m3::Vec3{};
                hashFloat(outInward[i].x); hashFloat(outInward[i].y); hashFloat(outInward[i].z);
            }
            // Reject non-anatomical collars (e.g. neck-zapped outfits or armor gorget cutouts) so `gpack.collarHeadRest` stays pristine!
            if (!metahead_fw::IsAnatomicalCollarRingValid(outRingPos, gpack.collarHeadRest)) {
                outRingPos.clear();
                outInward.clear();
                continue;
            }

            // Guard against non-torso high-neck ornaments/chokers weighted primarily to `Head` instead of torso/collar bones
            // + read live collar `half2` UVs (`VA_TEXCOORD0`). Cached per collar topology revision to eliminate per-poll
            // `std::vector` heap allocations and repeated skin-weight/UV scans on settled crowd NPCs!
            const std::uint64_t topoRev = entry.collar.revision();
            if (entry.validatedRevision != topoRev) {
                bool torsoOk = true;
                if (vtxBuf->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_SKINNED)) {
                    const std::uint32_t skinOff = vtxBuf->vertexDesc.GetAttributeOffset(RE::BSGraphics::Vertex::VA_SKINNING);
                    if (skinOff + 12u <= stride && np > 0u) {
                        using Role = metahead_fw::CollarBoneRole;
                        std::array<Role, 256> roles{};
                        bool foundAnyTorsoBone = false;
                        for (std::uint32_t b = 0; b < nb; ++b) {
                            RE::NiAVObject* bn = skin->bones[b];
                            const char* bnm = (bn && bn->name.c_str()) ? bn->name.c_str() : "";
                            if (ContainsCI(bnm, "Spine2") || ContainsCI(bnm, "Spine1") ||
                                ContainsCI(bnm, "Neck") || ContainsCI(bnm, "Clavicle") ||
                                ContainsCI(bnm, "Spn2") || ContainsCI(bnm, "Spn1"))
                            {
                                roles[b] = Role::torso;
                                foundAnyTorsoBone = true;
                            } else if (ContainsCI(bnm, "Head")) {
                                roles[b] = Role::head;
                            }
                        }
                        if (foundAnyTorsoBone) {
                            const auto weights = metahead_fw::ReadPackedCollarWeights(topo.cycleVertices,
                                std::span<const Role>(roles.data(), nb),
                                [&](std::uint16_t v) { return rawV + static_cast<std::size_t>(v) * stride + skinOff; },
                                metahead_fw::HalfBitsToFloat16);
                            torsoOk = weights.supportsTorso();
                        }
                    }
                }
                entry.torsoWeightsValid = torsoOk;
                entry.hasCachedUv = false;
                entry.hasCustomCollarUv = false;
                entry.customBotBodyUV.clear();
                entry.customTopBodyUV.clear();
                entry.customUvHash = 0u;
                entry.cachedUvScaleOffset[0] = 1.0f;
                entry.cachedUvScaleOffset[1] = 1.0f;
                entry.cachedUvScaleOffset[2] = 0.0f;
                entry.cachedUvScaleOffset[3] = 0.0f;
                if (torsoOk && vtxBuf->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_UV)) {
                    const std::uint32_t uvOff = vtxBuf->vertexDesc.GetAttributeOffset(RE::BSGraphics::Vertex::VA_TEXCOORD0);
                    if (uvOff + 4u <= stride) {
                        auto readUv = [&](std::uint32_t vi) noexcept -> std::pair<float, float> {
                            std::uint16_t hu = 0u, hv_u16 = 0u;
                            const std::uint8_t* pUv = rawV + static_cast<std::size_t>(vi) * stride + uvOff;
                            std::memcpy(&hu,     pUv + 0u, 2u);
                            std::memcpy(&hv_u16, pUv + 2u, 2u);
                            return { metahead_fw::HalfBitsToFloat16(hu), metahead_fw::HalfBitsToFloat16(hv_u16) };
                        };
                        std::vector<std::pair<float, float>> liveCollarUVs(ringN);
                        for (std::size_t i = 0; i < ringN; ++i) {
                            liveCollarUVs[i] = readUv(topo.cycleVertices[i]);
                        }
                        if (metahead_fw::IsSingleChartCollarUV(liveCollarUVs)) {
                            metahead_fw::ComputeLiveCollarUvScaleOffset(liveCollarUVs, entry.cachedUvScaleOffset);
                            entry.hasCachedUv = true;
                        } else {
                            // Multi-chart split-UV body (e.g. UBE 2.0 or custom split-UV armor/torso):
                            // build exact 2048-column triangle-consistent collar rim + inward UV tables!
                            auto forEachTri = [&](auto&& emitTri) {
                                for (const auto& piSpan : partitionIndices) {
                                    if (!piSpan.indices || piSpan.count < 3u) continue;
                                    for (std::size_t j = 0; j + 2u < piSpan.count; j += 3u) {
                                        std::uint16_t a = piSpan.indices[j + 0u];
                                        std::uint16_t b = piSpan.indices[j + 1u];
                                        std::uint16_t c = piSpan.indices[j + 2u];
                                        if (piSpan.vertexMap) {
                                            if (a >= piSpan.localVertices || b >= piSpan.localVertices || c >= piSpan.localVertices) continue;
                                            a = piSpan.vertexMap[a];
                                            b = piSpan.vertexMap[b];
                                            c = piSpan.vertexMap[c];
                                        }
                                        emitTri(a, b, c);
                                    }
                                }
                            };
                            if (metahead_fw::BuildMultiChartCollarUvTables(
                                    nv, topo.cycleVertices, readPosHS, readUv, forEachTri,
                                    entry.customBotBodyUV, entry.customTopBodyUV, entry.customUvHash, 2048u))
                            {
                                entry.hasCustomCollarUv = true;
                                entry.hasCachedUv = true;
                            }
                        }
                    }
                }
                entry.validatedRevision = topoRev;
            }
            if (!entry.torsoWeightsValid) {
                outRingPos.clear();
                outInward.clear();
                continue;
            }
            if (entry.hasCachedUv) {
                for (int k = 0; k < 4; ++k) outBodyUvScaleOffset[k] = entry.cachedUvScaleOffset[k];
            }
            if (outCustomUvTopology && liveTopologies && entry.hasCustomCollarUv) {
                *outCustomUvTopology = &entry;
            }

            outHash = fnv;
            outBodyName = g->name.c_str() ? g->name.c_str() : "Body";
            if (selectedSkin) *selectedSkin = g;
            return true;
        }
        return false;
    }

    static void CollectAllBSGeometryInTree(RE::NiAVObject* obj, std::vector<RE::BSGeometry*>& out, unsigned& budget, unsigned depth = 0) {
        if (!obj || budget == 0 || depth > 64) return;
        --budget;
        if (auto* g = obj->AsGeometry()) {
            out.push_back(g);
            return;
        }
        if (auto* n = obj->AsNode()) {
            metahead::forEachActiveChild(n, [&](RE::NiAVObject* child) {
                CollectAllBSGeometryInTree(child, out, budget, depth + 1);
            });
        }
    }

    const CachedNakedBodyCollarPair& BodyTemplateLocked(
        RE::Actor* actor,
        std::string_view packId,
        const RE::BGSTextureSet* skinRecord,
        const agy_m3::CanonicalGeometryPack& gpack, std::string_view wornModel = {})
    {
        RE::TESNPC* npc = actor->GetActorBase();
        RE::TESRace* race = actor->GetRace();
        if (!race && npc) race = npc->race;
        const bool isMale = npc ? (npc->GetSex() == RE::SEX::kMale) : false;
        const auto sexIdx = isMale ? RE::SEXES::kMale : RE::SEXES::kFemale;

        std::string modelPath = isMale
            ? "Actors\\Character\\Character Assets\\MaleBody_1.nif"
            : "Actors\\Character\\Character Assets\\FemaleBody_1.nif";

        RE::TESObjectARMO* skinArmo = (npc && npc->skin) ? npc->skin : (race ? race->skin : nullptr);
        if (!wornModel.empty()) modelPath = wornModel;
        else if (skinArmo && race) {
            RE::TESObjectARMA* bestArma = skinArmo->GetArmorAddonByMask(race, RE::BGSBipedObjectForm::BipedObjectSlot::kBody);
            if (!bestArma) {
                for (RE::TESObjectARMA* arma : skinArmo->armorAddons) {
                    if (arma && arma->HasPartOf(RE::BGSBipedObjectForm::BipedObjectSlot::kBody) && arma->IsValidRace(race)) {
                        bestArma = arma;
                        break;
                    }
                }
            }
            if (bestArma) {
                if (const char* m = bestArma->bipedModels[sexIdx].GetModel(); m && *m) {
                    modelPath = m;
                }
            }
        }

        std::string normModel = modelPath;
        for (char& c : normModel) {
            if (c == '/') c = '\\';
        }
        std::string lowerModel = normModel;
        for (char& c : lowerModel) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (lowerModel.rfind("meshes\\", 0) == 0) {
            normModel = normModel.substr(7);
            lowerModel = lowerModel.substr(7);
        }

        std::string path0 = normModel;
        std::string path1 = normModel;
        if (lowerModel.size() > 6 && (lowerModel.ends_with("_1.nif") || lowerModel.ends_with("_0.nif"))) {
            const std::string stem = normModel.substr(0, normModel.size() - 6);
            path0 = stem + "_0.nif";
            path1 = stem + "_1.nif";
        }

        const auto cacheKey = metahead::nakedCollarCacheKey(wornModel.empty() ? lowerModel : "worn:" + lowerModel,skinRecord ? skinRecord->GetFormID() : 0u,packId);
        auto& cached = vfsBodyCollarCache[cacheKey];
        const auto now=GetTickCount64();
        if (!cached.attempted || (cached.retryMissingModelAt && now>=cached.retryMissingModelAt)) {
            CachedNakedBodyCollarPair entry;
            entry.attempted = true;
            auto extractFromVfsNif = [&](const std::string& relNif,
                                         std::array<agy_m3::Vec3, 26>& dstCollar,
                                         std::array<agy_m3::Vec3, 26>& dstInward,
                                         float (&dstUv)[4], CachedNakedBodyCollarPair::Surface& surface) -> bool
            {
                RE::BSModelDB::DBTraits::ArgsType args{};
                args.LODmult = 0;
                args.texLoadLevel = 0;
                args.postProcess = true;
                RE::NiPointer<RE::NiNode> rootNode;
                auto errCode = RE::BSModelDB::Demand(relNif.c_str(), rootNode, args);
                if (errCode != RE::BSResource::ErrorCode::kNone || !rootNode) {
                    const std::string withPrefix = "Meshes\\" + relNif;
                    errCode = RE::BSModelDB::Demand(withPrefix.c_str(), rootNode, args);
                }
                if (errCode != RE::BSResource::ErrorCode::kNone || !rootNode) {
                    entry.retryMissingModelAt=now+metahead::MissingSkinPaths::retryMs;
                    return false;
                }
                std::vector<RE::BSGeometry*> geoms;
                unsigned budget = 2048;
                CollectAllBSGeometryInTree(rootNode.get(), geoms, budget);
                std::vector<agy_m3::Vec3> ringPos, inward;
                std::uint64_t tmpHash = 0;
                std::string tmpName;
                RE::BSGeometry* ringShape = nullptr;
                if (!wornModel.empty()) {
                    // Equipment can contain steel, collision shells and straps with open boundaries.
                    std::erase_if(geoms, [&](auto* g) { return !TorsoSkinMaterial(g->lightingShaderProp_cast(), skinRecord); });
                }
                const bool hasRing = ReadLiveBodyCollarInHeadSpace(
                    nullptr, gpack, geoms, ringPos, inward, dstUv, tmpHash, tmpName, true, &ringShape, skinRecord);
                int bestScore = -1;
                for (auto* geom : geoms) {
                    auto* prop = geom->lightingShaderProp_cast();
                    auto* mat = TorsoSkinMaterial(prop,skinRecord);
                    const auto* diffuse = mat ? SkinMapName(*mat,SkinMapSlot::kDiffuse,mat->diffuseTexture) : "";
                    const bool recorded = IsReceiverSkinMap(diffuse,skinRecord,SkinMapSlot::kDiffuse);
                    const std::string_view node = geom->name.empty() ? "" : geom->name.c_str();
                    auto* tri = geom->AsTriShape();
                    const int score = metahead_fw::NakedModelSkinScore(node,diffuse,tri ? tri->GetTrishapeRuntimeData().vertexCount : 0,
                        geom->GetGeometryRuntimeData().skinInstance.get()!=nullptr,mat!=nullptr,geom==ringShape,recorded);
                    if (score <= bestScore) continue;
                    bestScore = score;
                    surface.lighting.valid = metahead::copyTorsoLighting(*mat,surface.lighting);
                    surface.lighting.flags=ReceiverLightingFlags::Read(prop);
                    surface.lighting.flags.assumeEquippedCharacterLighting();
                    surface.diffuse = diffuse;
                    surface.companions=DeclaredSkinCompanions(mat->textureSet.get());
                    surface.normal = SkinMapName(*mat,SkinMapSlot::kNormal,mat->normalTexture);
                    surface.gloss = SkinMapName(*mat,SkinMapSlot::kSpecular,mat->specularBackLightingTexture);
                    surface.soft = SkinMapName(*mat,SkinMapSlot::kSubsurfaceTint,mat->rimSoftLightingTexture);
                    surface.modelSpaceNormals = prop->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kModelSpaceNormals);
                }
                if (!hasRing) return false;
                bool exact26 = false;
                agy_m3::MatchOrResampleCollar26(
                    ringPos, inward, gpack.collarHeadRest, gpack.collarAngles, dstCollar, dstInward, exact26);
                return true;
            };

            float uv0[4]{ 1.0f, 1.0f, 0.0f, 0.0f };
            float uv1[4]{ 1.0f, 1.0f, 0.0f, 0.0f };
            CachedNakedBodyCollarPair::Surface surface0, surface1;
            const bool ok1 = extractFromVfsNif(path1, entry.collar1, entry.inward1, uv1, surface1);
            bool ok0 = false;
            if (path0 == path1) {
                if (ok1) {
                    entry.collar0 = entry.collar1;
                    entry.inward0 = entry.inward1;
                    for (int k = 0; k < 4; ++k) uv0[k] = uv1[k];
                    ok0 = true;
                }
            } else {
                ok0 = extractFromVfsNif(path0, entry.collar0, entry.inward0, uv0, surface0);
            }
            // Skin lighting is authored on the model referenced by the add-on.
            // Skyrim blends vertex positions across weights, not these shader fields.
            if (surface0.lighting.valid && (lowerModel.ends_with("_0.nif") || !surface1.lighting.valid))
                entry.surface = std::move(surface0);
            else entry.surface = std::move(surface1);
            if (ok0 && ok1) {
                for (int k = 0; k < 4; ++k) entry.uvScaleOffset[k] = uv1[k];
                entry.valid = true;
            } else if (ok1 && wornModel.empty()) {
                entry.collar0 = entry.collar1;
                entry.inward0 = entry.inward1;
                for (int k = 0; k < 4; ++k) entry.uvScaleOffset[k] = uv1[k];
                entry.valid = true;
            } else if (ok0 && wornModel.empty()) {
                entry.collar1 = entry.collar0;
                entry.inward1 = entry.inward0;
                for (int k = 0; k < 4; ++k) entry.uvScaleOffset[k] = uv0[k];
                entry.valid = true;
            }
            if (!entry.valid && entry.retryMissingModelAt && cached.valid)
                cached.retryMissingModelAt=entry.retryMissingModelAt;
            else
                cached=std::move(entry);
        }

        return cached;
    }

    bool ResolveVfsBodyCollarAtWeightLocked(
        RE::Actor* actor, std::string_view packId, const RE::BGSTextureSet* skinRecord,
        const agy_m3::CanonicalGeometryPack& gpack, float actorWeight01,
        std::array<agy_m3::Vec3, 26>& outCollar26, std::array<agy_m3::Vec3, 26>& outInward26,
        float (&outUvScaleOffset)[4], std::uint64_t& outHash, std::string& outBodyName, std::string_view wornModel = {})
    {
        if (!actor) return false;
        const auto& entry = BodyTemplateLocked(actor,packId,skinRecord,gpack,wornModel);
        if (!entry.valid) return false;

        const float w = std::clamp(actorWeight01, 0.0f, 1.0f);
        const float w0 = 1.0f - w;
        std::uint64_t fnv = 14695981039346656037ull;
        auto hashFloat = [&](float x) noexcept {
            const auto q = static_cast<std::int32_t>(std::lround(x * 4096.0f));
            const auto u = static_cast<std::uint32_t>(q);
            for (int b = 0; b < 4; ++b) {
                fnv ^= static_cast<std::uint64_t>((u >> (b * 8)) & 0xFFu);
                fnv *= 1099511628211ull;
            }
        };
        for (std::size_t i = 0; i < 26u; ++i) {
            outCollar26[i] = entry.collar0[i] * w0 + entry.collar1[i] * w;
            outInward26[i] = entry.inward0[i] * w0 + entry.inward1[i] * w;
            hashFloat(outCollar26[i].x); hashFloat(outCollar26[i].y); hashFloat(outCollar26[i].z);
            hashFloat(outInward26[i].x); hashFloat(outInward26[i].y); hashFloat(outInward26[i].z);
        }
        for (int k = 0; k < 4; ++k) outUvScaleOffset[k] = entry.uvScaleOffset[k];
        outHash = fnv;
        const auto* npc = actor->GetActorBase();
        outBodyName = !wornModel.empty() ? std::string(wornModel) :
            npc && npc->GetSex()==RE::SEX::kMale ? "VfsNakedMaleBody" : "VfsNakedFemaleBody";
        return true;
    }

    static bool ApplyDualWriteToPart(
        RE::BSDynamicTriShape* dyn,
        const std::vector<agy_m3::Vec3>& targetBase,
        std::vector<agy_m3::Vec3>& ioOrigSnapshot,
        std::vector<agy_m3::Vec3>& ioPrevApplied,
        bool& ioHasOrig,
        std::span<const std::int16_t> fittedClasses = {})
    {
        if (!dyn) return false;
        // Share the overlay lock until the base + draw stream transaction commits.
        RE::BSSpinLockGuard muscleLock(g_neckMuscleLock);
        DynamicNeckMuscleSlot* neckSlot=nullptr;
        for (auto& [id,slot]:g_neckScene.active)
            if (slot.shape.get()==dyn) { neckSlot=&slot; StripNeckPositions(slot); slot.stream.clearDrawn(); break; }
        const std::size_t nv = targetBase.size();
        if (dyn->GetTrishapeRuntimeData().vertexCount != nv) return false;

        auto* morphExtra = FindBaseMorphExtraData(dyn);
        auto& rt = dyn->GetDynamicTrishapeRuntimeData();
        RE::BSSpinLockGuard dynLock(rt.lock);

        if (!rt.dynamicData || rt.dataSize < nv * 16u) return false;
        float* dynF4 = static_cast<float*>(rt.dynamicData);

        if (!ioHasOrig || ioOrigSnapshot.size() != nv) {
            ioOrigSnapshot.resize(nv);
            if (morphExtra && morphExtra->vertexData && morphExtra->vertexCount == nv) {
                for (std::size_t v = 0; v < nv; ++v) {
                    ioOrigSnapshot[v] = { morphExtra->vertexData[v].x, morphExtra->vertexData[v].y, morphExtra->vertexData[v].z };
                }
            } else {
                for (std::size_t v = 0; v < nv; ++v) {
                    ioOrigSnapshot[v] = { dynF4[v * 4 + 0], dynF4[v * 4 + 1], dynF4[v * 4 + 2] };
                }
            }
            ioPrevApplied = ioOrigSnapshot;
            ioHasOrig = true;
        }
        if (ioPrevApplied.size() != nv) ioPrevApplied = ioOrigSnapshot;

        const bool hasNeutral=morphExtra && morphExtra->vertexData && morphExtra->vertexCount==nv;
        if (neckSlot && !fittedClasses.empty() && !neckSlot->fittedCollar.rim.empty()) {
            const bool reset=hasNeutral && neckSlot->fittedCollar.repairNeutral(morphExtra->vertexData);
            neckSlot->fittedCollar.repairDraw(dynF4,reset);
        }
        float maxRadSq = 0.0f;
        agy_m3::Vec3 bCenter{};
        if (nv > 0u) {
            double sx = 0.0, sy = 0.0, sz = 0.0;
            for (std::size_t v = 0; v < nv; ++v) {
                // FaceGen can rebuild just part of the base when equipment
                // changes. Preserve this vertex's current expression displacement.
                auto neutral=ioPrevApplied[v];
                if (hasNeutral) {
                    auto& current=morphExtra->vertexData[v];
                    neutral={current.x,current.y,current.z};
                    current={targetBase[v].x,targetBase[v].y,targetBase[v].z};
                }
                const agy_m3::Vec3 drawn{dynF4[v*4],dynF4[v*4+1],dynF4[v*4+2]};
                // A refreshed neutral can coexist with a draw stream still at
                // the last fit. Reapplying the offset would double the fit.
                const auto fitted=neckSlot ? metahead_fw::FittedCollar::retarget(drawn,neutral,ioPrevApplied[v],targetBase[v],ioOrigSnapshot[v]) :
                    agy_m3::RetargetNeutralVertex(drawn,neutral,targetBase[v]);
                dynF4[v*4]=fitted.x;
                dynF4[v*4+1]=fitted.y;
                dynF4[v*4+2]=fitted.z;
                sx += targetBase[v].x;
                sy += targetBase[v].y;
                sz += targetBase[v].z;
            }
            const float invNv = 1.0f / static_cast<float>(nv);
            bCenter = { static_cast<float>(sx) * invNv, static_cast<float>(sy) * invNv, static_cast<float>(sz) * invNv };
            for (std::size_t v = 0; v < nv; ++v) {
                const float dx = targetBase[v].x - bCenter.x;
                const float dy = targetBase[v].y - bCenter.y;
                const float dz = targetBase[v].z - bCenter.z;
                maxRadSq = std::max(maxRadSq, dx * dx + dy * dy + dz * dz);
            }
        }
        if (neckSlot) {
            neckSlot->fittedCollar.bind(fittedClasses,ioOrigSnapshot,targetBase);
            if (!neckSlot->fittedCollar.rim.empty()) neckSlot->fittedCollar.repairDraw(dynF4,false);
        }
        ioPrevApplied = targetBase;
        rt.frameCount = 0;
        const float safeRadius = std::sqrt(maxRadSq) + 4.0f;
        auto& md = dyn->GetModelData();
        if (md.modelBound.radius < safeRadius) {
            md.modelBound.radius = safeRadius;
        }
        if (dyn->worldBound.radius < safeRadius) {
            dyn->worldBound.radius = safeRadius;
        }
        return true;
    }

    static bool EnsureExternalHairOrigSnapshot(ExternalHairShapeState& eh) {
        if (eh.dynShape) {
            const std::size_t nv = eh.dynShape->GetTrishapeRuntimeData().vertexCount;
            if (nv == 0u) return false;
            if (eh.hasOrig && eh.origBase.size() == nv) return true;
            std::vector<agy_m3::Vec3> snapOrig(nv);
            auto* mEx = FindBaseMorphExtraData(eh.dynShape);
            auto& rt = eh.dynShape->GetDynamicTrishapeRuntimeData();
            if (auto* fmd=GetHeadPartSource(eh.dynShape); fmd && fmd->m_model && fmd->m_model->modelMeshData) {
                if (auto* source=AuthoredHairShape(fmd->m_model->modelMeshData->faceNode.get(),eh.dynShape->name)) {
                    if (auto* dyn=source->AsDynamicTriShape(); dyn && rt.dynamicData &&
                        rt.dynamicData==dyn->GetDynamicTrishapeRuntimeData().dynamicData) return false;
                    if (auto* donor=FindBaseMorphExtraData(source); donor && mEx && donor->vertexData==mEx->vertexData)
                        eh.writeMorphBase=false;
                }
            }
            bool gotSnap = false;
            {
                RE::BSSpinLockGuard dl(rt.lock);
                if (mEx && mEx->vertexData && mEx->vertexCount == nv) {
                    for (std::size_t v = 0; v < nv; ++v) {
                        snapOrig[v] = { mEx->vertexData[v].x, mEx->vertexData[v].y, mEx->vertexData[v].z };
                    }
                    gotSnap = true;
                } else if (rt.dynamicData && rt.dataSize >= nv * 16u) {
                    const float* f4 = static_cast<const float*>(rt.dynamicData);
                    for (std::size_t v = 0; v < nv; ++v) {
                        snapOrig[v] = { f4[v * 4 + 0], f4[v * 4 + 1], f4[v * 4 + 2] };
                    }
                    gotSnap = true;
                }
            }
            if (!gotSnap) return false;
            eh.origBase = std::move(snapOrig);
            eh.hasOrig = true;
            return true;
        }

        if (!eh.triShape) return false;
        if (eh.hasOrig && eh.partition) return true;
        auto* renderer=RE::BSGraphics::Renderer::GetSingleton();
        if (!renderer) return false;
        RendererLockGuard renderLock(renderer);
        auto* dev=reinterpret_cast<ID3D11Device*>(renderer->GetRuntimeData().forwarder);
        auto* ctx=reinterpret_cast<ID3D11DeviceContext*>(renderer->GetRuntimeData().context);
        auto skin=eh.triShape->GetGeometryRuntimeData().skinInstance;
        if (!dev || !ctx || !skin || !skin->skinPartition) return false;
        SkinTryLockGuard skinLock(skin.get());
        if (!skinLock.acquired) return false;

        auto state=std::make_unique<PrivateHairPartition>();
        state->skin=skin;
        state->original=skin->skinPartition;
        const auto& src=*state->original;
        if (!src.numPartitions || !src.vertexCount || src.vertexCount>65535) return false;
        RE::NiPointer<RE::NiObject> copy;
        state->original->CreateDeepCopy(copy);
        if (!copy || copy.get()==state->original.get() || copy->GetRTTI()!=src.GetRTTI()) return false;
        state->fitted.reset(static_cast<RE::NiSkinPartition*>(copy.get()));
        auto& dst=*state->fitted;
        if (dst.numPartitions!=src.numPartitions || dst.vertexCount!=src.vertexCount ||
            &dst.partitions[0]==&src.partitions[0]) return false;
        std::vector<agy_m3::Vec3> verts;
        for (std::uint32_t i=0;i<src.numPartitions;++i) {
            auto* donor=src.partitions[i].buffData;
            auto* local=dst.partitions[i].buffData;
            if (!donor || !local || !donor->vertexBuffer || !local->indexBuffer ||
                (donor->rawVertexData && !local->rawVertexData)) return false;
            for (std::uint32_t j=0;j<src.numPartitions;++j) {
                auto* other=src.partitions[j].buffData;
                if (other && (other==local || (local->rawVertexData && local->rawVertexData==other->rawVertexData))) return false;
            }
            if (std::any_of(state->streams.begin(),state->streams.end(),
                [&](const auto& stream){return stream.shape==local;})) continue;
            std::uint64_t desc{}, localDesc{};
            std::memcpy(&desc,&donor->vertexDesc,sizeof(desc));
            std::memcpy(&localDesc,&local->vertexDesc,sizeof(localDesc));
            if (!metahead::hasSseHairPositions(desc) || desc!=localDesc) return false;
            const auto stride=static_cast<std::uint32_t>((desc&15u)*4u);
            const auto bytes=src.vertexCount*stride;
            auto* vb=reinterpret_cast<ID3D11Buffer*>(donor->vertexBuffer);
            D3D11_BUFFER_DESC gpu{};
            vb->GetDesc(&gpu);
            if (gpu.ByteWidth<bytes) return false;
            auto& stream=state->streams.emplace_back();
            stream.shape=local;
            stream.stride=stride;
            stream.firstVertex=verts.size();
            stream.rest.resize(bytes);
            if (donor->rawVertexData) {
                std::memcpy(stream.rest.data(),donor->rawVertexData,bytes);
            } else {
                D3D11_BUFFER_DESC staging{};
                staging.ByteWidth=gpu.ByteWidth;
                staging.Usage=D3D11_USAGE_STAGING;
                staging.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
                ComPtr<ID3D11Buffer> readable;
                if (FAILED(dev->CreateBuffer(&staging,nullptr,readable.GetAddressOf()))) return false;
                ctx->CopyResource(readable.Get(),vb);
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (FAILED(ctx->Map(readable.Get(),0,D3D11_MAP_READ,0,&mapped))) return false;
                std::memcpy(stream.rest.data(),mapped.pData,bytes);
                ctx->Unmap(readable.Get(),0);
            }
            for (std::uint32_t v=0;v<src.vertexCount;++v) {
                auto& point=verts.emplace_back();
                if (!metahead::readSseHairPosition(stream.rest.data()+v*stride,point)) return false;
            }
            stream.firstVertex=metahead::internHairSurface(verts,stream.firstVertex);
            D3D11_BUFFER_DESC own{};
            own.ByteWidth=bytes;
            own.Usage=D3D11_USAGE_DEFAULT;
            own.BindFlags=D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA init{};
            init.pSysMem=stream.rest.data();
            ComPtr<ID3D11Buffer> fittedVB;
            if (FAILED(dev->CreateBuffer(&own,&init,fittedVB.GetAddressOf()))) return false;
            // NiObject's deep copy can retain a reference to the original COM buffer.
            // Only the private engine-owned draw record receives our new stream.
            if (local->vertexBuffer) reinterpret_cast<ID3D11Buffer*>(local->vertexBuffer)->Release();
            local->vertexBuffer=reinterpret_cast<RE::ID3D11Buffer*>(fittedVB.Detach());
        }
        eh.origBase=std::move(verts);
        eh.partition=std::move(state);
        eh.hasOrig=true;
        return true;
    }

    // Hair positions have no face-expression deltas. Always write the absolute
    // fitted position from the immutable rest stream, including XYZ at the
    // head-weighted roots. The fourth float belongs to the packed tangent.
    static void PublishHairStream(ExternalHairShapeState& part,
        const std::vector<agy_m3::Vec3>& positions, ID3D11DeviceContext* ctx)
    {
        if (part.dynShape) {
            auto* dyn=part.dynShape;
            auto& rt=dyn->GetDynamicTrishapeRuntimeData();
            auto* out=static_cast<float*>(rt.dynamicData);
            auto* base=FindBaseMorphExtraData(dyn);
            const bool hasBase=part.writeMorphBase && base && base->vertexData && base->vertexCount==positions.size();
            auto& bound=dyn->GetModelData().modelBound;
            float radiusSq=0;
            for (std::size_t i=0;i<positions.size();++i) {
                const auto& p=positions[i];
                out[4*i]=p.x; out[4*i+1]=p.y; out[4*i+2]=p.z;
                if (hasBase) base->vertexData[i]={p.x,p.y,p.z};
                const float x=p.x-bound.center.x,y=p.y-bound.center.y,z=p.z-bound.center.z;
                radiusSq=std::max(radiusSq,x*x+y*y+z*z);
            }
            bound.radius=std::max(bound.radius,std::sqrt(radiusSq)+0.1f);
            rt.frameCount=0;
            return;
        }
        auto& state=*part.partition;
        for (const auto& stream:state.streams) {
            auto data=stream.rest;
            for (std::size_t i=0;i<data.size()/stream.stride;++i)
                metahead::writeSseHairPosition(data.data()+i*stream.stride,positions[stream.firstVertex+i]);
            if (stream.shape->rawVertexData) std::memcpy(stream.shape->rawVertexData,data.data(),data.size());
            ctx->UpdateSubresource(reinterpret_cast<ID3D11Buffer*>(stream.shape->vertexBuffer),0,nullptr,data.data(),0,0);
        }
        state.skin->skinPartition=state.fitted;
    }

    static const std::shared_ptr<const metahead_fw::ExternalHairContact>& NeutralExternalContact(
            const metahead_fw::LoadedHeadPack& receiver) {
        if (!receiver.externalHairContact && !receiver.geomPack.parts.empty())
            receiver.externalHairContact=metahead_fw::ExternalHairContact::build(
                receiver.geomPack.parts.front().restPos,receiver.cranialTriangles,receiver.lowerHairContactTriangles);
        return receiver.externalHairContact;
    }

    // Hidden head shells sometimes have CPU data only. Keep the donor's bounds,
    // indices, partitions, weights and all body-space helpers. FSMP reads the
    // first partition's vertex stream and triangle indices from all partitions.
    static bool MountExternalHeadShell(RE::BSGeometry* shape,const agy_m3::Mat4& toFace,const agy_m3::Mat4& toMesh,
            const metahead_fw::ExternalHairContact& contact,std::span<const float> influence) {
        auto skin=shape->GetGeometryRuntimeData().skinInstance;
        if (!skin || !skin->skinPartition) return false;
        SkinTryLockGuard lock(skin.get());
        if (!lock.acquired) return false;
        auto source=skin->skinPartition;
        if (!source->numPartitions || !source->vertexCount || source->vertexCount>65535) return false;
        if (!influence.empty() && influence.size()!=source->vertexCount) return false;
        auto* src=source->partitions[0].buffData;
        if (!src || !src->rawVertexData) return false;
        const auto desc=std::bit_cast<std::uint64_t>(source->partitions[0].vertexDesc);
        const unsigned stride=static_cast<unsigned>((desc&15u)*4u);
        if (!metahead::hasSseHairPositions(desc) || desc!=std::bit_cast<std::uint64_t>(src->vertexDesc)) return false;
        std::vector<agy_m3::Vec3> points(source->vertexCount);
        bool changed=false;
        for (unsigned i=0;i<points.size();++i) {
            agy_m3::Vec3 p;
            if (!metahead::readSseHairPosition(src->rawVertexData+i*stride,p)) return false;
            const auto v=toFace.TransformPoint(p);
            const auto q=v+(contact.outside(v,true)-v)*(influence.empty() ? 1.f : influence[i]);
            points[i]=agy_m3::Dot(q-v,q-v)>1.e-10f ? toMesh.TransformPoint(q) : p;
            if (!std::isfinite(points[i].x+points[i].y+points[i].z)) return false;
            changed|=agy_m3::Dot(points[i]-p,points[i]-p)>1.e-10f;
        }
        if (!changed) return true;
        RE::NiPointer<RE::NiObject> cloned;
        source->CreateDeepCopy(cloned);
        if (!cloned || cloned.get()==source.get() || cloned->GetRTTI()!=source->GetRTTI()) return false;
        auto* copy=static_cast<RE::NiSkinPartition*>(cloned.get());
        if (copy->numPartitions!=source->numPartitions || copy->vertexCount!=source->vertexCount) return false;
        auto* dst=copy->partitions[0].buffData;
        if (!dst || !dst->rawVertexData || std::bit_cast<std::uint64_t>(dst->vertexDesc)!=desc) return false;
        for (unsigned i=0;i<source->numPartitions;++i) {
            const auto* donor=source->partitions[i].buffData;
            if (donor && (donor==dst || dst->rawVertexData==donor->rawVertexData)) return false;
        }
        for (unsigned i=0;i<points.size();++i)
            metahead::writeSseHairPosition(dst->rawVertexData+i*stride,points[i]);
        skin->skinPartition.reset(copy);
        return true;
    }

    static void PrepareExternalHairForPhysics(const std::vector<PreparedFacePart>& parts,
            const metahead_fw::LoadedHeadPack& receiver,const metahead_fw::ExternalHairContact& contact,
            std::vector<ExternalHairShapeState>& mounted) {
        const bool rigged=std::any_of(parts.begin(),parts.end(),[](const auto& entry) {
            if (!entry.externalHair) return false;
            if (entry.source->GetExtraData("HDT Skinned Mesh Physics Object")) return true;
            const auto skin=entry.sourceGeometry->GetGeometryRuntimeData().skinInstance;
            for (unsigned i=0;i<skin->skinData->GetBoneCount();++i)
                if (!std::string_view(skin->bones[i]->name.c_str()).starts_with("NPC ")) return true;
            return false;
        });
        if (!rigged) return;
        auto* renderer=RE::BSGraphics::Renderer::GetSingleton();
        if (!renderer) return;
        auto* ctx=reinterpret_cast<ID3D11DeviceContext*>(renderer->GetRuntimeData().context);
        if (!ctx) return;
        unsigned shells=0,unavailable=0;
        for (const auto& entry:parts) {
            if (!entry.externalHair) continue;
            auto [surface,anatomical]=HairSurfaceRole(entry.geometry,entry.sourceGeometry);
            auto donor=entry.sourceGeometry->GetGeometryRuntimeData().skinInstance;
            const auto shell=metahead_fw::externalHeadShell(anatomical,donor->skinData->GetBoneCount(),
                [&](unsigned i){return std::string_view(donor->bones[i]->name.c_str());});
            const bool headShell=shell!=metahead_fw::ExternalHeadShell::none;
            if (!surface && !headShell) continue;
            agy_m3::Mat4 toFace{},toMesh{};
            if (!ResolveExternalBindFrame(entry.geometry,receiver.geomPack.restBones,toFace,toMesh,ToCoreMat4)) {
                ++unavailable; continue;
            }
            std::vector<float> influence;
            if (shell==metahead_fw::ExternalHeadShell::weighted) {
                const auto* part=donor->skinPartition.get();
                if (!part || !part->vertexCount || part->vertexCount>65535) { ++unavailable; continue; }
                influence.resize(part->vertexCount);
                for (unsigned b=0;b<donor->skinData->GetBoneCount();++b) {
                    if (std::string_view(donor->bones[b]->name.c_str())!="NPC Head [Head]") continue;
                    const auto* weights=donor->skinData->GetBoneDataBoneVertData(b);
                    if (!weights) break;
                    for (unsigned w=0;w<donor->skinData->GetBoneDataVerts(b);++w) {
                        const auto& row=weights[w];
                        if (row.vert<influence.size() && std::isfinite(row.weight))
                            influence[row.vert]=agy_m3::SmoothstepC2Scalar(2.f*row.weight-1.f);
                    }
                    break;
                }
                if (std::none_of(influence.begin(),influence.end(),[](float w){return w>0.f;})) continue;
            }
            if (headShell && !entry.geometry->AsDynamicTriShape()) {
                if (MountExternalHeadShell(entry.geometry,toFace,toMesh,contact,influence)) ++shells; else ++unavailable;
                continue;
            }
            ExternalHairShapeState part;
            part.geom.reset(entry.geometry); part.dynShape=entry.geometry->AsDynamicTriShape();
            part.triShape=entry.geometry->AsTriShape(); part.surface=surface; part.anatomicalCollider=headShell;
            if (!EnsureExternalHairOrigSnapshot(part)) { ++unavailable; continue; }
            std::vector<agy_m3::Vec3> points;
            bool changed=false;
            if (!influence.empty() && influence.size()!=part.origBase.size()) { ++unavailable; continue; }
            std::size_t vertex=0;
            if (!metahead::stageHairPositions(part.origBase,points,[&](auto p) {
                const auto v=toFace.TransformPoint(p);
                const auto q=v+(contact.outside(v,headShell)-v)*(influence.empty() ? 1.f : influence[vertex++]);
                if (agy_m3::Dot(q-v,q-v)<=1.e-10f) return p;
                changed=true; return toMesh.TransformPoint(q);
            })) { ++unavailable; continue; }
            if (changed) {
                RendererLockGuard renderLock(renderer);
                auto skin=part.geom->GetGeometryRuntimeData().skinInstance;
                SkinTryLockGuard skinLock(skin.get());
                if (!skinLock.acquired) { ++unavailable; continue; }
                if (part.dynShape) {
                    auto& rt=part.dynShape->GetDynamicTrishapeRuntimeData();
                    RE::BSSpinLockGuard drawLock(rt.lock);
                    if (!rt.dynamicData || rt.dataSize<points.size()*16u) { ++unavailable; continue; }
                    PublishHairStream(part,points,ctx);
                } else {
                    const auto& view=*part.partition;
                    // A provider that can read the original CPU stream must also
                    // be able to read our copy while it initializes physics.
                    if (skin!=view.skin || skin->skinPartition!=view.original ||
                        (view.original->partitions[0].buffData->rawVertexData &&
                         !view.fitted->partitions[0].buffData->rawVertexData)) { ++unavailable; continue; }
                    PublishHairStream(part,points,ctx);
                }
                part.wasModified=true;
            }
            if (headShell) ++shells;
            mounted.push_back(std::move(part));
        }
        if (g_log) g_log->info("[ExternalHairMount] pack={} layers={} headShells={} unavailable={}",
            receiver.meta.packId,mounted.size(),shells,unavailable);
    }

    static void SetHairJoints(UnifiedActorSlot& slot,RE::BSFaceGenNiNode* face,
        std::shared_ptr<HairDrawPose> next,bool previousLocked=false) {
        if (slot.hairJoints) {
            if (previousLocked) slot.hairJoints->restoreLocked();
            else slot.hairJoints->restore();
        }
        {
            RE::BSSpinLockGuard lock(g_hairPoseLock);
            if (slot.lastFaceNode && slot.lastFaceNode.get()!=face) g_hairPoses.erase(slot.lastFaceNode.get());
            if (face) {
                if (next) g_hairPoses[face]=next;
                else g_hairPoses.erase(face);
            }
        }
        slot.hairJoints=std::move(next);
        if (slot.hairJoints) slot.hairJoints->refresh(face);
    }

    template<class Fit>
    static bool StageHairJoints(HairDrawPose& fit,const HairDrawPose* previous,RE::BSGeometry* geom,const agy_m3::Mat4& toCanon,
        const agy_m3::Mat4& toMesh,const agy_m3::Mat4& canonToHead,Fit transform,
        std::span<const agy_m3::Vec3> visiblePoints) {
        auto skin=geom->GetGeometryRuntimeData().skinInstance;
        auto* fmd=GetHeadPartSource(geom);
        if (!skin || !skin->skinData || !skin->bones || !skin->boneWorldTransforms ||
            !fmd || !fmd->m_model || !fmd->m_model->modelMeshData) return true;
        auto* donor=fmd->m_model->modelMeshData->faceNode.get();
        if (!donor) return true;
        auto* sourceHead=donor->GetObjectByName("NPC Head [Head]");
        auto* sourceHeadNode=sourceHead ? sourceHead->AsNode() : nullptr;
        auto* liveHeadNode=fit.head ? fit.head->AsNode() : nullptr;
        if (!sourceHeadNode || !liveHeadNode) return true;
        auto* sourceShape=AuthoredHairShape(donor,geom->name);
        if (!sourceShape) return false;
        auto* source=sourceShape->GetGeometryRuntimeData().skinInstance.get();
        if (!source || !source->bones || !source->skinData || source==skin.get() ||
            source->boneWorldTransforms==skin->boneWorldTransforms ||
            source->skinData->GetBoneCount()!=skin->skinData->GetBoneCount()) return true;
        std::vector<const RE::NiAVObject*> liveHeadObjects;
        metahead::collectActiveSubtreeObjects<RE::NiAVObject>(
            liveHeadNode, liveHeadObjects,
            [](RE::NiAVObject* o) { return o ? o->AsNode() : nullptr; }, 32u, 2048u);
        HairDrawPose::Palette palette{};
        palette.geom.reset(geom);
        palette.skin=skin;
        palette.original=skin->skinData;
        if (previous) for (const auto& old:previous->palettes) {
            if (old.skin==skin && skin->skinData==old.fitted) {
                // Each installed fit owns a distinct writable palette. A
                // deferred restore from the previous fit can only retire its own copy.
                palette.original=old.original;
                break;
            }
        }
        const auto count=skin->skinData->GetBoneCount();
        // A shared SSE draw stream indexes the skin's complete bone array.
        // Partition-local remaps belong to older separate weight tables.
        // Read once per equip. GPU-only or split streams use donor skin data.
        std::vector<std::vector<std::uint16_t>> packed;
        auto& sd=*source->skinData;
        auto partition=source->skinPartition;
        const auto hasHairJoint=[&] {
            for (unsigned i=0;i<count;++i) {
                auto* b=source->bones[i];
                if (b && !b->name.empty() && !std::string_view(b->name.c_str()).starts_with("NPC ") &&
                    BelongsToSkeleton(b,sourceHeadNode)) return true;
            }
            return false;
        };
        if (!hasHairJoint()) return true;
        if (!visiblePoints.empty() && partition && partition->numPartitions &&
            partition->vertexCount==visiblePoints.size() && partition->vertexCount<=65535) {
            auto* buf=partition->partitions[0].buffData;
            bool shared=buf && buf->rawVertexData;
            for (unsigned n=1;shared && n<partition->numPartitions;++n) {
                auto* other=partition->partitions[n].buffData;
                shared=other && other->rawVertexData==buf->rawVertexData &&
                    std::bit_cast<std::uint64_t>(other->vertexDesc)==std::bit_cast<std::uint64_t>(buf->vertexDesc);
            }
            if (shared && buf->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_SKINNED)) {
                const auto stride=buf->vertexDesc.GetSize();
                const auto off=buf->vertexDesc.GetAttributeOffset(RE::BSGraphics::Vertex::VA_SKINNING);
                if (off+12u<=stride) {
                    packed.resize(count);
                    for (unsigned v=0;v<partition->vertexCount;++v) {
                        const auto* row=buf->rawVertexData+std::size_t(v)*stride+off;
                        for (unsigned k=0;k<4;++k) {
                            std::uint16_t bits{}; std::memcpy(&bits,row+2*k,sizeof(bits));
                            if (metahead_fw::HalfBitsToFloat16(bits)>=.25f && row[8+k]<count)
                                packed[row[8+k]].push_back(static_cast<std::uint16_t>(v));
                        }
                    }
                }
            }
        }
        for (std::uint32_t i=0;i<count;++i) {
            auto* live=skin->bones[i];
            auto* authored=source->bones[i];
            if (!live || !authored || live==authored || authored==sourceHead || !BelongsToSkeleton(authored,sourceHeadNode)) continue;
            if (!metahead::containsLiveSceneObject(liveHeadObjects, static_cast<const RE::NiAVObject*>(live))) continue;
            // Native body/head bones never receive hair pose corrections.
            const std::string_view name=authored->name.empty() ? "" : authored->name.c_str();
            if (name.empty() || name.starts_with("NPC ") || !IsAuthoredBoneName(live->name,authored->name)) continue;
            const auto bind=ToCoreMat4(source->skinData->GetBoneDataSkinToBone(i));
            agy_m3::Mat4 inverse{};
            if (!metahead::invertHairBindFrame(bind,inverse)) continue;
            const auto pivot=toCanon.TransformPoint(inverse.TransformPoint({}));
            const auto fitted=transform(pivot);
            const auto dh=canonToHead.TransformPoint(fitted)-canonToHead.TransformPoint(pivot);
            const auto db=bind.TransformPoint(toMesh.TransformPoint(fitted))-bind.TransformPoint(toMesh.TransformPoint(pivot));
            if (!std::isfinite(agy_m3::Length(db)) || !std::isfinite(agy_m3::Length(dh))) continue;
            unsigned driver=UINT32_MAX;
            if (fit.contact && !visiblePoints.empty()) {
                const auto originalBind=ToCoreMat4(palette.original->GetBoneDataSkinToBone(i));
                const auto add=[&](unsigned v) {
                    if (v>=visiblePoints.size()) return;
                    const auto p=visiblePoints[v];
                    const auto rest=toCanon.TransformPoint(p);
                    const auto local=originalBind.TransformPoint(p)-db;
                    if (!std::isfinite(agy_m3::Dot(rest,rest)+agy_m3::Dot(local,local))) return;
                    if (driver==UINT32_MAX) {
                        const auto [it,inserted]=fit.driverIndex.try_emplace(live,static_cast<unsigned>(fit.drivers.size()));
                        if (inserted) {
                            auto& group=fit.drivers.emplace_back();
                            group.bone=live;group.authoredName=authored->name;
                            group.restToCanon=toCanon*inverse;
                        }
                        driver=it->second;
                    }
                    fit.drivers[driver].probes.add({rest,local,fitted-pivot,fit.contact->clearance(rest)});
                };
                if (i<packed.size()) {
                    for (auto v:packed[i]) add(v);
                } else if (const auto* rows=sd.GetBoneDataBoneVertData(i);rows && sd.GetBoneDataVerts(i)) {
                    for (unsigned j=0;j<sd.GetBoneDataVerts(i);++j) if (rows[j].weight>=.25f) add(rows[j].vert);
                }
            }
            if (driver==UINT32_MAX && agy_m3::Length(dh)<1e-5f) continue;
            auto& j=palette.joints.emplace_back();
            j.driver=driver;
            j.index=i;j.bone=live;j.authoredName=authored->name;
            j.restTranslation=palette.original->GetBoneDataSkinToBone(i).translate;
            j.headDelta={dh.x,dh.y,dh.z};j.jointDelta={db.x,db.y,db.z};
        }
        if (palette.joints.empty()) return true;
        RE::NiPointer<RE::NiObject> copy;
        palette.original->CreateDeepCopy(copy);
        if (!copy || copy.get()==palette.original.get() || copy->GetRTTI()!=palette.original->GetRTTI()) return false;
        palette.fitted.reset(static_cast<RE::NiSkinData*>(copy.get()));
        if (palette.fitted->GetBoneCount()!=palette.original->GetBoneCount() ||
            &palette.fitted->GetBoneDataSkinToBone(0)==&palette.original->GetBoneDataSkinToBone(0)) return false;
        fit.palettes.push_back(std::move(palette));
        return true;
    }

    static bool ApplyHairAssembly(UnifiedActorSlot& slot,const metahead_fw::ActorCustomizationState& st,
        const metahead_fw::LoadedHeadPack& receiver,const std::vector<agy_m3::Vec3>& liveHead,
        const agy_m3::NeckHairSupport& neck,RE::BSFaceGenNiNode* face,RE::NiAVObject* actorRoot,
        const metahead_fw::CranialAntiClipField* measuredSkull=nullptr) {
        const auto* style=st.hairMode==0u ?
            g_registry.FindModularGroom(metahead_fw::GroomCategory::kHair,st.selectedModularHairKey) : nullptr;
        if (slot.extHairStates.empty()) {
            slot.crossHairSurface.reset();
            if (slot.hairJoints) SetHairJoints(slot,face,nullptr);
            return true;
        }
        const auto* source=style ? g_registry.FindLoadedExact(style->ownerPackId) : nullptr;
        const auto& rest=receiver.geomPack.parts.front().restPos;
        const bool cross=source && source!=&receiver && source->geomLoaded && !source->geomPack.parts.empty() &&
            !metahead_fw::HasPrefittedHairSurface(style,receiver.meta.packId,receiver.meta.faceNifSha256,
                                                  source->geomPack.parts.front().restPos.size()==rest.size());
        if (cross) {
            const bool revised=std::find(style->prefitPackIds.begin(),style->prefitPackIds.end(),receiver.meta.packId)
                               !=style->prefitPackIds.end();
            slot.crossHairSurface=receiver.hairSurfaces->acquire(source->meta.packId,[&](auto& surface) {
                if (!surface.build(source->geomPack.parts.front().restPos,rest,
                                   source->geomPack.scalpToHeadRender,receiver.geomPack.scalpToHeadRender,
                                   source->hairFaceAnchors,receiver.hairFaceAnchors)) {
                    if (g_log) g_log->warn("[HairAssemblyFit] incompatible skin correspondence {} -> {}; retaining authored hair",
                        source->meta.packId,receiver.meta.packId);
                    return;
                }
                for (const auto& part : receiver.geomPack.parts) if (part.name==receiver.meta.eyesGeometryNodeName) {
                    surface.includeEyes(part.restPos,true);
                    break;
                }
                surface.includeSkinProfiles(source->hairSkinProfile,receiver.hairSkinProfile);
                for (const auto& lash : receiver.meta.eyelashes) if (lash.groomKey==receiver.meta.defaultEquippedEyelashKey) {
                    for (const auto& part : receiver.geomPack.parts)
                        if (std::find(lash.geometryNodes.begin(),lash.geometryNodes.end(),part.name)!=lash.geometryNodes.end())
                            surface.includeEyes(part.restPos);
                    break;
                }
            },revised);
        } else slot.crossHairSurface.reset();
        agy_m3::Vec3 pivot{},offset{};
        float scale=1;
        metahead_fw::EvaluateCrossPackHairTransform(rest,liveHead,1.f,st.hairFitOffsetY,st.hairFitOffsetZ,pivot,scale,offset,st.hairMode==1u);
        const bool supportNeck=st.hairMode!=1u;
        const bool mountFit=(slot.crossHairSurface && slot.crossHairSurface->valid()) || metahead_fw::HasNonDefaultHairFitParams(st) || std::abs(scale-1.f)>1e-5f ||
            agy_m3::Length(offset)>1e-5f || (supportNeck && neck.shift< -1e-5f);
        std::shared_ptr<const metahead_fw::ExternalHairContact> contact;
        if (st.hairMode==1u && st.metaHeadEnabled && !receiver.cranialTriangles.empty()) {
            contact=(liveHead.size()==rest.size() && (liveHead.data()==rest.data() ||
                !std::memcmp(liveHead.data(),rest.data(),rest.size()*sizeof(rest[0])))) ?
                NeutralExternalContact(receiver) : metahead_fw::ExternalHairContact::build(liveHead,receiver.cranialTriangles,receiver.lowerHairContactTriangles);
        }
        const bool active=mountFit || contact;
        const auto& parts=slot.extHairStates;

        metahead_fw::CranialAntiClipField field;
        if (!measuredSkull && active && st.hairSkullPushOut>1e-4f) {
            metahead_fw::BuildCranialAntiClipField(liveHead,field,receiver.cranialTriangles);
            if (field.valid) measuredSkull=&field;
        }
        if (!active && !slot.hairJoints && std::none_of(parts.begin(),parts.end(),[](const auto& part){return part.wasModified;})) return true;
        struct Draw {
            ExternalHairShapeState& part;
            std::vector<agy_m3::Vec3> points;
            agy_m3::Mat4 toCanon=agy_m3::Mat4::Identity(),toMesh=agy_m3::Mat4::Identity();
            bool writeStream=true;
            std::unique_ptr<SkinTryLockGuard> staticLock;
            std::unique_ptr<RE::BSSpinLockGuard> dynamicLock;
        };
        auto pose=std::make_shared<HairDrawPose>();
        if (actorRoot) pose->head.reset(actorRoot->GetObjectByName("NPC Head [Head]"));
        agy_m3::Mat4 canonToHead{};
        const bool canPose=pose->head && metahead::invertHairBindFrame(receiver.geomPack.restBones[2],canonToHead);
        if (canPose && contact && g_fsmpPresent.load(std::memory_order_relaxed)) {
            pose->actorID=slot.actorFormID;pose->contact=contact;
            pose->headToCanon=receiver.geomPack.restBones[2];pose->canonToHead=canonToHead;
        }
        auto* renderer=RE::BSGraphics::Renderer::GetSingleton();
        if (!renderer) return false;
        const auto fitLive=[&](auto point,bool surface) {
            auto fitted=metahead_fw::TransformHairVertexInCanonicalSpace(
                point,pivot,scale,offset,st,surface ? measuredSkull : nullptr);
            if (surface && contact) fitted=contact->outside(fitted);
            if (supportNeck) neck.Apply(fitted);
            return fitted;
        };
        // A simulated joint is a pivot, even when it lies inside the head.
        // Keep projected skin contact on visible cards and mount the rig and
        // its hidden collision geometry in the same unprojected frame.
        const auto fitPivot=[&](auto point) {
            return fitLive(slot.crossHairSurface ? slot.crossHairSurface->fit(point) : point,false);
        };
        // Precompute all positions before pausing the renderer or FaceGen.
        std::vector<Draw> draws;
        draws.reserve(parts.size());
        for (auto& part:slot.extHairStates) {
            if (part.anatomicalCollider || (!part.surface && !mountFit && !part.wasModified)) continue;
            if (!EnsureExternalHairOrigSnapshot(part)) {
                if (!mountFit && !part.wasModified) continue;
                return false;
            }
            if (slot.crossHairSurface) {
                // Registered modular meshes already use canonical model space.
                if (!part.fittedBase || part.fittedSurface.lock()!=slot.crossHairSurface) {
                    part.fittedBase=receiver.fittedHairStreams->acquire(slot.crossHairSurface,part.origBase);
                    part.fittedSurface=slot.crossHairSurface;
                }
            } else {
                part.fittedSurface.reset();part.fittedBase.reset();
            }
            draws.push_back({part});
            auto& draw=draws.back();
            if (!active) continue;
            if (st.hairMode==1u && !ResolveExternalBindFrame(part.geom.get(),receiver.geomPack.restBones,
                draw.toCanon,draw.toMesh,ToCoreMat4)) {
                if (mountFit || part.wasModified) return false;
                draws.pop_back();
                continue;
            }
            const auto& base=part.fittedBase ? *part.fittedBase : part.origBase;
            bool changed=false;
            if (!metahead::stageHairPositions(base,draw.points,[&](auto point) {
                const auto before=draw.toCanon.TransformPoint(point);
                const auto after=fitLive(before,part.surface);
                if (!mountFit && agy_m3::Dot(after-before,after-before)<=1.e-10f) return point;
                changed=true;
                return draw.toMesh.TransformPoint(after);
            })) return false;
            if (!changed && !part.wasModified) {
                if (pose->contact && part.surface) draw.writeStream=false;
                else draws.pop_back();
            }
        }
        RendererLockGuard rendererLock(renderer);
        std::unique_lock portraitLock(g_studioCam.portraitHair.lock,std::defer_lock);
        if (st.hairMode==1u && g_studioOpen.load(std::memory_order_acquire)) {
            portraitLock.lock();
            if (!g_studioCam.portraitHair.HandBackForFit(face)) return false;
        }
        auto previous=slot.hairJoints;
        std::unique_ptr<RE::BSSpinLockGuard> previousLock;
        if (previous) previousLock=std::make_unique<RE::BSSpinLockGuard>(previous->guard);
        auto* ctx=reinterpret_cast<ID3D11DeviceContext*>(renderer->GetRuntimeData().context);
        if (!ctx) return false;
        const auto stage=[&](Draw& draw) {
            auto& part=draw.part;
            auto skin=part.geom->GetGeometryRuntimeData().skinInstance;
            if (!skin) return false;
            draw.staticLock=std::make_unique<SkinTryLockGuard>(skin.get());
            if (!draw.staticLock->acquired) return false;
            if (part.dynShape) {
                auto& rt=part.dynShape->GetDynamicTrishapeRuntimeData();
                draw.dynamicLock=std::make_unique<RE::BSSpinLockGuard>(rt.lock);
                if (!rt.dynamicData || rt.dataSize<part.origBase.size()*16u) return false;
            } else {
                auto& p=*part.partition;
                if (skin!=p.skin || (p.skin->skinPartition!=p.original && p.skin->skinPartition!=p.fitted))
                    return false;
            }
            const bool guarded=part.surface && pose->contact;
            return !canPose || (!mountFit && !guarded) || StageHairJoints(*pose,previous.get(),part.geom.get(),
                draw.toCanon,draw.toMesh,canonToHead,fitPivot,guarded ? std::span<const agy_m3::Vec3>(draw.points) :
                    std::span<const agy_m3::Vec3>{});
        };
        const auto publish=[&](Draw& draw) {
            if (!draw.writeStream) return;
            auto& part=draw.part;
            if (!active && part.partition) part.partition->skin->skinPartition=part.partition->original;
            else PublishHairStream(part,active ? draw.points : part.origBase,ctx);
            part.wasModified=active;
            if (active && part.dynShape) {
                auto& watched=pose->streams.emplace_back();
                watched.shape.reset(part.dynShape);
                watched.fit=std::move(draw.points);
            }
            if (!part.reportedFit && g_log) {
                g_log->info("[HairAssemblyFit] actor={:08X} style='{}' part='{}' stream={} vertices={} layers={}",
                    slot.actorFormID,style ? style->groomKey : st.externalHairEditorID,part.geom->name.c_str(),
                    part.dynShape ? "FaceGen" : "private-float3",part.origBase.size(),draws.size());
                part.reportedFit=true;
            }
        };
        const bool ready=metahead::fitSelectedHairAssembly(draws,stage,publish);
        draws.clear();
        if (!ready) return false;
        for (auto& driver:pose->drivers) driver.probes.seal();
        SetHairJoints(slot,face,(pose->palettes.empty() && pose->streams.empty()) ? nullptr : std::move(pose),previous!=nullptr);
        return true;
    }

    static void RestoreHairTintList(
        std::vector<SavedHairTintBackup>& ioBackups,
        bool& ioActive,
        float (&ioAppliedRGB)[3])
    {
        if (!ioBackups.empty()) {
            auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
            RendererLockGuard lock(renderer);
            for (auto& bk : ioBackups) {
                if (bk.geom && bk.geom->lightingShaderProp_cast() == bk.prop &&
                    bk.prop && bk.prop->material == bk.installedMat && bk.origMat)
                {
                    if (bk.hasOrigFlags) {
                        const std::uint64_t curFlags = bk.prop->flags.underlying();
                        for (unsigned bit : metahead::ScalpOverlayShaderPolicy::kClearedFlagBits) {
                            const bool want = (bk.origFlags & (std::uint64_t{ 1 } << bit)) != 0u;
                            const bool has  = (curFlags & (std::uint64_t{ 1 } << bit)) != 0u;
                            if (want != has) {
                                bk.prop->SetFlags(static_cast<RE::BSShaderProperty::EShaderPropertyFlag8>(bit), want);
                            }
                        }
                        bk.prop->DoClearRenderPasses();
                    }
                    bk.prop->SetMaterial(bk.origMat.get(), true);
                    bk.prop->SetupGeometry(bk.geom.get());
                    bk.prop->FinishSetupGeometry(bk.geom.get());
                }
            }
            ioBackups.clear();
        }
        ioActive = false;
        ioAppliedRGB[0] = -1.0f;
        ioAppliedRGB[1] = -1.0f;
        ioAppliedRGB[2] = -1.0f;
    }

    bool ApplyLiveHairTintList(
        UnifiedActorSlot& slot,
        std::vector<SavedHairTintBackup>& ioBackups,
        bool& ioActive,
        float (&ioAppliedRGB)[3],
        std::uint64_t& ioAppliedSig,
        const std::vector<RE::BSGeometry*>& targetGeoms,
        float r, float g, float b,
        float rootDarkening,
        float silverRatio,
        bool enableGpuPhysicalMelanin,
        float browAlphaScale = 1.0f,
        float beardAlphaScale = 1.0f,
        bool useAuthoredGroomColors = false,
        float browRootDarkening = metahead_fw::kDefaultBrowRootDarkening)
    {
        auto mixHash = [](std::uint64_t& h, std::uint32_t v) noexcept {
            h ^= v;
            h *= 1099511628211ull;
        };
        std::uint64_t sig = 14695981039346656037ull;
        mixHash(sig, std::bit_cast<std::uint32_t>(std::round(r * 2048.0f) / 2048.0f));
        mixHash(sig, std::bit_cast<std::uint32_t>(std::round(g * 2048.0f) / 2048.0f));
        mixHash(sig, std::bit_cast<std::uint32_t>(std::round(b * 2048.0f) / 2048.0f));
        mixHash(sig, std::bit_cast<std::uint32_t>(std::round(rootDarkening * 512.0f) / 512.0f));
        mixHash(sig, std::bit_cast<std::uint32_t>(std::round(silverRatio * 512.0f) / 512.0f));
        mixHash(sig, std::bit_cast<std::uint32_t>(std::round(browAlphaScale * 512.0f) / 512.0f));
        mixHash(sig, std::bit_cast<std::uint32_t>(std::round(browRootDarkening * 512.0f) / 512.0f));
        mixHash(sig, std::bit_cast<std::uint32_t>(std::round(beardAlphaScale * 512.0f) / 512.0f));
        mixHash(sig, enableGpuPhysicalMelanin ? 1u : 0u);
        mixHash(sig, useAuthoredGroomColors ? 1u : 0u);

        if (ioActive && ioBackups.size() == targetGeoms.size() && ioAppliedSig == sig) {
            bool allMatch = true;
            for (std::size_t i = 0; i < targetGeoms.size(); ++i) {
                const auto& bk = ioBackups[i];
                if (bk.geom.get() != targetGeoms[i] || !bk.prop ||
                    targetGeoms[i]->lightingShaderProp_cast() != bk.prop ||
                    bk.prop->material != bk.installedMat)
                {
                    allMatch = false;
                    break;
                }
            }
            if (allMatch) return false;
        }

        RestoreHairTintList(ioBackups, ioActive, ioAppliedRGB);
        auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
        RendererLockGuard lock(renderer);
        ComPtr<ID3D11Device> devHolder;
        ComPtr<ID3D11DeviceContext> ctx;
        AcquireCanonicalD3D11DeviceAndContext(renderer, devHolder, ctx);
        ID3D11Device* dev = devHolder.Get();

        const float overrideColor[3] = { r, g, b };
        std::uint32_t mapIdx = 0u;
        for (RE::BSGeometry* hg : targetGeoms) {
            if (!hg) continue;
            auto* lp = hg->lightingShaderProp_cast();
            if (!lp || !lp->material) continue;
            const auto* groom = hg->name.c_str() ?
                g_registry.FindModularGroomByGeometryNode(hg->name.c_str()) : nullptr;
            const auto feature=lp->material->GetFeature();
            auto* oldMat = static_cast<RE::BSLightingShaderMaterialBase*>(lp->material);
            const std::string_view origDiffSv = (oldMat->diffuseTexture && oldMat->diffuseTexture->name.c_str())
                ? std::string_view(oldMat->diffuseTexture->name.c_str()) : std::string_view{};
            const bool isScalpMesh = metahead::isScalpOverlayMesh(
                hg->name.c_str() ? std::string_view(hg->name.c_str()) : std::string_view{},
                groom ? std::string_view(groom->scalpNode) : std::string_view{},
                origDiffSv);
            const bool matteFiber=groom && groom->matteFiber && feature==RE::BSShaderMaterial::Feature::kDefault;
            if (!matteFiber && !isScalpMesh && feature!=RE::BSShaderMaterial::Feature::kHairTint) continue;
            const float* targetSrgb = metahead_fw::FacialPartPigment(useAuthoredGroomColors,groom,overrideColor);

            RE::NiPointer<RE::NiSourceTexture> gpuGroomNiTex;
            if (enableGpuPhysicalMelanin && dev && ctx && oldMat->diffuseTexture && oldMat->diffuseTexture->name.c_str()) {
                std::string origDiff = oldMat->diffuseTexture->name.c_str();
                if (matteFiber || ContainsCI(origDiff, "MetaHeadPacks")) {
                    // For a matte beard the model displays an already pigmented diffuse at rest.
                    // Use its neutral companion exactly once when applying the actor's live colour.
                    if (matteFiber) {
                        if (origDiff.size()<4 || !ContainsCI(std::string_view(origDiff).substr(origDiff.size()-4),".dds")) continue;
                        origDiff.insert(origDiff.size()-4, "_Fiber");
                    }
                    ID3D11ShaderResourceView* diffSrv = LoadOrCacheVfsTextureSrvLocked(dev, origDiff);
                    if (diffSrv) {
                        std::string attrPath = origDiff;
                        if (attrPath.size() > 4u && ContainsCI(std::string_view(attrPath).substr(attrPath.size() - 4u), ".dds")) {
                            attrPath = attrPath.substr(0, attrPath.size() - 4u) + "_Attr.dds";
                        } else {
                            attrPath += "_Attr.dds";
                        }
                        ID3D11ShaderResourceView* attrSrv = isScalpMesh ? nullptr : LoadOrCacheVfsTextureSrvLocked(dev, attrPath);

                        const bool isBrowTex = !isScalpMesh && (groom ? groom->category == metahead_fw::GroomCategory::kEyebrow : ContainsCI(origDiff, "Brow_"));
                        const bool isBeardTex = !isScalpMesh && (groom ? groom->category == metahead_fw::GroomCategory::kBeard : ContainsCI(origDiff, "Beard_"));
                        const auto& alphaProp = hg->GetGeometryRuntimeData().alphaProperty;
                        const bool usesAlphaBlend = alphaProp && ((alphaProp->alphaFlags & 0x0001u) != 0u);
                        const bool isSoftGroom = (isScalpMesh || isBrowTex || isBeardTex || usesAlphaBlend);
                        const bool headHair = !isScalpMesh && groom && groom->category == metahead_fw::GroomCategory::kHair;
                        const float perTexAlphaScale = isBrowTex ? browAlphaScale : (isBeardTex ? beardAlphaScale : 1.0f);
                        std::uint64_t texSig = sig;
                        mixHash(texSig, isSoftGroom ? 1u : 0u);
                        mixHash(texSig, isScalpMesh ? 0x5CA1Fu : 0u);
                        mixHash(texSig, std::bit_cast<std::uint32_t>(std::round(perTexAlphaScale * 512.0f) / 512.0f));

                        std::string mapKey = ToLowerASCII(origDiff);
                        if (groom) mapKey += "#" + groom->groomKey;
                        if (isScalpMesh) {
                            mapKey += "#scalp";
                        } else if (usesAlphaBlend && !isBrowTex && !isBeardTex) {
                            mapKey += "#soft";
                        }
                        auto& gEntry = slot.groomGpuMap[mapKey];
                        std::string gErr;
                        if (gEntry.lastParamHash != texSig || !gEntry.niTex) {
                            lastGpuComposeMs = GetTickCount64();
                            if (gpuEngine.AcquireGroomAtlas(
                                    ctx.Get(), diffSrv, attrSrv, targetSrgb,
                                    isBrowTex ? browRootDarkening : rootDarkening, 0.44f, silverRatio, gEntry.atlas, gErr,
                                    isSoftGroom, perTexAlphaScale, isScalpMesh, headHair))
                            {
                                const auto& texture = gEntry.atlas->image;
                                const auto gw = static_cast<std::uint16_t>(texture.width);
                                const auto gh = static_cast<std::uint16_t>(texture.height);
                                const auto gm = static_cast<std::uint8_t>(std::max<UINT>(1u, texture.mips));
                                if (!gEntry.niTex || !gEntry.bsTex) {
                                    if (gEntry.niTex) { gEntry.niTex->rendererTexture = nullptr; gEntry.niTex.reset(); }
                                    gEntry.bsTex.reset();
                                    char pfx[112]{};
                                    std::snprintf(pfx, sizeof(pfx), "textures\\actors\\character\\effects\\mh_gr_%08x_%u.dds",
                                                  slot.actorFormID, ++mapIdx + static_cast<std::uint32_t>(slot.groomGpuMap.size()));
                                    gEntry.niTex = WrapGpuTextureAsNiSourceTexture(
                                        pfx, texture.tex.Get(), texture.srv.Get(), gw, gh, gm, 28, gEntry.bsTex);
                                } else {
                                    gEntry.bsTex->texture = texture.tex.Get();
                                    gEntry.bsTex->resourceView = texture.srv.Get();
                                    gEntry.bsTex->width = gw;
                                    gEntry.bsTex->height = gh;
                                    gEntry.bsTex->mips = gm;
                                    gEntry.bsTex->format = 28;
                                }
                                gEntry.lastParamHash = texSig;
                            }
                        }
                        gpuGroomNiTex = gEntry.niTex;
                    }
                }
            }

            // Convert built-in scalp overlays to matte `kDefault` diffuse when GPU-composed so Community Shaders /
            // Open Shaders Hair Specular (`HairMode=1` Marschner squaring & `HairSelfShadow`) and vanilla `kHairTint`
            // double-multiplication never crush the scalp into a solid black cap.
            const bool convertScalpToDefault = isScalpMesh && (gpuGroomNiTex != nullptr);
            const auto targetFeature = convertScalpToDefault ? RE::BSShaderMaterial::Feature::kDefault : feature;
            std::unique_ptr<RE::BSLightingShaderMaterialBase, ScrapGroomMaterialDeleter> tmp(
                RE::BSLightingShaderMaterialBase::CreateMaterial(targetFeature));
            if (!tmp) continue;
            if (targetFeature == feature) {
                tmp->CopyMembers(oldMat);
            } else {
                tmp->specularColor                  = oldMat->specularColor;
                tmp->diffuseTexture                 = oldMat->diffuseTexture;
                tmp->diffuseRenderTargetSourceIndex = oldMat->diffuseRenderTargetSourceIndex;
                tmp->normalTexture                  = oldMat->normalTexture;
                tmp->rimSoftLightingTexture         = oldMat->rimSoftLightingTexture;
                tmp->specularBackLightingTexture    = oldMat->specularBackLightingTexture;
                tmp->textureClampMode               = oldMat->textureClampMode;
                tmp->textureSet                     = oldMat->textureSet;
                tmp->materialAlpha                  = oldMat->materialAlpha;
                tmp->refractionPower                = oldMat->refractionPower;
                tmp->specularPower                  = oldMat->specularPower;
                tmp->specularColorScale             = oldMat->specularColorScale;
                tmp->subSurfaceLightRolloff         = oldMat->subSurfaceLightRolloff;
                tmp->rimLightPower                  = oldMat->rimLightPower;
            }
            if (gpuGroomNiTex) {
                // Vanilla Skyrim `Lighting.fx` evaluates `2*c*t*(1-t) + t^2 === t` at `c = 0.5`,
                // whereas Community Shaders `Lighting.hlsl` (`CS_HAIR_SHADING` / `HAIR`) evaluates
                // `hairTint = lerp(1, Color::AuthoredColor(TintColor.xyz), input.Color.y)` (`c = 1.0` === 1.0x identity;
                // `c = 0.5` crushes linear hair/brow/beard albedo by `DecodeSRGB(0.5) = 0.214x`!).
                static const bool kHasCommunityShaders = (::GetModuleHandleW(L"CommunityShaders.dll") != nullptr);
                const float kNeutral = kHasCommunityShaders ? 1.0f : metahead_fw::kNeutralSkyrimHairTintChannel;
                tmp->diffuseTexture = gpuGroomNiTex;
                if (convertScalpToDefault) {
                    tmp->specularColorScale = metahead::ScalpOverlayShaderPolicy::clampSpecularScale(tmp->specularColorScale);
                } else if (!matteFiber && targetFeature == RE::BSShaderMaterial::Feature::kHairTint) {
                    static_cast<RE::BSLightingShaderMaterialHairTint*>(tmp.get())->tintColor =
                        RE::NiColor(kNeutral, kNeutral, kNeutral);
                }
            } else if (!matteFiber && targetFeature == RE::BSShaderMaterial::Feature::kHairTint) {
                static_cast<RE::BSLightingShaderMaterialHairTint*>(tmp.get())->tintColor = RE::NiColor(targetSrgb[0], targetSrgb[1], targetSrgb[2]);
            }

            if (matteFiber && g_log) {
                g_log->info("[BeardPigment] actor={:08X} groom={} material=matte_fiber source={} rgb={:.3f},{:.3f},{:.3f} density={:.2f} silver={:.2f}",
                    slot.actorFormID,groom->groomKey,gpuGroomNiTex ? "actor-gpu" : "authored-diffuse",
                    targetSrgb[0],targetSrgb[1],targetSrgb[2],beardAlphaScale,silverRatio);
            }
            SavedHairTintBackup bk{};
            bk.geom.reset(hg);
            bk.prop = lp;
            bk.origMat.reset(oldMat);
            if (isScalpMesh) {
                bk.origFlags = lp->flags.underlying();
                bk.hasOrigFlags = true;
                const std::uint64_t curFlags = lp->flags.underlying();
                for (unsigned bit : metahead::ScalpOverlayShaderPolicy::kClearedFlagBits) {
                    if (!convertScalpToDefault && bit == 18u) continue; // keep kHairTint only if material stayed kHairTint
                    if ((curFlags & (std::uint64_t{ 1 } << bit)) != 0u) {
                        lp->SetFlags(static_cast<RE::BSShaderProperty::EShaderPropertyFlag8>(bit), false);
                    }
                }
                lp->DoClearRenderPasses();
            }
            lp->SetMaterial(tmp.get(), true);
            bk.installedMat = lp->material;
            lp->SetupGeometry(hg);
            lp->FinishSetupGeometry(hg);
            ioBackups.push_back(std::move(bk));
        }
        ioAppliedRGB[0] = r;
        ioAppliedRGB[1] = g;
        ioAppliedRGB[2] = b;
        ioAppliedSig = sig;
        ioActive = !ioBackups.empty();
        return ioActive;
    }

    void RestoreHairTints(UnifiedActorSlot& slot) {
        RestoreHairTintList(slot.hairTintBackups, slot.hairTintActive, slot.appliedHairTintRGB);
        slot.appliedHairParamSig = 0;
    }

    void RestoreFacialHairTints(UnifiedActorSlot& slot) {
        RestoreHairTintList(slot.facialHairTintBackups, slot.facialHairTintActive, slot.appliedFacialHairTintRGB);
        slot.appliedFacialParamSig = 0;
    }

    bool ApplyLiveHairTints(
        UnifiedActorSlot& slot,
        const std::vector<RE::BSGeometry*>& hairGeoms,
        float r, float g, float b,
        float rootDarkening,
        float silverRatio,
        bool enableGpuPhysicalMelanin)
    {
        return ApplyLiveHairTintList(
            slot, slot.hairTintBackups, slot.hairTintActive, slot.appliedHairTintRGB,
            slot.appliedHairParamSig, hairGeoms, r, g, b, rootDarkening, silverRatio, enableGpuPhysicalMelanin);
    }

    bool ApplyLiveFacialHairTints(
        UnifiedActorSlot& slot,
        const std::vector<RE::BSGeometry*>& facialGeoms,
        float r, float g, float b,
        float rootDarkening,
        float silverRatio,
        bool enableGpuPhysicalMelanin,
        float browAlphaScale,
        float beardAlphaScale,
        bool useAuthoredGroomColors,
        float browRootDarkening)
    {
        return ApplyLiveHairTintList(
            slot, slot.facialHairTintBackups, slot.facialHairTintActive, slot.appliedFacialHairTintRGB,
            slot.appliedFacialParamSig, facialGeoms, r, g, b, rootDarkening, silverRatio, enableGpuPhysicalMelanin,
            browAlphaScale, beardAlphaScale, useAuthoredGroomColors, browRootDarkening);
    }

    static void RestoreFaceLayerVisibility(UnifiedActorSlot& slot) {
        for (auto& vb : slot.savedVanillaBrows) {
            if (vb.node && vb.node->GetAppCulled()) vb.node->SetAppCulled(vb.wasCulled);
        }
        slot.savedVanillaBrows.clear();
        for (auto& cf : slot.culledVanillaFaceOverlays) {
            if (cf.node && cf.node->GetAppCulled()) cf.node->SetAppCulled(cf.wasCulled);
        }
        slot.culledVanillaFaceOverlays.clear();
    }

    void RestoreGpuMaterialOnSlot(UnifiedActorSlot& slot, bool forMenuUnload) {
        if (forMenuUnload) {
            RestoreHairTints(slot);
            RestoreFacialHairTints(slot);
            RestoreFaceLayerVisibility(slot);
            for (auto& hc : slot.helmetCulledNodes) {
                if (hc) hc->SetAppCulled(false);
            }
            slot.helmetCulledNodes.clear();
            slot.lastHelmetCulled = false;

            SetHairJoints(slot,slot.lastFaceNode.get(),nullptr);
            for (auto& eh : slot.extHairStates) {
                if (eh.dynShape && eh.wasModified && eh.hasOrig) {
                    auto& rt=eh.dynShape->GetDynamicTrishapeRuntimeData();
                    RE::BSSpinLockGuard lock(rt.lock);
                    if (rt.dynamicData && rt.dataSize>=eh.origBase.size()*16u) PublishHairStream(eh,eh.origBase,nullptr);
                }
                eh.ResetStaticFit();
            }
            slot.extHairStates.clear();
            slot.crossHairSurface.reset();
            slot.conformedGroomStates.clear();
            slot.extBrowBeardStates.clear();

            for (auto& rb : slot.redirectedAccessoryBones) {
                if (!TryRestoreAccessoryBone(rb)) {
                    deferredAccessoryRestores.push_back(std::move(rb));
                }
            }
            slot.redirectedAccessoryBones.clear();
            slot.lastFaceNode.reset();
            for (auto& s : slot.lastShapes) s.reset();
            for (auto& s : slot.lastShapesSoft) s.reset();
        }
        RestoreBoundHeadSkin(slot,forMenuUnload);
        auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
        if (slot.boundEyeGeom && slot.boundEyeProp && slot.origEyeMat) {
            if (slot.boundEyeGeom->lightingShaderProp_cast() == slot.boundEyeProp &&
                slot.boundEyeProp->material == slot.installedEyeMat)
            {
                RendererLockGuard lock(renderer);
                slot.boundEyeProp->SetMaterial(slot.origEyeMat.get(), true);
                slot.boundEyeProp->SetupGeometry(slot.boundEyeGeom.get());
                slot.boundEyeProp->FinishSetupGeometry(slot.boundEyeGeom.get());
                slot.installedEyeMat = nullptr;
                slot.installedEyePackId.clear();
            }
        }
        if (forMenuUnload) {
            slot.boundEyeGeom.reset();
            slot.boundEyeProp = nullptr;
            slot.origEyeMat.reset();
            slot.installedEyeMat = nullptr;
            slot.installedEyePackId.clear();
        }
    }

    static void RestoreBoundHeadSkin(UnifiedActorSlot& slot, bool releaseBinding) {
        auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
        if (!slot.secondaryCloneBackups.empty()) {
            RendererLockGuard lock(renderer);
            for (auto& sb : slot.secondaryCloneBackups) {
                if (sb.geom && sb.prop && sb.origMat &&
                    sb.geom->lightingShaderProp_cast() == sb.prop &&
                    sb.prop->material == sb.installedMat)
                {
                    if (sb.hasOrigFlags) {
                        const std::uint64_t curFlags = sb.prop->flags.underlying();
                        for (unsigned bit : metahead::ScalpOverlayShaderPolicy::kClearedFlagBits) {
                            const bool want = (sb.origFlags & (std::uint64_t{ 1 } << bit)) != 0u;
                            const bool has  = (curFlags & (std::uint64_t{ 1 } << bit)) != 0u;
                            if (want != has) {
                                sb.prop->SetFlags(static_cast<RE::BSShaderProperty::EShaderPropertyFlag8>(bit), want);
                            }
                        }
                        sb.prop->DoClearRenderPasses();
                    }
                    sb.prop->SetMaterial(sb.origMat.get(), true);
                    sb.originalLighting.apply(sb.prop);
                    sb.prop->SetupGeometry(sb.geom.get());
                    sb.prop->FinishSetupGeometry(sb.geom.get());
                }
            }
            slot.secondaryCloneBackups.clear();
        }
        if (slot.boundHeadGeom && slot.boundHeadProp && slot.origHeadMat) {
            if (slot.boundHeadGeom->lightingShaderProp_cast() == slot.boundHeadProp &&
                slot.boundHeadProp->material == slot.installedHeadMat)
            {
                RendererLockGuard lock(renderer);
                if (!releaseBinding && slot.niNeutralTint && slot.niNeutralDetail &&
                    slot.origHeadMat->GetFeature() == RE::BSShaderMaterial::Feature::kFaceGen)
                {
                    auto* origFace = static_cast<RE::BSLightingShaderMaterialFacegen*>(slot.origHeadMat.get());
                    std::unique_ptr<RE::BSLightingShaderMaterialFacegen, ScrapFacegenMaterialDeleter> tmpStatic(
                        RE::BSLightingShaderMaterialBase::CreateMaterial<RE::BSLightingShaderMaterialFacegen>());
                    if (tmpStatic) {
                        tmpStatic->CopyMembers(origFace);
                        tmpStatic->tintTexture = slot.niNeutralTint;
                        tmpStatic->detailTexture = slot.niNeutralDetail;
                        slot.boundHeadProp->SetMaterial(tmpStatic.get(), true);
                        slot.installedHeadMat = slot.boundHeadProp->material;
                    } else {
                        slot.boundHeadProp->SetMaterial(slot.origHeadMat.get(), true);
                        slot.installedHeadMat = slot.boundHeadProp->material;
                    }
                } else {
                    slot.boundHeadProp->SetMaterial(slot.origHeadMat.get(), true);
                    slot.installedHeadMat = nullptr;
                }
                slot.originalHeadLighting.apply(slot.boundHeadProp);
                slot.boundHeadProp->SetupGeometry(slot.boundHeadGeom.get());
                slot.boundHeadProp->FinishSetupGeometry(slot.boundHeadGeom.get());
            }
        }
        slot.gpuActive = false;
        slot.appliedBodyShaderHash = 0;
        slot.lastAppliedLighting={};
        slot.appliedReceiverSet.reset();
        slot.appliedReceiverAlias.clear();
        slot.lastVisualStamp.fill(0);
        if (releaseBinding) {
            slot.boundHeadGeom.reset();
            slot.boundHeadProp = nullptr;
            slot.origHeadMat.reset();
            slot.installedHeadMat = nullptr;
        }
    }

    static void SaveOrUpdateSecondaryCloneBackup(
        UnifiedActorSlot& slot,
        RE::BSGeometry* geom,
        RE::BSLightingShaderProperty* lp,
        RE::BSShaderMaterial* prevMat,
        RE::BSShaderMaterial* installedMat, ReceiverLightingFlags originalLighting = {},
        std::uint64_t origFlags = 0u, bool hasOrigFlags = false)
    {
        for (auto& sb : slot.secondaryCloneBackups) {
            if (sb.geom.get() == geom && sb.prop == lp) {
                if (sb.installedMat != prevMat) {
                    sb.origMat.reset(prevMat);
                    sb.originalLighting = originalLighting;
                    sb.origFlags = origFlags;
                    sb.hasOrigFlags = hasOrigFlags;
                }
                sb.installedMat = installedMat;
                return;
            }
        }
        SavedSecondaryMatBackup sb{};
        sb.originalLighting=originalLighting;
        sb.geom.reset(geom);
        sb.prop = lp;
        sb.origMat.reset(prevMat);
        sb.installedMat = installedMat;
        sb.origFlags = origFlags;
        sb.hasOrigFlags = hasOrigFlags;
        slot.secondaryCloneBackups.push_back(std::move(sb));
    }

    void BindSecondaryCloneHeadIfPresent(RE::Actor* actor, UnifiedActorSlot& slot, RE::BSFaceGenNiNode* primaryFaceNode,
                                         const metahead_fw::PackRegistryEntry& pack) {
        if (!actor || !slot.gpuActive || !slot.niBase || !slot.niNorm || !slot.niSpec || !slot.niSoft || !slot.niTint) return;
        RE::BSFaceGenNiNode* skinnedFn = actor->GetFaceNodeSkinned();
        if (!skinnedFn || skinnedFn == primaryFaceNode) return;

        for (auto& ch : skinnedFn->GetChildren()) {
            if (!ch) continue;
            auto* g = ch->AsGeometry();
            if (!g || !g->name.c_str()) continue;
            const std::string_view sv(g->name.c_str());
            using Registry = metahead_fw::MultiPackRegistry;
            const auto receiver = Registry::HeadSurfaceFor(pack, sv);

            if (receiver == Registry::HeadSurface::face) {
                auto* lp = g->lightingShaderProp_cast();
                if (!lp || !lp->material || lp->material->GetFeature() != RE::BSShaderMaterial::Feature::kFaceGen) continue;
                if (g->GetUserData()!=actor) continue;
                MatchCharacterRain(actor,g,ReadCharacterRain(actor,slot.boundHeadGeom.get()));
                auto* curMat = static_cast<RE::BSLightingShaderMaterialFacegen*>(lp->material);
                auto source = slot.cachedBodyShaderParams;
                if (!source.valid && slot.boundHeadGeom && slot.boundHeadProp &&
                    slot.boundHeadGeom->lightingShaderProp_cast()==slot.boundHeadProp &&
                    slot.boundHeadProp->material==slot.installedHeadMat && slot.installedHeadMat) {
                    const auto* primary = static_cast<RE::BSLightingShaderMaterialFacegen*>(slot.installedHeadMat);
                    source.valid = metahead::copyTorsoLighting(*primary,source);
                }
                const auto originalFlags=ReceiverLightingFlags::Read(lp);
                const bool specMatches = !source.valid || (curMat->specularColor == source.specularColor &&
                    curMat->specularPower == source.specularPower && curMat->specularColorScale == source.specularColorScale &&
                    curMat->subSurfaceLightRolloff == source.subSurfaceLightRolloff && curMat->rimLightPower == source.rimLightPower);
                if (curMat->diffuseTexture.get() == slot.niBase.get() && curMat->detailTexture.get() == slot.niNeutralDetail.get() &&
                    curMat->normalTexture.get() == slot.niNorm.get() && curMat->tintTexture.get() == slot.niTint.get() &&
                    curMat->rimSoftLightingTexture.get() == slot.niSoft.get() && curMat->subsurfaceTexture.get() == slot.niSoft.get() &&
                    curMat->specularBackLightingTexture.get() == slot.niSpec.get() && specMatches && source.flags.matches(originalFlags) &&
                    (!slot.appliedReceiverSet || curMat->textureSet.get()==slot.appliedReceiverSet.get())) continue;

                auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
                RendererLockGuard lock(renderer);
                std::unique_ptr<RE::BSLightingShaderMaterialFacegen, ScrapFacegenMaterialDeleter> tmpMat(
                    RE::BSLightingShaderMaterialBase::CreateMaterial<RE::BSLightingShaderMaterialFacegen>());
                if (tmpMat) {
                    tmpMat->CopyMembers(curMat);
                    tmpMat->diffuseTexture = slot.niBase;
                    tmpMat->normalTexture = slot.niNorm;
                    tmpMat->specularBackLightingTexture = slot.niSpec;
                    tmpMat->rimSoftLightingTexture = slot.niSoft;
                    tmpMat->tintTexture = slot.niTint;
                    tmpMat->detailTexture = slot.niNeutralDetail;
                    tmpMat->subsurfaceTexture = slot.niSoft;
                    if (source.valid) metahead::copyTorsoLighting(source,*tmpMat);
                    BindReceiverSet(*tmpMat,slot.appliedReceiverSet.get(),slot.appliedReceiverAlias,actor->GetFormID());
                    RE::BSTSmartPointer<RE::BSShaderMaterial> prevMat(lp->material);
                    InstallReceiverMaterial(*lp,*tmpMat,slot.appliedReceiverSet.get());
                    source.flags.apply(lp);
                    lp->SetupGeometry(g);
                    lp->FinishSetupGeometry(g);
                    SaveOrUpdateSecondaryCloneBackup(slot, g, lp, prevMat.get(), lp->material,originalFlags);
                }
            } else if (receiver == Registry::HeadSurface::eyes && slot.niEyeCol && slot.niEyeNrm) {
                auto* lp = g->lightingShaderProp_cast();
                if (!lp || !lp->material || lp->material->GetFeature() != RE::BSShaderMaterial::Feature::kEye) continue;
                auto* curEye = static_cast<RE::BSLightingShaderMaterialEye*>(lp->material);
                if (curEye->diffuseTexture.get() == slot.niEyeCol.get()) continue;

                auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
                RendererLockGuard lock(renderer);
                std::unique_ptr<RE::BSLightingShaderMaterialEye, ScrapEyeMaterialDeleter> tmpEye(
                    RE::BSLightingShaderMaterialBase::CreateMaterial<RE::BSLightingShaderMaterialEye>());
                if (tmpEye) {
                    tmpEye->CopyMembers(curEye);
                    tmpEye->diffuseTexture = slot.niEyeCol;
                    tmpEye->normalTexture = slot.niEyeNrm;
                    RE::BSTSmartPointer<RE::BSShaderMaterial> prevEye(lp->material);
                    lp->SetMaterial(tmpEye.get(), true);
                    lp->SetupGeometry(g);
                    lp->FinishSetupGeometry(g);
                    SaveOrUpdateSecondaryCloneBackup(slot, g, lp, prevEye.get(), lp->material);
                }
            } else if (slot.hairTintActive || slot.facialHairTintActive) {
                auto* lp = g->lightingShaderProp_cast();
                if (!lp || !lp->material) continue;
                const auto* mg = g_registry.FindModularGroomByGeometryNode(sv);
                const auto feature=lp->material->GetFeature();
                auto* curHair = static_cast<RE::BSLightingShaderMaterialBase*>(lp->material);
                const std::string_view curDiffSv = (curHair->diffuseTexture && curHair->diffuseTexture->name.c_str())
                    ? std::string_view(curHair->diffuseTexture->name.c_str()) : std::string_view{};
                const bool isScalpClone = metahead::isScalpOverlayMesh(sv, mg ? std::string_view(mg->scalpNode) : std::string_view{}, curDiffSv);
                const bool legacyTint=feature==RE::BSShaderMaterial::Feature::kHairTint;
                if (!legacyTint && !isScalpClone && !(mg && mg->matteFiber && feature==RE::BSShaderMaterial::Feature::kDefault)) continue;
                const bool isFacialClone =
                    (mg && (mg->category == metahead_fw::GroomCategory::kEyebrow || mg->category == metahead_fw::GroomCategory::kBeard)) ||
                    (!mg && (ContainsCI(sv, "Brow") || ContainsCI(sv, "Beard") || ContainsCI(sv, "Mustache")));
                const bool wantThisTint = isFacialClone ? slot.facialHairTintActive : slot.hairTintActive;
                if (!wantThisTint) continue;
                const auto& originals = isFacialClone ? slot.facialHairTintBackups : slot.hairTintBackups;
                const auto source = std::find_if(originals.begin(), originals.end(), [&](const auto& item) {
                    return item.geom && item.geom->name.c_str() && sv == item.geom->name.c_str() &&
                        item.prop && item.geom->lightingShaderProp_cast() == item.prop && item.installedMat &&
                        item.prop->material == item.installedMat;
                });
                if (source == originals.end()) continue;
                const auto primaryFeature = source->installedMat->GetFeature();
                if (primaryFeature != feature && !isScalpClone) continue;
                auto* primary=static_cast<RE::BSLightingShaderMaterialBase*>(source->installedMat);
                const auto cloneGpuGroomTex=primary->diffuseTexture;
                const auto* sourceTint = (primaryFeature == RE::BSShaderMaterial::Feature::kHairTint)
                    ? static_cast<RE::BSLightingShaderMaterialHairTint*>(primary) : nullptr;
                if (primaryFeature == feature && curHair->diffuseTexture==cloneGpuGroomTex && (!sourceTint ||
                    static_cast<RE::BSLightingShaderMaterialHairTint*>(curHair)->tintColor==sourceTint->tintColor)) continue;
                auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
                RendererLockGuard lock(renderer);
                std::unique_ptr<RE::BSLightingShaderMaterialBase, ScrapGroomMaterialDeleter> tmpHair(
                    RE::BSLightingShaderMaterialBase::CreateMaterial(primaryFeature));
                if (tmpHair) {
                    if (primaryFeature == feature) {
                        tmpHair->CopyMembers(curHair);
                    } else {
                        tmpHair->specularColor                  = curHair->specularColor;
                        tmpHair->diffuseTexture                 = curHair->diffuseTexture;
                        tmpHair->diffuseRenderTargetSourceIndex = curHair->diffuseRenderTargetSourceIndex;
                        tmpHair->normalTexture                  = curHair->normalTexture;
                        tmpHair->rimSoftLightingTexture         = curHair->rimSoftLightingTexture;
                        tmpHair->specularBackLightingTexture    = curHair->specularBackLightingTexture;
                        tmpHair->textureClampMode               = curHair->textureClampMode;
                        tmpHair->textureSet                     = curHair->textureSet;
                        tmpHair->materialAlpha                  = curHair->materialAlpha;
                        tmpHair->refractionPower                = curHair->refractionPower;
                        tmpHair->specularPower                  = curHair->specularPower;
                        tmpHair->specularColorScale             = curHair->specularColorScale;
                        tmpHair->subSurfaceLightRolloff         = curHair->subSurfaceLightRolloff;
                        tmpHair->rimLightPower                  = curHair->rimLightPower;
                    }
                    if (cloneGpuGroomTex) tmpHair->diffuseTexture=cloneGpuGroomTex;
                    if (isScalpClone && primaryFeature == RE::BSShaderMaterial::Feature::kDefault) {
                        tmpHair->specularColorScale = metahead::ScalpOverlayShaderPolicy::clampSpecularScale(tmpHair->specularColorScale);
                    }
                    if (sourceTint) static_cast<RE::BSLightingShaderMaterialHairTint*>(tmpHair.get())->tintColor=sourceTint->tintColor;
                    RE::BSTSmartPointer<RE::BSShaderMaterial> prevHair(lp->material);
                    const std::uint64_t savedFlags = lp->flags.underlying();
                    bool modifiedFlags = false;
                    if (isScalpClone) {
                        modifiedFlags = true;
                        for (unsigned bit : metahead::ScalpOverlayShaderPolicy::kClearedFlagBits) {
                            if (primaryFeature != RE::BSShaderMaterial::Feature::kDefault && bit == 18u) continue;
                            if ((savedFlags & (std::uint64_t{ 1 } << bit)) != 0u) {
                                lp->SetFlags(static_cast<RE::BSShaderProperty::EShaderPropertyFlag8>(bit), false);
                            }
                        }
                        lp->DoClearRenderPasses();
                    }
                    lp->SetMaterial(tmpHair.get(), true);
                    lp->SetupGeometry(g);
                    lp->FinishSetupGeometry(g);
                    SaveOrUpdateSecondaryCloneBackup(slot, g, lp, prevHair.get(), lp->material, {}, savedFlags, modifiedFlags);
                }
            }
        }
    }

    static void SyncAccessorySocketLocked(
        RE::Actor* actor,
        const std::vector<RE::NiPointer<RE::BSGeometry>>& candidates,
        UnifiedActorSlot& slot,
        const metahead_fw::ActorCustomizationState& evalSt)
    {
        if (!actor) return;
        RE::NiAVObject* headBoneObj = actor->GetNodeByName("NPC Head [Head]");
        RE::NiNode* headBone = headBoneObj ? headBoneObj->AsNode() : nullptr;
        if (!headBone) return;

        RE::NiNode* accSocket = nullptr;
        for (auto& ch : headBone->GetChildren()) {
            if (ch && ch->name.c_str() && std::strcmp(ch->name.c_str(), "MH_AccSocket") == 0) {
                accSocket = ch->AsNode();
                break;
            }
        }
        if (!accSocket) {
            accSocket = RE::NiNode::Create(1);
            if (!accSocket) return;
            accSocket->name = RE::BSFixedString("MH_AccSocket");
            headBone->AttachChild(accSocket, true);
        }

        const auto autoDelta = slot.accessoryBridgeOffset;
        const float ox = std::clamp(autoDelta.x + evalSt.accessoryFitOffsetX, -5.0f, 5.0f);
        const float oy = std::clamp(autoDelta.y + evalSt.accessoryFitOffsetY, -5.0f, 5.0f);
        const float oz = std::clamp(autoDelta.z + evalSt.accessoryFitOffsetZ, -6.0f, 6.0f);
        const float sc = std::clamp(evalSt.accessoryFitScale, 0.80f, 1.25f);
        const float pitchRad = std::clamp(evalSt.accessoryFitPitchDeg, -20.0f, 20.0f) * (std::numbers::pi_v<float> / 180.0f);
        const float cp = std::cos(pitchRad);
        const float sp = std::sin(pitchRad);

        agy_m3::Mat3 localRot = agy_m3::Mat3::Identity();
        localRot.m[1][1] =  cp; localRot.m[1][2] = -sp;
        localRot.m[2][1] =  sp; localRot.m[2][2] =  cp;

        accSocket->local.translate = { ox, oy, oz };
        accSocket->local.scale = sc;
        accSocket->local.rotate = ToNiMat3(localRot);

        const agy_m3::Mat3 headWorldR = ToCoreMat3(headBone->world.rotate);
        const agy_m3::Vec3 offWorld = headWorldR.Mul({ ox, oy, oz }) * headBone->world.scale;
        accSocket->world.scale = headBone->world.scale * sc;
        accSocket->world.rotate = ToNiMat3(headWorldR * localRot);
        accSocket->world.translate = {
            headBone->world.translate.x + offWorld.x,
            headBone->world.translate.y + offWorld.y,
            headBone->world.translate.z + offWorld.z
        };

        // Exclude worn solid headwear (biped slots kHead/kHair/kLongHair) from MH_AccSocket
        // redirection so AlignVisor's eye-slit alignment against `NPC Head [Head]` is never
        // cancelled out by moving the helmet up along with the face. Also defensively restore
        // any geometry that was previously redirected and now belongs to a worn headwear root.
        const auto excludedHeadwearRoots = CollectHeadwearExclusionRoots(actor);
        if (!excludedHeadwearRoots.empty() && !slot.redirectedAccessoryBones.empty()) {
            std::vector<RedirectedAccessoryBone> kept;
            kept.reserve(slot.redirectedAccessoryBones.size());
            for (auto& rb : slot.redirectedAccessoryBones) {
                if (rb.geom && IsDescendantOfAnyRoot(rb.geom.get(), excludedHeadwearRoots)) {
                    if (!TryRestoreAccessoryBone(rb)) {
                        kept.push_back(std::move(rb));
                    }
                } else {
                    kept.push_back(std::move(rb));
                }
            }
            slot.redirectedAccessoryBones = std::move(kept);
        }

        // Redirect head-only NiSkinInstance bones (e.g., Slot 55 Glasses, circlets, earrings) onto MH_AccSocket
        auto isTorsoOrLimbBoneName = [](std::string_view bn) noexcept -> bool {
            return ContainsCI(bn, "Spine") || ContainsCI(bn, "Pelvis") || ContainsCI(bn, "Clavicle") ||
                   ContainsCI(bn, "UpperArm") || ContainsCI(bn, "Forearm") || ContainsCI(bn, "Hand") ||
                   ContainsCI(bn, "Thigh") || ContainsCI(bn, "Calf") || ContainsCI(bn, "Foot") ||
                   ContainsCI(bn, "Breast") || ContainsCI(bn, "Butt");
        };

        for (const auto& candidate : candidates) {
            auto* g = candidate.get();
            if (g->GetAppCulled()) continue;
            if (IsDescendantOfAnyRoot(g, excludedHeadwearRoots)) continue;
            auto skin = g->GetGeometryRuntimeData().skinInstance;
            if (!skin || !skin->bones || skin->numMatrices == 0u || skin->numMatrices > 4u) continue;
            SkinTryLockGuard skinLock(skin.get());
            if (!skinLock.acquired || !skin->bones || skin->numMatrices == 0u || skin->numMatrices > 4u) continue;
            bool hasTorsoBone = false;
            std::int32_t headIdx = -1;
            for (std::uint32_t b = 0; b < skin->numMatrices; ++b) {
                RE::NiAVObject* bone = skin->bones[b];
                if (!bone) continue;
                if (bone == headBone) {
                    headIdx = static_cast<std::int32_t>(b);
                } else if (bone != accSocket) {
                    const char* bnm = bone->name.c_str();
                    if (bnm && isTorsoOrLimbBoneName(bnm)) {
                        hasTorsoBone = true;
                        break;
                    }
                }
            }
            if (!hasTorsoBone && headIdx >= 0) {
                const std::uint32_t uIdx = static_cast<std::uint32_t>(headIdx);
                bool alreadyRecorded = false;
                for (const auto& rb : slot.redirectedAccessoryBones) {
                    if (rb.geom.get() == g && rb.boneIdx == uIdx) {
                        alreadyRecorded = true;
                        break;
                    }
                }
                skin->bones[uIdx] = accSocket;
                if (skin->boneWorldTransforms) skin->boneWorldTransforms[uIdx] = &accSocket->world;
                if (!alreadyRecorded) {
                    slot.redirectedAccessoryBones.push_back(
                        RedirectedAccessoryBone{
                            RE::NiPointer<RE::BSGeometry>(g),
                            uIdx,
                            RE::NiPointer<RE::NiAVObject>(headBone),
                            RE::NiPointer<RE::NiNode>(accSocket)
                        });
                }
            }
        }
    }

    ID3D11ShaderResourceView* LoadOrCacheVfsTextureSrvLocked(ID3D11Device* dev, std::string_view rawPath, bool skin2D=false,
                                                         std::unordered_set<std::string>* refreshedKeys=nullptr) {
        rawPath = metahead::relativeSkinResource(rawPath);
        if (!dev || rawPath.empty()) return nullptr;
        std::string norm = "textures\\";
        norm.reserve(rawPath.size() + 12u);
        for (char ch : rawPath) {
            norm.push_back(ch == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }

        const std::string key=skin2D ? "skin2d|"+norm : norm;
        // The same DDS can be named by multiple slots. Reload each canonical key once
        // per edit so earlier raw views remain owned until the actor has retained them.
        const bool reload=refreshedKeys && refreshedKeys->insert(key).second;
        if (reload) vfsSkinSrvCache.erase(key);
        if (auto it = vfsSkinSrvCache.find(key); it != vfsSkinSrvCache.end()) {
            return it->second.Get();
        }
        const auto now=GetTickCount64();
        if (!reload && vfsMissingPaths.waiting(key,now)) {
            return nullptr;
        }

        std::vector<std::uint8_t> bytes;
        if (!ReadVirtualAssetBytes(norm, bytes) || bytes.empty() || (skin2D && !metahead::isFlatSkinDds(bytes))) {
            vfsMissingPaths.miss(key,now);
            return nullptr;
        }
        ComPtr<ID3D11ShaderResourceView> srv;
        std::string err;
        if (!agy_m2::CreateSrvFromDdsBytes(dev, bytes.data(), bytes.size(), srv, err) || !srv) {
            vfsMissingPaths.miss(key,now);
            return nullptr;
        }
        ID3D11ShaderResourceView* rawPtr = srv.Get();
        vfsSkinSrvCache.insert_or_assign(key, std::move(srv));
        return rawPtr;
    }

    bool ResolveActorTorsoSkinInputsLocked(
        RE::Actor* actor,
        const UnifiedActorHarvest& hv,
        UnifiedActorSlot& slot,
        const agy_m3::CanonicalGeometryPack& geometry, std::string_view packId,
        ID3D11ShaderResourceView*& outDiffSrv,
        ID3D11ShaderResourceView*& outNormSrv,
        ID3D11ShaderResourceView*& outSpecSrv,
        ID3D11ShaderResourceView*& outSoftSrv,
        bool& outBodyIsMSN,
        float& outTintR,
        float& outTintG,
        float& outTintB,
        const char*& source)
    {
        outDiffSrv = nullptr;
        outNormSrv = nullptr;
        outSpecSrv = nullptr;
        outSoftSrv = nullptr;
        outBodyIsMSN = true;
        outTintR = outTintG = outTintB = 1.0f;
        if (!actor) return false;
        auto* npc = actor->GetActorBase();
        auto* race = actor->GetRace();
        if (!race && npc) race = npc->race;
        const bool isMale = npc && npc->GetSex() == RE::SEX::kMale;
        auto* skinArmo = npc && npc->skin ? npc->skin : (race ? race->skin : nullptr);
        const std::uint32_t recordTint = npc ? npc->bodyTintColor.red | (npc->bodyTintColor.green << 8) |
                                               (npc->bodyTintColor.blue << 16) : 0u;
        const std::array<std::uint32_t,5> identity{race ? race->GetFormID() : 0u, skinArmo ? skinArmo->GetFormID() : 0u,
                                                  isMale ? 1u : 0u, recordTint, hv.nakedTorsoTextures ? hv.nakedTorsoTextures->GetFormID() : 0u};
        // 1. Live exposed torso skin geometry (`3BA`, `CBBE`, `BHUNP`, `HIMBO`, skin-exposing armor):
        //    read exact live SRVs + tint + `BSLightingShaderMaterialBase` specular/subsurface uniforms, and cache on `slot`!
        auto* cleanBodyMat = TorsoSkinMaterial(hv.primaryBodyProp,hv.nakedTorsoTextures);
        const auto* diffuse=cleanBodyMat ? SkinMapName(*cleanBodyMat,SkinMapSlot::kDiffuse,cleanBodyMat->diffuseTexture) : "";
        auto* bodyAlpha=hv.primaryBodyGeom ? hv.primaryBodyGeom->GetGeometryRuntimeData().alphaProperty.get() : nullptr;
        const bool eligible = hv.primaryBodyGeom && cleanBodyMat && (!bodyAlpha || !bodyAlpha->GetAlphaBlending()) &&
            (!hv.primaryBodyGeom->GetUserData() || hv.primaryBodyGeom->GetUserData()==actor) &&
            metahead_fw::IsGenuineTorsoSkinGeometry(hv.primaryBodyGeom->name.empty() ? "" : hv.primaryBodyGeom->name.c_str(),
                                                    diffuse, true, IsReceiverSkinMap(diffuse,hv.nakedTorsoTextures,SkinMapSlot::kDiffuse));
        auto* dSrv = eligible ? metahead::flatSkinView(GetSrvFromNiTex(cleanBodyMat->diffuseTexture.get())) : nullptr;
        auto* nSrv = eligible ? metahead::flatSkinView(GetSrvFromNiTex(cleanBodyMat->normalTexture.get())) : nullptr;
        const bool conflictingPair = eligible && !(dSrv && nSrv) && slot.hasCachedLiveTorsoSkin &&
            std::string_view(slot.cachedBodyOrigin) == "live" &&
            (metahead::conflictsWithCachedSkin(diffuse,slot.cachedBodyDiffusePath,dSrv,slot.cachedBodyDiffSrv.Get()) ||
             metahead::conflictsWithCachedSkin(SkinMapName(*cleanBodyMat,SkinMapSlot::kNormal,cleanBodyMat->normalTexture),slot.cachedBodyNormalPath,
                                               nSrv,slot.cachedBodyNormSrv.Get()));
        const auto change = slot.torsoSkinOwner.observe(identity,packId,conflictingPair);
        if (change.restoreFace && slot.gpuActive) {
            RestoreBoundHeadSkin(slot,true);
            RestoreFaceLayerVisibility(slot);
        }
        if (change.discardInputs) {
            slot.retryTorsoSourceAt = 0;
            slot.hasCachedLiveTorsoSkin = false;
            slot.cachedBodyShaderParams = {};
            slot.cachedBodyDiffSrv.Reset();
            slot.cachedBodyNormSrv.Reset();
            slot.cachedBodySpecSrv.Reset();
            slot.cachedBodySoftSrv.Reset();
            slot.cachedBodyDiffusePath.clear();
            slot.cachedBodyNormalPath.clear();
            slot.auxiliaryBodyNormal.clear();
            slot.auxiliaryBodySpec.clear();
            slot.bodyCompanions={};
        }
        const auto now=GetTickCount64();
        const bool reload=std::exchange(slot.reloadDeclaredSkinFiles,false);
        const bool retryPreferred=slot.retryTorsoSourceAt && now>=slot.retryTorsoSourceAt;
        // Preserve actor-local texture overrides in armour. A removed skin surface cannot
        // supply current sweat/gloss scalars, which may have changed since its last draw.
        if (!eligible && slot.hadVisibleTorso && !change.discardInputs)
            slot.cachedBodyShaderParams=BodyTemplateLocked(actor,packId,hv.nakedTorsoTextures,geometry).surface.lighting;
        if (!eligible || (dSrv && nSrv)) slot.hadVisibleTorso=eligible;
        const auto input = metahead::chooseTorsoSkinSource(dSrv && nSrv,
            !retryPreferred && slot.hasCachedLiveTorsoSkin && slot.cachedBodyDiffSrv && slot.cachedBodyNormSrv);
        if (input == metahead::TorsoSkinSource::live) {
            source = "live";
            slot.cachedBodyOrigin = "live";
            slot.cachedBodyDiffusePath = diffuse;
            slot.cachedBodyNormalPath = SkinMapName(*cleanBodyMat,SkinMapSlot::kNormal,cleanBodyMat->normalTexture);
            auto* set=cleanBodyMat->textureSet.get();
            if (set && !HasAdvancedSkinRenderer()) {
                const auto* extra=set->GetTexturePath(SkinMapSlot::kEnvironment);
                const auto* wet=set->GetTexturePath(SkinMapSlot::kMultilayer);
                if ((extra && *extra && !metahead::advanced::texturePath(extra).empty()) ||
                        (wet && *wet && !metahead::advanced::texturePath(wet).empty()))
                    g_receiverSlotsObserved.store(true,std::memory_order_relaxed);
            }
            if (HasAdvancedSkinRenderer()) {
                const char* normal=set ? set->GetTexturePath(SkinMapSlot::kNormal) : nullptr;
                const char* spec=set ? set->GetTexturePath(SkinMapSlot::kSpecular) : nullptr;
                slot.bodyCompanions=DeclaredSkinCompanions(set);
                slot.auxiliaryBodyNormal=normal && *normal ? normal : slot.cachedBodyNormalPath.c_str();
                slot.auxiliaryBodySpec=cleanBodyMat->specularBackLightingTexture ?
                    (spec && *spec ? spec : SkinTextureName(cleanBodyMat->specularBackLightingTexture)) : "";
            }
            outDiffSrv = dSrv;
            outNormSrv = nSrv;
            outSoftSrv = metahead::flatSkinView(GetSrvFromNiTex(cleanBodyMat->rimSoftLightingTexture.get()));
            outSpecSrv = metahead::flatSkinView(GetSrvFromNiTex(cleanBodyMat->specularBackLightingTexture.get()));
            outBodyIsMSN = hv.primaryBodyProp->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kModelSpaceNormals);
            outTintR = std::clamp(cleanBodyMat->tintColor.red,   0.0f, 1.0f);
            outTintG = std::clamp(cleanBodyMat->tintColor.green, 0.0f, 1.0f);
            outTintB = std::clamp(cleanBodyMat->tintColor.blue,  0.0f, 1.0f);

            slot.cachedBodyDiffSrv = outDiffSrv;
            slot.cachedBodyNormSrv = outNormSrv;
            slot.cachedBodySpecSrv = outSpecSrv;
            slot.cachedBodySoftSrv = outSoftSrv;
            slot.cachedBodyIsMSN   = outBodyIsMSN;
            slot.cachedBodyTintRGB[0] = outTintR;
            slot.cachedBodyTintRGB[1] = outTintG;
            slot.cachedBodyTintRGB[2] = outTintB;
            slot.cachedBodyShaderParams.valid = metahead::copyTorsoLighting(*cleanBodyMat,slot.cachedBodyShaderParams);
            slot.cachedBodyShaderParams.flags=ReceiverLightingFlags::Read(hv.primaryBodyProp);
            slot.hasCachedLiveTorsoSkin = true;
            slot.retryTorsoSourceAt = 0;
            return true;
        }

        // 2. Closed Full-Coverage Armor (Slot 32 hides torso skin mesh completely, e.g. Dwarven/Ebony/Daedric):
        //    First reuse the actor's cached live torso skin SRVs if already observed in this session!
        if (input == metahead::TorsoSkinSource::cached) {
            source = "cached";
            outDiffSrv   = slot.cachedBodyDiffSrv.Get();
            outNormSrv   = slot.cachedBodyNormSrv.Get();
            outSpecSrv   = slot.cachedBodySpecSrv.Get();
            outSoftSrv   = slot.cachedBodySoftSrv.Get();
            outBodyIsMSN = slot.cachedBodyIsMSN;
            outTintR     = slot.cachedBodyTintRGB[0];
            outTintG     = slot.cachedBodyTintRGB[1];
            outTintB     = slot.cachedBodyTintRGB[2];
            return true;
        }

        // 3. Actor spawned directly in closed full-coverage armor:
        //    Resolve true naked Slot 32 (`kBody`) `TESObjectARMA -> BGSTextureSet` via Skyrim VFS!
        auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
        ComPtr<ID3D11Device> devHolder;
        ComPtr<ID3D11DeviceContext> ctxHolder;
        if (!AcquireCanonicalD3D11DeviceAndContext(renderer, devHolder, ctxHolder)) return false;
        ID3D11Device* dev = devHolder.Get();
        const std::string fallbackDiff = isMale
            ? "textures\\actors\\character\\male\\malebody_1.dds"
            : "textures\\actors\\character\\female\\femalebody_1.dds";
        const std::string fallbackNorm = isMale
            ? "textures\\actors\\character\\male\\malebody_1_msn.dds"
            : "textures\\actors\\character\\female\\femalebody_1_msn.dds";
        const std::string fallbackSoft = isMale
            ? "textures\\actors\\character\\male\\malebody_1_sk.dds"
            : "textures\\actors\\character\\female\\femalebody_1_sk.dds";
        const std::string fallbackSpec = isMale
            ? "textures\\actors\\character\\male\\malebody_1_s.dds"
            : "textures\\actors\\character\\female\\femalebody_1_s.dds";

        const auto& bodyTemplate = BodyTemplateLocked(actor,packId,hv.nakedTorsoTextures,geometry);
        const auto& model = bodyTemplate.surface;
        std::string diffPath = model.diffuse.empty() ? fallbackDiff : model.diffuse;
        std::string normPath = model.normal.empty() ? fallbackNorm : model.normal;
        std::string softPath = model.soft.empty() ? fallbackSoft : model.soft;
        std::string specPath = model.gloss.empty() ? fallbackSpec : model.gloss;
        bool isMsn = model.normal.empty() || model.modelSpaceNormals;

        auto* txst = hv.nakedTorsoTextures;
        bool recordDiffuse = false;
        if (txst) {
            using TexSlot = RE::BSTextureSet::Textures::Texture;
            if (const char* p = txst->textures[TexSlot::kDiffuse].textureName.c_str(); p && *p) {
                diffPath = p;
                recordDiffuse = true;
            }
            if (const char* p = txst->textures[TexSlot::kNormal].textureName.c_str(); p && *p) {
                normPath = p;
                isMsn = txst->flags.any(RE::BGSTextureSet::Flag::kHasModelSpaceNormalMap) || ContainsCI(normPath, "_msn");
            }
            if (const char* p = txst->textures[TexSlot::kSubsurfaceTint].textureName.c_str(); p && *p) softPath = p;
            if (const char* p = txst->textures[TexSlot::kSpecular].textureName.c_str(); p && *p) specPath = p;
        }

        // Texture-set overrides can supply the wrong asset in a single slot,
        // including a cubemap in the skin gloss or diffuse slot.
        if (NonSkinMap(diffPath,recordDiffuse) || metahead::isOtherBodyPartTexture(diffPath)) {
            recordDiffuse = false;
            diffPath = fallbackDiff;
            normPath = fallbackNorm;
            softPath = fallbackSoft;
            specPath = fallbackSpec;
            isMsn = true;
        }
        if (NonSkinMap(normPath,txst!=nullptr)) { normPath=fallbackNorm; isMsn=true; }
        if (recordDiffuse) {
            softPath=DeclaredSkinPath(txst,SkinMapSlot::kSubsurfaceTint);
            specPath=DeclaredSkinPath(txst,SkinMapSlot::kSpecular);
        }
        if (NonSkinDetailMap(softPath,txst!=nullptr)) softPath.clear();
        if (NonSkinDetailMap(specPath,txst!=nullptr)) specPath.clear();
        bool missingPreferred=false;
        std::unordered_set<std::string> refreshedKeys;
        auto readSkin=[&](const std::string& path) {
            auto* result=LoadOrCacheVfsTextureSrvLocked(dev,path,true,reload ? &refreshedKeys : nullptr);
            if (!result) missingPreferred=true;
            return result;
        };
        outDiffSrv = readSkin(diffPath);
        if (!outDiffSrv && diffPath != fallbackDiff) {
            recordDiffuse = false;
            diffPath = fallbackDiff;
            outDiffSrv = readSkin(fallbackDiff);
        }
        outNormSrv = readSkin(normPath);
        if (!outNormSrv && normPath != fallbackNorm) {
            normPath = fallbackNorm;
            outNormSrv = readSkin(fallbackNorm);
            isMsn = true;
        }
        if (!outDiffSrv || !outNormSrv) return false;

        outSoftSrv = softPath.empty() ? nullptr : readSkin(softPath);
        outSpecSrv = specPath.empty() ? nullptr : readSkin(specPath);
        const bool hasPreferredSpec=outSpecSrv!=nullptr;
        outBodyIsMSN = isMsn;

        if (npc) {
            outTintR = std::clamp(static_cast<float>(npc->bodyTintColor.red)   / 255.0f, 0.0f, 1.0f);
            outTintG = std::clamp(static_cast<float>(npc->bodyTintColor.green) / 255.0f, 0.0f, 1.0f);
            outTintB = std::clamp(static_cast<float>(npc->bodyTintColor.blue)  / 255.0f, 0.0f, 1.0f);
        }

        slot.cachedBodyDiffSrv = outDiffSrv;
        slot.cachedBodyNormSrv = outNormSrv;
        slot.cachedBodySpecSrv = outSpecSrv;
        slot.cachedBodySoftSrv = outSoftSrv;
        slot.cachedBodyIsMSN   = outBodyIsMSN;
        slot.cachedBodyShaderParams = model.lighting;
        slot.retryTorsoSourceAt = missingPreferred ? now+metahead::MissingSkinPaths::retryMs : bodyTemplate.retryMissingModelAt;
        slot.cachedBodyOrigin = recordDiffuse ? "skin-record" : "naked-body";
        slot.cachedBodyDiffusePath = diffPath;
        slot.cachedBodyNormalPath = normPath;
        slot.bodyCompanions=recordDiffuse ? metahead::advanced::CompanionMaps{} : model.companions;
        if (txst) {
            if (auto q=DeclaredSkinPath(txst,SkinMapSlot::kEnvironment); !q.empty()) slot.bodyCompanions.response=std::move(q);
            if (auto q=DeclaredSkinPath(txst,SkinMapSlot::kMultilayer); !q.empty()) slot.bodyCompanions.wet=std::move(q);
        }
        if (!slot.bodyCompanions.response.empty() || !slot.bodyCompanions.wet.empty())
            g_receiverSlotsObserved.store(true,std::memory_order_relaxed);
        if (HasAdvancedSkinRenderer()) {
            slot.auxiliaryBodyNormal=normPath;
            slot.auxiliaryBodySpec=hasPreferredSpec ? specPath : "";
        }
        source = slot.cachedBodyOrigin;
        slot.cachedBodyTintRGB[0] = outTintR;
        slot.cachedBodyTintRGB[1] = outTintG;
        slot.cachedBodyTintRGB[2] = outTintB;
        slot.hasCachedLiveTorsoSkin = true;
        return true;
    }

    // Original faces can have a different vertex count, head shape and bind frame.
    // Sample their private live rest stream and use that mesh's own coordinate system.
    static std::unique_ptr<metahead_fw::LoadedHeadPack> SampleOriginalFitReference(RE::Actor* actor) {
        auto* face=actor->GetFaceNodeSkinned();
        if (!face) return {};
        const auto records=ActorFacePartRecords(actor->GetActorBase());
        for (const auto& child:face->GetChildren()) {
            auto* geo=child ? child->AsGeometry() : nullptr;
            if (!geo || !std::any_of(records.begin(),records.end(),[&](auto* p){
                return p->type.get()==RE::BGSHeadPart::HeadPartType::kFace && MatchesPartRecord(geo,p);
            })) continue;
            auto skin=geo->GetGeometryRuntimeData().skinInstance;
            if (!skin || !skin->skinData || !skin->bones) continue;
            auto result=std::make_unique<metahead_fw::LoadedHeadPack>();
            const char* names[]{"NPC Spine2 [Spn2]","NPC Neck [Neck]","NPC Head [Head]"};
            bool head=false;
            for (unsigned i=0;i<3;++i) {
                result->geomPack.restBones[i]=agy_m3::Mat4::Identity();
                for (unsigned b=0;b<std::min<unsigned>(skin->skinData->GetBoneCount(),skin->numMatrices);++b) {
                    if (!skin->bones[b] || skin->bones[b]->name!=names[i]) continue;
                    result->geomPack.restBones[i]=ToCoreMat4(skin->skinData->GetBoneDataSkinToBone(b).Invert());
                    if (i==2) head=true;
                    break;
                }
            }
            if (!head) continue;
            ExternalHairShapeState points{};
            points.geom.reset(geo);points.dynShape=geo->AsDynamicTriShape();points.triShape=geo->AsTriShape();
            if (!EnsureExternalHairOrigSnapshot(points) || points.origBase.size()<256) continue;
            result->geomPack.parts.emplace_back().restPos=std::move(points.origBase);
            result->geomLoaded=true;
            return result;
        }
        return {};
    }

    bool ApplyMountedBrows(UnifiedActorSlot& slot,const metahead_fw::ActorCustomizationState& state,
        const metahead_fw::LoadedHeadPack& receiver,const std::vector<agy_m3::Vec3>& live,
        const std::vector<RE::BSGeometry*>& assembly) {
        if (assembly.empty()) return true;
        const bool conform=state.metaHeadEnabled && state.geometryEngineEnabled;
        if (!conform && slot.mountedBrows.empty() && state.browFit==metahead_fw::ExternalBrowFit{}) return true;
        // A successful installation makes a new slot. Its assembly contains only this reference's copies.
        if (slot.mountedBrows.empty()) {
            for (auto* g:assembly) {
                auto& part=slot.mountedBrows.emplace_back().stream;
                part.geom.reset(g);
                part.dynShape=g->AsDynamicTriShape(); part.triShape=g->AsTriShape();
            }
        }
        std::vector<std::vector<agy_m3::Vec3>> targets;
        const auto& rest=receiver.geomPack.parts.front().restPos;
        agy_m3::Vec3 lower{},upper{};
        bool haveBounds=false;
        for (auto& brow:slot.mountedBrows) {
            auto& stream=brow.stream;
            if (!EnsureExternalHairOrigSnapshot(stream)) return false;
            if (brow.restCanon.empty()) {
                agy_m3::Mat4 fromMesh{};
                if (!ResolveExternalBindFrame(stream.geom.get(),receiver.geomPack.restBones,fromMesh,brow.toMesh,ToCoreMat4)) return false;
                for (auto v:stream.origBase) brow.restCanon.push_back(fromMesh.TransformPoint(v));
            }
            auto& points=targets.emplace_back();
            if (conform) {
                if (!brow.binding.valid && !metahead_fw::BindGroomToCanonicalFace(brow.restCanon,rest,state.packId,brow.binding)) return false;
                if (!metahead_fw::EvaluateConformedGroom(brow.restCanon,brow.binding,rest,live,points)) return false;
                for (size_t i=0;i<points.size();++i) {
                    const auto& b=brow.binding.vtxBinds[i];
                    float surface=0;
                    for (int j=0;j<4;++j) surface+=live[b.idx[j]].y*b.w[j];
                    points[i].y=std::max(points[i].y,std::min(surface+.09f,points[i].y+2.4f));
                }
            } else points=brow.restCanon;
            for (auto p:points) {
                if (!haveBounds) {lower=upper=p; haveBounds=true;}
                lower={std::min(lower.x,p.x),std::min(lower.y,p.y),std::min(lower.z,p.z)};
                upper={std::max(upper.x,p.x),std::max(upper.y,p.y),std::max(upper.z,p.z)};
            }
        }
        if (!haveBounds) return false;
        const auto centre=(lower+upper)*.5f;
        for (size_t i=0;i<targets.size();++i) {
            auto& brow=slot.mountedBrows[i];
            auto& stream=brow.stream;
            auto& points=targets[i];
            state.browFit.apply(points,centre);
            for (auto& p:points) p=brow.toMesh.TransformPoint(p);
            if (stream.dynShape) {
                if (!ApplyDualWriteToPart(stream.dynShape,points,stream.origBase,brow.previousNeutral,stream.hasOrig)) return false;
            } else {
                auto* renderer=RE::BSGraphics::Renderer::GetSingleton();
                if (!renderer || !stream.partition) return false;
                RendererLockGuard renderLock(renderer);
                auto* ctx=reinterpret_cast<ID3D11DeviceContext*>(renderer->GetRuntimeData().context);
                auto& part=*stream.partition;
                SkinTryLockGuard skinLock(part.skin.get());
                if (!ctx || !skinLock.acquired || (part.skin->skinPartition!=part.original && part.skin->skinPartition!=part.fitted)) return false;
                PublishHairStream(stream,points,ctx);
            }
        }
        return true;
    }

    bool SyncOriginalHairLocked(RE::Actor* actor,const metahead_fw::ActorCustomizationState& state) {
        const auto fid=actor->GetFormID();
        const auto lease=graftedBackups.find(fid);
        if (lease==graftedBackups.end() || (lease->second.hairAssembly.empty() && lease->second.browAssembly.empty())) return true;
        auto& slot=slots[fid];
        if (!slot) {
            slot=std::make_unique<UnifiedActorSlot>();
            slot->actorFormID=fid;
            slot->lastFaceNode.reset(actor->GetFaceNodeSkinned());
            for (auto* geo:lease->second.hairAssembly) {
                auto& part=slot->extHairStates.emplace_back();
                part.geom.reset(geo);part.dynShape=geo->AsDynamicTriShape();part.triShape=geo->AsTriShape();
                std::tie(part.surface,part.anatomicalCollider)=HairSurfaceRole(geo);
            }
        }
        if ((lease->second.browAssembly.empty() || (slot->mountedBrows.empty() && state.browFit==metahead_fw::ExternalBrowFit{})) &&
            !slot->hairJoints && !metahead_fw::HasNonDefaultHairFitParams(state) &&
            std::none_of(slot->extHairStates.begin(),slot->extHairStates.end(),[](const auto& p){return p.wasModified;})) return true;
        const auto hash=state.ComputeGeometryHash();
        if (slot->originalFitHash==hash) return true;
        if (!slot->originalFitReference) slot->originalFitReference=SampleOriginalFitReference(actor);
        const auto& receiver=slot->originalFitReference;
        if (!receiver || !ApplyMountedBrows(*slot,state,*receiver,receiver->geomPack.parts.front().restPos,lease->second.browAssembly)) return false;
        if (!slot->extHairStates.empty() && !ApplyHairAssembly(*slot,state,*receiver,receiver->geomPack.parts.front().restPos,{},
            actor->GetFaceNodeSkinned(),actor->Get3D(false))) return false;
        slot->originalFitHash=hash;
        return true;
    }

    bool MeasureAndApplyHairFitLocked(RE::Actor* actor,metahead_fw::ActorCustomizationState& state) {
        if (!actor || metahead_fw::HairFitStyleKey(state).empty()) return false;
        const auto fid=actor->GetFormID();
        auto sl=slots.find(fid);
        if (sl==slots.end() || !sl->second) return false;
        auto& slot=*sl->second;
        if (!state.metaHeadEnabled && !slot.originalFitReference)
            slot.originalFitReference=SampleOriginalFitReference(actor);
        auto* receiver=state.metaHeadEnabled ? g_registry.FindLoaded(state.packId) : slot.originalFitReference.get();
        if (!receiver || !receiver->geomLoaded || receiver->geomPack.parts.empty()) return false;
        const auto& rest=receiver->geomPack.parts.front().restPos;
        const auto& live=slot.prevAppliedBase[0].empty() ? rest : slot.prevAppliedBase[0];
        std::size_t count=0;
        for (auto& part:slot.extHairStates) if (part.surface) {
            if (!part.geom || !EnsureExternalHairOrigSnapshot(part)) return false;
            count+=part.origBase.size();
        }
        std::vector<agy_m3::Vec3> points;
        points.reserve(count);
        for (auto& part:slot.extHairStates) {
            if (!part.surface) continue;
            if (state.hairMode==1u) {
                agy_m3::Mat4 toFace{},toMesh{};
                if (!ResolveExternalBindFrame(part.geom.get(),receiver->geomPack.restBones,toFace,toMesh,ToCoreMat4)) return false;
                for (const auto& pos:part.origBase) points.push_back(toFace.TransformPoint(pos));
            } else {
                // The normal assembly pass registers donor hair on this receiver.
                // Measure that immutable stream before any manual or automatic fit.
                if (slot.crossHairSurface && (!part.fittedBase || part.fittedSurface.lock()!=slot.crossHairSurface)) return false;
                const auto& base=slot.crossHairSurface ? *part.fittedBase : part.origBase;
                points.insert(points.end(),base.begin(),base.end());
            }
        }
        auto fitted=state;
        metahead_fw::HairFitQuality q;
        metahead_fw::CranialAntiClipField skull;
        metahead_fw::BuildCranialAntiClipField(live,skull,receiver->cranialTriangles);
        const auto& sourceFace=state.hairMode==1u ? live : rest;
        if (!metahead_fw::SolveSmartExternalHairAutoFit(points,live,fitted,&sourceFace,&q,receiver->cranialTriangles,&skull) ||
            !ApplyHairAssembly(slot,fitted,*receiver,live,slot.fittedNeckSupport,actor->GetFaceNodeSkinned(),actor->Get3D(false),&skull)) return false;
        state=std::move(fitted);
        if (!state.metaHeadEnabled) slot.originalFitHash=state.ComputeGeometryHash();
        ++uiStateRevision;
        if (g_log) g_log->info("[HairFit] explicit actor={:08X} head={} style={} vertices={} sectors={} forehead={} frontHover={:.3f}->{:.3f} rear={} rearGap={:.3f}->{:.3f} rearOpening={:.3f} finalPenetration={:.3f}->{:.3f} surfaceTriangles={} offset=({:.2f},{:.2f},{:.2f}) pitch={:.2f} clearance={:.2f}",
            fid,state.packId,metahead_fw::HairFitStyleKey(state),points.size(),q.measuredSectors,
            q.frontalSectors,q.frontHoverBefore,q.frontHoverAfter,q.rearSectors,q.rearGapBefore,q.rearGapAfter,q.rearOpening,
            q.insideBefore,q.insideAfterSurface,receiver->cranialTriangles.size()/3,
            state.hairFitOffsetX,state.hairFitOffsetY,state.hairFitOffsetZ,state.hairFitPitchDeg,state.hairSkullPushOut);
        return true;
    }

    bool SyncActorLocked(RE::Actor* actor, bool force, const char* reason, bool routinePoll=false, bool justMounted=false, bool refreshSkin=false) {
        if (!actor) return false;
        if (actor->IsPlayerRef() && g_raceMenuGate.isPlayerSuspended(GetTickCount64(), IsRaceSexMenuOpen(RE::UI::GetSingleton()))) {
            return false;
        }
        RE::NiAVObject* root3D = actor->Get3D(false);
        if (!root3D) return false;

        const RE::FormID fid = actor->GetFormID();
        if (fid==originalPreviewActor) return false;
        const bool hasSceneMH = HasMetaHeadGeometryInScene(actor);
        auto stateIt = actorStates.find(fid);
        if (stateIt==actorStates.end()) {
            if (hasSceneMH) UnequipMetaHeadToVanillaLocked(actor);
            return false;
        }
        EnsurePackGenderCoherenceLocked(actor,stateIt->second);
        const bool verifiedFastCheck = routinePoll && !force && !justMounted &&
            stateIt->second.metaHeadEnabled &&
            stateIt->second.hasCapturedOrigHeadMetrics && stateIt->second.origHeadMetrics.neckLength > 0.f &&
            graftedBackups.contains(fid) &&
            graftedBackups.at(fid).hasMountedSelection(actor->GetFaceNodeSkinned(), stateIt->second);
        if (!verifiedFastCheck) {
            if (auto* dh=RE::TESDataHandler::GetSingleton()) {
                const auto available=[&](metahead_fw::GroomCategory category,const std::string& plugin,std::uint32_t local) {
                    auto* part=dh->LookupForm<RE::BGSHeadPart>(local,plugin);
                    using Type=RE::BGSHeadPart::HeadPartType;
                    const auto type=category==metahead_fw::GroomCategory::kHair ? Type::kHair :
                        category==metahead_fw::GroomCategory::kEyebrow ? Type::kEyebrows : Type::kFacialHair;
                    return part && part->type.get()==type && AreExpandedPartsReadableInVfs(dh,part,nullptr,nullptr);
                };
                if (metahead_fw::ReconcileMissingExternalParts(g_registry,stateIt->second,available)) ++uiStateRevision;
            }
        }
        if (!stateIt->second.metaHeadEnabled && stateIt->second.originalPartMask) {
            return EnsureOriginalPartsLocked(actor,stateIt->second) && SyncOriginalHairLocked(actor,stateIt->second);
        }
        if (!stateIt->second.metaHeadEnabled || !CanActorEquipMetaHead(actor)) {
            if (graftedBackups.contains(fid)) UnequipMetaHeadToVanillaLocked(actor);
            return false;
        }
        const auto& selected=stateIt->second;
        const auto mounted=graftedBackups.find(fid);
        const bool canReuseMount=justMounted ||
            (routinePoll && !force && selected.hasCapturedOrigHeadMetrics && selected.origHeadMetrics.neckLength>0.f);
        const bool verified=canReuseMount &&
            mounted!=graftedBackups.end() && mounted->second.hasMountedSelection(actor->GetFaceNodeSkinned(),selected);
        if (verified && g_log) g_crowdCounters.mountedHits.fetch_add(1,std::memory_order_relaxed);
        if (!verified && !EnsureActorHeadPartsAndHairLocked(actor,selected)) return false;
        root3D=actor->Get3D(false);
        if (!root3D) return false;
        const metahead_fw::ActorCustomizationState& savedSt = stateIt->second;
        const auto& evalSt = savedSt;
        metahead_fw::LoadedHeadPack* lpack = g_registry.FindLoaded(evalSt.packId);
        if (!lpack || !lpack->geomLoaded) return false;

        UnifiedActorSlot* existingSlot = nullptr;
        if (auto esIt = slots.find(fid); esIt != slots.end()) {
            existingSlot = esIt->second.get();
        }

        UnifiedActorHarvest hv{};
        hv.actor = actor;
        hv.nakedTorsoTextures = NakedTorsoTextureSet(actor);
        if (auto lease=graftedBackups.find(fid);lease!=graftedBackups.end()) {
            hv.fittedHairParts=&lease->second.hairAssembly;
            hv.fittedBrowParts=&lease->second.browAssembly;
        }
        int budget = 32768;
        int bestBodyScore = -1;
        HarvestUnifiedScene(root3D, false, budget, bestBodyScore, *lpack, evalSt, existingSlot, hv);

        auto* rainDonor=hv.primaryBodyGeom;
        if (!hv.faceNode || !hv.headGeom || !hv.headProp || !hv.headParts[0]) {
            return false;
        }

        auto& slotPtr = slots[fid];
        if (!slotPtr) {
            slotPtr = std::make_unique<UnifiedActorSlot>();
            slotPtr->actorFormID = fid;
        }
        UnifiedActorSlot& slot = *slotPtr;

        const bool isStudioPoseTarget = g_studioOpen.load(std::memory_order_relaxed) && (fid == g_studioCam.trackedFid);
        RE::BSDynamicTriShape* crossLash=nullptr;
        std::shared_ptr<const metahead_fw::LashPoseBinding> lashPose;
        for (const auto& ref:hv.conformedGroomDynShapes) {
            if (!ref.shape || ref.ownerPackId==evalSt.packId || !ref.shape->name.c_str()) continue;
            const auto* owner=g_registry.FindLoadedExact(ref.ownerPackId);
            if (owner && owner->lashPose && owner->lashRootNode==ref.shape->name.c_str()) {
                crossLash=ref.shape; lashPose=owner->lashPose; break;
            }
        }
        const bool newNeckSlot=UpsertFastManagedNode(
            hv.faceNode, hv.headParts[0], actor, &lpack->geomPack, lpack->geometryLease,
            lpack->neckMusclePsd.loaded ? &lpack->neckMusclePsd : nullptr,
            &lpack->meta.studioExpressions, evalSt, crossLash, lashPose,
            isStudioPoseTarget, isStudioPoseTarget ? g_studioCam.studioPreviewExpr : 0u
        );

        // A. MetaHead / Mod Hair Toggle + Headgear Policy:
        //    0 = Auto (ONLY full-head Slot 31 kHair encloses hair; open hoods Slot 30, circlets Slot 42, Slot 55 glasses KEEP hair!),
        //    1 = Always Show, 2 = Force Hide
        bool wornHairSlot = false;
        if (evalSt.showMetaHair && evalSt.hairMode != 2u && evalSt.helmetHairPolicy == 0u && g_cfg.enableHelmetHairOcclusion) {
            using Slot = RE::BGSBipedObjectForm::BipedObjectSlot;
            if (auto* wornHair = actor->GetWornArmor(Slot::kHair)) {
                const char* fullNm = wornHair->GetFullName();
                const char* edId = wornHair->GetFormEditorID();
                const std::string_view edSv = edId ? std::string_view(edId) : std::string_view{};
                const bool isInvisibleCollisionHelper =
                    !wornHair->GetPlayable() ||
                    !fullNm || fullNm[0] == '\0' ||
                    ContainsCI(edSv, "Collision") ||
                    ContainsCI(edSv, "Uvi_") ||
                    ContainsCI(edSv, "Virtual") ||
                    ContainsCI(edSv, "Helper");
                if (!isInvisibleCollisionHelper) {
                    wornHairSlot = true;
                }
            }
        }
        const bool shouldCullMetaHair = metahead_fw::ShouldHideStudioHair(evalSt.showMetaHair,evalSt.hairMode,
            evalSt.helmetHairPolicy,g_cfg.enableHelmetHairOcclusion,wornHairSlot);
        if (shouldCullMetaHair) {
            for (RE::NiAVObject* hNode : hv.metaHairAndScalpNodes) {
                if (hNode && !hNode->GetAppCulled()) {
                    hNode->SetAppCulled(true);
                    slot.helmetCulledNodes.emplace_back(hNode);
                }
            }
        } else {
            if (!slot.helmetCulledNodes.empty()) {
                for (auto& hc : slot.helmetCulledNodes) {
                    if (hc) hc->SetAppCulled(false);
                }
                slot.helmetCulledNodes.clear();
            }
            // Guarantee every sub-mesh & dismember partition (`31`, `41`, `130`, `131`, `141`, etc.) of the active
            // hairstyle is un-culled and partition-visible (prevents partial hair invisibility when SMP collision
            // armor or neck/body items toggle `SBP_41_LONGHAIR` / `SBP_31_HAIR` partition flags off!).
            const auto* hairStyle=evalSt.hairMode==0u ?
                g_registry.FindModularGroom(metahead_fw::GroomCategory::kHair,evalSt.selectedModularHairKey) : nullptr;
            float cameraDistance = 0.f;
            if (!isStudioPoseTarget && hairStyle && !hairStyle->distanceLOD.empty()) {
                auto* head = actor->GetNodeByName("NPC Head [Head]");
                auto* camera = RE::PlayerCamera::GetSingleton();
                auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
                if (head && camera && camera->currentState && camera->cameraRoot && renderer) {
                    const auto range = RE::PlayerCamera::GetActiveCameraPosition().GetDistance(head->world.translate);
                    cameraDistance = metahead_fw::GroomDetailDistance(range, camera->GetRuntimeData2().worldFOV,
                        head->world.scale, renderer->GetRuntimeData().renderWindows[0].windowHeight);
                }
            }
            for (RE::NiAVObject* hNode : hv.metaHairAndScalpNodes) {
                if (!hNode) continue;
                const char* nodeName=hNode->name.c_str();
                if (cameraDistance>0.f && nodeName && hairStyle->CullDetailAt(nodeName,cameraDistance,hNode->GetAppCulled())) {
                    if (!hNode->GetAppCulled()) hNode->SetAppCulled(true);
                    continue;
                }
                if (hNode->GetAppCulled()) {
                    hNode->SetAppCulled(false);
                }
                if (auto* hg = hNode->AsGeometry()) {
                    auto skin = hg->GetGeometryRuntimeData().skinInstance;
                    if (auto* dism = skin ? netimmerse_cast<RE::BSDismemberSkinInstance*>(skin.get()) : nullptr) {
                        auto& drt = dism->GetRuntimeData();
                        if (drt.partitions && drt.numPartitions > 0 && drt.numPartitions <= 64) {
                            for (std::int32_t pi = 0; pi < drt.numPartitions; ++pi) {
                                if (!drt.partitions[pi].editorVisible || slot.lastHelmetCulled || force) {
                                    drt.partitions[pi].editorVisible = true;
                                    dism->UpdateDismemberPartion(drt.partitions[pi].slot, true);
                                }
                            }
                        }
                    }
                }
            }
        }
        slot.lastHelmetCulled = shouldCullMetaHair;

        bool didAnyWork = false;

        // B. Canonical Multi-Part Head + Universal Cross-Pack Modular Groom Conforming + Seamless Collar Weld
        const char* collarModeLog = "rest";
        {
            const RE::TESNPC* baseNpcEarly = actor->GetActorBase();
            const float actorWeightEarly01 = baseNpcEarly ? std::clamp(baseNpcEarly->weight * 0.01f, 0.0f, 1.0f) : 1.0f;

            std::vector<agy_m3::Vec3> liveRing, liveInward;
            std::array<agy_m3::Vec3, 26> vfsCollar26{}, vfsInward26{};
            float liveUvScaleOffset[4] = { 1.0f, 1.0f, 0.0f, 0.0f };
            std::uint64_t collarHash = 0;
            std::string bodyName = "None";
            RE::BSGeometry* collarSkin = nullptr;
            // Try known torso materials first. An unlabelled third-party mesh must
            // pass the same anatomical neck boundary and skeleton checks.
            hv.bodySkinCandidates.insert(hv.bodySkinCandidates.end(),
                hv.unlabelledSkinCandidates.begin(), hv.unlabelledSkinCandidates.end());
            using BodySlot = RE::BGSBipedObjectForm::BipedObjectSlot;
            auto* wornBody = actor->GetWornArmor(BodySlot::kBody);
            auto* race = actor->GetRace();
            const auto* nakedSkin = (baseNpcEarly && baseNpcEarly->skin) ? baseNpcEarly->skin : (race ? race->skin : nullptr);
            const bool isMaleActorEarly = baseNpcEarly ? (baseNpcEarly->GetSex() == RE::SEX::kMale) : (lpack->meta.gender == "male");
            const metahead_fw::CollarSourceIdentity collarIdentity{evalSt.packId, wornBody ? wornBody->GetFormID() : 0u,
                race ? race->GetFormID() : 0u, nakedSkin ? nakedSkin->GetFormID() : 0u, actorWeightEarly01, isMaleActorEarly};
            const auto nowMs = GetTickCount64();
            const bool identityChanged = !(slot.collarIdentity == collarIdentity);
            if (identityChanged || !evalSt.geometryEngineEnabled) slot.bodyTopologies.clear();
            if (identityChanged) {
                slot.hasCachedLiveCollar = false;
                slot.collarHistory = {};
                slot.preferredCollarSkin.reset();
                slot.lastCollarHash = 0;
                slot.cachedCustomBotBodyUV.clear();
                slot.cachedCustomTopBodyUV.clear();
                slot.cachedCustomCollarUvHash = 0u;
            }
            const bool cacheMatches = evalSt.geometryEngineEnabled && slot.hasCachedLiveCollar && !identityChanged;
            if (!cacheMatches) slot.preferredCollarSkin.reset();
            auto* preferred=slot.preferredCollarSkin.get();
            metahead_fw::PreferCollarCandidate(hv.bodySkinCandidates,preferred);
            bool preferredBusy=false;
            const LiveBodyTopology* liveCustomUvTopo = nullptr;
            bool hasLiveCollar = evalSt.geometryEngineEnabled && ReadLiveBodyCollarInHeadSpace(
                actor, lpack->geomPack, hv.bodySkinCandidates, liveRing, liveInward, liveUvScaleOffset, collarHash, bodyName, false, &collarSkin, hv.nakedTorsoTextures, preferred, &preferredBusy, &slot.bodyTopologies, &liveCustomUvTopo
            );
            using CollarHistory = metahead_fw::LiveCollarHistory;
            const auto collarSource = slot.collarHistory.Choose(hasLiveCollar,cacheMatches,bodyName,nowMs,
                hasLiveCollar ? CollarHistory::Measure(liveRing) : CollarHistory::Shape{},
                cacheMatches ? CollarHistory::Measure(slot.cachedCollar26) : CollarHistory::Shape{});
            hasLiveCollar = collarSource == metahead_fw::CollarSource::Live;
            const bool useCachedCollar = collarSource == metahead_fw::CollarSource::CachedLive;
            const bool needTemplate = !hasLiveCollar && !useCachedCollar && evalSt.geometryEngineEnabled;
            auto readTemplate = [&](std::string_view model) {
                return ResolveVfsBodyCollarAtWeightLocked(actor, evalSt.packId, hv.nakedTorsoTextures,
                    lpack->geomPack, actorWeightEarly01, vfsCollar26, vfsInward26, liveUvScaleOffset,
                    collarHash, bodyName, model);
            };
            bool hasWornCollar = false;
            if (needTemplate && wornBody && wornBody != nakedSkin && race) {
                const auto sex = isMaleActorEarly ? RE::SEXES::kMale : RE::SEXES::kFemale;
                for (auto* addon : wornBody->armorAddons) {
                    if (!addon || !addon->HasPartOf(BodySlot::kBody) || !addon->IsValidRace(race)) continue;
                    const auto* model = addon->bipedModels[sex].GetModel();
                    if (model && *model && readTemplate(model)) { hasWornCollar = true; break; }
                }
            }
            const bool hasVfsWeightCollar = hasWornCollar || (needTemplate && readTemplate({}));
            slot.collarIdentity = collarIdentity;
            if (hasLiveCollar) {
                slot.preferredCollarSkin.reset(collarSkin);
                collarModeLog = "live";
                hv.primaryBodyGeom = collarSkin;
                rainDonor = collarSkin;
                hv.primaryBodyProp = collarSkin->lightingShaderProp_cast();
                if (liveCustomUvTopo && liveCustomUvTopo->hasCustomCollarUv &&
                    liveCustomUvTopo->customBotBodyUV.size() == 2048u &&
                    liveCustomUvTopo->customTopBodyUV.size() == 2048u)
                {
                    if (slot.cachedCustomCollarUvHash != liveCustomUvTopo->customUvHash ||
                        slot.cachedCustomBotBodyUV.size() != 2048u)
                    {
                        slot.cachedCustomBotBodyUV = liveCustomUvTopo->customBotBodyUV;
                        slot.cachedCustomTopBodyUV = liveCustomUvTopo->customTopBodyUV;
                        slot.cachedCustomCollarUvHash = liveCustomUvTopo->customUvHash;
                    }
                } else if (slot.cachedCustomCollarUvHash != 0u) {
                    slot.cachedCustomBotBodyUV.clear();
                    slot.cachedCustomTopBodyUV.clear();
                    slot.cachedCustomCollarUvHash = 0u;
                }
            } else if (hasVfsWeightCollar) {
                collarModeLog = hasWornCollar ? "vfs_worn_weight" : "vfs_weight";
                if (slot.cachedCustomCollarUvHash != 0u) {
                    slot.cachedCustomBotBodyUV.clear();
                    slot.cachedCustomTopBodyUV.clear();
                    slot.cachedCustomCollarUvHash = 0u;
                }
            } else if (useCachedCollar) {
                collarHash = slot.cachedCollarHash;
                for (int k=0;k<4;++k) liveUvScaleOffset[k] = slot.cachedBodyUvScaleOffset[k];
                collarModeLog = "cached_live";
                // Keep material and collar selection together while the chosen skin
                // is busy. The previous live material or naked model is actor-local.
                // Keep using the selected live torso material while the vertex stream is busy.
                // The previous ring describes geometry only; its wetness and gloss can already be stale.
                if (preferred && std::find(hv.bodySkinCandidates.begin(),hv.bodySkinCandidates.end(),preferred)!=hv.bodySkinCandidates.end()) {
                    hv.primaryBodyGeom=preferred;
                    hv.primaryBodyProp=preferred->lightingShaderProp_cast();
                }
            }

            slot.lastCollarSource = collarModeLog;
            if ((slot.lastCollarHash!=collarHash || preferredBusy) && slot.collarTraceCount<12 && g_log) {
                ++slot.collarTraceCount;
                const auto ring=hasLiveCollar ? CollarHistory::Measure(liveRing) : useCachedCollar ?
                    CollarHistory::Measure(slot.cachedCollar26) : hasVfsWeightCollar ? CollarHistory::Measure(vfsCollar26) :
                    CollarHistory::Measure(lpack->geomPack.collarHeadRest);
                g_log->info("[CollarSource] actor={:08X} pack={} mode={} mesh={} preferredBusy={} radius={:.3f} hash={:016X}",
                    fid,evalSt.packId,collarModeLog,bodyName,preferredBusy,ring.radius,collarHash);
            }
            const std::size_t numParts = std::min(lpack->geomPack.parts.size(), agy_m3::kMaxHeadParts);
            bool shapesSame = (slot.lastFaceNode.get() == hv.faceNode);
            for (std::size_t p = 0; p < numParts; ++p) {
                if (slot.lastShapes[p].get() != hv.headParts[p]) {
                    shapesSame = false;
                    slot.hasOrigSnapshot[p] = false;
                }
                if (slot.lastShapesSoft[p].get() != hv.headPartsSoft[p]) {
                    shapesSame = false;
                    slot.hasOrigSnapshotSoft[p] = false;
                }
            }
            if (slot.conformedGroomStates.size() != hv.conformedGroomDynShapes.size()) {
                shapesSame = false;
            } else {
                for (std::size_t i = 0; i < hv.conformedGroomDynShapes.size(); ++i) {
                    if (slot.conformedGroomStates[i].shape != hv.conformedGroomDynShapes[i].shape ||
                        slot.conformedGroomStates[i].ownerPackId != hv.conformedGroomDynShapes[i].ownerPackId)
                    {
                        shapesSame = false;
                        break;
                    }
                }
            }
            if (slot.extHairStates.size() != hv.externalHairGeoms.size()) {
                shapesSame = false;
            } else {
                for (std::size_t i = 0; i < hv.externalHairGeoms.size(); ++i) {
                    if (slot.extHairStates[i].geom.get() != hv.externalHairGeoms[i]) {
                        shapesSame = false;
                        break;
                    }
                }
            }
            if (slot.extBrowBeardStates.size() != hv.externalBrowAndBeardDynShapes.size()) {
                shapesSame = false;
            } else {
                for (std::size_t i = 0; i < hv.externalBrowAndBeardDynShapes.size(); ++i) {
                    if (slot.extBrowBeardStates[i].shape != hv.externalBrowAndBeardDynShapes[i].shape ||
                        slot.extBrowBeardStates[i].isEyebrow != hv.externalBrowAndBeardDynShapes[i].isEyebrow)
                    {
                        shapesSame = false;
                        break;
                    }
                }
            }

            if (!shapesSame) {
                std::vector<ConformedModularGroomState> rebuiltConf;
                rebuiltConf.reserve(hv.conformedGroomDynShapes.size());
                for (const auto& ref : hv.conformedGroomDynShapes) {
                    ConformedModularGroomState cs{};
                    cs.shapeHold.reset(ref.shape);
                    cs.shape = ref.shape;
                    cs.ownerPackId = ref.ownerPackId;
                    for (auto& oldCs : slot.conformedGroomStates) {
                        if (oldCs.shape == ref.shape && oldCs.ownerPackId == ref.ownerPackId && oldCs.hasOrig) {
                            cs = std::move(oldCs);
                            cs.shapeHold.reset(ref.shape);
                            break;
                        }
                    }
                    rebuiltConf.push_back(std::move(cs));
                }
                slot.conformedGroomStates = std::move(rebuiltConf);

                std::vector<ExternalHairShapeState> rebuiltExt;
                rebuiltExt.reserve(hv.externalHairGeoms.size());
                for (RE::BSGeometry* extG : hv.externalHairGeoms) {
                    if (!extG) continue;
                    ExternalHairShapeState es{};
                    es.geom.reset(extG);
                    std::tie(es.surface,es.anatomicalCollider)=HairSurfaceRole(extG);
                    es.dynShape = extG->AsDynamicTriShape();
                    es.triShape = es.dynShape ? nullptr : extG->AsTriShape();
                    for (auto& oldEs : slot.extHairStates) {
                        if (oldEs.geom.get() == extG && oldEs.hasOrig) {
                            es = std::move(oldEs);
                            break;
                        }
                    }
                    rebuiltExt.push_back(std::move(es));
                }
                slot.extHairStates = std::move(rebuiltExt);

                std::vector<ExternalBrowBeardShapeState> rebuiltExtBB;
                rebuiltExtBB.reserve(hv.externalBrowAndBeardDynShapes.size());
                for (const auto& ref : hv.externalBrowAndBeardDynShapes) {
                    ExternalBrowBeardShapeState ebs{};
                    ebs.shapeHold.reset(ref.shape);
                    ebs.shape = ref.shape;
                    ebs.isEyebrow = ref.isEyebrow;
                    for (auto& oldEbs : slot.extBrowBeardStates) {
                        if (oldEbs.shape == ref.shape && oldEbs.isEyebrow == ref.isEyebrow && oldEbs.hasOrig) {
                            ebs = std::move(oldEbs);
                            ebs.shapeHold.reset(ref.shape);
                            break;
                        }
                    }
                    rebuiltExtBB.push_back(std::move(ebs));
                }
                slot.extBrowBeardStates = std::move(rebuiltExtBB);
            }

            if (shapesSame && slot.hasOrigSnapshot[0] && hv.headParts[0]) {
                auto* shape=hv.headParts[0];
                RE::BSSpinLockGuard lock(shape->GetDynamicTrishapeRuntimeData().lock);
                if (const auto* neutral=FindBaseMorphExtraData(shape); neutral && neutral->vertexData) {
                    shapesSame=!agy_m3::ProportionRefreshRequired(slot.proportionRefreshProbes,neutral->vertexCount,
                        slot.prevAppliedBase[0],[&](std::size_t i) {
                            const auto& p=neutral->vertexData[i];
                            return agy_m3::Vec3{p.x,p.y,p.z};
                        });
                }
            }

            auto ensureDynSnapshot = [](RE::BSDynamicTriShape* shape,
                                        std::vector<agy_m3::Vec3>& ioOrig,
                                        std::vector<agy_m3::Vec3>& ioPrev,
                                        bool& ioHasOrig) -> bool
            {
                if (!shape) return false;
                const std::size_t nv = shape->GetTrishapeRuntimeData().vertexCount;
                if (nv == 0u) return false;
                if (ioHasOrig && ioOrig.size() == nv) return true;

                std::vector<agy_m3::Vec3> snapOrig(nv);
                auto* mEx = FindBaseMorphExtraData(shape);
                auto& rt = shape->GetDynamicTrishapeRuntimeData();
                bool gotSnap = false;
                {
                    RE::BSSpinLockGuard dl(rt.lock);
                    if (mEx && mEx->vertexData && mEx->vertexCount == nv) {
                        for (std::size_t v = 0; v < nv; ++v) {
                            snapOrig[v] = { mEx->vertexData[v].x, mEx->vertexData[v].y, mEx->vertexData[v].z };
                        }
                        gotSnap = true;
                    } else if (rt.dynamicData && rt.dataSize >= nv * 16u) {
                        const float* f4 = static_cast<const float*>(rt.dynamicData);
                        for (std::size_t v = 0; v < nv; ++v) {
                            snapOrig[v] = { f4[v * 4 + 0], f4[v * 4 + 1], f4[v * 4 + 2] };
                        }
                        gotSnap = true;
                    }
                }
                if (!gotSnap) return false;
                ioOrig = std::move(snapOrig);
                ioPrev = ioOrig;
                ioHasOrig = true;
                return true;
            };

            const bool isMaleActor = baseNpcEarly ? baseNpcEarly->GetSex()==RE::SEX::kMale : lpack->meta.gender=="male";
            const bool hasWornSlot32Outfit = wornBody != nullptr;
            const auto* original = evalSt.hasCapturedOrigHeadMetrics && evalSt.origHeadMetrics.valid
                ? &evalSt.origHeadMetrics : nullptr;
            const auto& packMetrics = original && !original->measuredCollar && lpack->meta.estimatedHeadMetrics.valid
                ? lpack->meta.estimatedHeadMetrics : lpack->meta.packHeadMetrics;
            // Pose strength is consumed by the draw pass through the managed slot above.
            std::uint64_t geomHash = evalSt.ComputeGeometryHash(false);
            const auto mixGeometry = [&](std::uint32_t bits) { geomHash=(geomHash^bits)*1099511628211ull; };
            mixGeometry(collarIdentity.body);
            if (evalSt.autoProportionEnabled) {
                mixGeometry(std::bit_cast<std::uint32_t>(actorWeightEarly01));
                if (original) {
                    mixGeometry(original->measuredCollar ? 2u : 1u);
                    for (float v : {original->headWidth,original->headHeight,original->collarRadius,original->collarZ,original->neckLength,original->midNeckWidth})
                        mixGeometry(std::bit_cast<std::uint32_t>(v));
                }
            }
            const auto headwear = FindHeadwearMeshes(actor);
            const bool gearChanged = slot.wornHeadMeshes != headwear || slot.wornHeadPack != evalSt.packId ||
                (slot.retryHeadwearAfter != 0 && nowMs >= slot.retryHeadwearAfter);
            if (gearChanged) {
                slot.wornHeadMeshes = headwear;
                slot.wornHeadPack = evalSt.packId;
                slot.retryHeadwearAfter = 0;
                slot.headwearShell = {};
                if (headwear[0] || headwear[1]) {
                    if (!ReadHeadwearShell(actor,headwear,lpack->geomPack,slot.headwearShell)) slot.retryHeadwearAfter = nowMs + 1000;
                } else if (slot.lastFaceNode) {
                    if (g_log) g_log->info("[Headwear] actor={:08X} shell released",actor->GetFormID());
                }
            }
            if (force || newNeckSlot || !shapesSame || gearChanged || slot.lastGeomHash != geomHash || slot.lastCollarHash != collarHash) {
                const auto t0 = std::chrono::steady_clock::now();
                agy_m3::NeckHairSupport neckHair{};
                bool mainFaceApplied=!evalSt.geometryEngineEnabled;
                float appliedVisorWeight = 0.0f;
                std::vector<std::vector<agy_m3::Vec3>> evalParts;
                if (!evalSt.geometryEngineEnabled) {
                    for (std::size_t p = 0; p < numParts; ++p) {
                        if (hv.headParts[p] && slot.hasOrigSnapshot[p]) {
                            ApplyDualWriteToPart(
                                hv.headParts[p],
                                slot.origBaseVertices[p],
                                slot.origBaseVertices[p],
                                slot.prevAppliedBase[p],
                                slot.hasOrigSnapshot[p]
                            );
                        }
                        if (hv.headPartsSoft[p] && slot.hasOrigSnapshotSoft[p]) {
                            ApplyDualWriteToPart(
                                hv.headPartsSoft[p],
                                slot.origBaseVerticesSoft[p],
                                slot.origBaseVerticesSoft[p],
                                slot.prevAppliedBaseSoft[p],
                                slot.hasOrigSnapshotSoft[p]
                            );
                        }
                        slot.lastShapes[p].reset(hv.headParts[p]);
                        slot.lastShapesSoft[p].reset(hv.headPartsSoft[p]);
                    }
                    for (auto& cg : slot.conformedGroomStates) {
                        if (cg.shape && cg.hasOrig && !cg.origBase.empty()) {
                            ApplyDualWriteToPart(cg.shape, cg.origBase, cg.origBase, cg.prevApplied, cg.hasOrig);
                        }
                    }
                    for (auto& eb : slot.extBrowBeardStates) {
                        if (eb.shape && eb.hasOrig && !eb.origBase.empty()) {
                            ApplyDualWriteToPart(eb.shape, eb.origBase, eb.origBase, eb.prevApplied, eb.hasOrig);
                        }
                    }
                } else {
                    std::array<agy_m3::Vec3, 26> tgtCollar{};
                    std::array<agy_m3::Vec3, 26> tgtInward{};
                    bool exact26 = false;
                    const bool applyCustomCollar = (hasLiveCollar || hasVfsWeightCollar || useCachedCollar);
                    if (hasLiveCollar) {
                        agy_m3::MatchOrResampleCollar26(
                            liveRing, liveInward, lpack->geomPack.collarHeadRest, lpack->geomPack.collarAngles, tgtCollar, tgtInward, exact26
                        );
                        slot.cachedCollar26 = tgtCollar;
                        slot.cachedInward26 = tgtInward;
                        slot.cachedCollarHash = collarHash;
                        for (int k = 0; k < 4; ++k) slot.cachedBodyUvScaleOffset[k] = liveUvScaleOffset[k];
                        slot.hasCachedLiveCollar = true;
                        slot.collarHistory.lastMesh = bodyName;
                    } else if (hasVfsWeightCollar) {
                        tgtCollar = vfsCollar26;
                        tgtInward = vfsInward26;
                    } else if (useCachedCollar) {
                        tgtCollar = slot.cachedCollar26;
                        tgtInward = slot.cachedInward26;
                    }

                    auto effectiveWeights=evalSt.sculptWeights;
                    float bHead=0.f,bNeckL=0.f,bNeckT=0.f;
                    if (evalSt.autoProportionEnabled) {
                        metahead_fw::ComputeAnthropometricAutoProportionBiases(
                            lpack->geomPack.collarHeadRest, applyCustomCollar ? &tgtCollar : nullptr,
                            actorWeightEarly01,-1.f,-1.f,isMaleActor,bHead,bNeckL,bNeckT,
                            packMetrics.valid ? &packMetrics : nullptr, original,
                            &lpack->geomPack,applyCustomCollar ? &tgtInward : nullptr);
                        metahead_fw::ApplyAutoProportionBiases(effectiveWeights,bHead,bNeckL,bNeckT);
                    }

                    agy_m3::EvaluateMultiPartGeometry(
                        lpack->geomPack,
                        applyCustomCollar ? &tgtCollar : nullptr,
                        applyCustomCollar ? &tgtInward : nullptr,
                        effectiveWeights,
                        evalParts, evalSt.neckInclinationDeg, evalSt.earApertureDeg
                    );

                    if (!evalParts.empty() && (headwear[0] || headwear[1])) {
                        const float visorWeight=slot.retryHeadwearAfter ? 0.f :
                            slot.headwearShell.AlignVisor(lpack->geomPack,
                                applyCustomCollar ? &tgtCollar : nullptr, applyCustomCollar ? &tgtInward : nullptr,
                                effectiveWeights, evalParts, evalSt.neckInclinationDeg, evalSt.earApertureDeg);
                        appliedVisorWeight = visorWeight;
                        if ((gearChanged || force) && g_log) {
                            const auto& biped=actor->GetBiped(false);
                            const auto slotIndex=headwear[0] ? RE::BIPED_OBJECTS::kHead : RE::BIPED_OBJECTS::kHair;
                            const auto* item=biped ? biped->objects[slotIndex].item : nullptr;
                            const auto* addon=biped ? biped->objects[slotIndex].addon : nullptr;
                            g_log->info("[Headwear] actor={:08X} ears=authored visorTriangles={} visorWeight={:.3f} armor={:08X} addon={:08X}",
                                actor->GetFormID(),slot.headwearShell.visor.size(),visorWeight,
                                item ? item->GetFormID() : 0u,addon ? addon->GetFormID() : 0u);
                        }
                    }

                    // Zero-Seam Clothed Sub-Collar Clearance Tuck: keeps covered lower/mid cervical skin cleanly inside
                    // Spine2/Clavicle-weighted outfit collars during large head pitch & yaw, with `0.000` seam drift!
                    if (hasWornSlot32Outfit && evalSt.collarAntiClipTuck > 1e-4f &&
                        !evalParts.empty() && !evalParts[0].empty())
                    {
                        agy_m3::ApplyClothedSubCollarClearanceTuck(
                            evalParts[0],
                            applyCustomCollar ? tgtCollar : lpack->geomPack.collarHeadRest,
                            evalSt.collarAntiClipTuck,
                            lpack->geomPack.renderVertexClass
                        );
                    }

                    neckHair = agy_m3::MakeNeckHairSupport(lpack->geomPack,
                        applyCustomCollar ? tgtCollar : lpack->geomPack.collarHeadRest, effectiveWeights[1]);

                    for (std::size_t p = 0; p < numParts; ++p) {
                        if (hv.headParts[p] && p < evalParts.size()) {
                            const bool applied=ApplyDualWriteToPart(
                                hv.headParts[p],
                                evalParts[p],
                                slot.origBaseVertices[p],
                                slot.prevAppliedBase[p],
                                slot.hasOrigSnapshot[p],
                                p==0 && applyCustomCollar ? std::span<const std::int16_t>(lpack->geomPack.renderVertexClass)
                                                         : std::span<const std::int16_t>{}
                            );
                            if (p==0) mainFaceApplied=applied;
                        }
                        if (hv.headPartsSoft[p] && p < evalParts.size()) {
                            ApplyDualWriteToPart(
                                hv.headPartsSoft[p],
                                evalParts[p],
                                slot.origBaseVerticesSoft[p],
                                slot.prevAppliedBaseSoft[p],
                                slot.hasOrigSnapshotSoft[p]
                            );
                        }
                        slot.lastShapes[p].reset(hv.headParts[p]);
                        slot.lastShapesSoft[p].reset(hv.headPartsSoft[p]);
                    }

                    if (mainFaceApplied) slot.proportionRefreshProbes=agy_m3::ChooseProportionRefreshProbes(
                        slot.origBaseVertices[0],slot.prevAppliedBase[0],lpack->geomPack.renderVertexClass);
                    const auto& manual=evalSt.sculptWeights;
                    const float origLength=original ? original->neckLength : 0.f;
                    const std::array<float,14> trace{evalSt.autoProportionEnabled?1.f:0.f,original?1.f:0.f,
                        original && original->measuredCollar?1.f:0.f,origLength,packMetrics.neckLength,bHead,bNeckL,bNeckT,
                        manual[0],manual[1],manual[2],effectiveWeights[0],effectiveWeights[1],effectiveWeights[2]};
                    if (mainFaceApplied && g_log && (slot.lastReportedProportions!=trace || slot.lastProportionOutfit!=collarIdentity.body)) {
                        g_log->info("[HeadProportions] actor={:08X} pack={} enabled={} baseline={} originalNeck={:.3f} packNeck={:.3f} "
                            "autoHead={:.3f} autoLength={:.3f} autoGirth={:.3f} manualHead={:.3f} manualLength={:.3f} manualGirth={:.3f} "
                            "appliedHead={:.3f} appliedLength={:.3f} appliedGirth={:.3f} outfit={:08X} via={} receptorWxH={:.3f}/{:.3f} packWxH={:.3f}/{:.3f}",
                            fid,evalSt.packId,evalSt.autoProportionEnabled,origLength>0 ? "measured" : original ? "partial" : "missing",
                            origLength,packMetrics.neckLength,bHead,bNeckL,bNeckT,manual[0],manual[1],manual[2],
                            effectiveWeights[0],effectiveWeights[1],effectiveWeights[2],collarIdentity.body,reason,
                            original ? original->headWidth : 0.f,original ? original->headHeight : 0.f,packMetrics.headWidth,packMetrics.headHeight);
                        slot.lastReportedProportions=trace;
                        slot.lastProportionOutfit=collarIdentity.body;
                    }

                    auto resolveShapeToCanonicalMat4=[&](RE::BSGeometry* sh,agy_m3::Mat4& forward,agy_m3::Mat4& inverse) {
                        return ResolveExternalBindFrame(sh,lpack->geomPack.restBones,forward,inverse,ToCoreMat4);
                    };

                    // Live-conform Modular 3D Eyebrows, 3D Beards, Cross-Pack 3D Eyelashes & Cross-Pack Scalps onto `evalParts[0]`
                    // Uses global `groomBindingCache` (`0.000 ms` reuse across `Beard_0/1` and across actors!)
                    if (!slot.conformedGroomStates.empty() && !evalParts.empty() && !evalParts[0].empty()) {
                        std::vector<agy_m3::Vec3> conformedPos;
                        for (auto& cg : slot.conformedGroomStates) {
                            if (!ensureDynSnapshot(cg.shape, cg.origBase, cg.prevApplied, cg.hasOrig)) {
                                continue;
                            }
                            const auto* ownerLp = g_registry.FindLoadedExact(cg.ownerPackId);
                            if (!ownerLp || !ownerLp->geomLoaded || ownerLp->geomPack.parts.empty()) {
                                ownerLp = lpack;
                            }
                            const auto& ownerRest0 = ownerLp->geomPack.parts[0].restPos;
                            if (ownerRest0.size() != evalParts[0].size()) {
                                continue;
                            }
                            if (!cg.binding.valid ||
                                cg.binding.boundFaceVertexCount != ownerRest0.size() ||
                                cg.binding.vtxBinds.size() != cg.origBase.size())
                            {
                                const char* nodeName=cg.shape->name.c_str();
                                if (nodeName && ownerLp->lashRootNode==nodeName &&
                                    ownerLp->lashRoots.valid && ownerLp->lashRoots.vtxBinds.size()==cg.origBase.size()) {
                                    cg.binding=ownerLp->lashRoots;
                                } else {
                                    const std::size_t nvG = cg.origBase.size();
                                    const auto& pA = cg.origBase.front();
                                    const auto& pM = cg.origBase[nvG / 2u];
                                    const auto& pB = cg.origBase.back();
                                    char cacheKey[160]{};
                                    std::snprintf(
                                        cacheKey, sizeof(cacheKey), "%s|%zu|%.3f,%.3f,%.3f|%.3f",
                                        cg.ownerPackId.c_str(), nvG, pA.x, pA.y, pA.z, pM.z + pB.y);
                                    if (auto bit = groomBindingCache.find(cacheKey); bit != groomBindingCache.end() &&
                                        bit->second.valid && bit->second.vtxBinds.size() == nvG)
                                    {
                                        cg.binding = bit->second;
                                    } else if (metahead_fw::BindGroomToCanonicalFace(
                                                   cg.origBase, ownerRest0, cg.ownerPackId, cg.binding))
                                    {
                                        groomBindingCache.emplace(cacheKey, cg.binding);
                                    }
                                }
                            }
                            if (metahead_fw::EvaluateConformedGroom(
                                    cg.origBase, cg.binding, ownerRest0, evalParts[0], conformedPos))
                            {
                                ApplyDualWriteToPart(cg.shape, conformedPos, cg.origBase, cg.prevApplied, cg.hasOrig);
                            }
                        }
                    }

                    // Surface-conform External Vanilla / Mod Eyebrows & Beards onto `evalParts[0]` so they NEVER sink behind MetaHead brow ridge / jaw!
                    if (!slot.extBrowBeardStates.empty() && !evalParts.empty() && !lpack->geomPack.parts.empty()) {
                        const auto& packRest0 = lpack->geomPack.parts[0].restPos;
                        std::vector<agy_m3::Vec3> conformedCanon, targetMesh;
                        for (auto& eb : slot.extBrowBeardStates) {
                            if (!eb.shape) continue;
                            const bool hadOrig = eb.hasOrig;
                            if (!ensureDynSnapshot(eb.shape, eb.origBase, eb.prevApplied, eb.hasOrig)) {
                                continue;
                            }
                            if (!hadOrig || eb.origCanon.size() != eb.origBase.size() || !eb.binding.valid ||
                                eb.binding.boundFaceVertexCount != packRest0.size())
                            {
                                agy_m3::Mat4 mToC{};
                                if (!resolveShapeToCanonicalMat4(eb.shape,mToC,eb.canonToMesh)) continue;
                                eb.origCanon.resize(eb.origBase.size());
                                for (std::size_t v = 0; v < eb.origBase.size(); ++v) {
                                    eb.origCanon[v] = mToC.TransformPoint(eb.origBase[v]);
                                }
                                metahead_fw::BindGroomToCanonicalFace(eb.origCanon, packRest0, evalSt.packId, eb.binding);
                            }
                            if (!metahead_fw::EvaluateConformedGroom(eb.origCanon, eb.binding, packRest0, evalParts[0], conformedCanon)) {
                                continue;
                            }
                            targetMesh.resize(conformedCanon.size());
                            for (std::size_t v = 0; v < conformedCanon.size(); ++v) {
                                agy_m3::Vec3 pc = conformedCanon[v];
                                if (eb.isEyebrow) {
                                    // Lift any vanilla/mod eyebrow vertex buried behind MetaHead's brow skin (`+Y` is forward!)
                                    const auto& b = eb.binding.vtxBinds[v];
                                    float surfY = 0.0f;
                                    for (int j = 0; j < 4; ++j) {
                                        surfY += evalParts[0][b.idx[j]].y * b.w[j];
                                    }
                                    if (pc.y < surfY + 0.09f) {
                                        pc.y = std::min(surfY + 0.09f, pc.y + 2.40f);
                                    }
                                }
                                targetMesh[v] = eb.canonToMesh.TransformPoint(pc);
                            }
                            ApplyDualWriteToPart(eb.shape, targetMesh, eb.origBase, eb.prevApplied, eb.hasOrig);
                        }
                    }
                }
                const auto& faceForHair = evalParts.empty() ? lpack->geomPack.parts[0].restPos : evalParts[0];
                const bool browFitted=!hv.fittedBrowParts || ApplyMountedBrows(slot,evalSt,*lpack,faceForHair,*hv.fittedBrowParts);
                const bool hairFitted = ApplyHairAssembly(slot, evalSt, *lpack, faceForHair, neckHair,hv.faceNode,root3D);
                if (hairFitted) slot.fittedNeckSupport=neckHair;
                slot.accessoryBridgeOffset = evalSt.accessoryAutoTrackHead && evalSt.geometryEngineEnabled &&
                    slot.hasOrigSnapshot[0] && !lpack->geomPack.parts.empty()
                    ? metahead_fw::MeasureAccessoryBridge(lpack->geomPack.parts[0].restPos,slot.prevAppliedBase[0])
                    : agy_m3::Vec3{};
                const double geomUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
                slot.lastFaceNode.reset(hv.faceNode);
                slot.lastGeomHash = mainFaceApplied && browFitted && hairFitted ? geomHash : ~geomHash;
                const auto visorQuant = static_cast<std::uint32_t>(std::lround(appliedVisorWeight * 1000.0f));
                slot.currentEyePlacementHash = (slot.lastGeomHash ^ visorQuant) * 1099511628211ull;
                slot.lastCollarHash = collarHash;
                didAnyWork = true;

                {
                    RE::BSSpinLockGuard tl(g_telemetryLock);
                    g_telemetry.lastCpuGeomUs = geomUs;
                    if (hasLiveCollar) g_telemetry.lastBodyMeshName = bodyName;
                    g_telemetry.lastHelmetOccluded = shouldCullMetaHair;
                    g_telemetry.fsmpActive = g_fsmpPresent.load(std::memory_order_relaxed);
                    g_telemetry.anticlipClampTotal = g_anticlipCounter.load(std::memory_order_relaxed);
                }
            }
            std::uint64_t accSig = 14695981039346656037ull;
            auto mixAcc = [&](std::uint64_t v) noexcept { accSig ^= v; accSig *= 1099511628211ull; };
            mixAcc(hv.accessoryCandidates.size());
            for (const auto& c : hv.accessoryCandidates) mixAcc(reinterpret_cast<std::uintptr_t>(c.get()));
            mixAcc(std::bit_cast<std::uint32_t>(slot.accessoryBridgeOffset.x));
            mixAcc(std::bit_cast<std::uint32_t>(slot.accessoryBridgeOffset.y));
            mixAcc(std::bit_cast<std::uint32_t>(slot.accessoryBridgeOffset.z));
            mixAcc(std::bit_cast<std::uint32_t>(evalSt.accessoryFitOffsetX));
            mixAcc(std::bit_cast<std::uint32_t>(evalSt.accessoryFitOffsetY));
            mixAcc(std::bit_cast<std::uint32_t>(evalSt.accessoryFitOffsetZ));
            mixAcc(std::bit_cast<std::uint32_t>(evalSt.accessoryFitScale));
            mixAcc(std::bit_cast<std::uint32_t>(evalSt.accessoryFitPitchDeg));
            mixAcc(reinterpret_cast<std::uintptr_t>(headwear[0].get()));
            mixAcc(reinterpret_cast<std::uintptr_t>(headwear[1].get()));
            if (!routinePoll || force || didAnyWork || gearChanged || accSig != slot.lastAccessorySig) {
                SyncAccessorySocketLocked(actor,hv.accessoryCandidates,slot,evalSt);
                slot.lastAccessorySig = accSig;
            }
        }

        // B2. Live Independent Hair Tint vs 3D Eyebrow/Beard Tint (`BSLightingShaderMaterialHairTint`)
        {
            const auto* selectedHair = evalSt.hairMode == 0u ?
                g_registry.FindModularGroom(metahead_fw::GroomCategory::kHair, evalSt.selectedModularHairKey) : nullptr;
            const float* hairColor = evalSt.customHairColorEnabled ? evalSt.hairColorRGB :
                (selectedHair ? selectedHair->defaultTintRGB : lpack->meta.defaultHairTintRGB);

            std::array<float,3> externalPigment{};
            if (!evalSt.customHairColorEnabled && evalSt.hairMode == 1u) {
                const auto* npc = actor->GetActorBase();
                if (npc && npc->headRelatedData && npc->headRelatedData->hairColor) {
                    const auto color = npc->headRelatedData->hairColor->color;
                    externalPigment = {color.red/255.f, color.green/255.f, color.blue/255.f};
                    hairColor = externalPigment.data();
                }
            }
            const float* facialColor = evalSt.customFacialHairColorEnabled ? evalSt.facialHairColorRGB : hairColor;
            const bool wantHairNodeTint =
                (!shouldCullMetaHair) &&
                !hv.hairTintGeoms.empty() &&
                (evalSt.customHairColorEnabled || (evalSt.hairMode == 0u));
            if (wantHairNodeTint) {
                if (ApplyLiveHairTints(
                        slot, hv.hairTintGeoms, hairColor[0], hairColor[1], hairColor[2],
                        evalSt.hairRootDarkening, evalSt.hairSilverRatio, evalSt.hairMode == 0u))
                {
                    didAnyWork = true;
                }
            } else if (slot.hairTintActive) {
                RestoreHairTints(slot);
                didAnyWork = true;
            }

            const bool wantFacialNodeTint =
                !hv.facialHairTintGeoms.empty() &&
                (evalSt.customFacialHairColorEnabled ||
                 evalSt.eyebrowMode != 2u || evalSt.beardMode == 0u);
            if (wantFacialNodeTint) {
                if (ApplyLiveFacialHairTints(
                        slot, hv.facialHairTintGeoms, facialColor[0], facialColor[1], facialColor[2],
                        evalSt.beardRootDarkening, evalSt.beardSilverRatio,
                        (evalSt.eyebrowMode == 0u || evalSt.beardMode == 0u),
                        evalSt.browAlphaScale, evalSt.beardAlphaScale, !evalSt.customFacialHairColorEnabled,
                        evalSt.browRootDarkening))
                {
                    didAnyWork = true;
                }
            } else if (slot.facialHairTintActive) {
                RestoreFacialHairTints(slot);
                didAnyWork = true;
            }
        }

        // C. GPU BC7 Mode-6 AutoSkin + O(3) Neck Bridge + BrowAtlas + Per-Pack Iris + 4D Tattoos
        //    Works identically whether torso skin is exposed OR hidden under closed full-coverage armor!
        //    Keep stray original heads and RaceMenu/SexLab Face [Ovl*] surfaces culled even while
        //    torso skin inputs are mid-swap (e.g. immediately after SexLab strips armor).
        UpdateProjectedFaceVisibility(slot, hv);

        // Guard MH_DC_Face's multi-partition NiSkinPartition vertex normals/tangents and
        // dynamicData.w (tangentX) against external SKSE plugins (e.g. OStim/dynamic-normal
        // updaters that write partition-local 0..part[1].verts directly into global vertex 0..N).
        if (hv.headGeom && lpack) {
            if (auto cleanSnap = CleanReceiverFace(fid,hv.headGeom,evalSt.packId); cleanSnap && cleanSnap->valid()) {
                const bool isNodeUpdate = reason && std::strcmp(reason, "ninode_update") == 0;
                if (isNodeUpdate) slot.postNodeUpdateShieldPasses = 2u;

                const std::span<const std::uint16_t> neckIds = lpack->neckMusclePsd.loaded
                    ? std::span<const std::uint16_t>(lpack->neckMusclePsd.neckVertIndices)
                    : std::span<const std::uint16_t>{};
                const std::span<const std::uint8_t> neckMask = lpack->neckMusclePsd.loaded
                    ? std::span<const std::uint8_t>(lpack->neckMusclePsd.neckFreeMask)
                    : std::span<const std::uint8_t>{};

                std::uint32_t mutatedRaw = 0u;
                bool partitionVbDiverged = false;
                bool ownedVbHijacked = false;
                bool newForeignCpu = false;
                bool layoutMatches = false;
                bool ownsPosedBasis = false;
                if (auto skin = hv.headGeom->GetGeometryRuntimeData().skinInstance; skin && skin->skinPartition) {
                    SkinTryLockGuard skGuard(skin.get());
                    if (skGuard.acquired) {
                        const auto& sp = *skin->skinPartition;
                        const auto layout = ReadFaceStreamLayout(sp);
                        layoutMatches = layout.matches(*cleanSnap);
                        if (layoutMatches) {
                            const auto* bd0 = sp.partitions[0].buffData;
                            auto owner = graftedBackups.find(fid);
                            const auto observed=ObserveFaceStream(fid,hv.headGeom,sp,layout,*cleanSnap,
                                owner==graftedBackups.end()?nullptr:&owner->second);
                            ownedVbHijacked=observed.vbReplaced;
                            const auto* foreign=observed.bytes.empty()?bd0->rawVertexData:nullptr;
                            newForeignCpu=foreign && slot.lastForeignFaceStream!=foreign;
                            slot.lastForeignFaceStream=foreign;
                            ownsPosedBasis=observed.ownsPosedBasis;
                            const std::span<const std::uint16_t> controlled=ownsPosedBasis ? neckIds : std::span<const std::uint16_t>{};
                            mutatedRaw=metahead_fw::CountMutatedNonNeckFaceVertices(observed.bytes,*cleanSnap,controlled,neckMask);
                            for (std::uint32_t pi = 1; pi < sp.numPartitions; ++pi) {
                                if (sp.partitions[pi].buffData && sp.partitions[pi].buffData->vertexBuffer != bd0->vertexBuffer) {
                                    partitionVbDiverged = true;
                                    break;
                                }
                            }
                        }
                    }
                }

                std::uint32_t restoredTanX = 0u;
                if (layoutMatches && !cleanSnap->tangentX.empty()) {
                    if (auto* dynHead = hv.headGeom->AsDynamicTriShape()) {
                        auto& drt = dynHead->GetDynamicTrishapeRuntimeData();
                        RE::BSSpinLockGuard dynLk(drt.lock);
                        if (drt.dynamicData && drt.dataSize >= static_cast<std::size_t>(cleanSnap->vertexCount) * 16u) {
                            restoredTanX = metahead_fw::RestoreNonNeckTangentX(
                                static_cast<float*>(drt.dynamicData), cleanSnap->vertexCount,
                                cleanSnap->tangentX, ownsPosedBasis ? neckIds : std::span<const std::uint16_t>{}, neckMask);
                            if (restoredTanX > 0u) drt.frameCount = 0;
                        }
                    }
                }

                const bool needVertexShield = (mutatedRaw > 0u) || partitionVbDiverged || ownedVbHijacked || newForeignCpu || (slot.postNodeUpdateShieldPasses > 0u);
                if (layoutMatches && needVertexShield) {
                    if (slot.postNodeUpdateShieldPasses > 0u) --slot.postNodeUpdateShieldPasses;
                    if ((mutatedRaw > 0u || partitionVbDiverged || ownedVbHijacked || restoredTanX > 0u) && g_log) {
                        g_log->info("[FaceVertexGuard] actor={:08X} pack='{}' repaired mutatedRaw={} vbDiverged={} vbHijacked={} restoredTanX={} reason={}",
                            fid, evalSt.packId, mutatedRaw, partitionVbDiverged, ownedVbHijacked, restoredTanX, reason ? reason : "tick");
                    }
                    RE::BSSpinLockGuard nlk(g_neckMuscleLock);
                    for (auto& [nid, nslot] : g_neckScene.active) {
                        if (nslot.actorId == fid && nslot.shape.get() == hv.headGeom) {
                            nslot.cleanFaceSnapshot = cleanSnap;
                            if (mutatedRaw > 0u || partitionVbDiverged || ownedVbHijacked || newForeignCpu || isNodeUpdate) nslot.faceShieldPinned = true;
                            nslot.forceFullVertexUpload = true;
                            RequestNeckNormals(nslot);
                            break;
                        }
                    }
                }
            }
        }

        if (hv.headProp && hv.headProp->material) {
            if (HasSkinRendererModule()) {
                const auto bodyRain=rainDonor && !rainDonor->GetAppCulled() &&
                    TorsoSkinMaterial(rainDonor->lightingShaderProp_cast(),hv.nakedTorsoTextures) ?
                    ReadCharacterRain(actor,rainDonor) : std::nullopt;
                auto native=graftedBackups.find(fid);
                const auto fallback=native!=graftedBackups.end() && native->second.face.get()==actor->GetFaceNodeSkinned() ?
                    native->second.originalRainPass : std::nullopt;
                MatchCharacterRain(actor,hv.headGeom,bodyRain.has_value() ? bodyRain : fallback);
                if (g_log) {
                    const auto headRain=ReadCharacterRain(actor,hv.headGeom);
                    const int trace=(bodyRain ? int(*bodyRain)+1 : 0)*3+(headRain ? int(*headRain)+1 : 0);
                    if (trace!=slot.lastRainTrace) {
                        slot.lastRainTrace=trace;
                        g_log->info("[ReceiverRain] actor={:08X} headOwnerMatches={} bodyOwnerMatches={} bodyPass={} headPass={}",
                            fid,hv.headGeom->GetUserData()==actor,rainDonor && rainDonor->GetUserData()==actor,
                            bodyRain ? int(*bodyRain) : -1,headRain ? int(*headRain) : -1);
                    }
                }
            }
            bool headMatTampered = false;
            if (slot.gpuActive && slot.boundHeadGeom.get() == hv.headGeom &&
                slot.boundHeadProp == hv.headProp && slot.installedHeadMat &&
                hv.headProp->material == slot.installedHeadMat &&
                hv.headProp->material->GetFeature() == RE::BSShaderMaterial::Feature::kFaceGen)
            {
                const auto* liveMat = static_cast<const RE::BSLightingShaderMaterialFacegen*>(hv.headProp->material);
                headMatTampered = liveMat->diffuseTexture.get() != slot.niBase.get() ||
                    liveMat->normalTexture.get() != slot.niNorm.get() ||
                    liveMat->specularBackLightingTexture.get() != slot.niSpec.get() ||
                    liveMat->rimSoftLightingTexture.get() != slot.niSoft.get() ||
                    liveMat->tintTexture.get() != slot.niTint.get() ||
                    liveMat->detailTexture.get() != slot.niNeutralDetail.get() ||
                    liveMat->subsurfaceTexture.get() != slot.niSoft.get() ||
                    hv.headProp->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kModelSpaceNormals);
            }
            if (slot.boundHeadGeom && (slot.boundHeadGeom.get() != hv.headGeom || slot.boundHeadProp != hv.headProp ||
                (slot.installedHeadMat && hv.headProp->material != slot.installedHeadMat) || headMatTampered))
            {
                if (headMatTampered && g_log) {
                    g_log->info("[SurfaceGuard] actor={:08X} repaired in-place external head material override (NiOverride/SexLab)", fid);
                }
                RestoreBoundHeadSkin(slot,true);
                RestoreFaceLayerVisibility(slot);
                UpdateProjectedFaceVisibility(slot, hv);
            }

            ID3D11ShaderResourceView* bDiffSrv = nullptr;
            ID3D11ShaderResourceView* bNormSrv = nullptr;
            ID3D11ShaderResourceView* bSpecSrv = nullptr;
            ID3D11ShaderResourceView* bSoftSrv = nullptr;
            bool bodyIsMSN = true;
            float tR = 1.0f, tG = 1.0f, tB = 1.0f;
            const char* skinSource = "";

            if (!ResolveActorTorsoSkinInputsLocked(
                    actor, hv, slot, lpack->geomPack, evalSt.packId,
                    bDiffSrv, bNormSrv, bSpecSrv, bSoftSrv, bodyIsMSN, tR, tG, tB, skinSource))
            {
                UpdateProjectedFaceVisibility(slot, hv);
                if (g_log && slot.lightingTraceCount < 12) {
                    ++slot.lightingTraceCount;
                    g_log->info("[ReceiverLighting] actor={:08X} pack={} skinSource=unavailable material={}",
                        fid,evalSt.packId,slot.gpuActive ? "last-valid" : "authored");
                }
                return didAnyWork;
            }

            const bool hadReceiverChart=static_cast<bool>(lpack->gpuPack.skinChart);
            ResolveReceiverCompanions(actor,slot,*lpack,hv.headProp->material);
            const std::uint32_t curBodyShaderHash = slot.cachedBodyShaderParams.ComputeHash32();
            const bool liveUniforms = slot.cachedBodyShaderParams.valid && std::string_view(slot.cachedBodyOrigin)=="live" && slot.hadVisibleTorso;
            const char* uniformSource = liveUniforms ? "live" : slot.cachedBodyShaderParams.valid ? "naked-model" : "head-material";
            std::uint32_t uvRemapHash = static_cast<std::uint32_t>(
                slot.cachedCustomCollarUvHash ^ (slot.cachedCustomCollarUvHash >> 32u));
            for (int k = 0; k < 4; ++k) {
                const auto q = static_cast<std::uint32_t>(std::bit_cast<std::int32_t>(
                    std::round(slot.cachedBodyUvScaleOffset[k] * 2048.0f) / 2048.0f));
                uvRemapHash = (uvRemapHash ^ q) * 16777619u;
            }
            std::uintptr_t ovlHash = hv.bodyOverlays.size() + (hv.faceOverlays.size() << 8) +
                (static_cast<std::uintptr_t>(uvRemapHash) << 16) + (bodyIsMSN ? 0x4000u : 0u);
            auto mixOverlayHash = [&](const DiscoveredOverlayGeom& o, std::uintptr_t salt) noexcept {
                ovlHash ^= reinterpret_cast<std::uintptr_t>(o.srv) + salt + std::bit_cast<std::uint32_t>(o.opacity);
                ovlHash ^= (static_cast<std::uintptr_t>(std::bit_cast<std::uint32_t>(o.tintRGB[0])) << 3) ^
                           (static_cast<std::uintptr_t>(std::bit_cast<std::uint32_t>(o.tintRGB[1])) << 9) ^
                           (static_cast<std::uintptr_t>(std::bit_cast<std::uint32_t>(o.tintRGB[2])) << 15);
                ovlHash ^= (static_cast<std::uintptr_t>(std::bit_cast<std::uint32_t>(o.emissiveGlow[0])) << 5) ^
                           (static_cast<std::uintptr_t>(std::bit_cast<std::uint32_t>(o.emissiveGlow[1])) << 11) ^
                           (static_cast<std::uintptr_t>(std::bit_cast<std::uint32_t>(o.emissiveGlow[2])) << 17) ^
                           (o.isFaceGenRGBTint ? 0x9E3779B9ull : 0ull);
            };
            for (const auto& o : hv.bodyOverlays) mixOverlayHash(o, 0x11u);
            for (const auto& o : hv.faceOverlays) mixOverlayHash(o, 0x73u);

            auto skinHash = evalSt.ComputeSkinComposeHash();
            if (customMakeupRevision && std::any_of(evalSt.customMakeupSlots.begin(),evalSt.customMakeupSlots.end(),
                [](const auto& layer){return !layer.textureId.empty() && layer.strength>1e-4f;}))
                skinHash ^= customMakeupRevision * 0x9E3779B97F4A7C15ULL;
            // The original FaceGen geometry stays in this reference's restore lease even in closed armour.
            // Only scalar skin channels are portable through its face-UV correspondence.
            auto lease=graftedBackups.find(fid);
            auto* nativeFace=lease!=graftedBackups.end() && lease->second.face.get()==actor->GetFaceNodeSkinned() ?
                lease->second.originalSkinFace.get() : nullptr;
            auto* nativeProp=nativeFace && nativeFace!=hv.headGeom ? nativeFace->lightingShaderProp_cast() : nullptr;
            auto* nativeMat=nativeProp && nativeProp->material && (nativeProp->material->GetFeature()==RE::BSShaderMaterial::Feature::kFaceGen ||
                nativeProp->material->GetFeature()==RE::BSShaderMaterial::Feature::kFaceGenRGBTint) ?
                static_cast<RE::BSLightingShaderMaterialBase*>(nativeProp->material) : nullptr;
            const bool nativeMSN=nativeMat && nativeProp->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kModelSpaceNormals);
            auto* nativeGloss=nativeMat ? metahead::flatSkinView(GetSrvFromNiTex((nativeMSN ?
                nativeMat->specularBackLightingTexture : nativeMat->normalTexture).get())) : nullptr;
            auto* nativeSoft=nativeMat ? metahead::flatSkinView(GetSrvFromNiTex(nativeMat->rimSoftLightingTexture.get())) : nullptr;
            std::array<float,4> nativeUv{1,1,0,0};
            if (nativeMat) nativeUv={nativeMat->texCoordScale[0].x,nativeMat->texCoordScale[0].y,
                nativeMat->texCoordOffset[0].x,nativeMat->texCoordOffset[0].y};
            if (!std::all_of(nativeUv.begin(),nativeUv.end(),[](float v){return std::isfinite(v) && std::abs(v)<=1024.f;}) ||
                std::abs(nativeUv[0]*nativeUv[1])<1.e-8f) {
                nativeGloss=nullptr; nativeSoft=nullptr; nativeUv={1,1,0,0};
            }
            const auto nativeUvHash=metahead::advanced::hashBytes({reinterpret_cast<const std::uint8_t*>(nativeUv.data()),sizeof(nativeUv)});
            const std::array<std::uintptr_t, 16> curStamp = {
                reinterpret_cast<std::uintptr_t>(nativeGloss),reinterpret_cast<std::uintptr_t>(nativeSoft),
                static_cast<std::uintptr_t>(nativeMSN),static_cast<std::uintptr_t>(nativeUvHash),
                reinterpret_cast<std::uintptr_t>(hv.headGeom),
                reinterpret_cast<std::uintptr_t>(hv.headProp),
                reinterpret_cast<std::uintptr_t>(bDiffSrv),
                reinterpret_cast<std::uintptr_t>(bNormSrv),
                reinterpret_cast<std::uintptr_t>(bSpecSrv),
                reinterpret_cast<std::uintptr_t>(bSoftSrv),
                std::bit_cast<std::uint32_t>(tR),
                std::bit_cast<std::uint32_t>(tG),
                std::bit_cast<std::uint32_t>(tB),
                ovlHash,
                static_cast<std::uintptr_t>(skinHash & 0xFFFFFFFFull),
                static_cast<std::uintptr_t>(skinHash >> 32u)
            };

            const bool hasLiveEye = hv.eyeGeom && hv.eyeProp && hv.eyeProp->material &&
                hv.eyeProp->material->GetFeature() == RE::BSShaderMaterial::Feature::kEye;
            std::uint64_t eyeOptSig = 0;
            float quantizedEyeRgb[3] = { 0.0f, 0.0f, 0.0f };
            if (hasLiveEye) {
                eyeOptSig = 14695981039346656037ull;
                for (char ch : evalSt.packId) { eyeOptSig ^= static_cast<unsigned char>(ch); eyeOptSig *= 1099511628211ull; }
                eyeOptSig ^= std::bit_cast<std::uint32_t>(std::round(evalSt.eyeBrightness * 512.0f) / 512.0f);
                eyeOptSig *= 1099511628211ull;
                eyeOptSig ^= std::bit_cast<std::uint32_t>(std::round(evalSt.scleraBrightness * 512.0f) / 512.0f);
                eyeOptSig *= 1099511628211ull;
                eyeOptSig ^= std::bit_cast<std::uint32_t>(std::round(evalSt.eyeCubemapScale * 512.0f) / 512.0f);
                eyeOptSig *= 1099511628211ull;
                eyeOptSig ^= (evalSt.customEyeColorEnabled ? 1u : 0u);
                eyeOptSig *= 1099511628211ull;
                if (evalSt.customEyeColorEnabled) {
                    for (int ci = 0; ci < 3; ++ci) {
                        quantizedEyeRgb[ci] = std::round(std::clamp(evalSt.eyeColorRGB[ci], 0.02f, 0.98f) * 512.0f) / 512.0f;
                        eyeOptSig ^= std::bit_cast<std::uint32_t>(quantizedEyeRgb[ci]);
                        eyeOptSig *= 1099511628211ull;
                    }
                }
            }

            // Extra face copies that draw the same texture must use the same basis.
            // Alternate face-node paths retain the original compatible texture/mesh pair.
            const bool calibrate=bodyIsMSN && bNormSrv && evalSt.geometryEngineEnabled &&
                hv.headGeom->GetUserData()==actor && hv.faceNode==actor->GetFaceNodeSkinned() && CanFitReceiverRim(fid,hv.headGeom);
            auto& rim=slot.rim;
            auto* receiverNormal=calibrate ? bNormSrv : nullptr;
            if (rim.face.get()!=hv.headGeom || rim.source.Get()!=receiverNormal || rim.uvHash!=uvRemapHash ||
                rim.pack!=evalSt.packId || rim.size!=effectiveSkinDim) {
                rim={};
                rim.face.reset(hv.headGeom); rim.source=receiverNormal; rim.uvHash=uvRemapHash;
                rim.pack=evalSt.packId; rim.size=effectiveSkinDim;
            }
            const auto previousBasis=ActiveReceiverBasis(fid,hv.headGeom);
            const bool rimWork=rim.pending || previousBasis!=rim.target || slot.composedRim!=previousBasis ||
                (receiverNormal && !rim.attempted);
            bool needSkinCompose = force || refreshSkin || !slot.gpuActive || curStamp != slot.lastVisualStamp;
            const bool needEyeWork = hasLiveEye && (
                force ||
                !slot.installedEyeMat ||
                slot.installedEyePackId != evalSt.packId ||
                slot.boundEyeGeom.get() != hv.eyeGeom ||
                slot.boundEyeProp != hv.eyeProp ||
                hv.eyeProp->material != slot.installedEyeMat ||
                slot.lastEyeOpticsHash != eyeOptSig ||
                slot.lastEyePlacementHash != slot.currentEyePlacementHash);

            // Animated wet-gloss uniforms change independently of the four baked
            // textures. Rebind the private material without dispatching skin compute.
            const auto& lighting=slot.cachedBodyShaderParams;
            const auto* installed=slot.gpuActive && hv.headProp->material==slot.installedHeadMat &&
                hv.headProp->material->GetFeature()==RE::BSShaderMaterial::Feature::kFaceGen ?
                static_cast<RE::BSLightingShaderMaterialFacegen*>(hv.headProp->material) : nullptr;
            const bool needMaterialBind=!installed || slot.gpuTex.baseDim!=effectiveSkinDim || slot.appliedBodyShaderHash!=curBodyShaderHash ||
                slot.appliedReceiverAlias!=slot.receiverAlias;
            if (!needSkinCompose && !needEyeWork && !needMaterialBind && !rimWork)
            {
                UpdateProjectedFaceVisibility(slot,hv);
                BindSecondaryCloneHeadIfPresent(actor, slot, hv.faceNode, lpack->meta);
                return didAnyWork;
            }

            auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
            if (!renderer) return didAnyWork;

            double submitMs = 0.0;
            {
                RendererLockGuard lock(renderer);
                ComPtr<ID3D11Device> dev;
                ComPtr<ID3D11DeviceContext> ctx;
                if (!AcquireCanonicalD3D11DeviceAndContext(renderer, dev, ctx, bDiffSrv) ||
                    !EnsureGpuEngineReady(dev.Get(), evalSt.packId)) return didAnyWork;

                // Re-fetch lpack after EnsureGpuEngineReady guarantees GPU & eye SRVs are loaded
                lpack = g_registry.FindLoaded(evalSt.packId);
                if (!lpack) return didAnyWork;

                std::string err;
                if (rim.pending) {
                    const auto status=metahead_fw::readReceiverRim(ctx.Get(),rim.pending.Get(),rim.field);
                    if (status!=metahead_fw::RimRead::waiting) {
                        rim.pending.Reset();
                        if (status==metahead_fw::RimRead::ready) {
                            if (const auto base=GetCleanFaceVertexSnapshot(evalSt.packId))
                                rim.target=metahead_fw::makeReceiverRimSnapshot(*base,lpack->geomPack.renderVertexClass,
                                    rim.field,lpack->gpuPack.header.texSize,lpack->gpuPack.header.neckRows);
                        }
                    } else MarkActorForSync(fid,SyncCause::ReceiverMaterial);
                }
                if (needSkinCompose || rimWork) {
                    const auto* identity=identityFor(dev.Get());
                    if (!identity || !slot.EnsureWrappedTextures(dev.Get(),*identity,err,effectiveSkinDim)) return didAnyWork;
                }
                if (previousBasis!=rim.target && !SetReceiverBasis(fid,hv.headGeom,rim.target)) {
                    // A missing/unsupported partition keeps the original uncorrected composite.
                    // Retry a busy supported partition on the ordinary per-actor watchdog.
                    if (previousBasis) return didAnyWork;
                }
                const auto activeBasis=ActiveReceiverBasis(fid,hv.headGeom);
                needSkinCompose |= activeBasis!=slot.composedRim || (receiverNormal && !rim.attempted);
                if (needSkinCompose) {
                agy_m2::ComposeParams cp{};
                cp.bodyDiffSrv = bDiffSrv;
                cp.bodyNormSrv = bNormSrv;
                cp.receiverRim = activeBasis && activeBasis==rim.target ? &rim.field : nullptr;
                cp.bodySpecSrv = bSpecSrv;
                cp.bodySoftSrv = bSoftSrv;
                cp.bodyIsMSN = bodyIsMSN;
                cp.nativeFaceGloss=nativeGloss; cp.nativeFaceSoft=nativeSoft;
                cp.nativeGlossInAlpha=!nativeMSN; cp.nativeFaceUv=nativeUv;
                cp.matchBodyColour = evalSt.autoSkinEnabled;
                cp.actorTintRGB[0] = tR;
                cp.actorTintRGB[1] = tG;
                cp.actorTintRGB[2] = tB;
                for (int k = 0; k < 4; ++k) {
                    cp.bodyUvScaleOffset[k] = slot.cachedBodyUvScaleOffset[k];
                }
                if (slot.cachedCustomCollarUvHash != 0u &&
                    slot.cachedCustomBotBodyUV.size() == 2048u &&
                    slot.cachedCustomTopBodyUV.size() == 2048u)
                {
                    cp.customBotBodyUV = reinterpret_cast<const float (*)[2]>(slot.cachedCustomBotBodyUV.data());
                    cp.customTopBodyUV = reinterpret_cast<const float (*)[2]>(slot.cachedCustomTopBodyUV.data());
                    cp.customCollarUvCount = 2048u;
                }

                if (evalSt.browStyle >= 4u) {
                    cp.browStyle = 0u;
                    cp.browOpacity = 0.0f;
                } else {
                    cp.browStyle = evalSt.browStyle;
                    cp.browOpacity = evalSt.browOpacity;
                }
                cp.browTintRGB[0] = evalSt.browTintRGB[0];
                cp.browTintRGB[1] = evalSt.browTintRGB[1];
                cp.browTintRGB[2] = evalSt.browTintRGB[2];
                cp.browTintStrength = evalSt.browTintStrength;
                cp.lipGlossBoost = evalSt.lipGlossBoost;
                for (int k = 0; k < 3; ++k) {
                    cp.lipTintRGB[k]   = evalSt.lipTintRGB[k];
                    cp.eyeshadowRGB[k] = evalSt.eyeshadowRGB[k];
                    cp.eyelinerRGB[k]  = evalSt.eyelinerRGB[k];
                    cp.blushRGB[k]     = evalSt.blushRGB[k];
                }
                cp.lipTintStrength   = evalSt.lipTintStrength;
                cp.eyeshadowStrength = evalSt.eyeshadowStrength;
                cp.lowerLinerWeight  = evalSt.lowerLinerWeight;
                cp.eyelinerStrength  = evalSt.eyelinerStrength;
                cp.blushStrength     = evalSt.blushStrength;
                cp.lipStyle          = std::min(evalSt.lipStyle, 3u);
                cp.eyeshadowStyle    = std::min(evalSt.eyeshadowStyle, 3u);
                cp.eyelinerStyle     = std::min(evalSt.eyelinerStyle, 3u);
                cp.blushStyle        = std::min(evalSt.blushStyle, 3u);
                cp.eyeshadowShimmer  = evalSt.eyeshadowShimmer;
                for (int k = 0; k < 3; ++k) {
                    cp.noseContourRGB[k] = evalSt.noseContourRGB[k];
                    cp.faceContourRGB[k] = evalSt.faceContourRGB[k];
                    cp.underEyeRGB[k]    = evalSt.underEyeRGB[k];
                    cp.highlightRGB[k]   = evalSt.highlightRGB[k];
                }
                cp.noseContourStrength = evalSt.noseContourStrength;
                cp.faceContourStrength = evalSt.faceContourStrength;
                cp.underEyeStrength    = evalSt.underEyeStrength;
                cp.highlightStrength   = evalSt.highlightStrength;
                cp.highlightGloss      = evalSt.highlightGloss;

                metahead_fw::BindCustomMakeup(evalSt.customMakeupSlots,cp,[&](const std::string& id) {
                    return ResolveCustomMakeupSrvLocked(dev.Get(),id);
                });

                cp.builtinDecalIdx = std::min(evalSt.builtinDecalSlot, 3u);
                cp.builtinDecalAlpha = evalSt.builtinDecalAlpha;
                cp.bodyTatFeather = evalSt.bodyTatFeather;
                cp.skinLightnessBias = evalSt.skinLightnessBias;

                cp.numBodyOverlays = static_cast<std::uint32_t>(std::min<std::size_t>(4, hv.bodyOverlays.size()));
                for (std::uint32_t i = 0; i < cp.numBodyOverlays; ++i) {
                    cp.bodyOverlays[i].srv = hv.bodyOverlays[i].srv;
                    cp.bodyOverlays[i].tintRGB[0] = hv.bodyOverlays[i].tintRGB[0];
                    cp.bodyOverlays[i].tintRGB[1] = hv.bodyOverlays[i].tintRGB[1];
                    cp.bodyOverlays[i].tintRGB[2] = hv.bodyOverlays[i].tintRGB[2];
                    cp.bodyOverlays[i].emissiveGlow[0] = hv.bodyOverlays[i].emissiveGlow[0];
                    cp.bodyOverlays[i].emissiveGlow[1] = hv.bodyOverlays[i].emissiveGlow[1];
                    cp.bodyOverlays[i].emissiveGlow[2] = hv.bodyOverlays[i].emissiveGlow[2];
                    cp.bodyOverlays[i].opacity = hv.bodyOverlays[i].opacity;
                    cp.bodyOverlays[i].isFaceGenRGBTint = hv.bodyOverlays[i].isFaceGenRGBTint;
                }
                cp.numFaceOverlays = static_cast<std::uint32_t>(std::min<std::size_t>(4, hv.faceOverlays.size()));
                for (std::uint32_t i = 0; i < cp.numFaceOverlays; ++i) {
                    cp.faceOverlays[i].srv = hv.faceOverlays[i].srv;
                    cp.faceOverlays[i].tintRGB[0] = hv.faceOverlays[i].tintRGB[0];
                    cp.faceOverlays[i].tintRGB[1] = hv.faceOverlays[i].tintRGB[1];
                    cp.faceOverlays[i].tintRGB[2] = hv.faceOverlays[i].tintRGB[2];
                    cp.faceOverlays[i].emissiveGlow[0] = hv.faceOverlays[i].emissiveGlow[0];
                    cp.faceOverlays[i].emissiveGlow[1] = hv.faceOverlays[i].emissiveGlow[1];
                    cp.faceOverlays[i].emissiveGlow[2] = hv.faceOverlays[i].emissiveGlow[2];
                    cp.faceOverlays[i].opacity = hv.faceOverlays[i].opacity;
                    cp.faceOverlays[i].isFaceGenRGBTint = hv.faceOverlays[i].isFaceGenRGBTint;
                }

                if (g_log) {
                    g_crowdCounters.skinComposes.fetch_add(1,std::memory_order_relaxed);
                    if (slot.lightingTraceCount<12)
                        g_log->info("[ActorSkinSource] actor={:08X} headOwner={} originalFace={} nativeGloss={} nativeSoft={} modelSpaceSource={} visibleTorso={} surfaceRoute={}",
                            fid,hv.headGeom->GetUserData()==actor,nativeFace!=nullptr,nativeGloss!=nullptr,nativeSoft!=nullptr,
                            nativeMSN,slot.hadVisibleTorso,slot.receiverStatus);
                }
                lastGpuComposeMs = GetTickCount64();
                if (!gpuEngine.ComposeActorOnGPU(ctx.Get(), lpack->gpuPack, cp, slot.gpuTex, err)) {
                    if (activeBasis!=previousBasis) SetReceiverBasis(fid,hv.headGeom,previousBasis);
                    if (g_log) g_log->error("ComposeActorOnGPU failed for {:08X}: {}", fid, err);
                    return didAnyWork;
                }
                slot.composedRim=activeBasis;
                if (!activeBasis && receiverNormal && !rim.attempted) {
                    rim.attempted=true;
                    rim.pending=metahead_fw::stageReceiverRim(dev.Get(),ctx.Get(),slot.gpuTex.normalGlossBC7Tex.Get());
                    if (rim.pending) MarkActorForSync(fid,SyncCause::ReceiverMaterial);
                }
                if (activeBasis && activeBasis!=previousBasis && g_log)
                    g_log->info("[ReceiverRain] actor={:08X} pack={} collarVertices={} basis=private",fid,evalSt.packId,activeBasis->receiverVertices.size());
                submitMs = slot.gpuTex.lastGpuSubmitMs;
                slot.lastVisualStamp = curStamp;
                }

                if (needMaterialBind) {
                    auto* baseFaceMat = (slot.origHeadMat && slot.origHeadMat->GetFeature() == RE::BSShaderMaterial::Feature::kFaceGen)
                        ? static_cast<RE::BSLightingShaderMaterialFacegen*>(slot.origHeadMat.get())
                        : static_cast<RE::BSLightingShaderMaterialFacegen*>(hv.headProp->material);
                    std::unique_ptr<RE::BSLightingShaderMaterialFacegen, ScrapFacegenMaterialDeleter> tmpMat(
                        RE::BSLightingShaderMaterialBase::CreateMaterial<RE::BSLightingShaderMaterialFacegen>());
                    if (!tmpMat) return didAnyWork;

                    tmpMat->CopyMembers(baseFaceMat);
                    if (installed) metahead::copyTorsoLighting(*installed,*tmpMat);
                    metahead::mergeSkinLighting(lighting,installed ? slot.lastAppliedLighting : BodySurfaceShaderParams{},*tmpMat);
                    if (g_log) {
                        const auto nameOf = [](const auto& texture) -> const char* {
                            return texture && texture->name.c_str() ? texture->name.c_str() : "<unnamed>";
                        };
                        g_log->info("[SurfaceSync] actor={:08X} pack={} previousDetail='{}' previousTint='{}' detail=0.25 detailFormat=R16G16B16A16_FLOAT faceLayers={} bodyLayers={} tintRGB=({:.3f},{:.3f},{:.3f}) matchBody={} lightnessBias={:.3f} receiverPower={:.3f} receiverGlossScale={:.3f} skinSource={} skinOrigin={} diffuse='{}' normal='{}' uniformSource={}",
                            fid, evalSt.packId, nameOf(baseFaceMat->detailTexture), nameOf(baseFaceMat->tintTexture),
                            hv.faceOverlays.size(), hv.bodyOverlays.size(), tR, tG, tB, evalSt.autoSkinEnabled,
                            evalSt.skinLightnessBias, tmpMat->specularPower,tmpMat->specularColorScale,
                            skinSource,slot.cachedBodyOrigin,slot.cachedBodyDiffusePath,slot.cachedBodyNormalPath,uniformSource);
                        g_log->info("[HeadAtlas] actor={:08X} mode={} scale=({:.4f},{:.4f}) offset=({:.4f},{:.4f})",
                            fid, tmpMat->textureClampMode, tmpMat->texCoordScale[0].x, tmpMat->texCoordScale[0].y,
                            tmpMat->texCoordOffset[0].x, tmpMat->texCoordOffset[0].y);
                        for (const auto& layer : hv.faceOverlays) {
                            auto* prop = layer.geom->lightingShaderProp_cast();
                            auto* mat = static_cast<RE::BSLightingShaderMaterialBase*>(prop->material);
                            g_log->info("[SurfaceLayer] actor={:08X} texture='{}' opacity={:.2f}", fid,
                                        nameOf(mat->diffuseTexture), layer.opacity);
                        }
                    }
                    tmpMat->diffuseTexture = slot.niBase;
                    tmpMat->normalTexture = slot.niNorm;
                    tmpMat->specularBackLightingTexture = slot.niSpec;
                    tmpMat->rimSoftLightingTexture = slot.niSoft;
                    tmpMat->tintTexture = slot.niTint;
                    tmpMat->detailTexture = slot.niNeutralDetail;
                    tmpMat->subsurfaceTexture = slot.niSoft;
                    auto receiverSet=slot.appliedReceiverSet && slot.appliedReceiverAlias==slot.receiverAlias ?
                        slot.appliedReceiverSet : ReceiverTextureSet(baseFaceMat->textureSet.get(),slot.receiverAlias);
                    BindReceiverSet(*tmpMat,receiverSet.get(),slot.receiverAlias,fid);

                    if (!slot.origHeadMat || slot.boundHeadGeom.get() != hv.headGeom || slot.boundHeadProp != hv.headProp) {
                        slot.origHeadMat.reset(hv.headProp->material);
                        slot.originalHeadLighting=ReceiverLightingFlags::Read(hv.headProp);
                        slot.savedVanillaBrows.clear();
                        if (evalSt.eyebrowMode != 1u) {
                            for (RE::NiAVObject* bn : hv.vanillaBrowNodes) {
                                if (bn) {
                                    slot.savedVanillaBrows.push_back({ RE::NiPointer<RE::NiAVObject>(bn), bn->GetAppCulled() });
                                    bn->SetAppCulled(true);
                                }
                            }
                        }
                    }
                    slot.boundHeadGeom.reset(hv.headGeom);
                    slot.boundHeadProp = hv.headProp;

                    InstallReceiverMaterial(*hv.headProp,*tmpMat,receiverSet.get());
                    // Composed MetaHead normal maps (`slot.niNorm`) are always tangent-space; clear
                    // any external `kModelSpaceNormals` flag left by third-party skin/overlay scripts.
                    hv.headProp->SetFlags(RE::BSShaderProperty::EShaderPropertyFlag8::kModelSpaceNormals, false);
                    const auto& receiverFlags=slot.cachedBodyShaderParams.flags;
                    const auto& priorFlags=slot.lastAppliedLighting.flags;
                    if (!installed || !priorFlags.known || !receiverFlags.matches(priorFlags))
                        (receiverFlags.known ? receiverFlags : slot.originalHeadLighting).apply(hv.headProp);
                    slot.lastAppliedLighting=lighting;
                    if (g_log && slot.lightingTraceCount++<12) {
                        g_log->info("[NativeFaceSkin] actor={:08X} faceSource={} gloss={} soft={} torsoVisible={} receiver={} revision={}",
                            fid,nativeMat ? "original" : "pack",nativeGloss ? (nativeMSN ? "spec-red" : "normal-alpha") : "fallback",
                            nativeSoft ? "original" : "fallback",slot.hadVisibleTorso,slot.receiverStatus,slot.receiverEdit);
                        auto format=[](ID3D11ShaderResourceView* view) {
                            D3D11_SHADER_RESOURCE_VIEW_DESC d{};
                            if (view) view->GetDesc(&d);
                            return static_cast<unsigned>(d.Format);
                        };
                        g_log->info("[ReceiverLighting] actor={:08X} source={} mesh={} mask={:02X} bodyMSN={} headFeature={} headFlags={:016X} fadeNode={} lightMask={:08X} bodySRV={}/{}/{}/{}",
                            fid,skinSource,hv.primaryBodyGeom && !hv.primaryBodyGeom->name.empty() ? hv.primaryBodyGeom->name.c_str() : "<cached>",
                            receiverFlags.mask,bodyIsMSN,static_cast<unsigned>(tmpMat->GetFeature()),hv.headProp->flags.underlying(),
                            hv.headProp->fadeNode!=nullptr,hv.headProp->lightData ? hv.headProp->lightData->activeLightMask : 0u,
                            format(bDiffSrv),format(bNormSrv),format(bSpecSrv),format(bSoftSrv));
                    }
                    slot.installedHeadMat = hv.headProp->material;
                    slot.appliedBodyShaderHash = curBodyShaderHash;
                    slot.appliedReceiverSet=std::move(receiverSet);
                    slot.appliedReceiverAlias=slot.appliedReceiverSet ? slot.receiverAlias : "";
                    hv.headProp->SetupGeometry(hv.headGeom);
                    hv.headProp->FinishSetupGeometry(hv.headGeom);
                    if (slot.appliedReceiverSet && g_log && hv.headProp->material &&
                            hv.headProp->material->GetFeature()==RE::BSShaderMaterial::Feature::kFaceGen) {
                        const auto* installed=static_cast<const RE::BSLightingShaderMaterialFacegen*>(hv.headProp->material);
                        g_log->info("[ReceiverSkinBind] actor={:08X} hash={:08X} privateSet={} material='{}'",
                            fid,installed->hashKey,installed->textureSet.get()==slot.appliedReceiverSet.get(),slot.appliedReceiverAlias);
                    }
                    slot.gpuActive = true;
                }
                if (evalSt.eyebrowMode == 1u && !slot.savedVanillaBrows.empty()) {
                    for (auto& vb : slot.savedVanillaBrows) {
                        if (vb.node) vb.node->SetAppCulled(vb.wasCulled);
                    }
                    slot.savedVanillaBrows.clear();
                }

                UpdateProjectedFaceVisibility(slot,hv);

                // Per-HeadPack Live Physical Eye Optics (`ComposeEyeIrisCS` + Sculpted `eyeCenter[0..1]` + `envMapScale`)
                if (needEyeWork && slot.EnsureWrappedPackEyes(evalSt.packId, *lpack))
                {
                    bool eyeTextureReady = slot.lastEyeOpticsHash == eyeOptSig;
                    if (!eyeTextureReady && lpack->eyeColorSrv) {
                        lastGpuComposeMs = GetTickCount64();
                        std::string eyeErr;
                        if (gpuEngine.AcquireEyeAtlas(
                                ctx.Get(), lpack->eyeColorSrv.Get(), evalSt.eyeBrightness, 0.42f,
                                slot.eyeAtlas, eyeErr, evalSt.scleraBrightness,
                                evalSt.customEyeColorEnabled,
                                evalSt.customEyeColorEnabled ? quantizedEyeRgb : nullptr) &&
                            slot.bsEyeCol)
                        {
                            const auto& texture = slot.eyeAtlas->image;
                            slot.bsEyeCol->texture = texture.tex.Get();
                            slot.bsEyeCol->resourceView = texture.srv.Get();
                            slot.bsEyeCol->width = static_cast<std::uint16_t>(texture.width);
                            slot.bsEyeCol->height = static_cast<std::uint16_t>(texture.height);
                            slot.bsEyeCol->mips = static_cast<std::uint8_t>(std::max<UINT>(1u, texture.mips));
                            slot.bsEyeCol->format = 28;
                            eyeTextureReady = true;
                        }
                    }

                    const bool needEyeBind =
                        !slot.installedEyeMat ||
                        slot.boundEyeGeom.get() != hv.eyeGeom ||
                        slot.boundEyeProp != hv.eyeProp ||
                        hv.eyeProp->material != slot.installedEyeMat ||
                        slot.installedEyePackId != evalSt.packId ||
                        slot.lastEyeOpticsHash != eyeOptSig || slot.lastEyePlacementHash != slot.currentEyePlacementHash;
                    if (needEyeBind) {
                        auto* baseEyeMat = (slot.boundEyeGeom.get() == hv.eyeGeom && slot.boundEyeProp == hv.eyeProp &&
                            hv.eyeProp->material == slot.installedEyeMat && slot.origEyeMat && slot.origEyeMat->GetFeature() == RE::BSShaderMaterial::Feature::kEye)
                            ? static_cast<RE::BSLightingShaderMaterialEye*>(slot.origEyeMat.get())
                            : static_cast<RE::BSLightingShaderMaterialEye*>(hv.eyeProp->material);
                        std::unique_ptr<RE::BSLightingShaderMaterialEye, ScrapEyeMaterialDeleter> tmpEye(
                            RE::BSLightingShaderMaterialBase::CreateMaterial<RE::BSLightingShaderMaterialEye>());
                        if (tmpEye) {
                            tmpEye->CopyMembers(baseEyeMat);
                            tmpEye->diffuseTexture = slot.niEyeCol;
                            tmpEye->normalTexture = slot.niEyeNrm;
                            tmpEye->envMapScale = std::clamp(evalSt.eyeCubemapScale, 0.05f, 1.45f);

                            // Translate the NIF's true 3D sphere `eyeCenter[0..1]` by `(sculptedMean - restMean)`
                            // (NEVER overwrite with front-hemisphere vertex mean, preserving exact spherical reflection vectors!)
                            if (slot.hasOrigSnapshot[1] &&
                                slot.prevAppliedBase[1].size() == slot.origBaseVertices[1].size() &&
                                !slot.prevAppliedBase[1].empty())
                            {
                                agy_m3::Vec3 lDelta{}, rDelta{};
                                int lCnt = 0, rCnt = 0;
                                for (std::size_t ei = 0; ei < slot.prevAppliedBase[1].size(); ++ei) {
                                    const agy_m3::Vec3& ep = slot.prevAppliedBase[1][ei];
                                    const agy_m3::Vec3& er = slot.origBaseVertices[1][ei];
                                    if (er.x < 0.0f) { lDelta += (ep - er); ++lCnt; }
                                    else             { rDelta += (ep - er); ++rCnt; }
                                }
                                if (lCnt > 0 && rCnt > 0) {
                                    const float il = 1.0f / static_cast<float>(lCnt);
                                    const float ir = 1.0f / static_cast<float>(rCnt);
                                    tmpEye->eyeCenter[0] = RE::NiPoint3(
                                        baseEyeMat->eyeCenter[0].x + lDelta.x * il,
                                        baseEyeMat->eyeCenter[0].y + lDelta.y * il,
                                        baseEyeMat->eyeCenter[0].z + lDelta.z * il);
                                    tmpEye->eyeCenter[1] = RE::NiPoint3(
                                        baseEyeMat->eyeCenter[1].x + rDelta.x * ir,
                                        baseEyeMat->eyeCenter[1].y + rDelta.y * ir,
                                        baseEyeMat->eyeCenter[1].z + rDelta.z * ir);
                                }
                            }

                            if (baseEyeMat == hv.eyeProp->material) {
                                slot.origEyeMat.reset(hv.eyeProp->material);
                            }
                            slot.boundEyeGeom.reset(hv.eyeGeom);
                            slot.boundEyeProp = hv.eyeProp;

                            hv.eyeProp->SetMaterial(tmpEye.get(), true);
                            slot.installedEyeMat = hv.eyeProp->material;
                            slot.installedEyePackId = evalSt.packId;
                            slot.lastEyeOpticsHash = eyeTextureReady ? eyeOptSig : 0;
                            slot.lastEyePlacementHash = slot.currentEyePlacementHash;
                            hv.eyeProp->SetupGeometry(hv.eyeGeom);
                            hv.eyeProp->FinishSetupGeometry(hv.eyeGeom);
                        }
                    }
                }
            }

            if (!hadReceiverChart && lpack->gpuPack.skinChart) {
                ResolveReceiverCompanions(actor,slot,*lpack,hv.headProp->material);
                if (slot.appliedReceiverAlias!=slot.receiverAlias) MarkActorForSync(fid,SyncCause::ReceiverMaterial);
            }
            BindSecondaryCloneHeadIfPresent(actor, slot, hv.faceNode, lpack->meta);
            if (needSkinCompose) slot.lastVisualStamp = curStamp;
            const float gloss=evalSt.lipGlossBoost;
            const bool lipEndpoint=gloss<=0.10f || gloss>=3.50f;
            if (g_log && g_studioOpen.load(std::memory_order_relaxed) && fid==selectedStudioActor &&
                (std::abs(gloss-slot.lastReportedLipGloss)>=0.5f || (lipEndpoint && gloss!=slot.lastReportedLipGloss))) {
                g_log->info("[LipFinish] actor={:08X} pack={} gloss={:.2f} composedSpecular={} headMaterialBound={}",
                    fid,evalSt.packId,gloss,slot.niSpec.get()!=nullptr,
                    slot.gpuActive && hv.headProp && hv.headProp->material==slot.installedHeadMat);
                slot.lastReportedLipGloss=gloss;
            }
            didAnyWork = true;

            const char* bodyMeshLogName = (hv.primaryBodyGeom && hv.primaryBodyGeom->name.c_str())
                ? hv.primaryBodyGeom->name.c_str()
                : "BaseSkin(ClosedArmor)";

            {
                RE::BSSpinLockGuard tl(g_telemetryLock);
                g_telemetry.lastGpuSubmitMs = submitMs;
                g_telemetry.lastBodyIsMSN = bodyIsMSN;
                g_telemetry.fsmpActive = g_fsmpPresent.load(std::memory_order_relaxed);
                g_telemetry.lastBodyMeshName = bodyMeshLogName;
            }

            if (g_log && (!reason || std::strcmp(reason, "studio_frame") != 0)) {
                const auto* applied = static_cast<RE::BSLightingShaderMaterialFacegen*>(hv.headProp->material);
                g_log->info("[UnifiedSync] actor={:08X} pack='{}' body='{}' collar={} gpu={:.2f}ms helmetCull={} reason={} skinSource={} skinOrigin={} diffuse='{}' normal='{}' receiverPower={:.3f} receiverGlossScale={:.3f} liveUniforms={} uniformSource={}",
                            fid, evalSt.packId,
                            bodyMeshLogName, collarModeLog,
                            submitMs, shouldCullMetaHair, reason ? reason : "tick", skinSource, slot.cachedBodyOrigin,
                            slot.cachedBodyDiffusePath,slot.cachedBodyNormalPath,applied->specularPower,
                            applied->specularColorScale,liveUniforms,uniformSource);
            }
        }
        return didAnyWork;
    }

    static RE::ShadowSceneNode* NativePortraitScene() {
        return metahead::startup::installedServices.portraitLights()
            ? RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0] : nullptr;
    }

    void UpdateStudioPortraitLightsLocked() {
        const auto preview = g_studioOpen.load(std::memory_order_relaxed) ? selectedStudioActor : 0u;
        const auto selected=actorLights.find(preview);
        const bool previewEnabled=preview && selected!=actorLights.end() && selected->second.EmitsLight();
        if (!previewEnabled && pinnedLights.empty() && lightRigs.empty()) return;

        auto* scene=NativePortraitScene();
        for (auto it=lightRigs.begin(); it!=lightRigs.end();) {
            if (!scene || (!pinnedLights.contains(it->first) && !(previewEnabled && it->first==preview))) {
                it->second.release();
                it=lightRigs.erase(it);
            } else ++it;
        }
        if (!scene || (!previewEnabled && pinnedLights.empty())) return;
        const auto now=GetTickCount64();
        auto* player=RE::PlayerCharacter::GetSingleton();
        auto* viewerCell=player ? player->GetParentCell() : nullptr;
        const auto viewerPosition=player ? player->GetPosition() : RE::NiPoint3{};
        const auto space=metahead::portrait::LightingSpaceIdentity(viewerCell);
        auto* cameraOwner=RE::PlayerCamera::GetSingleton();
        if (previewEnabled && (!cameraOwner || !cameraOwner->currentState || !cameraOwner->cameraRoot)) return;
        const auto camera=previewEnabled ? RE::PlayerCamera::GetActiveCameraPosition() : RE::NiPoint3{};
        if (!metahead::FiniteStagePoint(camera)) return;
        auto update=[&](RE::FormID id) {
            auto retry=nextUnloadedLightCheck.find(id);
            const bool localPlayer=player && player->GetFormID()==id;
            if (id!=preview && !localPlayer && retry!=nextUnloadedLightCheck.end() && now<retry->second) return;
            auto profile=actorLights.find(id);
            if (profile==actorLights.end()) return;
            auto* target=RE::TESForm::LookupByID<RE::Actor>(id);
            auto prior=lightRigs.find(id);
            // Separate interiors can reuse identical world coordinates. Already loaded
            // actors in another room/world retain their profile but own no scene lights here.
            const bool previewing=id==preview;
            const bool eligible=metahead::portrait::LightOwnerInScene(target,viewerCell,viewerPosition,previewing,
                                                                      target==player,prior!=lightRigs.end());
            auto* body=eligible ? target->Get3D(false) : nullptr;
            auto* model=eligible ? metahead::portrait::LightOwnerModel(*target,body,previewing,target==player) : nullptr;
            const bool sameScene=prior!=lightRigs.end() && prior->second.scene.get()==scene && prior->second.space==space;
            const auto action=metahead::portrait::LightRigForFrame(eligible,sameScene,model!=nullptr,!previewing,
                                                                  sameScene ? now-prior->second.lastModel : 0);
            if (action==metahead::portrait::LightRigAction::Remove) {
                if (prior!=lightRigs.end()) { prior->second.release(); lightRigs.erase(prior); }
                if (!previewing && !localPlayer) nextUnloadedLightCheck[id]=now+(eligible ? 200 : 1000);
                return;
            }
            if (retry!=nextUnloadedLightCheck.end()) nextUnloadedLightCheck.erase(retry);
            auto& rig=prior!=lightRigs.end() ? prior->second : lightRigs[id];
            if (action==metahead::portrait::LightRigAction::Create) {
                rig.release();
                rig.scene.reset(scene);
                rig.space=space;
                rig.createdAt=now;
                rig.configure(profile->second);
            }
            if (model) rig.lastModel=now;
            // A rebuilt third-person body or first-person arms represent the same
            // actor in the same scene. Neither owns the lights registered there.
            if (rig.root.get()!=model) rig.root.reset(model);
            UpdateActorLightLocked(rig,scene,target,body,camera,previewing,now);
        };
        if (previewEnabled) update(preview);
        for (auto id:pinnedLights) if (id!=preview) update(id);
    }
    void UpdateActorLightLocked(ActorLightRig& owned,RE::ShadowSceneNode* shadowScene,RE::Actor* target,RE::NiAVObject* body,
                               const RE::NiPoint3& camera,bool previewing,uint64_t now) {
        const auto origin=target->GetPosition();
        const auto yaw=target->GetAngleZ(),scale=target->GetScale();
        std::array<RE::NiPoint3,3> positions;
        if (previewing) {
            const auto anchor=g_studioCam.anchorValid && g_studioCam.trackedFid==target->GetFormID()
                ? g_studioCam.smoothedHeadAnchor : StudioCameraController::QueryActorHeadAnchor(target);
            if (!metahead::portrait::FiniteLightPosition(anchor) || !metahead::portrait::FiniteLightPosition(camera)) {
                owned.release();
                return;
            }
            positions=metahead::portrait::SceneLampPositions(anchor,camera,owned.lamps);
            owned.follow.Preview(origin,yaw,scale,anchor,camera,now,body,
                                 body && !body->GetAppCulled() ? &body->world.translate : nullptr);
        } else {
            if (!metahead::portrait::FiniteLightPosition(origin) || !std::isfinite(yaw) ||
                !(scale>0.f && std::isfinite(scale))) {
                owned.release();
                return;
            }
            const auto* state=target->AsActorState();
            const unsigned posture=state ? (static_cast<unsigned>(state->GetSitSleepState()) |
                (unsigned(state->IsSneaking())<<8) | (unsigned(state->IsSwimming())<<9) | (unsigned(state->IsFlying())<<10)) : 0;
            auto* measuredBody=body && !body->GetAppCulled() ? body : nullptr;
            if (measuredBody && target->IsPlayerRef()) {
                auto* playerCam=RE::PlayerCamera::GetSingleton();
                if (playerCam && playerCam->IsInFirstPerson()) measuredBody=nullptr;
            }
            positions=owned.follow.Positions(origin,yaw,scale,measuredBody,posture,now,owned.lamps,[&](RE::NiPoint3& head) {
                auto* bone=measuredBody->GetObjectByName("NPC Head [Head]");
                if (bone) head=bone->world.translate;
                return bone!=nullptr;
            },measuredBody ? &measuredBody->world.translate : nullptr);
        }
        const bool verifyMembership=now>=owned.nextCheck;
        if (verifyMembership) {
            owned.nextCheck=now+500;
            owned.activeNativeLamps=0;
        }
        static constexpr std::array<const char*,3> names{"MetaHeadStudioKeyLight","MetaHeadStudioFillLight","MetaHeadStudioRimLight"};
        for (size_t i=0;i<owned.lamps.size();++i) {
            const auto& lamp=owned.lamps[i];
            auto& point=owned.nodes[i];
            auto& handle=owned.handles[i];
            if (lamp.radiance[0]==0.f && lamp.radiance[1]==0.f && lamp.radiance[2]==0.f) {
                if (handle) metahead::portrait::RemoveSceneLamp(shadowScene,point.get(),handle);
                point.reset(); // a queued removal still owns that node; a re-enabled lamp gets a fresh one
                continue;
            }
            const bool newPoint = !point;
            if (newPoint) {
                point.reset(RE::NiPointLight::Create());
                if (!point) continue;
                point->name=names[i];
            }
            auto* node=point.get();
            if (newPoint || node->world.translate!=positions[i]) {
                node->local.translate=positions[i];
                node->world.translate=node->local.translate;
            }
            auto& rt=node->GetLightRuntimeData();
            const RE::NiColor color{lamp.radiance[0],lamp.radiance[1],lamp.radiance[2]};
            if (rt.diffuse!=color || rt.ambient!=RE::NiColor{} || rt.fade!=1.f) {
                rt.diffuse=color;
                rt.ambient={0,0,0};
                rt.fade=1.0f;
            }
            if (newPoint || rt.radius.x!=lamp.radius) {
                rt.radius={lamp.radius,lamp.radius,lamp.radius};
                node->SetLightAttenuation(lamp.radius);
            }
            if (!handle) {
                if (newPoint || verifyMembership || owned.applyProfile)
                    metahead::portrait::RegisterSceneLamp(*shadowScene,*node,handle);
            } else if (verifyMembership && shadowScene->GetPointLight(node)==handle.get()) {
                ++owned.activeNativeLamps;
            } else if (verifyMembership) {
                // A cell or lighting mod can clear the arrays without replacing the scene object.
                // Wait for either queue to drain before restoring our existing light.
                auto& sceneData=shadowScene->GetRuntimeData();
                bool pending=false;
                {
                    RE::BSSpinLockGuard guard(sceneData.lightQueueLock);
                    auto contains=[&](const auto& list) {
                        return std::any_of(list.begin(),list.end(),[&](const auto& item){return item.get()==handle.get();});
                    };
                    pending=contains(sceneData.lightQueueAdd) || contains(sceneData.lightQueueRemove);
                }
                if (!pending) shadowScene->AddLight(handle.get());
            }
            if (handle && handle->worldTranslate!=node->world.translate) handle->worldTranslate=node->world.translate;
        }
        owned.applyProfile=false;
    }

    metahead_fw::StudioActorSummary BuildActorSummaryLocked(RE::Actor* actor) const {
        metahead_fw::StudioActorSummary s{};
        if (!actor) return s;
        s.formID = actor->GetFormID();
        s.runtimeHandle = actor->GetHandle().native_handle();
        s.displayName = GetActorDisplayString(actor);
        s.isPlayer = actor->IsPlayerRef();
        s.isFrontSelected = s.runtimeHandle && s.runtimeHandle==sessionFrontNpc.native_handle();
        s.hasMetaHead = HasMetaHeadGeometryInScene(actor);
        s.isLiveGrafted = (graftedBackups.find(s.formID) != graftedBackups.end());

        const ActorRaceGenderInfo rg = InspectActorRaceAndGender(actor);
        s.genderCode = rg.genderCode;
        s.genderLabel = rg.genderLabel;
        s.raceName = rg.raceName;
        s.isBeastRace = rg.isBeastRace;
        s.canEquipMetaHead = rg.canEquipAnyMetaHead;
        s.canEditOriginalParts = rg.isHumanoid && !rg.isChild && !rg.isBeastRace;

        auto stIt = actorStates.find(s.formID);
        const bool enabled = (stIt != actorStates.end()) ? stIt->second.metaHeadEnabled : s.hasMetaHead;
        if (s.hasMetaHead && enabled) {
            if (stIt != actorStates.end()) {
                s.activePackId = stIt->second.packId;
            } else if (const auto* gDef = g_registry.FindDefaultEntryForGender(s.genderCode)) {
                s.activePackId = gDef->packId;
            } else {
                s.activePackId = g_registry.defaultPackId;
            }
        } else {
            s.activePackId.clear();
        }
        return s;
    }

    void PublishUiBridgeSnapshotLocked(bool force = true) {
        if (!snapshotCadence.due(GetTickCount64(), {studioSession, uiStateRevision, catalogRevision,
                headActionSerial, fitNoticeSerial, portraitSerial, lightRequest, stateEditRequest, selectedStudioActor,
                g_studioCam.studioPreviewExpr, g_studioCam.activePreset, g_studioCam.leftDragTurnsHead, g_studioCam.poseLocked}, force)) return;
        EnsureExternalGroomsScannedLocked();
        if (!cachedStaticCatalog || cachedStaticCatalogRev != catalogRevision) {
            cachedCards.reset();
            auto cat = std::make_shared<metahead_fw::StudioStaticCatalog>();
            cat->modularHairs         = g_registry.modularHairs;
            cat->modularEyebrows      = g_registry.modularEyebrows;
            cat->modularEyelashes     = g_registry.modularEyelashes;
            cat->modularBeards        = g_registry.modularBeards;
            cat->externalHairs        = cachedExternalHairs;
            cat->externalEyebrows     = cachedExternalEyebrows;
            cat->externalBeards       = cachedExternalBeards;
            cat->customMakeupCatalog  = customMakeupCatalog;
            cat->rejectedPackWarnings = g_registry.rejectedPackWarnings;
            cachedStaticCatalog       = std::move(cat);
            cachedStaticCatalogRev    = catalogRevision;
        }

        metahead_fw::StudioUiSnapshot snap{};
        snap.customMakeupReady = customMakeupScanned;
        if (g_cfg.enableStudioExtensions) g_extensionActions.Snapshot(snap.extensionActions);
        snap.stateRevision = uiStateRevision;
        snap.sharedCatalog = cachedStaticCatalog;

        auto* dh = RE::TESDataHandler::GetSingleton();
        snap.hasFemaleShowcasePlugin = (dh && !g_cfg.showcasePlugin.empty() &&
                                        dh->LookupForm<RE::TESNPC>(g_cfg.showcaseFemaleLocalFormID, g_cfg.showcasePlugin) != nullptr);
        snap.hasMaleShowcasePlugin   = (dh && !g_cfg.showcasePlugin.empty() &&
                                        dh->LookupForm<RE::TESNPC>(g_cfg.showcaseMaleLocalFormID, g_cfg.showcasePlugin) != nullptr);
        snap.studioHotkey=g_cfg.ToHotkeyBinding(); snap.diagnosticKey=g_cfg.diagnosticKey;
        snap.vfsWarningZh            = g_vfsWarningZh;
        snap.vfsWarningEn            = g_vfsWarningEn;
        snap.portraitSerial=portraitSerial;
        snap.portraitUpdated=portraitUpdated;
        snap.headActionSerial=headActionSerial;
        snap.headActionRequest=headActionRequest;
        snap.studioSession=studioSession;
        snap.headActionDetailZh=headActionDetailZh;
        snap.headActionDetailEn=headActionDetailEn;
        snap.headActionActor=headActionActor;
        snap.headActionResult=headActionResult;
        auto checkAliveShowcase = [](RE::FormID& ioFid) {
            if (ioFid == 0u) return;
            auto* a = RE::TESForm::LookupByID<RE::Actor>(ioFid);
            if (!a || a->IsDisabled() || a->IsDeleted()) ioFid = 0u;
        };
        checkAliveShowcase(spawnedFemaleShowcaseFid);
        checkAliveShowcase(spawnedMaleShowcaseFid);
        snap.femaleShowcaseRefFid = spawnedFemaleShowcaseFid;
        snap.maleShowcaseRefFid   = spawnedMaleShowcaseFid;

        auto rosterContains = [&](RE::FormID fid) noexcept {
            for (const auto& rs : snap.roster) {
                if (rs.formID == fid) return true;
            }
            return false;
        };

        RE::PlayerCharacter* pc = RE::PlayerCharacter::GetSingleton();
        if (pc) {
            snap.playerActor = BuildActorSummaryLocked(pc);
            snap.roster.push_back(snap.playerActor);
        }

        if (auto front=sessionFrontNpc.get(); metahead_fw::StudioTargetAvailable(front.get())) {
            snap.frontNpcActor=BuildActorSummaryLocked(front.get());
            if (!rosterContains(snap.frontNpcActor.formID)) snap.roster.push_back(snap.frontNpcActor);
        }
        for (RE::FormID sfid : { spawnedFemaleShowcaseFid, spawnedMaleShowcaseFid }) {
            if (sfid != 0u && !rosterContains(sfid)) {
                if (auto* sa = RE::TESForm::LookupByID<RE::Actor>(sfid); sa && !sa->IsDisabled() && sa->Get3D(false)) {
                    snap.roster.push_back(BuildActorSummaryLocked(sa));
                }
            }
        }

        // Throttle 512-actor scene-graph roster scan to once per 250 ms (eliminates town main-thread frame stutter!)
        const std::uint64_t nowRosterMs = GetTickCount64();
        if (!lastNearbyRosterScanMs || nowRosterMs - lastNearbyRosterScanMs >= (g_studioCam.observedPause ? 1000ull : 250ull)) {
            cachedNearbyNpcRoster.clear();
            if (auto* pl = RE::ProcessLists::GetSingleton()) {
                unsigned visited = 0;
                for (auto& h : pl->highActorHandles) {
                    if (++visited > 512u) break;
                    auto a = h.get();
                    if (!a || a->IsPlayerRef() || a->IsDisabled() || a->IsDeleted() || a->IsDead()) continue;
                    const RE::FormID fid = a->GetFormID();
                    if (rosterContains(fid)) continue;
                    const float dist = pc ? pc->GetPosition().GetDistance(a->GetPosition()) : 9999.0f;
                    if (!std::isfinite(dist) || (dist > 600.0f && !graftedBackups.contains(fid)) || !a->Get3D(false)) continue;
                    auto summary = BuildActorSummaryLocked(a.get());
                    if (summary.hasMetaHead || (dist <= 600.0f && summary.canEditOriginalParts)) {
                        cachedNearbyNpcRoster.push_back(std::move(summary));
                    }
                }
            }
            lastNearbyRosterScanMs = nowRosterMs;
        }
        if (selectedStudioActor && !rosterContains(selectedStudioActor)) {
            if (auto selected=selectedStudioHandle.get(); metahead_fw::StudioTargetAvailable(selected.get()))
                snap.roster.push_back(BuildActorSummaryLocked(selected.get()));
        }
        for (const auto& nr : cachedNearbyNpcRoster) {
            if (!rosterContains(nr.formID)) {
                snap.roster.push_back(nr);
            }
        }

        snap.activeFid = selectedStudioActor;
        snap.activeHandle = selectedStudioHandle.native_handle();
        if (snap.activeFid != 0) {
            RE::Actor* act = RE::TESForm::LookupByID<RE::Actor>(snap.activeFid);
            auto stIt = actorStates.find(snap.activeFid);
            if (stIt != actorStates.end()) {
                if (act) EnsurePackGenderCoherenceLocked(act, stIt->second);
                snap.activeState = stIt->second;
                const auto saved = persistedBaseline.find(snap.activeFid);
                snap.activeSavedHeadMissing = !snap.activeState.metaHeadEnabled && saved != persistedBaseline.end() &&
                    saved->second.metaHeadEnabled && !g_registry.FindEntry(saved->second.packId);
                const auto slot=slots.find(snap.activeFid);
                snap.activeMaterialPending=stIt->second.metaHeadEnabled && graftedBackups.contains(snap.activeFid) &&
                    (slot==slots.end() || !slot->second || !slot->second->gpuActive);
            } else {
                const bool hasMH = act ? HasMetaHeadGeometryInScene(act) : false;
                const std::string wantGender = (act && act->GetActorBase() && act->GetActorBase()->GetSex() == RE::SEX::kMale)
                    ? "male"
                    : "female";
                if (const auto* defEntry = g_registry.FindDefaultEntryForGender(wantGender)) {
                    snap.activeState.ApplyPackDefaults(*defEntry, true);
                    SanitizeModularGroomSelectionsLocked(*defEntry, snap.activeState);
                }
                snap.activeState.metaHeadEnabled = hasMH;
            }
        }
        snap.stateEditRequest=stateEditRequest;
        const auto legacyStyle=snap.activeState.hairMode==1 ? metahead_fw::HairFitStyleKey(snap.activeState) : std::string{};
        if (legacyStyle!=checkedLegacyStyle) {
            checkedLegacyStyle=legacyStyle;
            std::error_code ec;
            const auto& st=snap.activeState;
            legacyFitAvailable=!legacyStyle.empty() && fs::is_regular_file(GetUserHairFitsDirectory()/
                metahead_fw::MakeExternalHairFitPresetFilename(st.externalHairPlugin,st.externalHairLocalFormID,st.externalHairEditorID),ec);
        }
        snap.legacyFitAvailable=legacyFitAvailable;
        snap.fitNoticeSerial=fitNoticeSerial;
        snap.fitNoticeActor=fitNoticeActor;
        snap.fitNotice=fitNotice;
        snap.fitSucceeded=fitSucceeded;
        auto actorLight=actorLights.find(selectedStudioActor);
        snap.lightCfg = actorLight==actorLights.end() ? lightCfg : actorLight->second;
        snap.lightRequest=actorLight==actorLights.end() ? 0 : actorLight->second.acknowledged;
        if (actorLight!=actorLights.end() && snap.lightCfg.EmitsLight()) {
            auto it=lightRigs.find(selectedStudioActor);
            snap.sceneLightsUnavailable=!metahead::startup::installedServices.portraitLights();
            snap.awaitingSceneLights=it==lightRigs.end() ||
                (GetTickCount64()-it->second.createdAt>=1200 && it->second.activeNativeLamps==0);
        }
        snap.cameraPreset = g_studioCam.activePreset;
        snap.leftDragTurnsHead = g_studioCam.leftDragTurnsHead;
        snap.poseLocked = g_studioCam.poseLocked;
        snap.preserveCamera = g_cfg.preserveCamera;
        snap.studioPreviewExpr = g_studioCam.studioPreviewExpr;
        snap.studioHeadYawDeg = g_studioCam.curHeadYaw * (180.0f / std::numbers::pi_v<float>);
        snap.studioHeadPitchDeg = g_studioCam.curHeadPitch * (180.0f / std::numbers::pi_v<float>);

        {
            RE::BSSpinLockGuard tl(g_telemetryLock);
            snap.telemetry = g_telemetry;
            snap.telemetry.fsmpActive = g_fsmpPresent.load(std::memory_order_relaxed);
        }

        auto resources = [&](const auto& entry) {
            const auto* lp = g_registry.FindLoaded(entry.packId);
            return std::make_tuple(lp ? lp->previewThumbSrv.Get() : nullptr, lp && lp->hasUserPortraitOverride,
                lp && lp->gpuPack.builtinDecalSrv, lp && lp->gpuPack.makeupStylesAtlas1Srv,
                lp && lp->gpuPack.makeupContourAtlas2Srv, lp && lp->gpuPack.browAtlasSrv, lp && lp->hasValidatedNeckPsd,
                lp && lp->geomLoaded && lp->geomPack.earAperture.available());
        };
        const auto& entries = g_registry.entries;
        if (!cachedCards || cachedCards->size() != entries.size() ||
            !std::equal(entries.begin(), entries.end(), cachedCards->begin(), [&](const auto& e, const auto& c) {
                return e.packId == c.meta.packId && resources(e) == std::make_tuple(c.thumbSrv.Get(),
                    c.hasUserPortraitOverride, c.hasBuiltinMarkings, c.hasMakeupStyles, c.hasFaceContour, c.hasBrowPowder, c.hasNeckMusclePsd, c.hasEarAperture);
            })) {
            auto cards = std::make_shared<std::vector<metahead_fw::StudioPackCardView>>();
            cards->reserve(entries.size());
            for (const auto& entry : entries) {
                auto& card = cards->emplace_back();
                card.meta = entry;
                auto [thumb, portrait, markings, makeup, contour, powder, muscle, ears] = resources(entry);
                card.thumbSrv = thumb;
                card.hasUserPortraitOverride = portrait;
                card.hasBuiltinMarkings = markings;
                card.hasMakeupStyles = makeup;
                card.hasFaceContour = contour;
                card.hasBrowPowder = powder;
                card.hasNeckMusclePsd = muscle;
                card.hasEarAperture = ears;
            }
            cachedCards = std::move(cards);
        }
        snap.sharedPackCards = cachedCards;

        g_uiBridge.PublishSnapshotFromMain(std::move(snap));
    }

    using SyncCause = metahead_fw::ActorSyncSchedule::Cause;

    metahead::advanced::BakeQueue receiverBakes;
    std::uint64_t receiverEditSequence=0;
    std::atomic_bool hasReceiverBake{false};

    void PollReceiverBakes() {
        if (!hasReceiverBake.load(std::memory_order_relaxed)) return;
        std::unique_lock lock(mtx,std::try_to_lock);
        if (!lock) return;
        receiverBakes.poll([this](std::uint32_t id){MarkActorForSync(id,SyncCause::ReceiverMaterial);});
        hasReceiverBake.store(receiverBakes.busy(),std::memory_order_relaxed);
    }

    void ResolveReceiverCompanions(RE::Actor* actor,UnifiedActorSlot& slot,const metahead_fw::LoadedHeadPack& pack,
                                   RE::BSShaderMaterial* headMaterial) {
        namespace adv=metahead::advanced;
        if (!HasAdvancedSkinRenderer()) return;
        auto chart=pack.gpuPack.skinChart;
        if (!chart) {slot.receiverAlias=adv::ordinaryAlias;slot.receiverRequestKey.clear();return;}
        auto* npc=actor->GetActorBase();
        auto* face=npc && npc->headRelatedData ? npc->headRelatedData->faceDetails : nullptr;
        auto faceSlot=[&](SkinMapSlot index) -> std::string_view {
            return face && !face->textures[index].textureName.empty() ? face->textures[index].textureName.c_str() : "";
        };
        std::string_view faceSpec=faceSlot(SkinMapSlot::kSpecular),faceNormal=faceSlot(SkinMapSlot::kNormal);
        const auto lease=graftedBackups.find(actor->GetFormID());
        if (lease!=graftedBackups.end() && (!lease->second.originalSkinNormal.empty() || !lease->second.originalSkinSpec.empty())) {
            faceNormal=lease->second.originalSkinNormal; faceSpec=lease->second.originalSkinSpec;
        }
        auto headSlots=DeclaredSkinCompanions(face);
        if (lease!=graftedBackups.end() && lease->second.originalSkinFace) {
            auto* prop=lease->second.originalSkinFace->lightingShaderProp_cast();
            if (prop && prop->material && prop->material->GetType()==RE::BSShaderMaterial::Type::kLighting) {
                const auto* material=static_cast<const RE::BSLightingShaderMaterialBase*>(prop->material);
                headSlots=DeclaredSkinCompanions(material->textureSet.get());
            }
        }
        const auto* source=slot.origHeadMat ? slot.origHeadMat.get() : headMaterial;
        const auto* base=source && source->GetFeature()==RE::BSShaderMaterial::Feature::kFaceGen ?
            static_cast<const RE::BSLightingShaderMaterialBase*>(source) : nullptr;
        const char* spec=base && base->textureSet ? base->textureSet->GetTexturePath(SkinMapSlot::kSpecular) : nullptr;
        const std::string_view authorSpec=spec ? spec : "";
        std::array<int,4> uvKey;
        for (unsigned i=0;i<4;++i) {
            const float v=slot.cachedBodyUvScaleOffset[i];
            if (!std::isfinite(v) || std::abs(v)>1024) { slot.receiverAlias=adv::ordinaryAlias; slot.receiverRequestKey.clear(); return; }
            uvKey[i]=std::lround(v*2048);
        }
        const bool same=!slot.receiverRequestKey.empty() && slot.observedChart==chart->signature &&
            slot.observedPack==pack.meta.packId && slot.observedBodySpec==slot.auxiliaryBodySpec &&
            slot.observedBodyNormal==slot.auxiliaryBodyNormal && slot.observedFaceSpec==faceSpec &&
            slot.observedFaceNormal==faceNormal && slot.observedAuthorSpec==authorSpec &&
            slot.observedBodySlots==slot.bodyCompanions && slot.observedHeadSlots==headSlots &&
            slot.observedRim==slot.cachedCustomCollarUvHash && slot.observedUv==uvKey;
        if (same && slot.receiverStatus!="pending" && (!slot.receiverRetryAt || GetTickCount64()<slot.receiverRetryAt)) return;
        const auto body=adv::skinCompanions(slot.auxiliaryBodySpec,slot.auxiliaryBodyNormal,slot.bodyCompanions);
        const auto head=adv::skinCompanions(faceSpec,faceNormal,headSlots);
        const auto author=adv::texturePath(authorSpec);
        if (!same) {
            slot.receiverRequestKey=adv::recipeKey(pack.meta.packId,chart->signature,body,head,author,slot.cachedCustomCollarUvHash,uvKey);
            if (slot.receiverEdit)
                slot.receiverRequestKey+="|edit="+std::to_string(slot.receiverEdit);
            slot.observedBodySlots=slot.bodyCompanions; slot.observedHeadSlots=headSlots;
            slot.observedChart=chart->signature; slot.observedPack=pack.meta.packId;
            slot.observedBodyNormal=slot.auxiliaryBodyNormal; slot.observedBodySpec=slot.auxiliaryBodySpec;
            slot.observedFaceSpec=faceSpec; slot.observedFaceNormal=faceNormal; slot.observedAuthorSpec=authorSpec;
            slot.observedRim=slot.cachedCustomCollarUvHash; slot.observedUv=uvKey;
        }
        static const auto dataDir=GetUserPresetDirectory().parent_path().parent_path().parent_path();
        static const std::string token=std::to_string(GetCurrentProcessId());
        adv::Binding result;
        try {
            result=receiverBakes.request(slot.receiverRequestKey,actor->GetFormID(),dataDir,token,[&] {
                auto rim=chart->rim;
                if (slot.cachedCustomCollarUvHash && slot.cachedCustomBotBodyUV.size()==rim.size())
                    std::copy(slot.cachedCustomBotBodyUV.begin(),slot.cachedCustomBotBodyUV.end(),rim.begin());
                for (auto& uv:rim) for (int axis=0;axis<2;++axis) {
                    uv[axis]=uv[axis]*slot.cachedBodyUvScaleOffset[axis]+slot.cachedBodyUvScaleOffset[axis+2];
                    if (!std::isfinite(uv[axis]) || std::abs(uv[axis])>1048576) return adv::PendingInput{};
                }
                auto pending=adv::prepareInput(chart,rim,body,head,author,OpenReceiverTexture);
                if (pending.needsBake()) {
                    auto& row=pending.input.adjacent;
                    if (slot.cachedCustomCollarUvHash && slot.cachedCustomTopBodyUV.size()==row.size())
                        std::copy(slot.cachedCustomTopBodyUV.begin(),slot.cachedCustomTopBodyUV.end(),row.begin());
                    for (auto& uv:row) for (int axis=0;axis<2;++axis) {
                        uv[axis]=uv[axis]*slot.cachedBodyUvScaleOffset[axis]+slot.cachedBodyUvScaleOffset[axis+2];
                        if (!std::isfinite(uv[axis]) || std::abs(uv[axis])>1048576) return adv::PendingInput{};
                    }
                }
                return pending;
            });
        } catch (...) {result={adv::ordinaryAlias,"unavailable"};}
        hasReceiverBake.store(receiverBakes.busy(),std::memory_order_relaxed);
        if (result.alias!=adv::ordinaryAlias) {
            auto prefix=result.alias.substr(0,result.alias.size()-6);
            if (!OpenReceiverTexture(result.alias) || !OpenReceiverTexture(prefix+"_rfaos.dds") || !OpenReceiverTexture(prefix+"_wet.dds"))
                result={adv::ordinaryAlias,"cache-not-visible"};
        }
        slot.receiverRetryAt=result.status=="cache-not-visible" || result.status=="unavailable" ? GetTickCount64()+10000 : 0;
        if (g_log && (!same || slot.receiverStatus!=result.status))
            g_log->info("[ReceiverSkin] actor={:08X} pack={} body='{}' originalHead='{}' route={} material='{}'",
                actor->GetFormID(),pack.meta.packId,body.response,head.response,result.status,result.alias);
        slot.receiverAlias=std::move(result.alias);
        slot.receiverStatus=std::move(result.status);
    }

    void MarkActorForSync(RE::FormID id, SyncCause cause) {
        std::lock_guard lock(actorScheduleMutex);
        actorSchedule.event(id,cause);
    }

    void DropScheduledActor(RE::FormID id) {
        std::lock_guard lock(actorScheduleMutex);
        actorSchedule.remove(id);
    }

    void QueueLoadedActors(bool force, SyncCause cause) {
        std::lock_guard<std::mutex> lk(mtx);
        loadedSyncIds.clear();
        std::uint32_t equipped = 0;
        const bool sampling=static_cast<bool>(g_log);
        auto* pc = RE::PlayerCharacter::GetSingleton();
        const bool playerRaceMenuSuspended = g_raceMenuGate.isPlayerSuspended(GetTickCount64(), IsRaceSexMenuOpen(RE::UI::GetSingleton()));
        auto consider = [&](RE::Actor* actor) {
            if (!actor) return;
            if (actor->IsPlayerRef() && playerRaceMenuSuspended) return;
            const auto id = actor->GetFormID();
            const auto state = actorStates.find(id);
            if ((state == actorStates.end() || (!state->second.metaHeadEnabled && !state->second.originalPartMask)) &&
                !graftedBackups.contains(id)) return;
            if (!actor->Get3D(false)) return;
            loadedSyncIds.push_back(id);
            if (sampling && HasMetaHeadGeometryInScene(actor)) ++equipped;
        };
        consider(pc);
        if (auto* pl = RE::ProcessLists::GetSingleton(); pl && (!actorStates.empty() || !graftedBackups.empty())) {
            metahead_fw::visitTrackedNpcs(actorStates,graftedBackups,pc ? pc->GetFormID() : 0u,pl->highActorHandles.size(),
                [&](RE::FormID id) {
                    auto* actor=RE::TESForm::LookupByID<RE::Actor>(id);
                    auto* process=actor ? actor->GetActorRuntimeData().currentProcess : nullptr;
                    if (process && process->InHighProcess()) consider(actor);
                },
                [&] {
                    unsigned visited = 0;
                    for (auto& h : pl->highActorHandles) {
                        if (++visited > 2048u) break;
                        if (auto a = h.get(); a && a.get() != pc) consider(a.get());
                    }
                });
        }
        g_loadedMetaHeadCount.store(equipped,std::memory_order_relaxed);
        // Safely reclaim per-actor GPU textures (~14 MiB/actor) and stale face leases when an
        // actor's 3D has already unloaded without firing `TESObjectLoadedEvent(loaded=false)`.
        // `actorStates[fid]` is preserved so returning actors re-mount seamlessly.
        const bool studioOpenNow = g_studioOpen.load(std::memory_order_relaxed);
        const RE::FormID protectedStudioFid = studioOpenNow ? selectedStudioActor : 0u;
        bool sweptAny = false;
        for (auto it = slots.begin(); it != slots.end(); ) {
            const RE::FormID sid = it->first;
            if (sid == protectedStudioFid || sid == originalPreviewActor) { ++it; continue; }
            auto* a = RE::TESForm::LookupByID<RE::Actor>(sid);
            if (a && a->Get3D(false)) { ++it; continue; }
            if (it->second) {
                RestoreGpuMaterialOnSlot(*it->second, true);
                it->second->DetachWrappedRendererTextures();
            }
            RemoveFastManagedActorByFid(sid);
            it = slots.erase(it);
            sweptAny = true;
        }
        for (auto it = graftedBackups.begin(); it != graftedBackups.end(); ) {
            const RE::FormID gid = it->first;
            if (gid == protectedStudioFid || gid == originalPreviewActor) { ++it; continue; }
            auto* a = RE::TESForm::LookupByID<RE::Actor>(gid);
            if (a && a->Get3D(false) && a->GetFaceNodeSkinned() == it->second.face.get()) { ++it; continue; }
            if (auto sit = slots.find(gid); sit != slots.end() && sit->second && sit->second->hairJoints) {
                SetHairJoints(*sit->second, sit->second->lastFaceNode.get(), nullptr);
            }
            it->second.restore();
            SetOwnedFace(gid, nullptr);
            RemoveFastManagedActorByFid(gid);
            reset3DGuards.erase(gid);
            it = graftedBackups.erase(it);
            sweptAny = true;
        }
        if (sweptAny) metahead::scene_lighting::Sweep();
        if (!pendingStudioHead) {
            if (queuedNpcGeometry.empty() && geometryPreparation.HasWork()) {
                std::string ignored;
                geometryPreparation.Advance({},g_registry,ReadVirtualAssetBytes,ignored);
            }
            const auto retired=g_registry.ReleaseOneUnusedGeometry();
            if (!retired.empty()) {
                RE::BSSpinLockGuard lock(g_cleanFaceSnapLock);
                g_cleanFaceSnapshots.erase(retired);
            }
        }
        const auto nowMs = GetTickCount64();
        if (studioOpenNow) {
            studioClosedAtMs = 0u;
        } else {
            if (studioClosedAtMs == 0u) studioClosedAtMs = nowMs;
            // Reclaim idle ~68 MiB GPU compose scratch textures (10 s idle) and ~55 MiB/pack
            // unreferenced CanonicalPackGPU VRAM (15 s idle) with 0.000% visual impact!
            // Pre-check before touching RendererLockGuard so idle ticks acquire ZERO render locks!
            const bool scratchIdle = gpuEngine.HasAllocatedScratch() &&
                (lastGpuComposeMs == 0u || nowMs >= lastGpuComposeMs + 10000ull);
            bool packsIdle = false;
            std::unordered_set<std::string> activePackIds;
            if (gpuInitialized &&
                (nowMs >= studioClosedAtMs + 15000ull) &&
                (lastGpuComposeMs == 0u || nowMs >= lastGpuComposeMs + 15000ull))
            {
                for (const auto& [sid, slPtr] : slots) {
                    if (!slPtr) continue;
                    if (auto stIt = actorStates.find(sid); stIt != actorStates.end() && !stIt->second.packId.empty()) {
                        activePackIds.insert(stIt->second.packId);
                    }
                }
                packsIdle = g_registry.HasUnusedGpuPack(activePackIds);
            }
            if (scratchIdle || packsIdle) {
                if (auto* renderer = RE::BSGraphics::Renderer::GetSingleton()) {
                    RendererLockGuard rLock(renderer);
                    if (scratchIdle && gpuEngine.ReleaseIdleScratch() && g_log) {
                        g_log->info("[MemoryBudget] Released idle GPU compose scratch (~68 MiB VRAM)");
                    }
                    if (packsIdle) {
                        if (const std::size_t evicted = g_registry.ReleaseUnusedGpuPacks(activePackIds); evicted > 0u && g_log) {
                            g_log->info("[MemoryBudget] Released {} idle unused head-pack GPU cache(s) (activePacks={})",
                                evicted, activePackIds.size());
                        }
                    }
                }
            }
        }
        std::lock_guard scheduleLock(actorScheduleMutex);
        actorSchedule.reconcile(loadedSyncIds,pc ? pc->GetFormID() : 0,nowMs,cause,force,
            !studioOpenNow);
    }

    void ProcessOneScheduledActor(std::uint64_t now, RE::FormID portrait = 0) {
        if (pumpNpcGeometry.load(std::memory_order_acquire)) {
            std::lock_guard lock(mtx);
            if (!pendingStudioHead && !queuedNpcGeometry.empty()) {
                using Result=metahead_fw::StudioGeometryPreparation::Result;
                std::string error;
                const auto step=geometryPreparation.Advance(queuedNpcGeometry,g_registry,ReadVirtualAssetBytes,error);
                if (step!=Result::pending) {
                    if (step==Result::failed) {
                        auto it=g_registry.loadedPacks.find(queuedNpcGeometry);
                        if (it!=g_registry.loadedPacks.end()) it->second.geometryRetryAfterMs=now+5000;
                        if (g_log) g_log->warn("[HeadGeometry] pack={} reason={}",queuedNpcGeometry,error);
                    }
                    queuedNpcGeometry.clear();
                    pumpNpcGeometry.store(false,std::memory_order_release);
                }
            }
        }
        std::optional<metahead_fw::ActorSyncSchedule::Request> work;
        {
            std::lock_guard lock(actorScheduleMutex);
            work = portrait ? actorSchedule.takePortrait(portrait, now) : actorSchedule.take(now);
        }
        if (!work) return;
        auto* actor = RE::TESForm::LookupByID<RE::Actor>(work->id);
        if (!actor || !actor->Get3D(false)) return;
        if (actor->IsPlayerRef() && g_raceMenuGate.isPlayerSuspended(now, IsRaceSexMenuOpen(RE::UI::GetSingleton()))) return;
        const char* why = "main_periodic";
        switch (work->cause) {
        case SyncCause::ObjectLoaded: why = "object_loaded"; break;
        case SyncCause::Equip: why = "equip_event"; break;
        case SyncCause::NodeUpdate: why = "ninode_update"; break;
        case SyncCause::Refresh: why = "scene_refresh"; break;
        case SyncCause::PortraitMaterial: why = "studio_skin_settle"; break;
        case SyncCause::ReceiverMaterial: why = "receiver_material_ready"; break;
        default: break;
        }
        const bool timed=static_cast<bool>(g_log);
        const auto start=timed ? CrowdClock::now() : CrowdClock::time_point{};
        std::lock_guard<std::mutex> lk(mtx);
        // A mesh update can rewrite index data in-place without changing its allocation.
        const bool refreshSkin = work->cause == SyncCause::PortraitMaterial;
        const bool skinOnly = refreshSkin || work->cause == SyncCause::ReceiverMaterial;
        if (!skinOnly && work->cause != SyncCause::Watchdog) {
            if (auto it = slots.find(work->id); it != slots.end()) it->second->bodyTopologies.clear();
        }
        if (portrait && !skinOnly && work->cause!=SyncCause::Watchdog) {
            g_studioCam.portraitHair.Reset();
            HairDrawPose::DrainDeferred();
        }
        if (portrait) metahead::scene_lighting::Sweep(portrait);
        if (portrait && work->force) why="studio_material_settle";
        struct DeferredBasisScope { bool& flag; ~DeferredBasisScope(){flag=false;} } scope{deferActorGeometry};
        deferActorGeometry=true;
        if (SyncActorLocked(actor,work->force,why,skinOnly || work->cause==SyncCause::Watchdog,false,refreshSkin) && portrait && (skinOnly || work->force))
            g_studioCam.pendingPortraitSurface = actor->GetFormID();
        if (timed) {
            g_crowdCounters.syncNs.fetch_add(CrowdNanoseconds(CrowdClock::now()-start),std::memory_order_relaxed);
            g_crowdCounters.syncs.fetch_add(1,std::memory_order_relaxed);
        }
    }

    std::string DescribeCrowdInCell(RE::TESObjectCELL* cell) {
        std::lock_guard lock(mtx);
        std::map<std::string,unsigned> styles;
        std::map<std::string,std::pair<unsigned,unsigned>> detailVisibility;
        unsigned local=0;
        for (auto id:loadedSyncIds) {
            auto* actor=RE::TESForm::LookupByID<RE::Actor>(id);
            const auto state=actorStates.find(id);
            if (!actor || actor->GetParentCell()!=cell || state==actorStates.end() || !HasMetaHeadGeometryInScene(actor)) continue;
            ++local;
            const auto style = metahead_fw::HairFitStyleKey(state->second);
            ++styles[style];
            const auto* groom = state->second.hairMode==0u ?
                g_registry.FindModularGroom(metahead_fw::GroomCategory::kHair,state->second.selectedModularHairKey) : nullptr;
            const auto lease = graftedBackups.find(id);
            if (!groom || groom->distanceLOD.empty() || lease==graftedBackups.end() ||
                lease->second.face.get()!=actor->GetFaceNodeSkinned()) continue;
            for (auto* node : lease->second.hairAssembly) {
                if (!node || !node->name.c_str()) continue;
                for (const auto& [name,cutoff] : groom->distanceLOD) {
                    if (name!=node->name.c_str()) continue;
                    auto& [visible,attached] = detailVisibility[style];
                    ++attached;
                    if (!node->GetAppCulled()) ++visible;
                    break;
                }
            }
        }
        std::string value=fmt::format("cell={:08X} sameCellHeads={} styles=",cell ? cell->GetFormID() : 0u,local);
        for (const auto& [style,count]:styles) value+=fmt::format("[{}*{}]",style.empty() ? "none" : style,count);
        for (const auto& [style,population] : detailVisibility)
            value+=fmt::format(" detailNodes[{}]={}/{}",style,population.first,population.second);
        auto* renderer=RE::BSGraphics::Renderer::GetSingleton();
        auto* device=renderer ? reinterpret_cast<ID3D11Device*>(renderer->GetRuntimeData().forwarder) : nullptr;
        ComPtr<IDXGIDevice> dx;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIAdapter3> stats;
        DXGI_QUERY_VIDEO_MEMORY_INFO memory{};
        if (device && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dx))) && SUCCEEDED(dx->GetAdapter(&adapter)) &&
            SUCCEEDED(adapter.As(&stats)) && SUCCEEDED(stats->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&memory)))
            value+=fmt::format(" localUsageMiB={} localBudgetMiB={}",memory.CurrentUsage>>20,memory.Budget>>20);
        return value;
    }

    bool CommitStudioEditLocked(const metahead_fw::StudioUiCommandBatch& cmds, std::uint64_t serial,
                                bool* updatedPoseOnly = nullptr) {
        if (!cmds.hasStateEdit || !cmds.stateEditFid || cmds.stateEditFid!=selectedStudioActor) return false;
        if (cmds.stateEditRequest > stateEditRequest) stateEditRequest = cmds.stateEditRequest;
        auto& committed=EnsureActorStateLocked(cmds.stateEditFid,false);
        if (!cmds.CanCommitEdit(serial,committed,studioSession)) return false;
        MarkUserEditLocked(cmds.stateEditFid);
        auto next=cmds.editedState;
        next.hasCapturedOrigHeadMetrics=committed.hasCapturedOrigHeadMetrics;
        next.origHeadMetrics=committed.origHeadMetrics;
        next.hasCapturedOrigHeadParts=committed.hasCapturedOrigHeadParts;
        next.origHeadPartRefs=committed.origHeadPartRefs;
        next.origWasChargenPreset=committed.origWasChargenPreset;
        if (updatedPoseOnly && !cmds.forceFullRecompose && next.neckMuscleStrength!=committed.neckMuscleStrength &&
            next.metaHeadEnabled && next.packId==committed.packId && next.geometryEngineEnabled) {
            const auto strength = std::exchange(next.neckMuscleStrength, committed.neckMuscleStrength);
            const bool onlyStrength = next==committed;
            next.neckMuscleStrength=strength;
            if (onlyStrength) {
                auto actor=selectedStudioHandle.get();
                auto* face=actor ? actor->GetFaceNodeSkinned() : nullptr;
                RE::BSSpinLockGuard guard(g_fastTableLock);
                for (auto& slot : g_fastTable) {
                    if (face && slot.ownerActor==actor.get() && slot.ownerFid==cmds.stateEditFid &&
                        slot.faceNode==face && slot.geomEnabled && slot.neckRegistration && slot.neckMusclePsd) {
                        slot.neckMuscleStrength=strength;
                        *updatedPoseOnly=true;
                        break;
                    }
                }
            }
            if (cmds.stateEditFid==g_studioCam.trackedFid && !cmds.requestCloseStudio && !g_studioCam.poseLocked)
                g_studioCam.neckStrengthPreview.OnEdit(GetTickCount64(),g_studioCam.targetHeadYaw,g_studioCam.targetHeadPitch);
        }
        committed=std::move(next);
        ++uiStateRevision;
        return true;
    }

    void CommitStudioShortcuts(const metahead_fw::StudioUiCommandBatch& cmds) {
        if (!cmds.changeDiagnosticKey && !cmds.hasHotkeyChange) return;
        using Result=metahead_fw::FrameworkConfig::ShortcutEdit;
        const auto& paths=GetStudioSettingsPaths();
        const auto result=g_cfg.CommitShortcutEdit(cmds,paths);
        if (result==Result::saved) {
            {
                std::lock_guard lock(mtx);
                ++uiStateRevision;
                if (g_studioOpen.load()) PublishUiBridgeSnapshotLocked();
            }
            StudioGuardMessage("快捷键已保存。","Shortcuts saved.");
        } else if (result==Result::conflict) {
            StudioGuardMessage("快捷键有冲突，请选择另一组按键。","Shortcut already in use. Choose another binding.");
        } else {
            if (g_log) g_log->warn("[Shortcuts] Could not publish settings to profile or per-user folder.");
            StudioGuardMessage("键位文件无法写入。请检查游戏配置目录和本机用户目录的写入权限。",
                "Could not write shortcuts. Check write access to the game configuration and your local user folder.");
        }
    }

    void FinishStudioEditOnClose(const metahead_fw::StudioUiCommandBatch& cmds) {
        if (!cmds.hasStateEdit && !cmds.hasLightChange) return;
        std::lock_guard lock(mtx);
        CommitLightLocked(cmds);
        const auto current=selectedStudioHandle.get();
        if (!metahead_fw::StudioTargetAvailable(current.get())) return;
        if (cmds.stateEditFid == selectedStudioActor && !cmds.selectTargetFid)
            CommitStudioEditLocked(cmds,headActionSerial);
    }

    void ProcessStudioFrameOnMain(float dt) {
        g_studioMainFrames.fetch_add(1, std::memory_order_relaxed);
        auto cmds = g_uiBridge.DrainCommandsOnMain();
        CommitStudioShortcuts(cmds);
        const auto current=selectedStudioHandle.get();
        auto* player=static_cast<RE::Actor*>(RE::PlayerCharacter::GetSingleton());
        auto* resolved=cmds.ResolveTarget(current.get(),player,studioSession,
            [](RE::FormID id){return RE::TESForm::LookupByID<RE::Actor>(id);},
            [](RE::Actor* candidate) {
                if (!StudioCombatOrKnockdown(candidate)) return false;
                StudioGuardMessage("这名角色正在战斗或倒地，暂时无法在 MetaHead Studio界面中选中。", "This character is in combat or down. Try again later.");
                return true;
            });
        if (!resolved) { FinishStudioEditOnClose(cmds); g_wantCloseStudio.store(true,std::memory_order_release); return; }
        // A rejected roster click leaves independent edits and recording commands in the batch.
        cmds.selectTargetFid=resolved!=current.get() ? resolved->GetFormID() : 0;

        if (cmds.hasPackCheckboxCmd || cmds.selectTargetFid || cmds.hairFitRequest.command!=metahead_fw::HairFitCommand::none)
            g_studioCam.portraitHair.Reset();
        if (cmds.requestCloseStudio) {
            FinishStudioEditOnClose(cmds);
            g_wantCloseStudio.store(true, std::memory_order_release);
            return;
        }
        if (g_cfg.enableStudioExtensions && cmds.actionToken && cmds.actionActor && !cmds.requestCloseStudio && !cmds.selectTargetFid &&
            !cmds.hasPackCheckboxCmd && g_studioOpen.load() && g_gameReady.load() &&
            cmds.actionSession==studioSession && cmds.actionActor==selectedStudioActor && metahead_fw::StudioTargetAvailable(current.get())) {
            const auto beforeAction=g_epoch.load();
            auto status=g_extensionActions.Invoke(cmds.actionToken,cmds.actionActor);
            // A third-party action can invalidate the actor, switch menus or trigger a load.
            if (beforeAction!=g_epoch.load() || !g_studioOpen.load() || !g_gameReady.load()) return;
            if (selectedStudioHandle.get().get()!=current.get() || !metahead_fw::StudioTargetAvailable(current.get())) {
                g_wantCloseStudio.store(true);
                return;
            }
            if (status==MHS_INTERNAL_ERROR)
                StudioGuardMessage("扩展运行异常，已停用这个按钮。","An extension failed. Its button was disabled.");
            if (g_log) g_log->info("[Extension] action={} actor={:08X} status={}",cmds.actionToken,cmds.actionActor,status);
        }
        // Stall diagnostics: measure this main-thread Studio frame; publish to telemetry (Settings → Advanced)
        // and log a rate-limited warning naming the command that caused any long stall (> 120 ms).
        struct StudioFrameStallProbe {
            const metahead_fw::StudioUiCommandBatch& c;
            LARGE_INTEGER t0{};
            explicit StudioFrameStallProbe(const metahead_fw::StudioUiCommandBatch& cc) noexcept : c(cc) { QueryPerformanceCounter(&t0); }
            ~StudioFrameStallProbe() {
                LARGE_INTEGER t1{}, fq{};
                QueryPerformanceCounter(&t1);
                QueryPerformanceFrequency(&fq);
                const double ms = fq.QuadPart > 0 ? (static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(fq.QuadPart)) : 0.0;
                {
                    RE::BSSpinLockGuard tl(g_telemetryLock);
                    g_telemetry.lastStudioFrameMs = ms;
                    g_telemetry.maxStudioFrameMs = std::max(g_telemetry.maxStudioFrameMs, ms);
                }
                static ULONGLONG s_lastWarnTick = 0;
                const ULONGLONG now = GetTickCount64();
                if (ms > 120.0 && g_log && now - s_lastWarnTick > 5000ull) {
                    s_lastWarnTick = now;
                    g_log->warn("[Stall] Studio main-thread frame took {:.1f} ms (packCheckbox={}, stateEdit={}, fullRecompose={}, selectTarget={:08X}, showcase={})",
                                ms, c.hasPackCheckboxCmd, c.hasStateEdit, c.forceFullRecompose, c.selectTargetFid,
                                (c.summonFemaleShowcase || c.summonMaleShowcase || c.dismissShowcaseNpcs));
                }
            }
        } stallProbe(cmds);

        if (cmds.hasLeftDragModeCmd) {
            g_studioCam.leftDragTurnsHead = cmds.newLeftDragTurnsHead;
        }
        if (cmds.resetHeadPose || cmds.cameraPresetCmd == 99) {
            g_studioCam.neckStrengthPreview = {};
            g_studioCam.targetHeadYaw = 0.0f;
            g_studioCam.targetHeadPitch = 0.0f;
            g_studioCam.studioPreviewExpr = 0u;
            if (g_studioCam.trackedFid != 0u) {
                if (auto* ta = RE::TESForm::LookupByID<RE::Actor>(g_studioCam.trackedFid)) {
                    ClearStudioPreviewExpressionOnActor(ta);
                }
            }
        }

        // Camera orbit / zoom / pan + Head-Orientation inputs + Dynamic Stage Center (Main Thread only)
        if (cmds.stageCenterXNorm > 0.05f) {
            g_studioCam.stageCenterXNorm = std::clamp(cmds.stageCenterXNorm, 0.15f, 0.60f);
        }
        if (cmds.cameraPresetCmd == 99) {
            g_studioCam.ApplyPresetTargets(g_studioCam.activePreset, true);
        } else if (cmds.cameraPresetCmd >= 0 && cmds.cameraPresetCmd <= 3) {
            g_studioCam.ApplyPresetTargets(cmds.cameraPresetCmd, false);
        }
        g_studioCam.targetOrbitYaw += cmds.orbitDeltaYawRad;
        g_studioCam.targetOrbitPitch = std::clamp(g_studioCam.targetOrbitPitch + cmds.orbitDeltaPitchRad, -0.72f, 0.80f);
        if (std::abs(cmds.zoomDeltaUnits) > 1e-4f) {
            g_studioCam.targetDist = std::clamp(g_studioCam.targetDist + cmds.zoomDeltaUnits, 34.0f, 185.0f);
        }
        g_studioCam.targetPanRight = std::clamp(g_studioCam.targetPanRight + cmds.panDeltaRight, -28.0f, 28.0f);
        g_studioCam.targetPanUp    = std::clamp(g_studioCam.targetPanUp    + cmds.panDeltaUp,    -34.0f, 28.0f);
        g_studioCam.targetHeadYaw   = std::clamp(g_studioCam.targetHeadYaw   + cmds.headDeltaYawRad,   -0.95f, 0.95f);
        g_studioCam.targetHeadPitch = std::clamp(g_studioCam.targetHeadPitch + cmds.headDeltaPitchRad, -0.42f, 0.42f);

        RE::NiPointer<RE::Actor> activeActor;
        RE::Actor* activeActorPtr = nullptr;
        {
            std::lock_guard<std::mutex> lk(mtx);
            bool needSyncSelected = false;
            bool forceSyncSelected = false;

            auto currentPortrait=[&](std::uint32_t actor,std::uint64_t session,const std::string& pack) {
                const auto it=actorStates.find(actor);
                return !cmds.requestCloseStudio && !cmds.selectTargetFid && !cmds.hasPackCheckboxCmd &&
                    actor==selectedStudioActor && session==studioSession && actor!=originalPreviewActor &&
                    it!=actorStates.end() && it->second.metaHeadEnabled && it->second.packId==pack && graftedBackups.contains(actor);
            };
            std::optional<PortraitResult> portrait;
            {
                metahead_fw::MicroSpinLockGuard guard(g_portraitReqLock);
                portrait=std::exchange(g_completedPortrait,std::nullopt);
                if (!cmds.capturePortraitPackId.empty()) {
                    const bool ready=currentPortrait(cmds.portraitActor,cmds.portraitSession,cmds.capturePortraitPackId);
                    if (g_log) g_log->info("[Portrait] actor={:08X} pack='{}' requested=true ready={}",cmds.portraitActor,cmds.capturePortraitPackId,ready);
                    if (ready) g_pendingPortrait=PortraitRequest{cmds.capturePortraitPackId,cmds.portraitActor,cmds.portraitSession,g_studioCam.stageCenterXNorm};
                    else { portraitUpdated=false; ++portraitSerial; ++uiStateRevision; }
                }
            }
            if (portrait && currentPortrait(portrait->request.actor,portrait->request.session,portrait->request.pack)) {
                const auto& name=portrait->request.pack;
                auto size=portrait->image.dimension;
                bool saved=size && metahead_fw::WriteRgba8PortraitDds(GetUserPortraitsDirectory()/(name+".dds"),size,size,portrait->image.pixels.data());
                auto* renderer=RE::BSGraphics::Renderer::GetSingleton();
                auto* dev=renderer ? reinterpret_cast<ID3D11Device*>(renderer->GetRuntimeData().forwarder) : nullptr;
                portraitUpdated=saved && dev && g_registry.ReloadPackThumbnail(name,dev,ReadVirtualAssetBytes,GetUserPortraitsDirectory());
                ++portraitSerial;
                ++uiStateRevision;
                if (g_log) g_log->info("[Portrait] actor={:08X} pack='{}' saved={} displayed={} size={}x{}",selectedStudioActor,name,saved,portraitUpdated,size,size);
            }
            if (portrait && !currentPortrait(portrait->request.actor,portrait->request.session,portrait->request.pack) && g_log)
                g_log->info("[Portrait] actor={:08X} pack='{}' discarded=context_changed",portrait->request.actor,portrait->request.pack);
            if (!cmds.resetPortraitPackId.empty() && currentPortrait(cmds.portraitActor,cmds.portraitSession,cmds.resetPortraitPackId)) {
                std::error_code ec;
                auto dir=GetUserPortraitsDirectory();
                fs::remove(dir/(cmds.resetPortraitPackId+".dds"),ec);
                auto* renderer=RE::BSGraphics::Renderer::GetSingleton();
                auto* dev=renderer ? reinterpret_cast<ID3D11Device*>(renderer->GetRuntimeData().forwarder) : nullptr;
                portraitUpdated=!ec && dev && g_registry.ReloadPackThumbnail(cmds.resetPortraitPackId,dev,ReadVirtualAssetBytes,dir);
                ++portraitSerial;
                ++uiStateRevision;
            }

            if (cmds.openCustomMakeupLibrary && !cmds.reloadCustomMakeupCmd) ReloadCustomMakeupCatalogLocked(false);
            if (cmds.reloadCustomMakeupCmd) {
                ReloadCustomMakeupCatalogLocked(true);
                ++uiStateRevision;
                needSyncSelected = true;
                forceSyncSelected = true;
            }
            if (cmds.exportUvTemplateCmd) {
                fs::path exportedPng;
                std::string expErr;
                if (metahead_fw::ExportCustomMakeupUvTemplate(GetUserCustomMakeupDirectory(), exportedPng, expErr)) {
                    if (g_log) g_log->info("[CustomMakeup] Exported 2048x2048 UV Reference Guide to '{}'", metahead_fw::FsPathToUtf8(exportedPng));
                } else if (g_log) {
                    g_log->warn("[CustomMakeup] Failed to export UV Reference Guide: {}", expErr);
                }
            }
            if (cmds.triggerDiagCaptureCmd) {
                g_wantDiagCapture.store(true, std::memory_order_release);
            }

            if (cmds.selectTargetFid) {
                EndOriginalPreviewLocked();
                if (auto prior=graftedBackups.find(selectedStudioActor);prior!=graftedBackups.end()) prior->second.hairWatch={};
                SetStudioTargetLocked(resolved);
                ++uiStateRevision;
                needSyncSelected = true;
            }
            const auto serialBeforeCommands=headActionSerial;
            const bool cancelPreparation=cmds.selectTargetFid ||
                cmds.summonFemaleShowcase || cmds.summonMaleShowcase || cmds.dismissShowcaseNpcs || cmds.hasHoldCompareChange;
            if (pendingStudioHead) AdvanceStudioHeadLocked(cancelPreparation || cmds.hasPackCheckboxCmd ||
                (cmds.hasStateEdit && cmds.stateEditFid==pendingStudioHead->actor));
            if (cmds.hasPackCheckboxCmd && cmds.packCheckboxFid!=0 && cmds.packCheckboxSession==studioSession) {
                const auto fid=cmds.packCheckboxFid;
                g_vfsWarningZh.clear();
                g_vfsWarningEn.clear();
                bool accepted=false;
                bool materialPending=false;
                bool preparing=false;
                if (auto* actor=RE::TESForm::LookupByID<RE::Actor>(fid);
                    actor && actor->GetFaceNodeSkinned() && fid==selectedStudioActor && !cancelPreparation &&
                    cmds.packCheckboxHeadSerial==headActionSerial) {
                    auto candidate=cmds.packCheckboxNextState;
                    if (cmds.loadHairFitPreset && candidate.hairMode!=2u) {
                        candidate.ResetHairFit();
                        if (candidate.metaHeadEnabled && candidate.hairMode==0)
                            metahead_fw::LoadHairFitProfile(GetUserHairFitsDirectory(),candidate);
                    }
                    StudioFaceModelPreparation models;
                    // Public SDK and restore requests retain their synchronous transaction contract.
                    // Preflight only a newly requested Studio pack and only its first-use source models.
                    const bool stageSources=cmds.packCheckboxChecked && candidate.metaHeadEnabled &&
                        candidate.packId==cmds.packCheckboxPackId && originalPreviewActor!=fid;
                    const bool planReady=!stageSources || EnsureActorHeadPartsAndHairLocked(actor,candidate,&models);
                    if (planReady && (!models.assets.empty() || !models.geometryPacks.empty())) {
                        pendingStudioHead.emplace(StudioHeadRequest{fid,actor->GetHandle(),actor->GetFaceNodeSkinned(),studioSession,
                            headActionSerial,cmds.packCheckboxRequest,std::move(candidate),std::move(models)});
                        cancelStudioHeadAfterSave=false;
                        preparing=true;
                    } else if (planReady) {
                        accepted=CommitAppearanceLocked(actor,std::move(candidate),cmds.packCheckboxPackId,cmds.packCheckboxChecked,"studio_pack_accepted",materialPending);
                    }
                }
                if (!preparing) ReportHeadAction(fid,accepted,cmds.packCheckboxChecked,cmds.packCheckboxRequest,materialPending);
            }
            if (cmds.hasStateEdit && cmds.stateEditFid==selectedStudioActor) {
                auto current=actorStates.find(selectedStudioActor);
                if (current!=actorStates.end() && cmds.CanCommitEdit(serialBeforeCommands,current->second,studioSession) &&
                    (cmds.forceFullRecompose || current->second.ComputeGeometryHash(false)!=cmds.editedState.ComputeGeometryHash(false)))
                    g_studioCam.portraitHair.Reset();
            }
            bool updatedPoseOnly=false;
            if (CommitStudioEditLocked(cmds, serialBeforeCommands, &updatedPoseOnly)) {
                if (cmds.stateEditFid==selectedStudioActor) {
                    needSyncSelected=needSyncSelected || !updatedPoseOnly;
                    forceSyncSelected=forceSyncSelected || cmds.forceFullRecompose;
                } else if (auto* editedActor=RE::TESForm::LookupByID<RE::Actor>(cmds.stateEditFid)) {
                    SyncActorLocked(editedActor,cmds.forceFullRecompose,"studio_edit");
                }
            }
            using FitCmd=metahead_fw::HairFitCommand;
            const auto fitState=actorStates.find(selectedStudioActor);
            const bool fitCurrent=fitState!=actorStates.end() && !cmds.hasPackCheckboxCmd && !cmds.selectTargetFid &&
                !cmds.requestCloseStudio && cmds.hairFitRequest.Matches(selectedStudioActor,studioSession,headActionSerial,fitState->second);
            const auto requestedFit=fitCurrent ? cmds.hairFitRequest.command : FitCmd::none;
            if (requestedFit!=FitCmd::none) MarkUserEditLocked(selectedStudioActor);
            auto reportFit=[&](FitCmd cmd,bool ok) {
                fitNotice=cmd;fitNoticeActor=selectedStudioActor;fitSucceeded=ok;++fitNoticeSerial;
                if (g_log) g_log->info("[HairFit] actor={:08X} pack={} operation={} success={}",selectedStudioActor,fitState->second.packId,static_cast<int>(cmd),ok);
            };
            if (requestedFit==FitCmd::measure) {
                auto* actor=RE::TESForm::LookupByID<RE::Actor>(selectedStudioActor);
                const bool success=MeasureAndApplyHairFitLocked(actor,fitState->second);
                reportFit(FitCmd::measure,success);
                // A successful measurement has already published the selected
                // assembly and joint palettes. Other edits keep their own sync.
                if (!success) {
                    g_vfsWarningZh="当前发型或脸部可测范围不足，已保留原有贴合。";
                    g_vfsWarningEn="The hairstyle or face has insufficient usable geometry. Previous fit retained.";
                    ++uiStateRevision;
                }
            }
            if (requestedFit==FitCmd::save) {
                reportFit(FitCmd::save,metahead_fw::SaveHairFitProfile(GetUserHairFitsDirectory(),fitState->second));
            } else if (requestedFit==FitCmd::importLegacy || requestedFit==FitCmd::load) {
                bool ok=metahead_fw::LoadHairFitProfile(GetUserHairFitsDirectory(),fitState->second,requestedFit==FitCmd::importLegacy);
                if (ok) {++uiStateRevision;needSyncSelected=true;forceSyncSelected=true;}
                reportFit(requestedFit,ok);
            }
            if (cmds.hasHoldCompareChange && cmds.compareSession==studioSession && cmds.compareActor==selectedStudioActor) {
                if (!cmds.holdCompareActive) EndOriginalPreviewLocked();
                else if (!originalPreviewActor && graftedBackups.contains(selectedStudioActor)) {
                    if (auto* actor=RE::TESForm::LookupByID<RE::Actor>(selectedStudioActor);
                        actor && UnequipMetaHeadToVanillaLocked(actor,"original_preview_begin")) originalPreviewActor=selectedStudioActor;
                }
            }
            CommitLightLocked(cmds);

            const std::uint64_t showcaseNowMs = GetTickCount64();
            const bool showcaseReady = (showcaseNowMs - lastShowcaseActionTickMs) >= 450ull;

            if (cmds.dismissShowcaseNpcs && showcaseReady) {
                EndOriginalPreviewLocked();
                lastShowcaseActionTickMs = showcaseNowMs;
                for (RE::FormID* sfidPtr : { &spawnedFemaleShowcaseFid, &spawnedMaleShowcaseFid }) {
                    const RE::FormID sfid = *sfidPtr;
                    *sfidPtr = 0u;
                    if (sfid == 0u) continue;
                    if (g_studioCam.trackedFid == sfid) g_studioCam.ReleasePortraitOnMain(true);
                    if (auto sit = slots.find(sfid); sit != slots.end()) {
                        if (sit->second) {
                            RestoreGpuMaterialOnSlot(*sit->second, true);
                            sit->second->DetachWrappedRendererTextures();
                        }
                        slots.erase(sit);
                    }
                    if (auto git = graftedBackups.find(sfid); git != graftedBackups.end()) {
                        git->second.restore();
                        SetOwnedFace(sfid,nullptr);
                        graftedBackups.erase(git);
                    }
                    reset3DGuards.erase(sfid);
                    ForgetLightLocked(sfid);
                    actorStates.erase(sfid);
                    persistedBaseline.erase(sfid);
                    if (auto* sa = RE::TESForm::LookupByID<RE::Actor>(sfid)) {
                        RemoveFastManagedActor(sa);
                        ClearStudioPreviewExpressionOnActor(sa);
                        sa->Disable();
                        sa->SetDelete(true);
                    }
                    if (selectedStudioActor == sfid) {
                        SetStudioTargetLocked(nullptr);
                    }
                }
                if (selectedStudioActor == 0u) {
                    if (auto* pc = RE::PlayerCharacter::GetSingleton()) {
                        SetStudioTargetLocked(pc);
                        g_studioCam.RetargetActor(pc, false);
                    }
                }
                ++uiStateRevision;
                needSyncSelected = true;
            }

            if ((cmds.summonFemaleShowcase || cmds.summonMaleShowcase) && showcaseReady) {
                lastShowcaseActionTickMs = showcaseNowMs;
                const bool wantMale = cmds.summonMaleShowcase;
                RE::FormID& slotFidRef   = wantMale ? spawnedMaleShowcaseFid    : spawnedFemaleShowcaseFid;
                RE::FormID& persistFidRef = wantMale ? persistentMaleShowcaseFid : persistentFemaleShowcaseFid;
                auto* pc = RE::PlayerCharacter::GetSingleton();
                auto* dh = RE::TESDataHandler::GetSingleton();
                if (pc && dh && !g_cfg.showcasePlugin.empty()) {
                    RE::Actor* spawned = (slotFidRef != 0u) ? RE::TESForm::LookupByID<RE::Actor>(slotFidRef) : nullptr;
                    if (!spawned && persistFidRef != 0u) {
                        spawned = RE::TESForm::LookupByID<RE::Actor>(persistFidRef);
                    }
                    if (spawned && spawned->IsDeleted()) {
                        spawned = nullptr;
                        persistFidRef = 0u;
                    }
                    if (spawned && spawned->IsDisabled()) {
                        spawned->Enable(false);
                    } else if (!spawned) {
                        const std::uint32_t localFid = wantMale ? g_cfg.showcaseMaleLocalFormID : g_cfg.showcaseFemaleLocalFormID;
                        if (auto* baseNpc = dh->LookupForm<RE::TESNPC>(localFid, g_cfg.showcasePlugin)) {
                            auto placed = pc->PlaceObjectAtMe(baseNpc, false);
                            spawned = placed ? placed->As<RE::Actor>() : nullptr;
                        }
                    }
                    if (spawned) {
                        slotFidRef    = spawned->GetFormID();
                        persistFidRef = slotFidRef;
                        const float pYaw = pc->GetAngleZ();
                        RE::NiPoint3 pos = pc->GetPosition();
                        pos.x += std::sin(pYaw) * 115.0f;
                        pos.y += std::cos(pYaw) * 115.0f;
                        spawned->SetPosition(pos, true);
                        spawned->SetAngle({ 0.0f, 0.0f, pYaw + std::numbers::pi_v<float> });

                        auto& st = EnsureActorStateLocked(slotFidRef, true);
                        if (const auto* entry = g_registry.FindDefaultEntryForGender(wantMale ? "male" : "female")) {
                            st.ApplyPackDefaults(*entry, true);
                        }
                        EnsurePackGenderCoherenceLocked(spawned, st);
                        EndOriginalPreviewLocked();
                        SetStudioTargetLocked(spawned);
                        ++uiStateRevision;
                        SyncActorLocked(spawned, true, wantMale ? "summon_male_showcase" : "summon_female_showcase");
                        g_studioCam.RetargetActor(spawned, false);
                    }
                }
            }

            activeActor=selectedStudioHandle.get();
            activeActorPtr=activeActor.get();
            if (!metahead_fw::StudioTargetAvailable(activeActorPtr)) {
                g_wantCloseStudio.store(true,std::memory_order_release);
                return;
            }

            if (activeActorPtr) {
                const RE::FormID activeFid = activeActorPtr->GetFormID();
                auto stIt = actorStates.find(activeFid);
                const bool hasSceneMH = HasMetaHeadGeometryInScene(activeActorPtr);
                const bool wantMH = (stIt != actorStates.end())
                    ? stIt->second.metaHeadEnabled
                    : (!activeActorPtr->IsPlayerRef() && hasSceneMH);
                const auto gIt = reset3DGuards.find(activeFid);
                const bool asyncBuildInFlight = (!hasSceneMH && gIt != reset3DGuards.end() &&
                                                 (GetTickCount64() - gIt->second.lastResetTickMs) < 2500ull);
                const auto slIt = slots.find(activeFid);
                const auto now=GetTickCount64();
                const bool materialMissing=slIt==slots.end() || !slIt->second ||
                    (stIt!=actorStates.end() && !slIt->second->gpuActive);
                const bool needsInitialGpuCompose=hasSceneMH && materialMissing && (activeFid!=materialRetryActor || now>=nextMaterialRetry);
                if (stIt!=actorStates.end() && !wantMH && stIt->second.originalPartMask && needSyncSelected)
                    SyncActorLocked(activeActorPtr,forceSyncSelected,"studio_original_parts");
                if (wantMH && (needSyncSelected || needsInitialGpuCompose || (!hasSceneMH && !asyncBuildInFlight))) {
                    if (needsInitialGpuCompose) {
                        materialRetryActor=activeFid;
                        nextMaterialRetry=now+750;
                    }
                    SyncActorLocked(activeActorPtr, forceSyncSelected || needsInitialGpuCompose, "studio_frame");
                }
            }
        }

        // Step smooth 60-144 FPS Portrait Camera + World Freeze + Head Orientation FIRST, then position 3-Point lights!
        g_studioCam.StepFrameOnMain(activeActorPtr, dt, cmds.headDeltaYawRad != 0.f || cmds.headDeltaPitchRad != 0.f);
        if (g_wantCloseStudio.load() || !g_studioOpen.load()) return;

        {
            std::lock_guard<std::mutex> lk(mtx);
            UpdateStudioPortraitLightsLocked();
            AdvanceStudioGalleryLocked();
            PublishUiBridgeSnapshotLocked(false);
        }
    }

    static bool ObserveHair(ReferenceHeadLease& lease, RE::Actor* actor, uint64_t now, bool retried=false) {
        auto* root3d=actor ? actor->Get3D(false) : nullptr;
        auto* root=root3d ? root3d->AsNode() : nullptr;
        if (!root || lease.physicsStyle.empty() || actor->GetFaceNodeSkinned()!=lease.face.get()) return false;
        auto* head=root->GetObjectByName("NPC Head [Head]");
        if (!head) return false;
        auto& watch=lease.hairWatch;
        watch={};
        watch.style=lease.physicsStyle;
        watch.head.reset(head);
        unsigned slots=0,unresolved=0,realtime=0;
        std::set<std::string> xml;
        for (auto* part:lease.hairAssembly) {
            if (!part || part->parent!=lease.face.get()) continue;
            auto* fmd=GetHeadPartSource(part);
            auto* source=fmd && fmd->m_model && fmd->m_model->modelMeshData ? fmd->m_model->modelMeshData->faceNode.get() : nullptr;
            auto* model=source ? source->AsNode() : nullptr;
            if (!model) continue;
            auto* tag=model->GetExtraData("HDT Skinned Mesh Physics Object");
            static const REL::Relocation<const RE::NiRTTI*> strType{RE::NiRTTI_NiStringExtraData};
            if (tag && tag->GetRTTI() && tag->GetRTTI()->IsKindOf(strType.get())) {
                const auto* name=static_cast<RE::NiStringExtraData*>(tag)->value;
                if (name && *name) xml.emplace(name);
            }
            RE::NiSkinInstance* donor=nullptr;
            for (const auto& child:model->GetChildren()) if (auto* g=child ? child->AsGeometry() : nullptr) {
                donor=g->GetGeometryRuntimeData().skinInstance.get();break;
            }
            auto* live=part->GetGeometryRuntimeData().skinInstance.get();
            if (!donor || !donor->skinData || !donor->bones || !live || !live->skinData || !live->bones ||
                !live->boneWorldTransforms || donor->skinData->GetBoneCount()!=live->skinData->GetBoneCount()) continue;
            for (unsigned i=0;i<donor->skinData->GetBoneCount();++i) {
                auto* ref=donor->bones[i];
                if (!ref || ref->name.empty() || std::string_view(ref->name.c_str()).starts_with("NPC ")) continue;
                ++slots;
                auto* joint=live->bones[i];
                if (!joint || joint==ref || !IsAuthoredBoneName(joint->name,ref->name) || !BelongsToSkeleton(joint,root)) {++unresolved;continue;}
                if (live->boneWorldTransforms[i]==&joint->world) ++realtime;
                if (std::none_of(watch.joints.begin(),watch.joints.end(),[joint](const auto& v){return v.bone==joint;}))
                    watch.joints.push_back({joint,{},{},{},{}});
            }
        }
        if (g_log) g_log->info("[HairMotion] bind actor={:08X} style={} slots={} distinctJoints={} unresolved={} directWorld={} sourceXml={}",
            actor->GetFormID(),watch.style,slots,watch.joints.size(),unresolved,realtime,fmt::join(xml,"|"));
        if (watch.joints.empty()) {watch={};return false;}
        watch.retried=retried || lease.hairRecovery.attempted;
        if (!watch.beginGameplaySample(now, root)) {watch={};return false;}
        return true;
    }

    void SampleGameplayHairOnMain(std::uint64_t now) {
        const auto fid=postCloseHairActor.load(std::memory_order_relaxed);
        if (!fid) return;
        std::lock_guard<std::mutex> lk(mtx);
        auto found=graftedBackups.find(fid);
        if (found!=graftedBackups.end()) {
            auto& watch=found->second.hairWatch;
            auto* actor=RE::TESForm::LookupByID<RE::Actor>(fid);
            auto* liveRoot3d=actor ? actor->Get3D(false) : nullptr;
            auto* liveRoot=liveRoot3d ? liveRoot3d->AsNode() : nullptr;
            if (actor && liveRoot && !StudioCombatOrKnockdown(actor) && actor->GetFaceNodeSkinned()==found->second.face.get()) {
                if (!watch.head) {
                    if (ObserveHair(found->second,actor,now)) return;
                    postCloseHairActor.store(0,std::memory_order_relaxed);
                    return;
                }
                const auto status = watch.sample(now, liveRoot);
                if (status == HairMotionWatch::SampleStatus::Pending) return;
                if (status == HairMotionWatch::SampleStatus::Completed) {
                    using Slot=RE::BGSBipedObjectForm::BipedObjectSlot;
                    auto* camera=RE::PlayerCamera::GetSingleton();
                    bool firstPerson=actor->IsPlayerRef() && camera && camera->IsInFirstPerson();
                    auto* hair=actor->GetWornArmor(Slot::kHair);
                    auto* longHair=actor->GetWornArmor(Slot::kLongHair);
                    if (g_log) g_log->info("[HairMotion] sampled actor={:08X} style={} samples={} maxHeadDeg={:.2f} maxJointRelativeDeg={:.2f} maxJointTravel={:.3f} playerFirstPerson={} hairSlot={:08X} longHairSlot={:08X} resampled={}",
                        fid,watch.style,watch.samples,watch.maxHead,watch.maxJoint,watch.maxJointTravel,firstPerson,
                        hair ? hair->GetFormID() : 0u,longHair ? longHair->GetFormID() : 0u,watch.retried);
                    if (g_log) g_log->info("[HairMotion] consecutive actor={:08X} style={} quietSamples={} movingSamples={} quietLargeSteps={} quietPeakDeg={:.2f} quietPeakTravel={:.3f} settledSamples={} settledLargeSteps={} settledPeakDeg={:.2f} settledPeakTravel={:.3f}",
                        fid,watch.style,watch.interval.quietSamples,watch.interval.drivenSamples,watch.interval.quietSteps,
                        watch.interval.quietMaxDegrees,watch.interval.quietMaxTravel,watch.interval.settledSamples,
                        watch.interval.settledSteps,watch.interval.settledMaxDegrees,watch.interval.settledMaxTravel);
                    // Recover just this head once after a genuine rigid, moving third-person trial. Reuse the engine's
                    // FSMP-intercepted skin dispatch. Other actors, equipment, provider budgets and saves are untouched.
                    ActorFaceGraph graph{found->second.face.get()};
                    if (found->second.hairRecovery.request(watch.interval,
                            g_fsmpExtendedPalette && found->second.changes.present(graph),firstPerson,hair || longHair,
                            watch.samples,watch.maxHead,watch.maxJoint,watch.maxJointTravel)) {
                        watch={};
                        if (auto sl=slots.find(fid); sl!=slots.end() && sl->second && sl->second->hairJoints) {
                            SetHairJoints(*sl->second, sl->second->lastFaceNode.get(), nullptr);
                            sl->second->lastGeomHash = 0;
                            sl->second->originalFitHash.reset();
                            MarkActorForSync(fid, SyncCause::Refresh);
                        }
                        found->second.refreshRestoredSkin();
                        if (ObserveHair(found->second,actor,now,true)) return;
                    }
                }
            }
            watch={};
        }
        postCloseHairActor.store(0,std::memory_order_relaxed);
    }

    void ClearSessionForLoadOrMainMenu() {
        g_openGate={};
        g_extensionSession={};
        g_studioFrames.Reset();
        g_studioCam.EndSessionOnMain();
        std::lock_guard<std::mutex> lk(mtx);
        pendingStudioHead.reset();
        geometryPreparation.Cancel();
        queuedNpcGeometry.clear();
        pumpNpcGeometry.store(false,std::memory_order_release);
        studioDemandedModels.clear();
        cancelStudioHeadAfterSave=false;
        {
            std::lock_guard scheduleLock(actorScheduleMutex);
            actorSchedule = {};
            loadedSyncIds.clear();
            g_loadedMetaHeadCount.store(0,std::memory_order_relaxed);
            g_sceneRefreshFlags.store(0,std::memory_order_relaxed);
        }
        postCloseHairActor.store(0,std::memory_order_relaxed);
        for (auto& [id,rig]:lightRigs) rig.release();
        lightRigs.clear(); actorLights.clear(); pinnedLights.clear(); nextUnloadedLightCheck.clear(); hasPinnedLights.store(false);
        lastGameplayLightFrame.reset();
        originalPreviewActor = 0;

        for (auto& [fid, slotPtr] : slots) {
            if (slotPtr && slotPtr->hairJoints) {
                SetHairJoints(*slotPtr, slotPtr->lastFaceNode.get(), nullptr);
            }
        }
        for (auto& [fid,lease]:graftedBackups) {
            lease.restore();
            SetOwnedFace(fid,nullptr);
        }
        graftedBackups.clear();
        metahead::scene_lighting::ClearSession();
        vfsBodyCollarCache.clear();
        reset3DGuards.clear();
        actorStates.clear();
        persistedBaseline.clear();
        raceMenuEntryMale.reset();
        vfsSkinSrvCache.clear();
        customMakeupSrvCache.clear();
        customMakeupScanned = false;
        cachedStaticCatalog.reset();
        cachedCards.reset();
        cachedStaticCatalogRev = 0;
        ++catalogRevision;
        cachedNearbyNpcRoster.clear();
        lastNearbyRosterScanMs = 0;
        vfsMissingPaths.clear();
        groomBindingCache.clear();
        modularExpandedPartsCache.clear();
        {
            metahead_fw::MicroSpinLockGuard vg(g_vfsReadableLock);
            g_vfsReadableCache.clear();
        }
        SetStudioTargetLocked(nullptr);
        sessionFrontNpc.reset();
        spawnedFemaleShowcaseFid = 0;
        spawnedMaleShowcaseFid = 0;
        persistentFemaleShowcaseFid = 0;
        persistentMaleShowcaseFid = 0;
        lastShowcaseActionTickMs = 0;
        ++uiStateRevision;

        for (auto& [fid, slotPtr] : slots) {
            if (slotPtr) {
                RestoreGpuMaterialOnSlot(*slotPtr, true);
                slotPtr->DetachWrappedRendererTextures();
            }
        }
        slots.clear();
        DrainDeferredAccessoryRestoresLocked(true);
        HairDrawPose::DrainDeferred(true);
        PrivateHairPartition::DrainDeferred(true);
        ClearAllFastManagedNodes();
        FlushPendingNeckNormalBuffers();
    }
};

UnifiedFrameworkRuntime g_fw;

void RequestSceneRefresh(bool force) {
    if (g_gameReady.load(std::memory_order_relaxed))
        g_sceneRefreshFlags.fetch_or(force ? 3u : 1u,std::memory_order_relaxed);
}

// ============================================================================
// AGY-M5-v03: Proven 3-Pillar Creation Engine UI Architecture
//   Pillar 1: Priority Input Dispatch Hook (`ID 67315/68617 + 0x7B`) — 100% Game Input Suppression
//   Pillar 2: True Main-Thread Frame Hook (`Main::Update ID 35565/36564`) — ZERO `BSJobs` Deadlocks
//   Pillar 3: D3D11 `RenderUI` Hook (`ID 75461/77246 + 0x9`) — 100% `DX12SwapChain`/FSR3/HDR10 Safe
// ============================================================================
struct StudioInputBridge {
    struct ButtonEdge {
        int button;
        bool down;
        float dx, dy;
        POINT screen;
        bool haveScreen;
        float wheel;
    };
    RE::BSSpinLock                         lock;
    float                                  rawMouseDeltaX = 0.0f;
    float                                  rawMouseDeltaY = 0.0f;
    metahead::StudioPadButtons padButtons{};
    std::uint64_t nativePadAt=0;
    bool padCursor=false, rawPadActive=false;
    float                                  stickLX = 0.0f;
    float                                  stickLY = 0.0f;
    float                                  stickRX = 0.0f;
    float                                  stickRY = 0.0f;
    float                                  triggerZoomLeft = 0.0f;
    float                                  triggerZoomRight = 0.0f;
    int                                    tabCycleDelta = 0;
    int                                    padStepDelta = 0;
    bool                                   padResetHovered = false;
    bool                                   padToggleDragMode = false;
    bool                                   padCycleCameraPreset = false;
    bool                                   padHoldCompare = false;
    std::uint32_t                          mouseButtonsMask = 0u;
    bool                                   shiftHeld = false;
    bool                                   ctrlHeld = false;
    bool                                   altHeld = false;
    std::vector<ButtonEdge>                mouseBtnEvents;
    std::uint32_t                          deviceButtons[2]{};
    bool                                   sawMouseTravel = false;
    void Button(int button, bool down, unsigned device) {
        const std::uint32_t bit = 1u << button;
        const auto oldMask = mouseButtonsMask;
        if (down) deviceButtons[device] |= bit;
        else deviceButtons[device] &= ~bit;
        mouseButtonsMask = deviceButtons[0] | deviceButtons[1];
        if (((mouseButtonsMask ^ oldMask) & bit) == 0 || mouseBtnEvents.size() >= 64) return;
        Event(button, down, device == 0, 0.f);
    }
    void Event(int button, bool down, bool useScreen, float wheel) {
        if (mouseBtnEvents.size() >= 64) return;
        POINT pt{};
        const bool haveScreen = useScreen && ::GetCursorPos(&pt);
        mouseBtnEvents.push_back({button, down, rawMouseDeltaX, rawMouseDeltaY, pt, haveScreen, wheel});
        rawMouseDeltaX = rawMouseDeltaY = 0.f;
    }
    std::vector<std::uint32_t>             charQueue;
    std::vector<std::pair<ImGuiKey, bool>> keyEvents;

    void ResetUnlocked() {
        padButtons={}; nativePadAt=0; rawPadActive=false; padCursor=false;
        deviceButtons[0] = deviceButtons[1] = 0;
        sawMouseTravel = false;
        rawMouseDeltaX = 0.0f;
        rawMouseDeltaY = 0.0f;
        stickLX = 0.0f;
        stickLY = 0.0f;
        stickRX = 0.0f;
        stickRY = 0.0f;
        triggerZoomLeft = 0.0f;
        triggerZoomRight = 0.0f;
        tabCycleDelta = 0;
        padStepDelta = 0;
        padResetHovered = false;
        padToggleDragMode = false;
        padCycleCameraPreset = false;
        padHoldCompare = false;
        mouseButtonsMask = 0u;
        shiftHeld = false;
        ctrlHeld = false;
        altHeld = false;
        mouseBtnEvents.clear();
        charQueue.clear();
        keyEvents.clear();
    }
};

std::atomic<bool> g_imguiPopupOpen{ false };

StudioInputBridge g_inputBridge;
std::atomic<std::uint64_t> g_pointerEpoch{0};
std::atomic<bool> g_cursorMenuOpen{false};

constexpr UINT kImVkKeypadEnter = (VK_RETURN + 256u);

ImGuiKey MapVirtualKeyToImGuiKey(UINT vk) noexcept {
    switch (vk) {
        case VK_TAB:          return ImGuiKey_Tab;
        case VK_LEFT:         return ImGuiKey_LeftArrow;
        case VK_RIGHT:        return ImGuiKey_RightArrow;
        case VK_UP:           return ImGuiKey_UpArrow;
        case VK_DOWN:         return ImGuiKey_DownArrow;
        case VK_PRIOR:        return ImGuiKey_PageUp;
        case VK_NEXT:         return ImGuiKey_PageDown;
        case VK_HOME:         return ImGuiKey_Home;
        case VK_END:          return ImGuiKey_End;
        case VK_INSERT:       return ImGuiKey_Insert;
        case VK_DELETE:       return ImGuiKey_Delete;
        case VK_BACK:         return ImGuiKey_Backspace;
        case VK_SPACE:        return ImGuiKey_Space;
        case VK_RETURN:       return ImGuiKey_Enter;
        case VK_ESCAPE:       return ImGuiKey_Escape;
        case VK_OEM_7:        return ImGuiKey_Apostrophe;
        case VK_OEM_COMMA:    return ImGuiKey_Comma;
        case VK_OEM_MINUS:    return ImGuiKey_Minus;
        case VK_OEM_PERIOD:   return ImGuiKey_Period;
        case VK_OEM_2:        return ImGuiKey_Slash;
        case VK_OEM_1:        return ImGuiKey_Semicolon;
        case VK_OEM_PLUS:     return ImGuiKey_Equal;
        case VK_OEM_4:        return ImGuiKey_LeftBracket;
        case VK_OEM_5:        return ImGuiKey_Backslash;
        case VK_OEM_6:        return ImGuiKey_RightBracket;
        case VK_OEM_3:        return ImGuiKey_GraveAccent;
        case VK_CAPITAL:      return ImGuiKey_CapsLock;
        case VK_NUMPAD0:      return ImGuiKey_Keypad0;
        case VK_NUMPAD1:      return ImGuiKey_Keypad1;
        case VK_NUMPAD2:      return ImGuiKey_Keypad2;
        case VK_NUMPAD3:      return ImGuiKey_Keypad3;
        case VK_NUMPAD4:      return ImGuiKey_Keypad4;
        case VK_NUMPAD5:      return ImGuiKey_Keypad5;
        case VK_NUMPAD6:      return ImGuiKey_Keypad6;
        case VK_NUMPAD7:      return ImGuiKey_Keypad7;
        case VK_NUMPAD8:      return ImGuiKey_Keypad8;
        case VK_NUMPAD9:      return ImGuiKey_Keypad9;
        case VK_DECIMAL:      return ImGuiKey_KeypadDecimal;
        case VK_DIVIDE:       return ImGuiKey_KeypadDivide;
        case VK_MULTIPLY:     return ImGuiKey_KeypadMultiply;
        case VK_SUBTRACT:     return ImGuiKey_KeypadSubtract;
        case VK_ADD:          return ImGuiKey_KeypadAdd;
        case kImVkKeypadEnter:return ImGuiKey_KeypadEnter;
        case VK_LSHIFT:       return ImGuiKey_LeftShift;
        case VK_LCONTROL:     return ImGuiKey_LeftCtrl;
        case VK_LMENU:        return ImGuiKey_LeftAlt;
        case VK_RSHIFT:       return ImGuiKey_RightShift;
        case VK_RCONTROL:     return ImGuiKey_RightCtrl;
        case VK_RMENU:        return ImGuiKey_RightAlt;
        case VK_F1:           return ImGuiKey_F1;
        case VK_F2:           return ImGuiKey_F2;
        case VK_F3:           return ImGuiKey_F3;
        case VK_F4:           return ImGuiKey_F4;
        case VK_F5:           return ImGuiKey_F5;
        case VK_F6:           return ImGuiKey_F6;
        case VK_F7:           return ImGuiKey_F7;
        case VK_F8:           return ImGuiKey_F8;
        case VK_F9:           return ImGuiKey_F9;
        case VK_F10:          return ImGuiKey_F10;
        case VK_F11:          return ImGuiKey_F11;
        case VK_F12:          return ImGuiKey_F12;
        default: {
            if (vk >= '0' && vk <= '9') return static_cast<ImGuiKey>(ImGuiKey_0 + (vk - '0'));
            if (vk >= 'A' && vk <= 'Z') return static_cast<ImGuiKey>(ImGuiKey_A + (vk - 'A'));
            return ImGuiKey_None;
        }
    }
}

ImGuiKey MapDikScanCodeToImGuiKey(std::uint32_t dik) noexcept {
    UINT vk = MapVirtualKeyExA(dik, MAPVK_VSC_TO_VK_EX, GetKeyboardLayout(0));
    switch (dik) {
        case 0xCBu: vk = VK_LEFT;          break;
        case 0xCDu: vk = VK_RIGHT;         break;
        case 0xC8u: vk = VK_UP;            break;
        case 0xD0u: vk = VK_DOWN;          break;
        case 0xD3u: vk = VK_DELETE;        break;
        case 0xCFu: vk = VK_END;           break;
        case 0xC7u: vk = VK_HOME;          break;
        case 0xC9u: vk = VK_PRIOR;         break;
        case 0xD1u: vk = VK_NEXT;          break;
        case 0xD2u: vk = VK_INSERT;        break;
        case 0x9Cu: vk = kImVkKeypadEnter; break;
        case 0xB8u: vk = VK_RMENU;         break;
        case 0x9Du: vk = VK_RCONTROL;      break;
        case 0x2Au: vk = VK_LSHIFT;        break;
        case 0x36u: vk = VK_RSHIFT;        break;
        case 0x1Du: vk = VK_LCONTROL;      break;
        case 0x38u: vk = VK_LMENU;         break;
        default: break;
    }
    return MapVirtualKeyToImGuiKey(vk);
}

// Covers both paused vanilla menus AND unpaused `Skyrim Souls RE` interactive menus!
bool IsBlockingSystemMenuOpen(RE::UI* ui) noexcept {
    if (!ui) return true;
    static constexpr const char* kBlockingMenus[] = {
        "Main Menu",
        "Loading Menu",
        "Fader Menu",
        "RaceSex Menu",
        "InventoryMenu",
        "MagicMenu",
        "ContainerMenu",
        "Dialogue Menu",
        "BarterMenu",
        "GiftMenu",
        "TweenMenu",
        "MapMenu",
        "Journal Menu",
        "Sleep/Wait Menu",
        "Lockpicking Menu",
        "Book Menu",
        "FavoritesMenu",
        "StatsMenu",
        "Crafting Menu",
        "Training Menu",
        "LevelUp Menu",
        "MessageBoxMenu",
        "CustomMenu",
        "RaceMenu",
        "OStimSearchMenu",
        "Console Native UI Menu"
    };
    for (const char* name : kBlockingMenus) {
        if (ui->IsMenuOpen(name)) {
            return true;
        }
    }
    return false;
}

void ZeroPlayerMovementInputsOnMain() noexcept {
    if (auto* pctrl = RE::PlayerControls::GetSingleton()) {
        pctrl->data.moveInputVec = { 0.0f, 0.0f };
        pctrl->data.lookInputVec = { 0.0f, 0.0f };
        pctrl->data.prevMoveVec  = { 0.0f, 0.0f };
        pctrl->data.prevLookVec  = { 0.0f, 0.0f };
        pctrl->data.autoMove     = false;
    }
}

void EnsureStudioWndProcHookInstalled(HWND hwnd) noexcept;

void SuppressWin32CursorOnMainThread(bool postSetCursorMsg) noexcept {
    auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
    if (!renderer) return;
    HWND hwnd = reinterpret_cast<HWND>(renderer->GetRuntimeData().renderWindows[0].hWnd);
    if (!hwnd) return;
    EnsureStudioWndProcHookInstalled(hwnd);
    if (::GetForegroundWindow() == hwnd) {
        ::SetCursor(nullptr);
        if (postSetCursorMsg) {
            ::PostMessageW(hwnd, WM_SETCURSOR, reinterpret_cast<WPARAM>(hwnd), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
        }
    }
}

// MQ101 stage 240, fragment 74, removes PrisonerCuffsPlayer on both keep routes.
bool HelgenHandsStillBound(RE::PlayerCharacter& player) {
    auto* quest = RE::TESForm::LookupByID<RE::TESQuest>(0x0003372B);
    if (!quest || !quest->IsRunning() || quest->IsCompleted()) return false;
    const auto stage = quest->GetCurrentStageID();
    const bool cuffs = player.GetWornArmor(0x0010E039u, true) != nullptr;
    if (stage >= 240 || cuffs) return metahead_fw::helgenIntroBlocksStudio(stage, cuffs, false, false, false);
    auto* scene = player.GetCurrentScene();
    auto* controls = RE::ControlMap::GetSingleton();
    const bool scriptedControls = controls && !controls->IsFightingControlsEnabled() && !controls->IsMenuControlsEnabled();
    return metahead_fw::helgenIntroBlocksStudio(stage, false, scene && scene->parentQuest == quest,
        scriptedControls, stage == 0 && scriptedControls && player.GetOccupiedFurniture().get());
}

void OpenStudioSessionOnMain() {
    if (g_studioOpen.load(std::memory_order_relaxed) || !g_gameReady.load(std::memory_order_relaxed)) {
        return;
    }
    auto* ui = RE::UI::GetSingleton();
    if (!ui || !RE::UIMessageQueue::GetSingleton() || ui->IsMenuOpen(kStudioOverlayMenu) || IsBlockingSystemMenuOpen(ui) || ui->GameIsPaused() ||
        g_raceMenuGate.isPlayerSuspended(GetTickCount64(), false)) {
        return;
    }

    RE::PlayerCharacter* pc = RE::PlayerCharacter::GetSingleton();
    auto* playerCamera = RE::PlayerCamera::GetSingleton();
    TraceStudio("check",true);
    if (g_renderSuspended.load()) {
        TraceStudio("renderer_suspended");
        StudioGuardMessage("绘制组件初始化异常，请重启游戏后再试。", "Studio renderer unavailable. Restart the game to retry.");
        return;
    }
    if (!metahead_fw::StudioTargetAvailable(static_cast<RE::Actor*>(pc)) || !playerCamera ||
        !playerCamera->cameraRoot || !playerCamera->currentState ||
        (!g_cfg.preserveCamera && !StudioCameraView{*playerCamera}.Available()) ||
        !metahead::UsableStageSubject(pc->GetPosition(),pc->GetAngleZ(),pc->GetScale())) {
        TraceStudio("deferred_scene");
        StudioGuardMessage("请等人物和镜头稳定后再试。", "Wait for the character and camera to settle, then try again.");
        return;
    }
    if (HelgenHandsStillBound(*pc)) {
        StudioGuardMessage("原版开场剧情进行中。进入海尔根堡垒，等哈达瓦或拉罗夫解开你的绑绳后，再按快捷键打开 MetaHead Studio界面。",
            "Helgen intro in progress. After Hadvar or Ralof unties your hands inside the keep, use the hotkey to open the MetaHead Studio interface.");
        return;
    }
    if (StudioCombatOrKnockdown(pc)) {
        StudioGuardMessage("请等战斗或倒地动作结束，再打开 MetaHead Studio界面。", "Wait until combat or knockdown ends, then open the MetaHead Studio interface again.");
        return;
    }

    // 1. Detect front-selected NPC (`BTPS` or vanilla `CrosshairPickData`) BEFORE moving camera!
    TraceStudio("pick");
    auto pickedActor = DetectFrontSelectedNpcBeforeOpen();
    auto* frontNpc = pickedActor.get();
    if (!metahead_fw::StudioTargetAvailable(frontNpc) ||
        !metahead::UsableStageSubject(frontNpc->GetPosition(),frontNpc->GetAngleZ(),frontNpc->GetScale())) frontNpc=nullptr;
    RE::Actor* initialTarget = frontNpc ? frontNpc : static_cast<RE::Actor*>(pc);
    if (StudioCombatOrKnockdown(frontNpc)) {
        StudioGuardMessage("面前的角色正在战斗或倒地，等角色恢复后再打开 MetaHead Studio界面。",
            "Wait for the selected character to leave combat or recover, then open the MetaHead Studio interface again.");
        return;
    }

    // Immediately zero held WASD / autorun vectors so player never walks out of portrait frame
    ZeroPlayerMovementInputsOnMain();

    {
        std::lock_guard<std::mutex> lk(g_fw.mtx);
        g_fw.sessionFrontNpc = frontNpc ? frontNpc->GetHandle() : RE::ActorHandle{};
        g_fw.EndOriginalPreviewLocked();
        g_fw.SetStudioTargetLocked(initialTarget);
        ++g_fw.studioSession;
        g_fw.nextGalleryThumbnail = 0;
        g_fw.lastNearbyRosterScanMs=0;
        ++g_fw.uiStateRevision;
    }

    // Reset input and enter the portrait camera before loading any gallery images.
    {
        RE::BSSpinLockGuard lk(g_inputBridge.lock);
        g_inputBridge.ResetUnlocked();
    }
    g_fw.CommitStudioShortcuts(g_uiBridge.DrainCommandsOnMain());

    TraceStudio("overlay");
    g_studioCam.BeginSessionOnMain(initialTarget, g_fw.studioSession);
    if (!g_studioCam.sessionActive) return;
    g_previousDrawCount=g_successfulDraws.load(std::memory_order_acquire);
    g_drawWatch.begin(GetTickCount64());
    g_pointerEpoch.fetch_add(1, std::memory_order_release);
    TraceStudio("snapshot");
    {
        std::lock_guard lock(g_fw.mtx);
        g_fw.PublishUiBridgeSnapshotLocked();
    }
    // Only expose the new session to render and input after its snapshot exists.
    g_studioOpen.store(true, std::memory_order_release);
    SuppressWin32CursorOnMainThread(true);
    TraceStudio("await_draw");

    if (g_log) {
        g_log->info(
            "[Studio] Opened MetaHead Studio on Main Thread (target='{}' [{:08X}], frontNpc={:08X}) session={}",
            GetActorDisplayString(initialTarget),
            initialTarget->GetFormID(),
            frontNpc ? frontNpc->GetFormID() : 0u, g_fw.studioSession
        );
    }
}

void CloseStudioSessionOnMain(bool handingOffToSystemMenu = false) {
    g_pendingStudioNotice.store(nullptr, std::memory_order_release);
    if (!g_studioOpen.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    g_uiBridge.SetHotkeyCaptureFromRender(false);
    g_imguiWantTextInput.store(false, std::memory_order_relaxed);
    ZeroPlayerMovementInputsOnMain();
    {
        RE::BSSpinLockGuard lk(g_inputBridge.lock);
        g_inputBridge.ResetUnlocked();
    }
    const auto lastCommands = g_uiBridge.DrainCommandsOnMain(true);
    g_fw.CommitStudioShortcuts(lastCommands);
    if (!handingOffToSystemMenu) g_fw.FinishStudioEditOnClose(lastCommands);
    else if (lastCommands.hasLightChange) {
        std::lock_guard lock(g_fw.mtx);
        g_fw.CommitLightLocked(lastCommands);
    }

    g_studioCam.EndSessionOnMain(handingOffToSystemMenu);
    {
        std::lock_guard<std::mutex> lk(g_fw.mtx);
        g_fw.pendingStudioHead.reset();
        g_fw.cancelStudioHeadAfterSave=false;
        g_fw.postCloseHairActor.store(0,std::memory_order_relaxed);
        for (auto& [actor,lease]:g_fw.graftedBackups) {
            auto& watch=lease.hairWatch;
            auto* owner=actor==g_fw.selectedStudioActor ? RE::TESForm::LookupByID<RE::Actor>(actor) : nullptr;
            if (owner && g_log) {
                if (auto found=g_fw.actorStates.find(actor);found!=g_fw.actorStates.end()) {
                    const auto& st=found->second;
                    g_log->info("[HairFit] close actor={:08X} head='{}' style='{}' modified={} surfaces={} scale={:.3f} "
                        "axis={:.3f}/{:.3f}/{:.3f} offset={:.3f}/{:.3f}/{:.3f} pitchYawRoll={:.2f}/{:.2f}/{:.2f} clearance={:.3f}",
                        actor,st.metaHeadEnabled ? st.packId : "<original>",metahead_fw::HairFitStyleKey(st),
                        metahead_fw::HasNonDefaultHairFitParams(st),lease.hairAssembly.size(),st.hairFitScale,
                        st.hairFitScaleX,st.hairFitScaleY,st.hairFitScaleZ,st.hairFitOffsetX,st.hairFitOffsetY,st.hairFitOffsetZ,
                        st.hairFitPitchDeg,st.hairFitYawDeg,st.hairFitRollDeg,st.hairSkullPushOut);
                }
            }
            watch = {};
            // Camera and menu teardown can rebuild a live face. Observe the new graph
            // on a later gameplay frame, after the engine has processed its UI queue.
            if (owner && !handingOffToSystemMenu && g_fsmpExtendedPalette && !StudioCombatOrKnockdown(owner)) {
                g_fw.postCloseHairActor.store(actor,std::memory_order_relaxed);
            }
        }
        if (g_fw.selectedStudioActor != 0u) {
            if (auto* sa = RE::TESForm::LookupByID<RE::Actor>(g_fw.selectedStudioActor)) {
                g_fw.MarkActorForSync(g_fw.selectedStudioActor,UnifiedFrameworkRuntime::SyncCause::Refresh);
            }
        }
        g_fw.EndOriginalPreviewLocked();
        g_fw.UpdateStudioPortraitLightsLocked();
    }

    TraceStudio("closed");
    if (g_cfg.enableStudioExtensions && g_extensionSession.Close(g_extensionEvents,g_cfg.preserveCamera) && g_log)
        g_log->warn("[Extension] close callback disabled");
    if (g_log) {
        g_log->info("[Studio] Closed MetaHead Studio (per-savegame assignments persist via SKSE Cosave 'MHFW')");
    }
}

// Optional SKSEMenuFramework (SMF3) Bridge Page
void __stdcall RenderSmfBridgePage() {
    const bool english = g_studioEnglish.load(std::memory_order_relaxed);
    const std::string hkLbl = metahead_fw::FormatStudioHotkeyLabel(g_cfg.ToHotkeyBinding());
    const std::string btnLbl = fmt::format("{} ({})", english ? "Open MetaHead Studio interface" : "打开 MetaHead Studio界面", hkLbl);
    SMF3::UI::TextColored({ 0.92f, 0.80f, 0.55f, 1.0f }, "MetaHead Studio " MHS_PRODUCT_VERSION_STRING);
    SMF3::UI::Text(english ? "Registered head packs: %d (pack/7 and pack/6) | Hotkey: %s" :
        "已注册头包 %d 套（支持 pack/7 和 pack/6）  快捷键 %s",
        static_cast<int>(g_registry.entries.size()), hkLbl.c_str());
    if (SMF3::UI::ColoredButton(btnLbl.c_str(),
                                { 0.72f, 0.58f, 0.34f, 1.0f },
                                { 0.84f, 0.68f, 0.42f, 1.0f },
                                { 0.60f, 0.48f, 0.28f, 1.0f },
                                { 420.0f, 38.0f }))
    {
        g_wantOpenStudio.store(true, std::memory_order_release);
    }
}

void TryRegisterSmfBridgeOnce() {
    if (!g_cfg.enableSMF3Integration) return;
    if (g_smfRegistered.load(std::memory_order_acquire)) return;
    if (!SMF3::IsAvailable()) return;
    bool expected = false;
    if (!g_smfRegistered.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return;
    if (!SMF3::AddPage("MetaHead/MetaHead Studio", RenderSmfBridgePage)) {
        g_smfRegistered.store(false, std::memory_order_release);
        return;
    }
    if (g_log) g_log->info("Registered SKSEMenuFramework (SMF3) bridge page!");
}

// ============================================================================
// The first input sink consumes Studio controls and leaves normal gameplay events alone.
// ============================================================================
void ApplyStudioPadButton(unsigned key,bool down) {
    auto& b=g_inputBridge;
    if (key==0x1000) { b.Button(0,down,1); return; }
    if (key==0x8000) { b.padHoldCompare=down; return; }
    if (!down) return;
    switch (key) {
        case 0x2000:
            if (g_imguiPopupOpen.load() || g_imguiWantTextInput.load()) {
                if (b.keyEvents.size()<=126) {
                    b.keyEvents.emplace_back(ImGuiKey_Escape,true); b.keyEvents.emplace_back(ImGuiKey_Escape,false);
                }
                break;
            }
            [[fallthrough]];
        case 0x0020: g_wantCloseStudio.store(true,std::memory_order_release); break;
        case 0x0100: --b.tabCycleDelta; break;
        case 0x0200: ++b.tabCycleDelta; break;
        case 1: case 2: b.Event(-1,false,false,key==1?1.25f:-1.25f); break;
        case 4: case 8: b.padStepDelta+=key==4?-1:1; break;
        case 0x4000: b.padResetHovered=true; break;
        case 0x0040: b.padToggleDragMode=true; break;
        case 0x0080: b.padCycleCameraPreset=true; break;
    }
}

struct StudioWindowsPad {
    using Poll=DWORD (WINAPI*)(DWORD,REX::W32::XINPUT_STATE*);
    static Poll systemReader() {
        for (const auto* name:{L"xinput1_4.dll",L"xinput9_1_0.dll"}) {
            auto lib=LoadLibraryExW(name,nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!lib) continue;
            if (auto fn=GetProcAddress(lib,"XInputGetState")) return reinterpret_cast<Poll>(fn);
            FreeLibrary(lib);
        }
        return nullptr;
    }
    int active=-1;
    unsigned nextSlot=0;
    std::uint64_t probeAt=0;
    std::array<std::uint16_t,4> blocked{};
    std::array<bool,4> seen{};
    std::optional<REX::W32::XINPUT_GAMEPAD> read(std::uint64_t now) {
        static const Poll poll=systemReader();
        if (!poll) return {};
        auto get=[&](unsigned slot)->std::optional<REX::W32::XINPUT_GAMEPAD>{
            REX::W32::XINPUT_STATE st{};
            if (poll(slot,&st)!=ERROR_SUCCESS) {seen[slot]=false;return {};}
            auto p=st.gamepad;
            if (!seen[slot]) { blocked[slot]=p.buttons; seen[slot]=true; }
            blocked[slot]&=p.buttons;
            p.buttons &= ~blocked[slot];
            return p;
        };
        std::optional<REX::W32::XINPUT_GAMEPAD> current;
        if (active>=0) {
            current=get(unsigned(active));
            if (!current) active=-1;
        }
        if (now>=probeAt) {
            const unsigned slot=nextSlot++%4;
            probeAt=now+120;
            if (int(slot)!=active) if (auto p=get(slot)) {
                if (active<0 || p->buttons || std::abs(int(p->thumbLX))>8000 || std::abs(int(p->thumbLY))>8000 ||
                    std::abs(int(p->thumbRX))>8500 || std::abs(int(p->thumbRY))>8500 || p->leftTrigger>30 || p->rightTrigger>30) {
                    active=int(slot); current=p;
                }
            }
        }
        return current;
    }
};

bool ConsumeStudioInput(RE::InputEvent* const* a_events) {
    if (!a_events || !g_gameReady.load(std::memory_order_relaxed)) {
        return false;
    }

    auto* ui = RE::UI::GetSingleton();
    if (ui && ui->IsMenuOpen("Console")) {
        return false;
    }

    if (g_studioOpen.load(std::memory_order_acquire)) {
        {
            RE::BSSpinLockGuard lk(g_inputBridge.lock);
            const auto now=GetTickCount64();
            for (auto* e = *a_events; e; e = e->next) {
                if (e->GetEventType()==RE::INPUT_EVENT_TYPE::kDeviceConnect && e->GetDevice()==RE::INPUT_DEVICE::kGamepad) {
                    if (!static_cast<RE::DeviceConnectEvent*>(e)->connected) {
                        auto& b=g_inputBridge;
                        b.padButtons.sample(0,now,ApplyStudioPadButton);
                        b.stickLX=b.stickLY=b.stickRX=b.stickRY=0.f;
                        b.triggerZoomLeft=b.triggerZoomRight=0.f;
                        b.rawPadActive=false;
                        b.nativePadAt=0;
                    }
                } else if (auto* mm = e->AsMouseMoveEvent()) {
                    if (mm->mouseInputX || mm->mouseInputY) g_inputBridge.padCursor=false;
                    g_inputBridge.sawMouseTravel |= mm->mouseInputX != 0 || mm->mouseInputY != 0;
                    g_inputBridge.rawMouseDeltaX += static_cast<float>(mm->mouseInputX);
                    g_inputBridge.rawMouseDeltaY += static_cast<float>(mm->mouseInputY);
                } else if (auto* ts = e->AsThumbstickEvent()) {
                    if (std::abs(ts->xValue)>.18f || std::abs(ts->yValue)>.18f) {
                        g_inputBridge.nativePadAt=now; g_inputBridge.padCursor=true;
                    }
                    if (g_inputBridge.rawPadActive && g_inputBridge.nativePadAt+220<now) continue;
                    if (ts->IsLeft()) {
                        g_inputBridge.stickLX = metahead::StudioPadButtons::axis(ts->xValue);
                        g_inputBridge.stickLY = metahead::StudioPadButtons::axis(ts->yValue);
                    } else if (ts->IsRight()) {
                        g_inputBridge.stickRX = metahead::StudioPadButtons::axis(ts->xValue);
                        g_inputBridge.stickRY = metahead::StudioPadButtons::axis(ts->yValue);
                    }
                } else if (auto* ce = e->AsCharEvent()) {
                    if (ce->keyCode >= 32u && g_inputBridge.charQueue.size() < 64u) {
                        g_inputBridge.charQueue.push_back(ce->keyCode);
                    }
                } else if (auto* btn = e->AsButtonEvent()) {
                    const auto dev = btn->GetDevice();
                    const std::uint32_t code = btn->GetIDCode();
                    if (dev == RE::INPUT_DEVICE::kMouse) {
                        if (code < 5u) {
                            g_inputBridge.Button(static_cast<int>(code), btn->IsPressed(), 0);
                        } else if (code == 8u && btn->IsDown()) {
                            g_inputBridge.Event(-1,false,true,std::max(1.0f, std::abs(btn->Value())));
                        } else if (code == 9u && btn->IsDown()) {
                            g_inputBridge.Event(-1,false,true,-std::max(1.0f, std::abs(btn->Value())));
                        }
                    } else if (dev == RE::INPUT_DEVICE::kGamepad) {
                        const auto* map=RE::ControlMap::GetSingleton();
                        const bool orbis=map && map->GetGamePadType()==RE::PC_GAMEPAD_TYPE::kOrbis;
                        const unsigned key=(orbis && code!=9 && code!=10) ? SKSE::InputMap::ScePadOffsetToXInput(code) : code;
                        g_inputBridge.nativePadAt=now;
                        g_inputBridge.padCursor=true;
                        g_inputBridge.rawPadActive=false;
                        if (key==9 || key==10) {
                            auto& trigger=key==9 ? g_inputBridge.triggerZoomLeft : g_inputBridge.triggerZoomRight;
                            trigger=btn->IsPressed() ? std::clamp(btn->Value(),0.f,1.f) : 0.f;
                        } else g_inputBridge.padButtons.button(key,btn->IsPressed(),now,ApplyStudioPadButton);
                    } else if (dev == RE::INPUT_DEVICE::kKeyboard) {
                        const bool isDown = btn->IsDown();
                        const bool isPressed = btn->IsPressed();
                        const bool ctrlHeld  = ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0);
                        const bool altHeld   = ((GetAsyncKeyState(VK_MENU)    & 0x8000) != 0);
                        const bool shiftHeld = ((GetAsyncKeyState(VK_SHIFT)   & 0x8000) != 0);

                        if (g_uiBridge.IsHotkeyCaptureActive()) {
                            if (isDown) {
                                if (code == 0x01u) { // ESC cancels hotkey capture without closing Studio
                                    g_uiBridge.SetHotkeyCaptureFromRender(false);
                                    continue;
                                }
                                const std::uint32_t mappedVk = metahead_fw::MapDikToVk(code);
                                const metahead_fw::StudioHotkeyBinding newHk{code,mappedVk,shiftHeld,ctrlHeld,altHeld};
                                if (metahead_fw::IsAllowedStudioHotkey(newHk)) {
                                    g_uiBridge.PushCapturedKey(newHk);
                                    continue;
                                }
                            }
                            if (code == 0x01u || metahead_fw::MapDikToVk(code) != 0u) {
                                continue;
                            }
                        }

                        const bool textBusy = g_imguiWantTextInput.load(std::memory_order_relaxed);
                        const auto shortcut=g_cfg.StudioKey(code,isDown,ctrlHeld,altHeld,shiftHeld,textBusy);
                        if (shortcut==metahead_fw::FrameworkConfig::StudioShortcut::Close) {
                            g_wantCloseStudio.store(true, std::memory_order_release);
                            continue;
                        }
                        if (shortcut==metahead_fw::FrameworkConfig::StudioShortcut::Capture) {
                            g_wantDiagCapture.store(true, std::memory_order_release);
                            continue;
                        }

                        const ImGuiKey ik = MapDikScanCodeToImGuiKey(code);
                        if (ik == ImGuiKey_LeftShift || ik == ImGuiKey_RightShift) {
                            g_inputBridge.shiftHeld = isPressed;
                        } else if (ik == ImGuiKey_LeftCtrl || ik == ImGuiKey_RightCtrl) {
                            g_inputBridge.ctrlHeld = isPressed;
                        } else if (ik == ImGuiKey_LeftAlt || ik == ImGuiKey_RightAlt) {
                            g_inputBridge.altHeld = isPressed;
                        }

                        if (ik != ImGuiKey_None && g_inputBridge.keyEvents.size() < 128u) {
                            g_inputBridge.keyEvents.emplace_back(ik, isPressed);
                        }
                    }
                }
            }
        }

        return *a_events != nullptr;
    }

    // Normal gameplay mode: listen for `F2` (`studioHotkeyDIK` + optional modifiers) and `F11` (`0x57`)
    bool swallowedStudioToggle = false;
    bool containsRelease = false;
    if (ui && !ui->GameIsPaused() && !IsBlockingSystemMenuOpen(ui)) {
        const bool ctrlHeld  = ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0);
        const bool altHeld   = ((GetAsyncKeyState(VK_MENU)    & 0x8000) != 0);
        const bool shiftHeld = ((GetAsyncKeyState(VK_SHIFT)   & 0x8000) != 0);
        using Shortcut = metahead_fw::FrameworkConfig::GameplayShortcut;

        for (auto* e = *a_events; e; e = e->next) {
            auto* btn = e->AsButtonEvent();
            if (!btn) continue;
            containsRelease |= btn->IsUp();
            const auto action = g_cfg.GameplayButton(*btn, RE::INPUT_DEVICE::kKeyboard, ctrlHeld, altHeld, shiftHeld);
            if (action == Shortcut::OpenStudio) {
                g_wantToggleStudio.store(true, std::memory_order_release);
                swallowedStudioToggle = true;
            } else if (action == Shortcut::Capture) {
                g_wantDiagCapture.store(true, std::memory_order_release);
                swallowedStudioToggle = true;
            } else if (action == Shortcut::RefreshSkin) {
                RequestSceneRefresh(true);
                if (g_tasks) {
                    g_tasks->AddTask([]() {
                        StudioGuardMessage("[MetaHead] 已手动刷新肤色融合与颈部无缝焊接", "[MetaHead] Skin and neck alignment refreshed.");
                    });
                }
            }
        }
    }

    // kStop consumes the entire chain. A run/sprint/POV release sharing
    // this poll must reach the engine, even when a shortcut also fired.
    return swallowedStudioToggle && !containsRelease;
}

// ============================================================================
// Player-controlled local recording from Settings or an explicitly assigned key.
// Captures real-time Havok animation state, 4x4 bone transforms, camera angles,
// FaceGen morph weights and shader state are streamed in bounded groups.
// ============================================================================
struct MetaHeadFlightRecorder {
    static constexpr std::size_t kBatchFrames=16;
    std::ofstream stream;
    fs::path capturePath;
    std::uint64_t sampleCount=0,nextSampleMs=0;

    struct BoneSnap {
        bool  valid = false;
        float locT[3]{};
        float locS = 1.0f;
        float locR[9]{};
        float wrldT[3]{};
        float wrldS = 1.0f;
        float wrldR[9]{};
    };

    struct ChildGeomSnap {
        std::string   name;
        std::uint32_t vertexCount = 0;
        bool          appCulled = false;
        float         bound[4]{};
        std::uint16_t alphaFlags = 0;
        std::uint8_t  alphaThreshold = 0;
        std::uint32_t sf1 = 0;
        std::uint32_t sf2 = 0;
        float         matAlpha = 1.0f;
        std::string   diffuseTex;
    };

    struct NeckFramePoint {
        unsigned index;
        agy_m3::Vec3 local;
        std::optional<float> baseError;
        std::optional<float> drawError;
        unsigned region;
    };

    struct ActorFrameSnap {
        std::uint32_t formID = 0;
        std::string   name;
        std::string   sex;
        std::string   race;
        std::string   packId;
        bool          metaEnabled = false;
        bool          lightRequested=false, lightPinned=false;
        bool          lightRootMatches=false, lightRootVisible=false, lightInPreview=false;
        unsigned      lightHandles=0, activeNativeLights=0;
        std::array<std::optional<RE::NiPoint3>,3> nativeLampPositions;
        float         lightRootRadius=0.f;
        float         weight = 50.0f;
        float         scale = 1.0f;
        float         pos[3]{};
        float         angleZ = 0.0f;
        std::int32_t  hkxState = 0;
        bool          animDriven = false;
        bool          isSynced = false;
        std::int32_t  sitSleepState = 0;
        std::string   wornBody;
        std::string   wornHair;
        std::string   rightHand;
        std::string   leftHand;
        BoneSnap      spn1, spn2, neck, head, lClav, rClav;
        float         headToSpn2Dist = 0.0f;
        float         neckToSpn2Dist = 0.0f;
        float         headToNeckDist = 0.0f;
        float         frameHeadSpn2Jump = 0.0f;
        float         camToHeadFwdDeg = 0.0f;
        std::vector<std::pair<std::string, float>> activeMorphs;
        std::vector<ChildGeomSnap>                 faceChildren;
        bool                                       morphsSampled = false;
        const char*                                collarSource = nullptr;
        std::vector<NeckFramePoint>                neckPoints;
        std::uint32_t                              faceVbMutated = 0;
        bool                                       faceVbChecked = false;
        bool                                       facePrivateVb = false;
    };

    struct FrameRecord {
        std::uint64_t              frameIdx = 0;
        double                     dtMs = 0.0;
        bool                       studioOpen = false;
        bool cameraReady{}, playerBody{}, bodyCulled{}, playerArms{}, armsCulled{};
        bool sprinting{}, preserveCamera{}, leasedBody{};
        int cameraState=-1;
        float                      camPos[3]{};
        float                      camFwd[3]{};
        std::vector<ActorFrameSnap> actors;
    };

    bool                                        recording = false;
    std::vector<FrameRecord>                    frames;
    std::unordered_map<std::uint32_t, float>    prevHeadSpn2Dist;
    std::unordered_map<std::string, metahead_fw::NeckFlightPlan> neckPlans;
    float                                       maxRecordedJump = 0.0f;
    std::uint32_t                               maxJumpActorFid = 0;

    void Abort() noexcept {
        if (recording) {
            try { if (!frames.empty()) FlushToDisk(); } catch (...) {}
            stream.close(); g_log.stop();
        }
        recording = false;
        frames.clear();
        neckPlans.clear();
        prevHeadSpn2Dist.clear();
        maxRecordedJump = 0.0f;
        maxJumpActorFid = 0;
        RE::BSSpinLockGuard tl(g_telemetryLock);
        g_telemetry.diagRecordingActive = false;
    }

    static BoneSnap ReadBone(RE::Actor* a, const char* nodeName) noexcept {
        BoneSnap b{};
        if (!a) return b;
        RE::NiAVObject* nd = a->GetNodeByName(nodeName);
        if (!nd) return b;
        b.valid = true;
        b.locT[0] = nd->local.translate.x; b.locT[1] = nd->local.translate.y; b.locT[2] = nd->local.translate.z;
        b.locS = nd->local.scale;
        b.wrldT[0] = nd->world.translate.x; b.wrldT[1] = nd->world.translate.y; b.wrldT[2] = nd->world.translate.z;
        b.wrldS = nd->world.scale;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                b.locR[r * 3 + c]  = nd->local.rotate.entry[r][c];
                b.wrldR[r * 3 + c] = nd->world.rotate.entry[r][c];
            }
        }
        return b;
    }

    // Called with the framework state locked. Copy a few CPU stream values under
    // the same dynamic-shape lock as the writer. No GPU readback or scene edits.
    void SampleNeck(RE::Actor* actor, ActorFrameSnap& snap) {
        const auto it = g_fw.slots.find(snap.formID);
        if (it == g_fw.slots.end() || !it->second) return;
        const auto& slot = *it->second;
        auto* face = actor->GetFaceNodeSkinned();
        auto* shape = slot.lastShapes[0].get();
        const auto* pack = g_registry.FindLoaded(snap.packId);
        if (!pack || !shape || !face || slot.lastFaceNode.get() != face || shape->parent != face ||
            slot.collarIdentity.pack != snap.packId) return;
        const auto count = shape->GetTrishapeRuntimeData().vertexCount;
        if (!count || count != pack->geomPack.renderVertexClass.size()) return;
        if (auto cleanSnap = CleanReceiverFace(snap.formID,shape,snap.packId); cleanSnap && cleanSnap->valid()) {
            if (auto skin = shape->GetGeometryRuntimeData().skinInstance; skin && skin->skinPartition) {
                SkinTryLockGuard skGuard(skin.get());
                if (skGuard.acquired) {
                    const auto& sp = *skin->skinPartition;
                    const auto layout = ReadFaceStreamLayout(sp);
                    auto owner = g_fw.graftedBackups.find(snap.formID);
                    if (layout.matches(*cleanSnap)) {
                        const std::span<const std::uint16_t> neckIds = pack->neckMusclePsd.loaded
                            ? std::span<const std::uint16_t>(pack->neckMusclePsd.neckVertIndices)
                            : std::span<const std::uint16_t>{};
                        const std::span<const std::uint8_t> neckMask = pack->neckMusclePsd.loaded
                            ? std::span<const std::uint8_t>(pack->neckMusclePsd.neckFreeMask)
                            : std::span<const std::uint8_t>{};
                        const auto observed=ObserveFaceStream(snap.formID,shape,sp,layout,*cleanSnap,
                            owner==g_fw.graftedBackups.end()?nullptr:&owner->second);
                        snap.facePrivateVb=observed.privateVb;
                        snap.faceVbChecked=!observed.bytes.empty();
                        snap.faceVbMutated=metahead_fw::CountMutatedNonNeckFaceVertices(observed.bytes,*cleanSnap,neckIds,neckMask);
                    }
                }
            }
        }
        const auto& plan = neckPlans.try_emplace(snap.packId, pack->geomPack).first->second;
        snap.collarSource = slot.lastCollarSource;
        snap.neckPoints.reserve(plan.indices.size());
        auto& rt = shape->GetDynamicTrishapeRuntimeData();
        RE::BSSpinLockGuard lock(rt.lock);
        if (!rt.dynamicData || rt.dataSize < count * 16u) return;
        const auto* stream = static_cast<const float*>(rt.dynamicData);
        const auto* base = FindBaseMorphExtraData(shape);
        for (unsigned n = 0; n < plan.indices.size(); ++n) {
            const auto i = plan.indices[n];
            if (i >= count) continue;
            const auto* p = stream + 4u * i;
            if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) continue;
            const unsigned region = n < plan.collarSlots ? 0 : 1 + (n - plan.collarSlots) / 4;
            NeckFramePoint point{i, {p[0],p[1],p[2]}, {}, {}, region};
            if (slot.prevAppliedBase[0].size() == count) {
                const auto& target = slot.prevAppliedBase[0][i];
                const float drawError = agy_m3::Length(point.local - target);
                if (std::isfinite(drawError)) point.drawError = drawError;
                if (base && base->vertexData && base->vertexCount == count) {
                    const auto& v = base->vertexData[i];
                    const float baseError = agy_m3::Length(agy_m3::Vec3{v.x,v.y,v.z} - target);
                    if (std::isfinite(baseError)) point.baseError = baseError;
                }
            }
            snap.neckPoints.push_back(point);
        }
    }

    void TickOnMain(double rawDt, bool blocked) {
        if (g_wantDiagCapture.exchange(false, std::memory_order_acq_rel)) {
            if (recording) {
                const bool saved=frames.empty() || FlushToDisk();
                Abort();
                StudioGuardMessage(saved ? "诊断录制已停止。文件位置见设置。" : "诊断写入失败，已停止。",
                    saved ? "Recording stopped. See Settings for the file location." : "Could not write diagnostics. Recording stopped.");
                std::lock_guard lock(g_fw.mtx); ++g_fw.uiStateRevision;
                return;
            }
            try {
                wchar_t documents[MAX_PATH]{};
                auto folder=GetUserPresetDirectory() / "Diagnostics";
                if (SUCCEEDED(SHGetFolderPathW(nullptr,CSIDL_MYDOCUMENTS,nullptr,SHGFP_TYPE_CURRENT,documents)))
                    folder=fs::path(documents)/"My Games"/(g_gogDiagnosticPath?"Skyrim Special Edition GOG":"Skyrim Special Edition")/"SKSE"/"MetaHeadDiag";
                SYSTEMTIME st{}; GetLocalTime(&st);
                folder/=fmt::format("{:04}{:02}{:02}-{:02}{:02}{:02}-{}-{}",st.wYear,st.wMonth,st.wDay,st.wHour,st.wMinute,st.wSecond,GetCurrentProcessId(),GetTickCount64());
                if (!fs::create_directories(folder)) throw std::runtime_error("recording directory unavailable");
                capturePath=folder/"frames.jsonl"; stream.clear(); stream.open(capturePath,std::ios::binary);
                if (!stream) throw std::runtime_error("recording stream unavailable");
                g_log.start(folder/"framework.log"); recording=true;
                g_log->info("User started local diagnostics. Framework {}. Game {}.",MHS_VERSION_STRING,REL::Module::get().version().string("."));
                frames.reserve(kBatchFrames); sampleCount=nextSampleMs=0;
                {
                    RE::BSSpinLockGuard lock(g_telemetryLock);
                    g_telemetry.diagRecordingActive=true;
                    g_telemetry.lastDiagPath=metahead_fw::FsPathToUtf8(capturePath);
                }
                std::lock_guard lock(g_fw.mtx); ++g_fw.uiStateRevision;
            } catch (...) {
                Abort(); if (stream.is_open()) stream.close(); g_log.stop();
                StudioGuardMessage("无法创建本地诊断文件。","Could not create the local recording.");
                return;
            }
            StudioGuardMessage("已开始本地诊断录制，再次按下录制键或点击停止即可保存。","Recording locally. Use Stop or your recording shortcut to finish.");
        }
        if (!recording || blocked) return;
        const auto now=GetTickCount64();
        if (now<nextSampleMs) return;
        nextSampleMs=now+65;

        FrameRecord fr{};
        fr.frameIdx   = sampleCount++;
        fr.dtMs       = rawDt * 1000.0;
        fr.studioOpen = g_studioOpen.load(std::memory_order_relaxed);

        auto* camera=RE::PlayerCamera::GetSingleton();
        fr.cameraReady=camera && camera->cameraRoot && camera->currentState;
        if (fr.cameraReady) {
            for (int i=0;i<RE::CameraStates::kTotal;++i)
                if (camera->currentState==camera->GetRuntimeData().cameraStates[i]) fr.cameraState=i;
        }
        fr.preserveCamera=g_cfg.preserveCamera;
        if (auto* player=RE::PlayerCharacter::GetSingleton()) {
            auto* body=player->Get3D(false);
            auto* arms=player->Get3D(true);
            fr.playerBody=body!=nullptr;
            fr.bodyCulled=body && body->GetAppCulled();
            fr.playerArms=arms && arms!=body;
            fr.armsCulled=fr.playerArms && arms->GetAppCulled();
            fr.leasedBody=body && g_studioCam.previewCamera.models.body.node.get()==body;
            fr.sprinting=player->AsActorState() && player->AsActorState()->IsSprinting();
        }
        const RE::NiPoint3 cp = fr.cameraReady ? RE::PlayerCamera::GetActiveCameraPosition() : RE::NiPoint3{};
        fr.camPos[0] = cp.x; fr.camPos[1] = cp.y; fr.camPos[2] = cp.z;
        fr.camFwd[0] = 0.0f; fr.camFwd[1] = 1.0f; fr.camFwd[2] = 0.0f;
        if (auto* pcam = RE::PlayerCamera::GetSingleton(); pcam && pcam->cameraRoot) {
            const auto& rm = pcam->cameraRoot->world.rotate;
            // Skyrim NiCamera world forward is column 1 (`+Y` view direction)
            const float fx = rm.entry[0][1], fy = rm.entry[1][1], fz = rm.entry[2][1];
            const float fl = std::sqrt(fx * fx + fy * fy + fz * fz);
            if (fl > 1e-5f) { fr.camFwd[0] = fx / fl; fr.camFwd[1] = fy / fl; fr.camFwd[2] = fz / fl; }
        }

        std::vector<RE::NiPointer<RE::Actor>> targets;
        auto addTarget = [&](RE::Actor* a) {
            if (!a || a->IsDisabled() || a->IsDeleted() || !a->Get3D(false)) return;
            for (const auto& ex : targets) if (ex.get() == a) return;
            targets.emplace_back(a);
        };
        auto* pc = RE::PlayerCharacter::GetSingleton();
        addTarget(pc);
        if (auto frontNpc = DetectFrontSelectedNpcBeforeOpen()) addTarget(frontNpc.get());
        {
            std::lock_guard<std::mutex> lk(g_fw.mtx);
            if (g_fw.selectedStudioActor != 0u) {
                addTarget(RE::TESForm::LookupByID<RE::Actor>(g_fw.selectedStudioActor));
            }
            if (auto front=g_fw.sessionFrontNpc.get()) addTarget(front.get());
        }
        if (auto* pl = RE::ProcessLists::GetSingleton()) {
            std::vector<std::pair<float, RE::NiPointer<RE::Actor>>> nearActors;
            for (auto& h : pl->highActorHandles) {
                auto a = h.get();
                if (!a || !a->IsHumanoid() || a->IsDisabled() || !a->Get3D(false)) continue;
                const float d = cp.GetDistance(a->GetPosition());
                if (d <= 1450.0f) nearActors.emplace_back(d, a);
            }
            std::sort(nearActors.begin(), nearActors.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
            for (const auto& kv : nearActors) {
                if (targets.size() >= 6u) break;
                addTarget(kv.second.get());
            }
        }

        const bool captureHeavyDetails = (fr.frameIdx % 120u == 0u);
        for (const auto& retained : targets) {
            RE::Actor* a=retained.get();
            ActorFrameSnap as{};
            as.formID = a->GetFormID();
            if (const char* nm = a->GetDisplayFullName()) as.name = nm;
            if (auto* ab = a->GetActorBase()) {
                as.sex = ab->IsFemale() ? "female" : "male";
                as.weight = ab->GetWeight();
            }
            if (auto* rc = a->GetRace(); rc && rc->GetFormEditorID()) as.race = rc->GetFormEditorID();
            {
                std::lock_guard<std::mutex> lk(g_fw.mtx);
                if (auto it = g_fw.actorStates.find(as.formID); it != g_fw.actorStates.end()) {
                    as.metaEnabled = it->second.metaHeadEnabled;
                    as.packId = it->second.packId;
                    if (as.metaEnabled) SampleNeck(a, as);
                }
                if (auto profile=g_fw.actorLights.find(as.formID); profile!=g_fw.actorLights.end()) {
                    as.lightRequested=profile->second.enabled;
                    as.lightPinned=profile->second.keepInGame;
                    if (auto it=g_fw.lightRigs.find(as.formID); it!=g_fw.lightRigs.end()) {
                        const auto& rig=it->second;
                        as.lightInPreview=g_studioOpen.load(std::memory_order_relaxed) && g_fw.selectedStudioActor==as.formID;
                        as.lightRootMatches=rig.root && (rig.root.get()==a->Get3D(false) ||
                            (a->IsPlayerRef() && rig.root.get()==a->Get3D(true)));
                        if (as.lightRootMatches) {
                            as.lightRootVisible=!rig.root->GetAppCulled();
                            as.lightRootRadius=rig.root->worldBound.radius;
                        }
                        as.activeNativeLights=rig.activeNativeLamps;
                        for (size_t i=0;i<rig.handles.size();++i) if (rig.handles[i]) {
                            as.nativeLampPositions[i]=rig.handles[i]->worldTranslate;
                            ++as.lightHandles;
                        }
                    }
                }
            }
            as.scale = a->GetScale();
            const RE::NiPoint3 ap = a->GetPosition();
            as.pos[0] = ap.x; as.pos[1] = ap.y; as.pos[2] = ap.z;
            as.angleZ = a->GetAngleZ();
            (void)a->GetGraphVariableInt("iState", as.hkxState);
            (void)a->GetGraphVariableBool("bAnimationDriven", as.animDriven);
            (void)a->GetGraphVariableBool("bIsSynced", as.isSynced);
            if (auto* st = a->AsActorState()) as.sitSleepState = static_cast<std::int32_t>(st->GetSitSleepState());

            using Slot = RE::BGSBipedObjectForm::BipedObjectSlot;
            if (auto* ar = a->GetWornArmor(Slot::kBody); ar && ar->GetName()) as.wornBody = ar->GetName();
            if (auto* hr = a->GetWornArmor(Slot::kHair); hr && hr->GetName()) as.wornHair = hr->GetName();
            if (auto* rh = a->GetEquippedObject(false); rh && rh->GetName())  as.rightHand = rh->GetName();
            if (auto* lh = a->GetEquippedObject(true); lh && lh->GetName())   as.leftHand  = lh->GetName();

            as.spn1  = ReadBone(a, "NPC Spine1 [Spn1]");
            as.spn2  = ReadBone(a, "NPC Spine2 [Spn2]");
            as.neck  = ReadBone(a, "NPC Neck [Neck]");
            as.head  = ReadBone(a, "NPC Head [Head]");
            as.lClav = ReadBone(a, "NPC L Clavicle [LClv]");
            as.rClav = ReadBone(a, "NPC R Clavicle [RClv]");

            auto dist3 = [](const float p[3], const float q[3]) noexcept -> float {
                const float dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
                return std::sqrt(dx * dx + dy * dy + dz * dz);
            };
            if (as.head.valid && as.spn2.valid) {
                as.headToSpn2Dist = dist3(as.head.wrldT, as.spn2.wrldT);
                if (auto pit = prevHeadSpn2Dist.find(as.formID); pit != prevHeadSpn2Dist.end()) {
                    as.frameHeadSpn2Jump = std::abs(as.headToSpn2Dist - pit->second);
                    if (as.frameHeadSpn2Jump > maxRecordedJump) {
                        maxRecordedJump = as.frameHeadSpn2Jump;
                        maxJumpActorFid = as.formID;
                    }
                }
                prevHeadSpn2Dist[as.formID] = as.headToSpn2Dist;
            }
            if (as.neck.valid && as.spn2.valid) as.neckToSpn2Dist = dist3(as.neck.wrldT, as.spn2.wrldT);
            if (as.head.valid && as.neck.valid) as.headToNeckDist = dist3(as.head.wrldT, as.neck.wrldT);
            if (as.head.valid) {
                // Head `+Y` world forward = column 1 of `head.wrldR`
                const float hfx = as.head.wrldR[1], hfy = as.head.wrldR[4], hfz = as.head.wrldR[7];
                const float vx = fr.camPos[0] - as.head.wrldT[0];
                const float vy = fr.camPos[1] - as.head.wrldT[1];
                const float vz = fr.camPos[2] - as.head.wrldT[2];
                const float vl = std::sqrt(vx * vx + vy * vy + vz * vz);
                const float hl = std::sqrt(hfx * hfx + hfy * hfy + hfz * hfz);
                if (vl > 1e-4f && hl > 1e-4f) {
                    const float c = std::clamp((vx * hfx + vy * hfy + vz * hfz) / (vl * hl), -1.0f, 1.0f);
                    as.camToHeadFwdDeg = std::acos(c) * 57.2957795f;
                }
            }

            if (RE::BSFaceGenNiNode* fn = a->GetFaceNodeSkinned()) {
                if (captureHeavyDetails) {
                    for (auto& ch : fn->GetChildren()) {
                        if (!ch) continue;
                        auto* gm = ch->AsGeometry();
                        if (!gm) continue;
                        ChildGeomSnap cg{};
                        if (gm->name.c_str()) cg.name = gm->name.c_str();
                        cg.appCulled = gm->GetAppCulled();
                        cg.bound[0] = gm->worldBound.center.x;
                        cg.bound[1] = gm->worldBound.center.y;
                        cg.bound[2] = gm->worldBound.center.z;
                        cg.bound[3] = gm->worldBound.radius;
                        if (auto* ts = gm->AsTriShape()) {
                            cg.vertexCount = ts->GetTrishapeRuntimeData().vertexCount;
                        }
                        if (auto ap = gm->GetGeometryRuntimeData().alphaProperty) {
                            cg.alphaFlags = ap->alphaFlags;
                            cg.alphaThreshold = ap->alphaThreshold;
                        }
                        if (auto* lp = gm->lightingShaderProp_cast()) {
                            const std::uint64_t f64 = lp->flags.underlying();
                            cg.sf1 = static_cast<std::uint32_t>(f64 & 0xFFFFFFFFull);
                            cg.sf2 = static_cast<std::uint32_t>((f64 >> 32u) & 0xFFFFFFFFull);
                            cg.matAlpha = lp->alpha;
                            if (lp->material) {
                                if (lp->material->GetFeature() == RE::BSShaderMaterial::Feature::kHairTint) {
                                    auto* hm = static_cast<RE::BSLightingShaderMaterialHairTint*>(lp->material);
                                    if (hm->diffuseTexture && hm->diffuseTexture->name.c_str()) cg.diffuseTex = hm->diffuseTexture->name.c_str();
                                } else {
                                    auto* bm = static_cast<RE::BSLightingShaderMaterialBase*>(lp->material);
                                    if (bm->diffuseTexture && bm->diffuseTexture->name.c_str()) cg.diffuseTex = bm->diffuseTexture->name.c_str();
                                }
                            }
                        }
                        as.faceChildren.push_back(std::move(cg));
                    }
                    // Also record any RaceMenu/NiOverride/SexLab overlay meshes attached to `root3D` outside `fn`.
                    if (RE::NiAVObject* r3d = a->Get3D(false)) {
                        int ovlBudget = 4096;
                        auto scanOverlays = [&](auto&& self, RE::NiAVObject* obj) -> void {
                            if (!obj || obj == fn || ovlBudget <= 0) return;
                            --ovlBudget;
                            if (auto* gm = obj->AsGeometry()) {
                                const char* nm = gm->name.c_str();
                                const std::string_view sv = nm ? std::string_view(nm) : std::string_view{};
                                if (metahead::skinOverlayRegion(sv) != metahead::SkinOverlayRegion::none ||
                                    ContainsCI(sv, "Overlay") || ContainsCI(sv, "Cum") || ContainsCI(sv, "Blindfold"))
                                {
                                    ChildGeomSnap cg{};
                                    cg.name = std::string("ovl:") + std::string(sv);
                                    cg.appCulled = gm->GetAppCulled();
                                    cg.bound[0] = gm->worldBound.center.x;
                                    cg.bound[1] = gm->worldBound.center.y;
                                    cg.bound[2] = gm->worldBound.center.z;
                                    cg.bound[3] = gm->worldBound.radius;
                                    if (auto* ts = gm->AsTriShape()) cg.vertexCount = ts->GetTrishapeRuntimeData().vertexCount;
                                    if (auto ap = gm->GetGeometryRuntimeData().alphaProperty) {
                                        cg.alphaFlags = ap->alphaFlags;
                                        cg.alphaThreshold = ap->alphaThreshold;
                                    }
                                    if (auto* lp = gm->lightingShaderProp_cast()) {
                                        const std::uint64_t f64 = lp->flags.underlying();
                                        cg.sf1 = static_cast<std::uint32_t>(f64 & 0xFFFFFFFFull);
                                        cg.sf2 = static_cast<std::uint32_t>((f64 >> 32u) & 0xFFFFFFFFull);
                                        cg.matAlpha = lp->alpha;
                                        if (lp->material && lp->material->GetType() == RE::BSShaderMaterial::Type::kLighting) {
                                            auto* bm = static_cast<RE::BSLightingShaderMaterialBase*>(lp->material);
                                            if (bm->diffuseTexture && bm->diffuseTexture->name.c_str()) cg.diffuseTex = bm->diffuseTexture->name.c_str();
                                        }
                                    }
                                    as.faceChildren.push_back(std::move(cg));
                                }
                                return;
                            }
                            if (auto* nd = obj->AsNode()) {
                                for (auto& ch : nd->GetChildren()) if (ch) self(self, ch.get());
                            }
                        };
                        scanOverlays(scanOverlays, r3d);
                    }
                }
                if (as.metaEnabled || captureHeavyDetails) {
                    if (auto anim = fn->GetRuntimeData().animationData) {
                        metahead_fw::FlightMorphSnapshot morphs;
                        as.morphsSampled=morphs.capture<RE::BSSpinLockGuard>(*anim);
                        if (as.morphsSampled) {
                            constexpr std::array prefixes{"exp_","mod_","phn_"};
                            for (unsigned k=0; k<morphs.channels.size(); ++k) {
                                const auto& channel=morphs.channels[k];
                                for (unsigned i=0; i<channel.count; ++i) {
                                    const float value=channel.values[i];
                                    if (std::abs(value)>0.005f)
                                        as.activeMorphs.emplace_back(std::string(prefixes[k])+std::to_string(i),value);
                                }
                            }
                            if (morphs.hasActiveChannels) {
                                constexpr std::array livePrefixes{"live_exp_","live_mod_","live_phn_"};
                                for (unsigned k=0; k<morphs.activeChannels.size(); ++k) {
                                    const auto& channel=morphs.activeChannels[k];
                                    for (unsigned i=0; i<channel.count; ++i) {
                                        const float value=channel.values[i];
                                        if (std::abs(value)>0.005f)
                                            as.activeMorphs.emplace_back(std::string(livePrefixes[k])+std::to_string(i),value);
                                    }
                                }
                                if (morphs.exprOverride) {
                                    as.activeMorphs.emplace_back("expr_override", 1.0f);
                                }
                            }
                        }
                    }
                }
            }
            fr.actors.push_back(std::move(as));
        }

        frames.push_back(std::move(fr));
        if (frames.size()>=kBatchFrames) {
            std::error_code ec;
            const auto space=fs::space(capturePath.parent_path(),ec);
            if (!FlushToDisk() || (!ec && space.available < 128ull*1024*1024)) {
                Abort();
                StudioGuardMessage("诊断已停止，请检查磁盘空间与写入权限。","Recording stopped. Check disk space and write permissions.");
            }
        }
    }

    bool FlushToDisk() {
        rapidjson::StringBuffer sb;
        rapidjson::Writer<rapidjson::StringBuffer> w(sb);
        w.SetMaxDecimalPlaces(4);
        const auto writeNumber = [&](double value) {
            if (std::isfinite(value)) w.Double(value); else w.Null();
        };
        w.StartObject();
        w.Key("schema"); w.String("metahead-flight-recorder/1");
        w.Key("framework_version"); w.String(MHS_VERSION_STRING);
        w.Key("product_version"); w.String(MHS_PRODUCT_VERSION_STRING);
        w.Key("neck_sample_layout"); w.String("vertex,x,y,z,neutral_to_fitted_or_null,draw_to_fitted_or_null,region; head_local; region 0=collar,1..3=low..high neck");
        w.Key("frame_count"); w.Uint(static_cast<unsigned>(frames.size()));
        w.Key("max_frame_to_frame_head_spn2_jump_units"); writeNumber(maxRecordedJump);
        char fidHex[16]{};
        std::snprintf(fidHex, sizeof(fidHex), "0x%08X", maxJumpActorFid);
        w.Key("max_jump_actor_form_id"); w.String(fidHex);

        auto writeArr = [&](const char* k, const float* v, int n) {
            w.Key(k); w.StartArray();
            for (int i = 0; i < n; ++i) writeNumber(v[i]);
            w.EndArray();
        };
        auto writeBone = [&](const char* k, const BoneSnap& b) {
            w.Key(k);
            if (!b.valid) { w.Null(); return; }
            w.StartObject();
            writeArr("local_t", b.locT, 3);
            w.Key("local_s"); writeNumber(b.locS);
            writeArr("local_r", b.locR, 9);
            writeArr("world_t", b.wrldT, 3);
            w.Key("world_s"); writeNumber(b.wrldS);
            writeArr("world_r", b.wrldR, 9);
            w.EndObject();
        };

        w.Key("frames");
        w.StartArray();
        for (const auto& fr : frames) {
            w.StartObject();
            w.Key("f"); w.Uint64(fr.frameIdx);
            w.Key("dt_ms"); writeNumber(fr.dtMs);
            w.Key("studio_open"); w.Bool(fr.studioOpen);
            w.Key("camera_ready"); w.Bool(fr.cameraReady);
            w.Key("camera_state"); w.Int(fr.cameraState);
            w.Key("preserve_camera"); w.Bool(fr.preserveCamera);
            w.Key("body_present"); w.Bool(fr.playerBody);
            w.Key("body_culled"); w.Bool(fr.bodyCulled);
            w.Key("body_leased"); w.Bool(fr.leasedBody);
            w.Key("separate_arms"); w.Bool(fr.playerArms);
            w.Key("arms_culled"); w.Bool(fr.armsCulled);
            w.Key("sprinting"); w.Bool(fr.sprinting);
            writeArr("cam_pos", fr.camPos, 3);
            writeArr("cam_fwd", fr.camFwd, 3);
            w.Key("actors");
            w.StartArray();
            for (const auto& as : fr.actors) {
                w.StartObject();
                char afid[16]{};
                std::snprintf(afid, sizeof(afid), "0x%08X", as.formID);
                w.Key("form_id"); w.String(afid);
                w.Key("name"); w.String(as.name.c_str());
                w.Key("sex"); w.String(as.sex.c_str());
                w.Key("race"); w.String(as.race.c_str());
                w.Key("meta_enabled"); w.Bool(as.metaEnabled);
                if (as.lightRequested) {
                    w.Key("portrait_lighting"); w.StartObject();
                    w.Key("renderer"); w.String("native_scene_point_lights");
                    w.Key("keep_after_close"); w.Bool(as.lightPinned);
                    w.Key("current_actor_root"); w.Bool(as.lightRootMatches);
                    w.Key("visible_root"); w.Bool(as.lightRootVisible);
                    w.Key("root_radius"); writeNumber(as.lightRootRadius);
                    w.Key("submitted_lamps"); w.Uint(as.lightHandles);
                    w.Key("scene_lamps_at_last_check"); w.Uint(as.activeNativeLights);
                    w.Key("camera_relative_preview"); w.Bool(as.lightInPreview);
                    w.Key("key_fill_rim_world"); w.StartArray();
                    for (const auto& position:as.nativeLampPositions) {
                        if (!position) { w.Null(); continue; }
                        w.StartArray(); w.Double(position->x); w.Double(position->y); w.Double(position->z); w.EndArray();
                    }
                    w.EndArray();
                    w.EndObject();
                }
                w.Key("pack_id"); w.String(as.packId.c_str());
                w.Key("weight"); writeNumber(as.weight);
                w.Key("scale"); writeNumber(as.scale);
                writeArr("pos", as.pos, 3);
                w.Key("angle_z"); writeNumber(as.angleZ);
                w.Key("hkx_state"); w.Int(as.hkxState);
                w.Key("anim_driven"); w.Bool(as.animDriven);
                w.Key("is_synced"); w.Bool(as.isSynced);
                w.Key("sit_sleep"); w.Int(as.sitSleepState);
                if (!as.wornBody.empty())  { w.Key("worn_body");  w.String(as.wornBody.c_str()); }
                if (!as.wornHair.empty())  { w.Key("worn_hair");  w.String(as.wornHair.c_str()); }
                if (!as.rightHand.empty()) { w.Key("right_hand"); w.String(as.rightHand.c_str()); }
                if (!as.leftHand.empty())  { w.Key("left_hand");  w.String(as.leftHand.c_str()); }
                w.Key("head_to_spn2_dist"); writeNumber(as.headToSpn2Dist);
                w.Key("neck_to_spn2_dist"); writeNumber(as.neckToSpn2Dist);
                w.Key("head_to_neck_dist"); writeNumber(as.headToNeckDist);
                w.Key("frame_head_spn2_jump"); writeNumber(as.frameHeadSpn2Jump);
                w.Key("cam_to_head_fwd_deg"); writeNumber(as.camToHeadFwdDeg);
                writeBone("spn1", as.spn1);
                writeBone("spn2", as.spn2);
                writeBone("neck", as.neck);
                writeBone("head", as.head);
                writeBone("l_clav", as.lClav);
                writeBone("r_clav", as.rClav);
                if (as.collarSource) {
                    w.Key("collar_source"); w.String(as.collarSource);
                    w.Key("face_vb_mutated"); w.Uint(as.faceVbMutated);
                    w.Key("face_vb_checked"); w.Bool(as.faceVbChecked);
                    w.Key("face_private_vb"); w.Bool(as.facePrivateVb);
                    w.Key("neck_samples"); w.StartArray();
                    for (const auto& sample : as.neckPoints) {
                        w.StartArray(); w.Uint(sample.index);
                        writeNumber(sample.local.x); writeNumber(sample.local.y); writeNumber(sample.local.z);
                        if (sample.baseError) writeNumber(*sample.baseError); else w.Null();
                        if (sample.drawError) writeNumber(*sample.drawError); else w.Null();
                        w.Uint(sample.region);
                        w.EndArray();
                    }
                    w.EndArray();
                }
                if (as.morphsSampled) {
                    w.Key("morphs");
                    w.StartObject();
                    for (const auto& kv : as.activeMorphs) {
                        w.Key(kv.first.c_str()); writeNumber(kv.second);
                    }
                    w.EndObject();
                }
                if (!as.faceChildren.empty()) {
                    w.Key("face_children");
                    w.StartArray();
                    for (const auto& cg : as.faceChildren) {
                        w.StartObject();
                        w.Key("name"); w.String(cg.name.c_str());
                        w.Key("verts"); w.Uint(cg.vertexCount);
                        w.Key("culled"); w.Bool(cg.appCulled);
                        writeArr("world_bound", cg.bound, 4);
                        char ahex[12]{}, s1hex[16]{}, s2hex[16]{};
                        std::snprintf(ahex, sizeof(ahex), "0x%04X", cg.alphaFlags);
                        std::snprintf(s1hex, sizeof(s1hex), "0x%08X", cg.sf1);
                        std::snprintf(s2hex, sizeof(s2hex), "0x%08X", cg.sf2);
                        w.Key("alpha_flags"); w.String(ahex);
                        w.Key("alpha_thr"); w.Uint(cg.alphaThreshold);
                        w.Key("sf1"); w.String(s1hex);
                        w.Key("sf2"); w.String(s2hex);
                        w.Key("mat_alpha"); writeNumber(cg.matAlpha);
                        w.Key("diffuse_tex"); w.String(cg.diffuseTex.c_str());
                        w.EndObject();
                    }
                    w.EndArray();
                }
                w.EndObject();
            }
            w.EndArray();
            w.EndObject();
        }
        w.EndArray();
        w.EndObject();

        stream.write(sb.GetString(),static_cast<std::streamsize>(sb.GetSize()));
        stream.put('\n'); stream.flush();
        frames.clear();
        return bool(stream);
    }
};

MetaHeadFlightRecorder g_flightRecorder;

// ============================================================================
// Studio frame work runs on the SKSE game thread outside the input dispatcher lock.
// ============================================================================
LARGE_INTEGER                  g_mainQpcFreq{};
LARGE_INTEGER                  g_mainQpcPrev{};
bool                           g_mainQpcInit = false;
std::atomic<bool>              g_activationChanged{false};

void SampleDiagnosticGameplayFrame(bool blockedOrPaused, double rawDt) {
    static metahead::GameplayFrameWindow gameplayFrames;
    static bool samplingLastFrame=false;
    if (!g_log) {
        if (samplingLastFrame) {
            gameplayFrames.sample(false,0,0,0,0);
            samplingLastFrame=false;
        }
        return;
    }
    samplingLastFrame=true;
    auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
    const auto hwnd = renderer ? reinterpret_cast<HWND>(renderer->GetRuntimeData().renderWindows[0].hWnd) : nullptr;
    const bool focusChanged = g_activationChanged.exchange(false,std::memory_order_relaxed);
    const bool playing = !blockedOrPaused && !g_studioOpen.load(std::memory_order_relaxed) &&
        !focusChanged && hwnd && ::GetForegroundWindow()==hwnd;
    auto* player = playing ? RE::PlayerCharacter::GetSingleton() : nullptr;
    const auto cell = reinterpret_cast<std::uintptr_t>(player ? player->GetParentCell() : nullptr);
    const unsigned heads = g_loadedMetaHeadCount.load(std::memory_order_relaxed);
    if (auto window = gameplayFrames.sample(playing, g_epoch.load(std::memory_order_relaxed), cell, heads, rawDt,g_crowdCounters.take()); window) {
        const auto& work=window->work;
        PROCESS_MEMORY_COUNTERS_EX processMemory{};
        const bool hasProcessMemory = K32GetProcessMemoryInfo(GetCurrentProcess(),
            reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&processMemory), sizeof(processMemory)) != FALSE;
        g_log->info("[CrowdFrames] heads={} frames={} seconds={:.2f} avgFPS={:.1f} p95UpperMs={:.1f} maxMs={:.1f} over50ms={} "
            "syncCalls={} mountedHits={} skinComposes={} syncSumMs={:.2f} facePasses={} nativeFaceSumMs={:.2f} pluginFaceSumMs={:.2f} {} "
            "p50UpperMs={:.1f} p99UpperMs={:.1f} processPrivateMiB={}",
            heads, window->frames, window->seconds, window->frames / window->seconds,
            window->p95UpperMs, window->longestMs, window->over50Ms,work.syncs,work.mountedHits,work.skinComposes,
            work.syncNs/1.e6,work.facePasses,work.nativeFaceNs/1.e6,work.pluginFaceNs/1.e6,
            g_fw.DescribeCrowdInCell(player ? player->GetParentCell() : nullptr), window->p50UpperMs, window->p99UpperMs,
            hasProcessMemory ? static_cast<int64_t>(processMemory.PrivateUsage / (1024 * 1024)) : -1);
    }
}

void UpdateStudioOnGameThread() {
    g_fw.PollReceiverBakes();
    if (!g_gameReady.load(std::memory_order_relaxed)) {
        return;
    }

    if (!g_mainQpcInit) {
        QueryPerformanceFrequency(&g_mainQpcFreq);
        QueryPerformanceCounter(&g_mainQpcPrev);
        g_mainQpcInit = true;
    }
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const double rawDt = static_cast<double>(now.QuadPart - g_mainQpcPrev.QuadPart) /
                         static_cast<double>(std::max<LONGLONG>(1, g_mainQpcFreq.QuadPart));
    g_mainQpcPrev = now;
    const float dt = static_cast<float>(std::clamp(rawDt, 1.0 / 500.0, 0.10));

    auto* ui = RE::UI::GetSingleton();
    const std::uint64_t nowMs = GetTickCount64();
    const bool overlayOpen = ui && ui->IsMenuOpen(kStudioOverlayMenu);
    const auto pauseState = metahead::CheckPortraitPause(overlayOpen, ui ? ui->numPausesGame : 0,
        g_studioCam.observedPause, nowMs - g_studioCam.pauseRequestedAt);
    const bool foreignPause = pauseState == metahead::PortraitPause::HandOff;
    const bool systemMenuOpen = IsBlockingSystemMenuOpen(ui) || foreignPause;
    const bool blockedOrPaused = !ui || systemMenuOpen || ui->GameIsPaused() ||
        g_raceMenuGate.isPlayerSuspended(nowMs, false);

    SampleDiagnosticGameplayFrame(blockedOrPaused,rawDt);

    const bool studioActive = g_studioOpen.load(std::memory_order_relaxed);
    if (studioActive) {
        g_cursorMenuOpen.store(ui && ui->IsMenuOpen(RE::CursorMenu::MENU_NAME), std::memory_order_release);

    }
    auto* activePlayer = studioActive ? RE::PlayerCharacter::GetSingleton() : nullptr;
    const auto portraitActor=studioActive ? g_fw.selectedStudioHandle.get() : RE::NiPointer<RE::Actor>{};
    if (studioActive) {
        auto* liveCamera=RE::PlayerCamera::GetSingleton();
        const auto count=g_successfulDraws.load(std::memory_order_acquire);
        const bool drew=g_drawnStudioSession.load(std::memory_order_acquire)==g_fw.studioSession &&
            count!=std::exchange(g_previousDrawCount,count);
        const bool firstDraw=drew && !g_drawWatch.started;
        const bool lostDraw=g_drawWatch.lost(nowMs,drew);
        if (firstDraw) TraceStudio("first_draw");
        if (!liveCamera || !liveCamera->cameraRoot || !liveCamera->currentState ||
            !activePlayer || !activePlayer->Get3D(false) || lostDraw) {
            TraceStudio(lostDraw?"draw_timeout":"scene_lost");
            CloseStudioSessionOnMain(true);
            if (lostDraw) StudioGuardMessage("未能持续绘制工作台，已归还操作。请检查 HUD 模组。",
                "Studio stopped drawing and released controls. Check HUD mods.");
            return;
        }
        const bool pausedHere = pauseState == metahead::PortraitPause::Editing;
        if (pausedHere && !g_studioCam.observedPause) {
            g_studioCam.observedPause = true;
            if (g_log) g_log->info("[StudioPause] acquired session={} menuPauseCount={}", g_studioCam.sessionId, ui->numPausesGame);
        } else if (!systemMenuOpen && pauseState == metahead::PortraitPause::Lost) {
            StudioGuardMessage("MetaHead Studio界面已关闭，游戏未能维持暂停。", "The MetaHead Studio interface closed because its world pause was unavailable.");
            CloseStudioSessionOnMain(true);
            return;
        }
    }
    if (studioActive && (systemMenuOpen || !activePlayer || activePlayer->IsDead() || StudioCombatOrKnockdown(activePlayer) ||
        (metahead_fw::StudioTargetAvailable(portraitActor.get()) && StudioCombatOrKnockdown(portraitActor.get())))) {
        g_wantCloseStudio.store(false, std::memory_order_relaxed);
        g_wantToggleStudio.store(false, std::memory_order_relaxed);
        g_wantOpenStudio.store(false, std::memory_order_relaxed);
        CloseStudioSessionOnMain(systemMenuOpen);
        return;
    }

    const bool doToggle = g_wantToggleStudio.exchange(false, std::memory_order_acq_rel);
    const bool doOpen   = g_wantOpenStudio.exchange(false, std::memory_order_acq_rel);
    const bool doClose  = g_wantCloseStudio.exchange(false, std::memory_order_acq_rel);

    if (doClose || (doToggle && studioActive)) {
        g_openGate={};
        CloseStudioSessionOnMain();
        return;
    }
    const bool lostFocus=g_cancelPendingOpen.exchange(false);
    if (!studioActive && (doToggle || doOpen || g_openGate.waiting)) {
        auto* controls=RE::PlayerControls::GetSingleton();
        const bool held=controls &&
            ((controls->runHandler && controls->runHandler->heldStateActive) ||
             (controls->sprintHandler && controls->sprintHandler->heldStateActive) ||
             (controls->togglePOVHandler && (controls->togglePOVHandler->heldStateActive ||
                                             controls->togglePOVHandler->pressRegistered)));
        const auto action=g_openGate.poll(doToggle || doOpen,blockedOrPaused || (lostFocus && !doToggle && !doOpen),held,nowMs);
        if (action==metahead::StudioOpenGate::Action::timeout) {
            StudioGuardMessage("请松开移动和视角按键后再试。","Release run, sprint and POV before opening Studio.");
        } else if (action==metahead::StudioOpenGate::Action::open) {
            OpenStudioSessionOnMain();
            // The old closed-state snapshot must not run a gameplay scan or a
            // second portrait update in the same frame as the open request.
            return;
        }
    }

    if (g_postMenuResyncDeadlineMs != 0 && nowMs >= g_postMenuResyncDeadlineMs && !systemMenuOpen) {
        g_postMenuResyncDeadlineMs = 0;
        RequestSceneRefresh(true);
    }

    // Inventory and dialogue can dress or rebuild a live actor while the world
    // is paused. Deliver its event there too, but never touch a loading scene.
    if (!studioActive && (!systemMenuOpen || (ui && !ui->IsMenuOpen("Main Menu") && !ui->IsMenuOpen("Loading Menu")))) {
        const auto refresh = g_sceneRefreshFlags.exchange(0,std::memory_order_relaxed);
        if (refresh || (!systemMenuOpen && nowMs >= g_nextMainWatchdogMs)) {
            g_nextMainWatchdogMs = nowMs + 350;
            g_fw.QueueLoadedActors((refresh & 2u) != 0,refresh ? UnifiedFrameworkRuntime::SyncCause::Refresh :
                UnifiedFrameworkRuntime::SyncCause::Watchdog);
            if (const auto swept=metahead::scene_lighting::Sweep(); (swept.released || swept.registered) && g_log)
                g_log->info("[SceneLighting] sweep released={} detached={} lateRegistered={} tracked={}",
                    swept.released,swept.detached,swept.registered,metahead::scene_lighting::Count());
            HairDrawPose::DrainDeferred();
            PrivateHairPartition::DrainDeferred();
            {
                std::lock_guard<std::mutex> lk(g_fw.mtx);
                if (!g_fw.deferredAccessoryRestores.empty()) g_fw.DrainDeferredAccessoryRestoresLocked();
            }
        }
        g_fw.ProcessOneScheduledActor(nowMs);
        FlushPendingNeckNormalBuffers();
    }

    if (g_studioOpen.load(std::memory_order_relaxed)) {
        SuppressWin32CursorOnMainThread(false);
        if (g_studioCam.observedPause && g_drawWatch.started &&
            !g_wantCloseStudio.load(std::memory_order_acquire)) {
            const bool initial=std::exchange(g_studioCam.firstPortraitFrame,false);
            if (initial && !g_cfg.preserveCamera && metahead_fw::StudioTargetAvailable(portraitActor.get())) {
                // A failed/hidden overlay must never cause a forced actor sync.
                // Re-resolve the actor after pause and after a submitted UI draw.
                TraceStudio("sync");
                std::lock_guard lock(g_fw.mtx);
                g_fw.SyncActorLocked(portraitActor.get(),false,"studio_opened");
            }
            if (initial) TraceStudio("portrait");
            g_fw.ProcessStudioFrameOnMain(dt);
            if (!g_wantCloseStudio.load() && g_studioOpen.load()) {
                if (initial && g_cfg.enableStudioExtensions) TraceStudio("extensions");
                if (g_cfg.enableStudioExtensions &&
                    g_extensionSession.Update(g_extensionEvents,g_fw.studioSession,g_fw.selectedStudioActor,g_cfg.preserveCamera) && g_log)
                    g_log->warn("[Extension] event callback disabled");
                if (initial) TraceStudio("ready");
            }
        }
        if (!g_wantCloseStudio.load() && g_studioCam.observedPause && g_studioCam.trackedFid) {
            g_fw.ProcessOneScheduledActor(nowMs,g_studioCam.trackedFid);
        }
        if (g_wantCloseStudio.exchange(false, std::memory_order_acq_rel)) {
            CloseStudioSessionOnMain();
        }
    } else {
        if (!blockedOrPaused) {
            g_fw.SampleGameplayHairOnMain(nowMs);
            if (g_fw.hasPinnedLights.load(std::memory_order_relaxed)) {
                std::lock_guard lock(g_fw.mtx);
                if (metahead::portrait::NextGameplayLightFrame(g_fw.lastGameplayLightFrame,
                    metahead::scene_lighting::GraphicsStateFrameCount())) g_fw.UpdateStudioPortraitLightsLocked();
            }
        }
    }

    g_flightRecorder.TickOnMain(rawDt, systemMenuOpen);
}

// Only handle C++ exceptions at the SKSE boundary. Do not mask native faults.
// Drop stale preview inputs instead of committing partially processed UI commands.
void AbortStudioFrame() noexcept {
    const bool active=g_studioOpen.exchange(false) || g_studioCam.sessionActive;
    if (!active) return;
    TraceStudio("frame_exception");
    g_openGate={};
    g_extensionSession={};
    g_wantCloseStudio.store(false);
    g_wantToggleStudio.store(false);
    g_wantOpenStudio.store(false);
    g_imguiWantTextInput.store(false);
    g_uiBridge.SetHotkeyCaptureFromRender(false);
    try { g_studioCam.EndSessionOnMain(true); } catch (...) {
        g_studioCam.previewCamera.models.Restore();
    }
    try {
        std::lock_guard lock(g_fw.mtx);
        g_fw.pendingStudioHead.reset();
        g_fw.EndOriginalPreviewLocked();
        g_fw.UpdateStudioPortraitLightsLocked();
    } catch (...) {}
    try { StudioGuardMessage("工作台初始化或编辑中断，已结束预览。", "Studio could not continue. Preview closed."); }
    catch (...) {}
}

void RequestStudioGameFrame() {
    if (!g_gameReady.load(std::memory_order_acquire) || !g_tasks) return;
    const auto epoch = g_epoch.load();
    try {
        g_studioFrames.Request([](auto task) { g_tasks->AddTask(std::move(task)); }, [epoch] {
            if (g_epoch.load()!=epoch || !g_gameReady.load()) return;
            try { UpdateStudioOnGameThread(); }
            catch (...) {
                AbortStudioFrame();
                if (g_log) g_log->error("[Studio] game-thread C++ exception");
            }
        });
    } catch (...) {
        // The queue ticket was released. Retry on the next poll.
        if (g_studioOpen.load()) g_wantCloseStudio.store(true);
    }
}

// Called once for the selected HUD/cursor draw. Actor and camera access stays on the SKSE game thread.
void RequestPresentedStudioFrame() {
    if (!g_studioOpen.load(std::memory_order_acquire)) return;
    g_studioFrames.Presented(GetTickCount64());
    RequestStudioGameFrame();
}

// ============================================================================
// Render from the game's HUD and cursor menus with the current UI render target.
// ============================================================================
ImGuiContext*                g_imguiCtx = nullptr;
bool                         g_imguiReady = false;
LARGE_INTEGER                g_renderQpcFreq{};
LARGE_INTEGER                g_renderQpcPrev{};
metahead_ui::LuxuryUiSession g_uiSession{};

bool                         g_studioCursorInitialized = false;
metahead_ui::StudioPointer   g_studioPointer;
metahead_ui::StudioPresentation g_studioPresentation;

metahead::GameplayFrameWindow g_studioFrameWindow{2.0};
double                       g_studioDrawMs = 0.;
std::uint64_t                g_windowStartMainFrames = 0;
bool                         g_wasAppFocused = true;

bool EnsureImGuiInitializedOnRenderThread(ID3D11Device* dev, ID3D11DeviceContext* ctx, UINT uiHeight) {
    static ID3D11Device* boundDevice=nullptr;
    static ID3D11DeviceContext* boundContext=nullptr;
    if (g_imguiReady && g_imguiCtx) return dev==boundDevice && ctx==boundContext;
    if (!dev || !ctx) return false;

    QueryPerformanceFrequency(&g_renderQpcFreq);
    QueryPerformanceCounter(&g_renderQpcPrev);

    ImGuiContext* prevCtx = ImGui::GetCurrentContext();
    g_imguiCtx = ImGui::CreateContext();
    ImGui::SetCurrentContext(g_imguiCtx);

    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.MouseDrawCursor = false; // Crisp custom champagne-gold vector cursor!
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;

    const float initScale = (g_cfg.uiScaleOverride > 0.50f)
        ? std::clamp(g_cfg.uiScaleOverride, 0.75f, 2.50f)
        : std::clamp(static_cast<float>(std::max<UINT>(720u, uiHeight)) / 1080.0f, 0.80f, 2.25f);
    metahead_ui::ApplyLuxuryAtelierStyle(ImGui::GetStyle(), initScale);
    const bool fontLoaded = metahead_ui::LoadLuxuryChineseFonts(io, g_uiSession, initScale, ReadVirtualAssetBytes);

    if (!ImGui_ImplDX11_Init(dev, ctx)) {
        ImGui::DestroyContext(g_imguiCtx);
        g_imguiCtx = nullptr;
        ImGui::SetCurrentContext(prevCtx);
        return false;
    }

    boundDevice=dev;
    boundContext=ctx;
    g_imguiReady = true;
    ImGui::SetCurrentContext(prevCtx);
    if (g_log) {
        g_log->info("MetaHead Studio Luxury D3D11 RenderUI initialized (Chinese fonts={}, bakeScale={:.3f}, uiHeight={}, DX12SwapChain/HDR10/FSR3 compatible)",
                    fontLoaded, initScale, uiHeight);
    }
    return true;
}

metahead_fw::MicroSpinLock g_wndProcHookLock;
std::atomic<WNDPROC>       g_origSkyrimWndProc{ nullptr };
std::atomic<HWND>          g_hookedSkyrimHwnd{ nullptr };

LRESULT CALLBACK HookedSkyrimWndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    if (uMsg==WM_ACTIVATEAPP) {
        g_activationChanged.store(true,std::memory_order_relaxed);
        if (!wParam) g_cancelPendingOpen.store(true);
    }
    if (g_studioOpen.load(std::memory_order_relaxed)) {
        if (uMsg == WM_KILLFOCUS) {
            RE::BSSpinLockGuard lk(g_inputBridge.lock);
            g_inputBridge.ResetUnlocked();
            g_pointerEpoch.fetch_add(1, std::memory_order_release);
        }
        if (uMsg == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT) {
            ::SetCursor(nullptr);
            return TRUE;
        }
    }
    WNDPROC orig = g_origSkyrimWndProc.load(std::memory_order_acquire);
    return orig ? ::CallWindowProcW(orig, hWnd, uMsg, wParam, lParam)
                : ::DefWindowProcW(hWnd, uMsg, wParam, lParam);
}

void EnsureStudioWndProcHookInstalled(HWND hwnd) noexcept {
    if (!hwnd || g_hookedSkyrimHwnd.load(std::memory_order_acquire) == hwnd) return;
    metahead_fw::MicroSpinLockGuard lk(g_wndProcHookLock);
    if (g_hookedSkyrimHwnd.load(std::memory_order_relaxed) == hwnd) return;
    WNDPROC cur = reinterpret_cast<WNDPROC>(::GetWindowLongPtrW(hwnd, GWLP_WNDPROC));
    if (!cur || cur == HookedSkyrimWndProc) {
        g_hookedSkyrimHwnd.store(hwnd, std::memory_order_release);
        return;
    }
    // Store `g_origSkyrimWndProc` BEFORE `SetWindowLongPtrW` so an incoming message on another thread
    // NEVER observes `HookedSkyrimWndProc` active while `g_origSkyrimWndProc == nullptr`!
    g_origSkyrimWndProc.store(cur, std::memory_order_release);
    WNDPROC prev = reinterpret_cast<WNDPROC>(
        ::SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(HookedSkyrimWndProc)));
    if (prev && prev != HookedSkyrimWndProc) {
        g_origSkyrimWndProc.store(prev, std::memory_order_release);
    }
    g_hookedSkyrimHwnd.store(hwnd, std::memory_order_release);
}

void PreWarmStudioImGuiAtlasOnce() {
    static bool s_prewarmed = false;
    if (s_prewarmed) return;
    auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
    if (!renderer) return;
    auto& rdata = renderer->GetRuntimeData();
    auto* dev = reinterpret_cast<ID3D11Device*>(rdata.forwarder);
    auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(rdata.context);
    HWND hwnd = reinterpret_cast<HWND>(rdata.renderWindows[0].hWnd);
    if (!dev || !ctx) return;
    if (hwnd) EnsureStudioWndProcHookInstalled(hwnd);
    const UINT uiH = static_cast<UINT>(std::max<std::int32_t>(720, rdata.renderWindows[0].windowHeight));
    if (EnsureImGuiInitializedOnRenderThread(dev, ctx, uiH) && g_imguiCtx) {
        ImGuiContext* prev = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(g_imguiCtx);
        ImGui_ImplDX11_NewFrame(); // Builds D3D11 CJK font atlas once at game boot so opening Studio in-game has 0ms stall!
        ImGui::SetCurrentContext(prev);
        s_prewarmed = true;
    }
}

using CursorMenuPostDisplayFn = void (*)(RE::IMenu*);
REL::Relocation<CursorMenuPostDisplayFn> g_origCursorMenuPostDisplay;
REL::Relocation<CursorMenuPostDisplayFn> g_origHudMenuPostDisplay;

void RenderStudioImGuiOverlay(bool cursorPass) {
    if (!g_studioOpen.load(std::memory_order_acquire)) {
        g_studioCursorInitialized = false;
        return;
    }

    auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
    if (!renderer) return;
    auto& rdata = renderer->GetRuntimeData();
    auto* dev = reinterpret_cast<ID3D11Device*>(rdata.forwarder);
    auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(rdata.context);
    HWND hwnd = reinterpret_cast<HWND>(rdata.renderWindows[0].hWnd);
    if (!dev || !ctx) return;

    // Obtain the active D3D11 UI render target (`OpenShaders` `uiTexture` or Skyrim `kFRAMEBUFFER`)
    std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> originalTargets{};
    std::array<ComPtr<ID3D11RenderTargetView>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> heldTargets;
    ComPtr<ID3D11DepthStencilView> prevDsv;
    ID3D11RenderTargetView* targetRtv = nullptr;
    ComPtr<ID3D11RenderTargetView> retainedFallback;
    {
        RendererLockGuard renderLock(renderer);
        ctx->OMGetRenderTargets(static_cast<UINT>(originalTargets.size()), originalTargets.data(), &prevDsv);
        for (std::size_t i = 0; i < originalTargets.size(); ++i) heldTargets[i].Attach(originalTargets[i]);

        targetRtv = originalTargets.front();
        if (!targetRtv) {
            targetRtv = reinterpret_cast<ID3D11RenderTargetView*>(
                rdata.renderTargets[RE::RENDER_TARGETS::kFRAMEBUFFER].RTV);
        }
        if (!targetRtv) {
            targetRtv = reinterpret_cast<ID3D11RenderTargetView*>(rdata.renderWindows[0].renderView);
        }
        if (!originalTargets.front()) retainedFallback=targetRtv;
    }
    if (!targetRtv) return;

    auto* chain = reinterpret_cast<IDXGISwapChain*>(rdata.renderWindows[0].swapChain);
    std::optional<std::uint32_t> present = metahead::scene_lighting::GraphicsStateFrameCount();
    const bool syncCounter = present.has_value();
    if (!syncCounter) {
        UINT count{};
        if (chain && chain->GetLastPresentCount(&count) == S_OK) present = count;
    }
    if (!g_studioPresentation.begin(g_pointerEpoch.load(std::memory_order_acquire),
                                    reinterpret_cast<std::uintptr_t>(chain), present, cursorPass,
                                    GetTickCount64(), syncCounter)) return;
    RequestPresentedStudioFrame();

    UINT uiWidth  = static_cast<UINT>(std::max<std::int32_t>(1, rdata.renderWindows[0].windowWidth));
    UINT uiHeight = static_cast<UINT>(std::max<std::int32_t>(1, rdata.renderWindows[0].windowHeight));
    ComPtr<ID3D11Texture2D> targetTex2D;
    {
        ComPtr<ID3D11Resource> res;
        targetRtv->GetResource(&res);
        if (res && SUCCEEDED(res.As(&targetTex2D)) && targetTex2D) {
            D3D11_TEXTURE2D_DESC td{};
            targetTex2D->GetDesc(&td);
            if (td.Width > 0 && td.Height > 0) {
                uiWidth = td.Width;
                uiHeight = td.Height;
            }
        }
    }

    // RaceMenu Portraits-style Live 3D Stage Portrait Capture BEFORE ImGui draws any Studio panels!
    {
        std::optional<PortraitRequest> pending;
        {
            metahead_fw::MicroSpinLockGuard guard(g_portraitReqLock);
            pending=std::exchange(g_pendingPortrait,std::nullopt);
        }
        if (pending) {
            PortraitResult result{std::move(*pending),{}};
            ComPtr<ID3D11Texture2D> winBackBuf;
            if (auto* winRtv = reinterpret_cast<ID3D11RenderTargetView*>(rdata.renderWindows[0].renderView)) {
                ComPtr<ID3D11Resource> wRes;
                winRtv->GetResource(&wRes);
                if (wRes) (void)wRes.As(&winBackBuf);
            }
            struct SceneCand { ID3D11Texture2D* tex; const char* tag; };
            const std::array<SceneCand, 4> cands = {{
                {winBackBuf.Get(),"renderWindow0"},
                {reinterpret_cast<ID3D11Texture2D*>(rdata.renderTargets[RE::RENDER_TARGETS::kFRAMEBUFFER].texture),"kFRAMEBUFFER"},
                {reinterpret_cast<ID3D11Texture2D*>(rdata.renderTargets[RE::RENDER_TARGETS::kMAIN].texture),"kMAIN"},
                {reinterpret_cast<ID3D11Texture2D*>(rdata.renderTargets[RE::RENDER_TARGETS::kMAIN_COPY].texture),"kMAIN_COPY"}
            }};
            bool capturedOk = false;
            const char* usedTag = "none";
            {
                RendererLockGuard renderLock(renderer);
                for (std::size_t ci = 0; ci < cands.size(); ++ci) {
                    ID3D11Texture2D* ct = cands[ci].tex;
                    if (!ct) continue;
                    bool dup = false;
                    for (std::size_t prev = 0; prev < ci; ++prev) {
                        if (cands[prev].tex == ct) { dup = true; break; }
                    }
                    if (dup) continue;
                    if (metahead_fw::ReadStagePortrait(dev,ctx,ct,result.request.stageCenter,result.image)) {
                        capturedOk = true;
                        usedTag = cands[ci].tag;
                        break;
                    }
                }
            }
            if (g_log) g_log->info("[Portrait] actor={:08X} pack='{}' sharpSource={} read={} size={}",
                result.request.actor,result.request.pack,usedTag,capturedOk,result.image.dimension);
            metahead_fw::MicroSpinLockGuard guard(g_portraitReqLock);
            g_completedPortrait=std::move(result);
        }
    }

    if (!EnsureImGuiInitializedOnRenderThread(dev, ctx, uiHeight)) {
        return;
    }

    ImGuiContext* prevImGuiCtx = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(g_imguiCtx);
    ImGuiIO& io = ImGui::GetIO();

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const double dt = static_cast<double>(now.QuadPart - g_renderQpcPrev.QuadPart) /
                      static_cast<double>(std::max<LONGLONG>(1, g_renderQpcFreq.QuadPart));
    g_renderQpcPrev = now;
    io.DeltaTime = static_cast<float>(std::clamp(dt, 1.0 / 1000.0, 0.25));
    io.DisplaySize = ImVec2(static_cast<float>(uiWidth), static_cast<float>(uiHeight));

    // Hybrid OS (`GetCursorPos` + DPI/Upscale ratio) + DirectInput (`MouseMoveEvent`) + Gamepad Cursor Tracking
    const bool isFocused = (!hwnd || GetForegroundWindow() == hwnd);
    if (!isFocused && g_wasAppFocused) {
        io.AddFocusEvent(false);
        io.AddMouseButtonEvent(0, false);
        io.AddMouseButtonEvent(1, false);
        io.AddMouseButtonEvent(2, false);
    } else if (isFocused && !g_wasAppFocused) {
        io.AddFocusEvent(true);
    }
    const bool refocused = isFocused && !g_wasAppFocused;
    g_wasAppFocused = isFocused;

    float scaleX = 1.0f;
    float scaleY = 1.0f;
    RECT clientRect{};
    if (hwnd && GetClientRect(hwnd, &clientRect) && clientRect.right > 0 && clientRect.bottom > 0) {
        scaleX = io.DisplaySize.x / static_cast<float>(clientRect.right);
        scaleY = io.DisplaySize.y / static_cast<float>(clientRect.bottom);
    }

    auto toUI = [&](POINT pt, ImVec2& out) {
        if (!hwnd || !isFocused || !ScreenToClient(hwnd, &pt)) return false;
        out.x = std::clamp(static_cast<float>(pt.x) * scaleX, 0.0f, io.DisplaySize.x - 1.0f);
        out.y = std::clamp(static_cast<float>(pt.y) * scaleY, 0.0f, io.DisplaySize.y - 1.0f);
        return true;
    };
    POINT screen{};
    ImVec2 osScaled{};
    const bool haveOsPos = isFocused && GetCursorPos(&screen) && toUI(screen, osScaled);

    static std::uint64_t renderEpoch = 0;
    static unsigned reportedLeftPresses = 0;
    const auto epoch = g_pointerEpoch.load(std::memory_order_acquire);
    const bool newPointerSession = !g_studioCursorInitialized || refocused || epoch != renderEpoch;
    if (newPointerSession) {
        metahead_ui::ResetStudioPointerInput();
        io.AddFocusEvent(isFocused);
        renderEpoch = epoch;
        reportedLeftPresses = 0;
        g_studioCursorInitialized = true;
        g_studioFrameWindow = metahead::GameplayFrameWindow{2.0};
        g_studioDrawMs = 0.;
        g_windowStartMainFrames = g_studioMainFrames.load(std::memory_order_relaxed);
        if (hwnd) {
            EnsureStudioWndProcHookInstalled(hwnd);
            ::SetCursor(nullptr);
        }
        // Never call `SetCursorPos` from the render thread (avoids synthesizing `WM_SETCURSOR` / Windows busy spinner under game cursor!)
        g_studioPointer.open(io.DisplaySize, haveOsPos, osScaled);
    }
    if (hwnd && isFocused) {
        ::SetCursor(nullptr);
    }

    float rawDX = 0.0f;
    float rawDY = 0.0f;
    bool rawTravel = false;
    std::vector<StudioInputBridge::ButtonEdge> buttons;
    std::uint32_t buttonsMask = 0;
    float padLX = 0.0f, padLY = 0.0f, padRX = 0.0f, padRY = 0.0f;
    float padTrigZoom = 0.0f;
    int   padTabDelta = 0;
    int   padStepDelta = 0;
    bool  padResetHovered = false;
    bool  padToggleDragMode = false;
    bool  padCycleCamPreset = false;
    bool  padHoldCmp = false, drawPadPointer=false;
    static StudioWindowsPad windowsPad;
    if (newPointerSession || !isFocused) windowsPad={};
    const auto padNow=GetTickCount64();
    const auto windowsState=isFocused ? windowsPad.read(padNow) : std::nullopt;
    {
        RE::BSSpinLockGuard lk(g_inputBridge.lock);
        if (!isFocused) g_inputBridge.ResetUnlocked();
        auto& b=g_inputBridge;
        if (isFocused && (!b.nativePadAt || padNow-b.nativePadAt>=220)) {
            if (windowsState) {
                const auto& p=*windowsState;
                const auto axis=[](short v){ return metahead::StudioPadButtons::axis(float(v)/32767.f,.23f); };
                const auto trigger=[](unsigned char v){return v>30 ? float(v-30)/225.f : 0.f;};
                if (p.buttons || axis(p.thumbLX) || axis(p.thumbLY) || axis(p.thumbRX) || axis(p.thumbRY) ||
                    trigger(p.leftTrigger) || trigger(p.rightTrigger)) { b.padCursor=true; b.rawPadActive=true; }
                if (b.rawPadActive) {
                    b.padButtons.sample(p.buttons,padNow,ApplyStudioPadButton);
                    b.stickLX=axis(p.thumbLX); b.stickLY=axis(p.thumbLY);
                    b.stickRX=axis(p.thumbRX); b.stickRY=axis(p.thumbRY);
                    b.triggerZoomLeft=trigger(p.leftTrigger); b.triggerZoomRight=trigger(p.rightTrigger);
                }
            } else if (b.rawPadActive) {
                b.padButtons.sample(0,padNow,ApplyStudioPadButton);
                b.stickLX=b.stickLY=b.stickRX=b.stickRY=b.triggerZoomLeft=b.triggerZoomRight=0;
                b.rawPadActive=false;
            }
        }
        drawPadPointer=b.padCursor;
        rawTravel = std::exchange(g_inputBridge.sawMouseTravel, false);
        rawDX = g_inputBridge.rawMouseDeltaX;
        rawDY = g_inputBridge.rawMouseDeltaY;
        g_inputBridge.rawMouseDeltaX = 0.0f;
        g_inputBridge.rawMouseDeltaY = 0.0f;

        padLX = g_inputBridge.stickLX;
        padLY = g_inputBridge.stickLY;
        padRX = g_inputBridge.stickRX;
        padRY = g_inputBridge.stickRY;
        padTrigZoom = g_inputBridge.triggerZoomLeft - g_inputBridge.triggerZoomRight;
        padTabDelta = g_inputBridge.tabCycleDelta;
        g_inputBridge.tabCycleDelta = 0;
        padStepDelta = g_inputBridge.padStepDelta;
        g_inputBridge.padStepDelta = 0;
        padResetHovered = g_inputBridge.padResetHovered;
        g_inputBridge.padResetHovered = false;
        padToggleDragMode = g_inputBridge.padToggleDragMode;
        g_inputBridge.padToggleDragMode = false;
        padCycleCamPreset = g_inputBridge.padCycleCameraPreset;
        g_inputBridge.padCycleCameraPreset = false;
        padHoldCmp = g_inputBridge.padHoldCompare;

        buttons.swap(g_inputBridge.mouseBtnEvents);
        buttonsMask = g_inputBridge.mouseButtonsMask;

        io.AddKeyEvent(ImGuiMod_Shift, g_inputBridge.shiftHeld);
        io.AddKeyEvent(ImGuiMod_Ctrl,  g_inputBridge.ctrlHeld);
        io.AddKeyEvent(ImGuiMod_Alt,   g_inputBridge.altHeld);
        for (const auto& [k, down] : g_inputBridge.keyEvents) {
            io.AddKeyEvent(k, down);
        }
        g_inputBridge.keyEvents.clear();

        for (std::uint32_t ch : g_inputBridge.charQueue) {
            io.AddInputCharacter(ch);
        }
        g_inputBridge.charQueue.clear();
    }

    if (padTabDelta != 0) {
        g_uiSession.pendingTabDelta += padTabDelta;
    }
    if (padStepDelta != 0) {
        g_uiSession.pendingPadStepDelta += padStepDelta;
    }
    if (padResetHovered) {
        g_uiSession.pendingPadResetHovered = true;
    }
    if (padToggleDragMode) {
        g_uiSession.pendingPadToggleDragMode = true;
    }
    if (padCycleCamPreset) {
        g_uiSession.pendingPadCycleCameraPreset = true;
    }
    g_uiSession.padHoldCompare = padHoldCmp;

    const auto frameSnapshot = g_uiBridge.ReadSnapshotPtrForRender();
    if (std::abs(padRX) > 1e-3f || std::abs(padRY) > 1e-3f) {
        if (!frameSnapshot || frameSnapshot->leftDragTurnsHead) {
            g_uiBridge.AccumulateHeadPoseDragFromRender(
                padRX * 1.95f * io.DeltaTime,
                padRY * 1.35f * io.DeltaTime
            );
        } else {
            g_uiBridge.AccumulateCameraDragFromRender(
                 padRX * 2.15f * io.DeltaTime,
                -padRY * 1.45f * io.DeltaTime,
                0.0f, 0.0f, 0.0f
            );
        }
    }
    if (std::abs(padTrigZoom) > 1e-3f) {
        g_uiBridge.AccumulateCameraDragFromRender(
            0.0f, 0.0f, padTrigZoom * 42.0f * io.DeltaTime, 0.0f, 0.0f
        );
    }

    const float curScale = std::max(0.80f, g_uiSession.uiScale);
    auto& pointer = g_studioPointer;
    ImVec2 rawSum{rawDX, rawDY};
    for (const auto& edge : buttons) { rawSum.x += edge.dx; rawSum.y += edge.dy; }
    const bool mouseOwnsScreen=haveOsPos && !drawPadPointer;
    pointer.begin(io.DisplaySize, rawTravel, mouseOwnsScreen, osScaled, io.DeltaTime,
                  {rawSum.x * scaleX, rawSum.y * scaleY});
    for (const auto& edge : buttons) {
        ImVec2 at{};
        const bool havePoint = edge.haveScreen && toUI(edge.screen, at);
        pointer.submit({edge.dx * scaleX, edge.dy * scaleY}, havePoint, at, edge.button, edge.down, edge.wheel);
    }
    if (buttons.size() == 64) {
        for (int i = 0; i < 5; ++i) io.AddMouseButtonEvent(i, (buttonsMask & (1u << i)) != 0);
    }
    pointer.mouse({rawDX * scaleX, rawDY * scaleY}, mouseOwnsScreen, osScaled);
    if (std::abs(padLX) > 1e-3f || std::abs(padLY) > 1e-3f) {
        const float mag = std::clamp(std::hypot(padLX, padLY), 0.0f, 1.0f);
        const float padSpeed = (320.0f + 620.0f * std::pow(mag, 1.60f)) * curScale * io.DeltaTime;
        pointer.travel(padLX * padSpeed, -padLY * padSpeed);
    }
    const auto coord = [](float p, float extent) {
        return static_cast<std::uint64_t>(std::clamp(p/std::max(1.f,extent),0.f,1.f)*65535.f);
    };
    g_cursorPacket.store((epoch << 32) | (coord(pointer.pos.y,io.DisplaySize.y) << 16) |
        coord(pointer.pos.x,io.DisplaySize.x),std::memory_order_release);
    io.AddMousePosEvent(pointer.pos.x, pointer.pos.y);

    ImGui_ImplDX11_NewFrame();
    if (io.Fonts->TexID == 0) {
        static bool s_loggedFontFail = false;
        if (!s_loggedFontFail && g_log) {
            s_loggedFontFail = true;
            g_log->error("MetaHead Studio D3D11 font atlas texture creation failed (atlas={}x{}) — closing Studio cleanly instead of crashing!",
                         io.Fonts->TexWidth, io.Fonts->TexHeight);
        }
        g_wantCloseStudio.store(true, std::memory_order_release);
        ImGui::SetCurrentContext(prevImGuiCtx);
        return;
    }
    ImGui::NewFrame();
    if (const auto* notice = g_pendingStudioNotice.exchange(nullptr, std::memory_order_acq_rel))
        g_uiSession.SetToast(notice);
    if (g_uiSession.fontBody) ImGui::PushFont(g_uiSession.fontBody);
    // ANTI-CRASH: never let a C++ exception (e.g. std::bad_alloc from a string/vector in the UI) unwind
    // through the engine's render hook. Recover ImGui's begin/end stacks, close the Studio cleanly, log once.
    bool uiFaulted = false;
    try {
        metahead_ui::DrawLuxuryStudioAtelier(
            io.DisplaySize.x,
            io.DisplaySize.y,
            g_uiSession,
            g_uiBridge,
            GetUserPresetDirectory(),
            g_cfg.uiScaleOverride,frameSnapshot
        );
        if (drawPadPointer && isFocused) {
            // Gamepad mode can hide the native cursor movie. Mark the exact ImGui hit point.
            auto* fg=ImGui::GetForegroundDrawList();
            fg->AddCircle(pointer.pos,8.f*curScale,IM_COL32(22,20,17,245),20,3.f*curScale);
            fg->AddCircle(pointer.pos,8.f*curScale,IM_COL32(249,231,198,255),20,1.5f*curScale);
        }
        g_studioEnglish.store(g_uiSession.langEn, std::memory_order_relaxed);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            const bool stage = g_uiSession.stageDragButton == 0;
            const unsigned bit = stage ? 1u : 2u;
            if (!(reportedLeftPresses & bit) && g_log) {
                reportedLeftPresses |= bit;
                g_log->info("[StudioPointer] leftPress={} x={:.0f} y={:.0f} display={:.0f}x{:.0f} mode={} hairFit={} actor={:08X} session={}",
                    stage ? "stage" : "ui", io.MousePos.x, io.MousePos.y, io.DisplaySize.x, io.DisplaySize.y,
                    !frameSnapshot || frameSnapshot->leftDragTurnsHead ? "head" : "camera", g_uiSession.hairViewportDragMode,
                    frameSnapshot ? frameSnapshot->activeFid : 0u, frameSnapshot ? frameSnapshot->studioSession : 0u);
            }
        }
    } catch (const std::exception& ex) {
        uiFaulted = true;
        static bool s_loggedUiEx = false;
        if (!s_loggedUiEx && g_log) {
            s_loggedUiEx = true;
            g_log->error("MetaHead Studio UI raised an exception on the render thread ('{}') — closing Studio safely.", ex.what());
        }
    } catch (...) {
        uiFaulted = true;
        static bool s_loggedUiUnknown = false;
        if (!s_loggedUiUnknown && g_log) {
            s_loggedUiUnknown = true;
            g_log->error("MetaHead Studio UI raised an unknown exception on the render thread — closing Studio safely.");
        }
    }
    if (uiFaulted) {
        ImGui::ErrorCheckEndFrameRecover(nullptr);
        if (ImGuiContext* gctx = ImGui::GetCurrentContext(); gctx && gctx->FontStack.Size > 0) {
            ImGui::PopFont();
        }
        g_wantCloseStudio.store(true, std::memory_order_release);
    } else if (g_uiSession.fontBody) {
        ImGui::PopFont();
    }
    g_imguiWantTextInput.store(io.WantTextInput, std::memory_order_relaxed);
    g_imguiPopupOpen.store(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId), std::memory_order_relaxed);
    metahead::StudioDrawReceipt receipt;
    if (!uiFaulted) receipt.append();
    ImGui::Render();

    // Bind UI RTV without depth-stencil so 2D Atelier glass & vector cursor never clip against scene depth
    {
        RendererLockGuard renderLock(renderer);
        UINT targetCount = static_cast<UINT>(originalTargets.size());
        while (targetCount && !originalTargets[targetCount-1]) --targetCount;
        struct RestoreTargets {
            ID3D11DeviceContext* ctx;
            UINT count;
            ID3D11RenderTargetView* const* targets;
            ID3D11DepthStencilView* depth;
            ~RestoreTargets() { ctx->OMSetRenderTargets(count,targets,depth); }
        } restore{ctx,targetCount,originalTargets.data(),prevDsv.Get()};
        ctx->OMSetRenderTargets(1, &targetRtv, nullptr);
        // The ImGui DX11 backend sets its UI viewport and restores the complete viewport array.
        SavedStudioShaderStage<ID3D11HullShader> hull(ctx, &ID3D11DeviceContext::HSGetShader, &ID3D11DeviceContext::HSSetShader);
        SavedStudioShaderStage<ID3D11DomainShader> domain(ctx, &ID3D11DeviceContext::DSGetShader, &ID3D11DeviceContext::DSSetShader);
        SavedStudioShaderStage<ID3D11ComputeShader> compute(ctx, &ID3D11DeviceContext::CSGetShader, &ID3D11DeviceContext::CSSetShader);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    }
    if (receipt.submitted && frameSnapshot && ImGui::GetDrawData() && ImGui::GetDrawData()->TotalVtxCount>0) {
        g_drawnStudioSession.store(frameSnapshot->studioSession, std::memory_order_release);
        g_successfulDraws.fetch_add(1,std::memory_order_release);
    }

    ImGui::SetCurrentContext(prevImGuiCtx);
    LARGE_INTEGER drawEnd{};
    QueryPerformanceCounter(&drawEnd);
    if (isFocused && !newPointerSession) {
        g_studioDrawMs += 1000. * static_cast<double>(drawEnd.QuadPart - now.QuadPart) /
                          static_cast<double>(std::max<LONGLONG>(1, g_renderQpcFreq.QuadPart));
    }
    if (const auto window = g_studioFrameWindow.sample(isFocused, epoch, 1, 0, dt)) {
        const auto mainFrames = g_studioMainFrames.load(std::memory_order_relaxed);
        if (g_log) g_log->info("[StudioFrames] frames={} p95Ms={:.1f} overlayCpuMeanMs={:.2f} mouse={} seconds={:.3f} maxMs={:.1f} over50ms={} gameThreadUpdates={}",
            window->frames, window->p95UpperMs, g_studioDrawMs / window->frames,
            pointer.relative ? "relative" : "absolute", window->seconds, window->longestMs,
            window->over50Ms, mainFrames - g_windowStartMainFrames);
        g_studioDrawMs = 0.;
        g_windowStartMainFrames = mainFrames;
    }
}

// Prewarm, input conversion and atlas upload also run inside the hook.
// If a backend throws, never resume a partially constructed ImGui frame.
template<class Work>
void GuardStudioRender(Work work) noexcept {
    if (g_renderSuspended.load()) return;
    auto* previous=ImGui::GetCurrentContext();
    try { work(); }
    catch (...) {
        g_renderSuspended.store(true);
        ImGui::SetCurrentContext(previous);
        if (g_studioOpen.load()) g_wantCloseStudio.store(true);
        if (g_log) g_log->error("[Studio] render C++ exception");
    }
}

void HookedCursorMenuPostDisplay(RE::IMenu* a_menu) {
    if (!g_gameReady.load(std::memory_order_acquire)) {
        g_origCursorMenuPostDisplay(a_menu);
        return;
    }
    FlushPendingNeckNormalBuffers();
    if (g_studioOpen.load(std::memory_order_acquire) && a_menu) {
        GuardStudioRender([]{ RenderStudioImGuiOverlay(true); });
        // Draw the cursor movie supplied by the active load order above the Studio panels.
    }
    g_origCursorMenuPostDisplay(a_menu);
}

void HookedHudMenuPostDisplay(RE::IMenu* menu) {
    g_origHudMenuPostDisplay(menu);
    if (!g_gameReady.load(std::memory_order_acquire)) return;
    FlushPendingNeckNormalBuffers();
    GuardStudioRender([]{ PreWarmStudioImGuiAtlasOnce(); });
    if (!g_studioOpen.load(std::memory_order_acquire)) {
        g_studioCursorInitialized = false;
        return;
    }
    const bool cursorVisible = g_cursorMenuOpen.load(std::memory_order_acquire);
    if (cursorVisible) {
        auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
        auto* chain = renderer ? reinterpret_cast<IDXGISwapChain*>(renderer->GetRuntimeData().renderWindows[0].swapChain) : nullptr;
        std::optional<std::uint32_t> frame = metahead::scene_lighting::GraphicsStateFrameCount();
        if (!frame && chain) {
            UINT count{};
            if (chain->GetLastPresentCount(&count) == S_OK) frame = count;
        }
        if (g_studioPresentation.deferHudToCursor(
                g_pointerEpoch.load(std::memory_order_acquire),
                reinterpret_cast<std::uintptr_t>(chain), frame, true))
        {
            return;
        }
    }
    GuardStudioRender([]{ RenderStudioImGuiOverlay(false); });
}

class StudioInputSink final : public RE::BSTEventSink<RE::InputEvent*> {
public:
    RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* events,
                                          RE::BSTEventSource<RE::InputEvent*>*) override {
        const bool consumed = ConsumeStudioInput(events);
        if (g_studioFrames.NeedsInputFrame(g_studioOpen.load(std::memory_order_acquire), GetTickCount64()))
            RequestStudioGameFrame();
        return consumed ? RE::BSEventNotifyControl::kStop : RE::BSEventNotifyControl::kContinue;
    }
};

StudioInputSink g_studioInputSink;
bool g_studioInputRegistered = false;

bool RegisterStudioInput() {
    if (g_studioInputRegistered) return true;
    if (auto* input = RE::BSInputDeviceManager::GetSingleton()) {
        input->PrependEventSink(&g_studioInputSink);
        g_studioInputRegistered = true;
        if (g_log) g_log->info("[Startup] Registered priority input and game-thread frame delivery.");
    }
    return g_studioInputRegistered;
}

void OnSKSEMessage(SKSE::MessagingInterface::Message* msg);

// Accept a chained menu handler in another module, but the table itself must belong to the game.
std::uintptr_t ReadStudioCallback(std::uintptr_t table, std::size_t index) {
    MEMORY_BASIC_INFORMATION page{};
    const auto slot = table + index * sizeof(void*);
    if (!table || slot < table || VirtualQuery(reinterpret_cast<void*>(slot), &page, sizeof(page)) != sizeof(page) ||
        page.State != MEM_COMMIT || page.Type != MEM_IMAGE || page.AllocationBase != GetModuleHandleW(nullptr) ||
        (page.Protect & (PAGE_NOACCESS | PAGE_GUARD | PAGE_EXECUTE)) ||
        slot - reinterpret_cast<std::uintptr_t>(page.BaseAddress) > page.RegionSize - sizeof(void*)) return 0;
    const auto target = *reinterpret_cast<const std::uintptr_t*>(slot);
    if (!target || VirtualQuery(reinterpret_cast<void*>(target), &page, sizeof(page)) != sizeof(page) ||
        page.State != MEM_COMMIT || (page.Protect & PAGE_GUARD)) return 0;
    constexpr DWORD executable = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (page.Protect & executable) ? target : 0;
}

bool InstallStudioEngineHooks(const SKSE::MessagingInterface& messaging) {
    REL::Relocation<std::uintptr_t> hud{RE::VTABLE_HUDMenu[0]};
    REL::Relocation<std::uintptr_t> cursor{RE::VTABLE_CursorMenu[0]};
    REL::Relocation<std::uintptr_t> face{RE::VTABLE_BSFaceGenNiNode[0]};
    constexpr std::size_t postDisplay = 0x06;       // RE::IMenu::PostDisplay
    constexpr std::size_t updateDownward = 0x2C;    // RE::BSFaceGenNiNode::UpdateDownwardPass
    constexpr std::size_t onVisible = 0x34;         // RE::NiAVObject::OnVisible
    const auto hudOriginal = ReadStudioCallback(hud.address(), postDisplay);
    const auto cursorOriginal = ReadStudioCallback(cursor.address(), postDisplay);
    const auto faceOriginal = ReadStudioCallback(face.address(), updateDownward);
    const auto faceVisibleOriginal = ReadStudioCallback(face.address(), onVisible);
    const bool installed = metahead_fw::InstallStudioCallbacks(hudOriginal, cursorOriginal, faceOriginal && faceVisibleOriginal,
        [&] { return messaging.RegisterListener(OnSKSEMessage); },
        [&] {
            g_origHudMenuPostDisplay = hudOriginal;
            g_origCursorMenuPostDisplay = cursorOriginal;
            g_origUpdateDownwardPass = faceOriginal;
            g_origFaceOnVisible = faceVisibleOriginal;
            hud.write_vfunc(postDisplay, HookedHudMenuPostDisplay);
            cursor.write_vfunc(postDisplay, HookedCursorMenuPostDisplay);
            face.write_vfunc(updateDownward, HookedUpdateDownwardPass);
            face.write_vfunc(onVisible, HookedFaceOnVisible);
        });
    if (g_log) {
        if (installed) g_log->info("[Startup] HUD, cursor and face (UpdateDownwardPass + OnVisible) callbacks installed; SKSE lifecycle listener ready.");
        else g_log->error("[Startup] Studio disabled before installing callbacks. HUD={} cursor={} face={} faceVisible={} (all true indicates SKSE listener refusal).",
                          hudOriginal != 0, cursorOriginal != 0, faceOriginal != 0, faceVisibleOriginal != 0);
    }
    return installed;
}

// ============================================================================
// Scene Lifecycle Event Sinks (`TESObjectLoaded`, `TESFormDelete`, `NiNodeUpdate`, `MenuOpenClose`)
// ============================================================================
class FrameworkEventSink final :
    public RE::BSTEventSink<RE::TESObjectLoadedEvent>,
    public RE::BSTEventSink<RE::TESFormDeleteEvent>,
    public RE::BSTEventSink<RE::TESEquipEvent>,
    public RE::BSTEventSink<SKSE::NiNodeUpdateEvent>,
    public RE::BSTEventSink<RE::MenuOpenCloseEvent>
{
public:
    RE::BSEventNotifyControl ProcessEvent(const RE::TESObjectLoadedEvent* ev, RE::BSTEventSource<RE::TESObjectLoadedEvent>*) override {
        if (ev && ev->loaded) g_fw.MarkActorForSync(ev->formID,UnifiedFrameworkRuntime::SyncCause::ObjectLoaded);
        else if (ev && g_tasks) {
            const auto id=ev->formID;
            const auto epoch=g_epoch.load();
            g_tasks->AddTask([id,epoch] {
                if (g_epoch.load()!=epoch) return;
                std::lock_guard lock(g_fw.mtx);
                auto it=g_fw.graftedBackups.find(id);
                if (it==g_fw.graftedBackups.end()) return;
                auto* actor=RE::TESForm::LookupByID<RE::Actor>(id);
                if (actor && actor->Get3D(false) && actor->GetFaceNodeSkinned()==it->second.face.get()) return;
                g_fw.DropScheduledActor(id);
                if (auto slot=g_fw.slots.find(id);slot!=g_fw.slots.end() && slot->second) {
                    g_fw.RestoreGpuMaterialOnSlot(*slot->second,true);
                    slot->second->DetachWrappedRendererTextures();
                    g_fw.slots.erase(slot);
                }
                it->second.restore();
                metahead::scene_lighting::Sweep();
                g_fw.graftedBackups.erase(it);
                g_fw.reset3DGuards.erase(id);
                SetOwnedFace(id,nullptr);
                RemoveFastManagedActorByFid(id);
            });
        }
        return RE::BSEventNotifyControl::kContinue;
    }

    RE::BSEventNotifyControl ProcessEvent(const RE::TESEquipEvent* ev, RE::BSTEventSource<RE::TESEquipEvent>*) override {
        if (ev && ev->actor) {
            if (ev->actor->GetFormID() == 0x14u && g_raceMenuGate.isPlayerSuspended(GetTickCount64(), false)) {
                return RE::BSEventNotifyControl::kContinue;
            }
            g_fw.MarkActorForSync(ev->actor->GetFormID(),UnifiedFrameworkRuntime::SyncCause::Equip);
        }
        return RE::BSEventNotifyControl::kContinue;
    }

    RE::BSEventNotifyControl ProcessEvent(const RE::TESFormDeleteEvent* ev, RE::BSTEventSource<RE::TESFormDeleteEvent>*) override {
        if (ev && ev->formID != 0u) {
            const RE::FormID dfid = ev->formID;
            // Engine events can fire inside a graft that already holds g_fw.mtx, or
            // off the main thread. Only the ID-only schedules are touched here; the
            // scene and state cleanup runs as a main-thread task like the unload path.
            g_fw.DropScheduledActor(dfid);
            RemoveFastManagedActorByFid(dfid);
            if (!g_tasks) return RE::BSEventNotifyControl::kContinue;
            const auto epoch = g_epoch.load();
            g_tasks->AddTask([dfid, epoch] {
                if (g_epoch.load() != epoch) return;
                // A reused temporary FormID can belong to a new, live reference by now.
                if (auto* live = RE::TESForm::LookupByID(dfid); live && !live->IsDeleted()) return;
                std::lock_guard<std::mutex> lk(g_fw.mtx);
                g_fw.ForgetLightLocked(dfid);
                g_fw.actorStates.erase(dfid);
                g_fw.persistedBaseline.erase(dfid);
                g_fw.reset3DGuards.erase(dfid);
                if (auto git = g_fw.graftedBackups.find(dfid); git != g_fw.graftedBackups.end()) {
                    git->second.restore();
                    metahead::scene_lighting::Sweep();
                    SetOwnedFace(dfid,nullptr);
                    g_fw.graftedBackups.erase(git);
                }
                if (auto sit = g_fw.slots.find(dfid); sit != g_fw.slots.end()) {
                    if (sit->second) {
                        g_fw.RestoreGpuMaterialOnSlot(*sit->second, true);
                        sit->second->DetachWrappedRendererTextures();
                    }
                    g_fw.slots.erase(sit);
                }
                if (g_fw.spawnedFemaleShowcaseFid == dfid) g_fw.spawnedFemaleShowcaseFid = 0u;
                if (g_fw.spawnedMaleShowcaseFid == dfid) g_fw.spawnedMaleShowcaseFid = 0u;
                if (g_fw.originalPreviewActor==dfid) g_fw.originalPreviewActor=0;
                if (g_fw.selectedStudioActor == dfid) g_fw.SetStudioTargetLocked(nullptr);
                ++g_fw.uiStateRevision;
            });
        }
        return RE::BSEventNotifyControl::kContinue;
    }

    RE::BSEventNotifyControl ProcessEvent(const SKSE::NiNodeUpdateEvent* ev, RE::BSTEventSource<SKSE::NiNodeUpdateEvent>*) override {
        if (ev && ev->reference) {
            if (ev->reference->GetFormID() == 0x14u && g_raceMenuGate.isPlayerSuspended(GetTickCount64(), false)) {
                return RE::BSEventNotifyControl::kContinue;
            }
            g_fw.MarkActorForSync(ev->reference->GetFormID(),UnifiedFrameworkRuntime::SyncCause::NodeUpdate);
        }
        return RE::BSEventNotifyControl::kContinue;
    }

    RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* ev, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override {
        if (!ev) return RE::BSEventNotifyControl::kContinue;
        const char* m = ev->menuName.c_str();
        if (!m) return RE::BSEventNotifyControl::kContinue;

        if (ev->opening && std::strcmp(m, "Main Menu") == 0) {
            g_studioOpen.store(false);
            g_uiBridge.SetHotkeyCaptureFromRender(false);
            g_wantToggleStudio.store(false);
            g_wantOpenStudio.store(false);
            g_wantCloseStudio.store(false);
            g_wantDiagCapture.store(false);
            g_flightRecorder.Abort();
            g_gameReady.store(false);
            g_postMenuResyncDeadlineMs = 0;
            g_nextMainWatchdogMs = 0;
            g_raceMenuGate.clear();
            g_epoch.fetch_add(1);
            // CRITICAL: Run synchronously right here on the Main Thread! `SKSE::TaskInterface` does NOT
            // pump on `"Main Menu"`, so deferring via `g_tasks->AddTask` previously caused the cleanup
            // lambda to run AFTER `TESNPC::Revert` on Frame 1 of Start New Game (`tbbmalloc` CTD)!
            g_fw.ClearSessionForLoadOrMainMenu();
        } else if (metahead_fw::RaceMenuSuspendGate::IsRaceMenuName(m)) {
            const auto now = GetTickCount64();
            if (ev->opening) {
                if (g_studioOpen.load(std::memory_order_relaxed)) {
                    g_wantCloseStudio.store(false, std::memory_order_relaxed);
                    g_wantToggleStudio.store(false, std::memory_order_relaxed);
                    g_wantOpenStudio.store(false, std::memory_order_relaxed);
                    CloseStudioSessionOnMain(true);
                }
                g_raceMenuGate.onMenuEvent(m, true, now);
                g_postMenuResyncDeadlineMs = 0;
                if (auto* pc = RE::PlayerCharacter::GetSingleton()) {
                    const auto pcFid = pc->GetFormID();
                    g_fw.DropScheduledActor(pcFid);
                    std::lock_guard<std::mutex> lk(g_fw.mtx);
                    if (!g_fw.raceMenuEntryMale && pc->GetActorBase())
                        g_fw.raceMenuEntryMale = pc->GetActorBase()->GetSex()==RE::SEX::kMale;
                    if (g_fw.graftedBackups.contains(pcFid) || HasMetaHeadGeometryInScene(pc)) {
                        g_fw.UnequipMetaHeadToVanillaLocked(pc, "racemenu_suspend");
                        if (g_log) g_log->info("[RaceMenu] suspended MetaHead on player {:08X} while editing in '{}'", pcFid, m);
                    }
                }
            } else {
                g_raceMenuGate.onMenuEvent(m, false, now, 250ull);
                if (auto* pc = RE::PlayerCharacter::GetSingleton()) {
                    const auto pcFid = pc->GetFormID();
                    g_fw.DropScheduledActor(pcFid);
                    std::lock_guard<std::mutex> lk(g_fw.mtx);
                    const auto entryMale=std::exchange(g_fw.raceMenuEntryMale,std::nullopt);
                    if (auto stIt = g_fw.actorStates.find(pcFid); stIt != g_fw.actorStates.end()) {
                        // Invalidate cached original-head anatomy and vanilla headpart refs so
                        // sex, race, weight, or chargen preset changes made inside RaceMenu are
                        // always freshly captured from the settled vanilla head.
                        stIt->second.hasCapturedOrigHeadMetrics = false;
                        stIt->second.origHeadMetrics = {};
                        if (!g_fw.graftedBackups.contains(pcFid)) {
                            stIt->second.hasCapturedOrigHeadParts = false;
                            stIt->second.origHeadPartRefs.clear();
                        }
                        const std::string beforePack = stIt->second.packId;
                        const bool changedSex = pc->GetActorBase() && metahead_fw::ApplyPlayerRaceMenuSexChange(
                            entryMale, pc->GetActorBase()->GetSex()==RE::SEX::kMale, stIt->second);
                        if (!changedSex) g_fw.EnsurePackGenderCoherenceLocked(pc, stIt->second);
                        if (changedSex || stIt->second.packId != beforePack) {
                            g_fw.MarkUserEditLocked(pcFid);
                        }
                        if (g_log) g_log->info("[RaceMenu] player={:08X} changedSex={} equipped={} selectedPack='{}'",
                            pcFid,changedSex,stIt->second.metaHeadEnabled,stIt->second.packId);
                    }
                    if (auto sit = g_fw.slots.find(pcFid); sit != g_fw.slots.end() && sit->second) {
                        g_fw.RestoreGpuMaterialOnSlot(*sit->second, true);
                        sit->second->DetachWrappedRendererTextures();
                        g_fw.slots.erase(sit);
                    }
                    if (g_log) g_log->info("[RaceMenu] closed '{}'; scheduled refresh of the player's selected appearance {:08X}", m, pcFid);
                }
                g_postMenuResyncDeadlineMs = now + 350ull;
            }
        } else if (!ev->opening && (std::strcmp(m, "InventoryMenu") == 0 ||
                                    std::strcmp(m, "ContainerMenu") == 0 ||
                                    std::strcmp(m, "Console") == 0 ||
                                    std::strcmp(m, "Loading Menu") == 0))
        {
            const bool force = (std::strcmp(m, "Loading Menu") == 0);
            if (force) {
                g_postMenuResyncDeadlineMs = GetTickCount64() + 350ull;
            }
            RequestSceneRefresh(force);
        }
        return RE::BSEventNotifyControl::kContinue;
    }
};

FrameworkEventSink g_sink;

// ============================================================================
// Per-Savegame SKSE Cosave Persistence (`'MHFW'` / `'ACT7'` + `'ACT6'` compat)
// Ensures MetaHead ONLY activates in savegames where the user explicitly
// enabled it in `MetaHead Studio` (`F2`), with full FormID load-order remapping!
// ============================================================================
constexpr std::uint32_t kCosavePluginUid         = 0x4D484657u; // 'MHFW'
constexpr std::uint32_t kPortraitLightRecord = 0x4c475431u; // LGT1
constexpr std::uint32_t kCosaveActorsRecV9       = 0x41435439u; // 'ACT9'
constexpr std::uint32_t kCosaveActorsRecV8       = 0x41435438u; // 'ACT8'
constexpr std::uint32_t kCosaveActorsRecV7       = 0x41435437u; // 'ACT7'
constexpr std::uint32_t kCosaveActorsRecLegacyV6 = 0x41435436u; // 'ACT6'

// Co-save records this build could not read (newer version, damaged bytes).
// They are written back unchanged after the current record, so a downgrade or a
// one-off read problem never erases what a newer framework stored.
struct PreservedCosaveRecord { std::uint32_t type=0, version=0; std::vector<std::uint8_t> bytes; };
std::vector<PreservedCosaveRecord> g_preservedCosaveRecords;

void OnCosaveRevert(SKSE::SerializationInterface*) {
    g_preservedCosaveRecords.clear();
    g_studioOpen.store(false);
    g_uiBridge.SetHotkeyCaptureFromRender(false);
    g_wantToggleStudio.store(false);
    g_wantOpenStudio.store(false);
    g_wantCloseStudio.store(false);
    g_wantDiagCapture.store(false);
    g_flightRecorder.Abort();
    g_gameReady.store(false);
    g_postMenuResyncDeadlineMs = 0;
    g_nextMainWatchdogMs = 0;
    g_raceMenuGate.clear();
    g_epoch.fetch_add(1);
    g_fw.ClearSessionForLoadOrMainMenu();
}

void OnCosaveSave(SKSE::SerializationInterface* a_intfc) {
    if (!a_intfc) return;
    std::vector<std::uint8_t> blob;
    std::vector<metahead_fw::SavedPortraitLight> lights;
    std::size_t savedCount = 0u, baselineCount = 0u;
    bool writeCurrent = true;
    {
        std::lock_guard<std::mutex> lk(g_fw.mtx);
        if (g_studioOpen.load(std::memory_order_acquire)) g_fw.CommitLightLocked(g_uiBridge.TakeLightsForSave());
        for (const auto& [id,c]:g_fw.actorLights) {
            if (lights.size()>=metahead_fw::kMaxCosaveActors) break;
            lights.push_back(metahead_fw::SavedPortraitLight::Pack(id,c));
        }
        if (g_fw.pendingStudioHead) g_fw.cancelStudioHeadAfterSave=true;
        if (g_fw.actorStates.empty() && g_fw.persistedBaseline.empty() &&
            !g_preservedCosaveRecords.empty()) {
            writeCurrent = false;
        } else if (g_fw.persistedBaseline.empty()) {
            savedCount = g_fw.actorStates.size();
            blob = metahead_fw::SerializeActorMapToCosaveBlob(g_fw.actorStates);
        } else {
            // Repaired-but-untouched actors keep exactly what the save contained.
            auto toWrite = g_fw.actorStates;
            for (const auto& [fid, original] : g_fw.persistedBaseline) toWrite[fid] = original;
            baselineCount = g_fw.persistedBaseline.size();
            savedCount = toWrite.size();
            blob = metahead_fw::SerializeActorMapToCosaveBlob(toWrite);
        }
    }
    if (writeCurrent) {
        if (blob.size() < 12u || !a_intfc->WriteRecord(kCosaveActorsRecV9, 1u, blob.data(), static_cast<std::uint32_t>(blob.size()))) {
            if (g_log) g_log->error("[Cosave] SKSE could not write the appearance record; this save may lack character customizations.");
            return;
        }
    }
    if (!lights.empty() && !a_intfc->WriteRecord(kPortraitLightRecord,1u,lights.data(),
        static_cast<std::uint32_t>(lights.size()*sizeof(lights.front()))) && g_log) g_log->warn("Saving portrait lights failed");
    for (const auto& record : g_preservedCosaveRecords) {
        const bool kept = !record.bytes.empty() && record.bytes.size() <= 0xFFFFFFFFull &&
            a_intfc->WriteRecord(record.type, record.version, record.bytes.data(), static_cast<std::uint32_t>(record.bytes.size()));
        if (g_log) g_log->warn("[Cosave] Kept an unread appearance record type={:08X} version={} bytes={} written={}",
            record.type, record.version, record.bytes.size(), kept);
    }
    if (writeCurrent && g_log) {
        std::uint32_t written = 0;
        std::memcpy(&written, blob.data() + 8u, sizeof(written));
        if (written < savedCount) g_log->warn("[Cosave] Wrote {} of {} actor states within the record limits.", written, savedCount);
        g_log->info("[Cosave] Saved {} per-savegame actor state(s) ({} bytes, {} repaired-on-load kept unchanged) to SKSE Cosave 'MHFW' ('ACT9')",
            written, blob.size(), baselineCount);
    }
}

void OnCosaveLoad(SKSE::SerializationInterface* a_intfc) {
    if (!a_intfc) return;
    std::uint32_t type = 0u, version = 0u, length = 0u;
    std::size_t retainedBytes=0;
    for (const auto& record : g_preservedCosaveRecords) retainedBytes+=record.bytes.size();
    auto preserveRemaining = [a_intfc,&retainedBytes](std::uint32_t recordType, std::uint32_t recordVersion, std::uint32_t recordLength,
                                       std::vector<std::uint8_t> prefix) {
        constexpr auto limit=metahead_fw::kMaxCosaveRecordBytes;
        if (!recordLength || retainedBytes>limit || recordLength>limit-retainedBytes ||
            prefix.size()>recordLength || g_preservedCosaveRecords.size()>=256) return false;
        PreservedCosaveRecord record{recordType,recordVersion,std::move(prefix)};
        std::array<std::uint8_t,16384> buffer;
        while (record.bytes.size()<recordLength) {
            const auto want=static_cast<std::uint32_t>(std::min<std::size_t>(buffer.size(),recordLength-record.bytes.size()));
            if (a_intfc->ReadRecordData(buffer.data(),want)!=want) return false;
            record.bytes.insert(record.bytes.end(),buffer.data(),buffer.data()+want);
        }
        g_preservedCosaveRecords.push_back(std::move(record));
        retainedBytes+=recordLength;
        return true;
    };
    while (a_intfc->GetNextRecordInfo(type, version, length)) {
        if (type==kPortraitLightRecord) {
            using Row=metahead_fw::SavedPortraitLight;
            if (version!=1 || !length || length%sizeof(Row) || length>metahead_fw::kMaxCosaveActors*sizeof(Row)) {
                preserveRemaining(type,version,length,{}); continue;
            }
            std::vector<Row> lights(length/sizeof(Row));
            if (a_intfc->ReadRecordData(lights.data(),length)!=length) continue;
            std::lock_guard lock(g_fw.mtx);
            for (const auto& row:lights) {
                RE::FormID id=0; metahead_fw::StudioLightConfig cfg;
                if (!row.Read(cfg) || !a_intfc->ResolveFormID(row.actor,id) || !id) continue;
                g_fw.actorLights[id]={cfg,0};
                if (auto it=g_fw.lightRigs.find(id); it!=g_fw.lightRigs.end()) it->second.configure(cfg);
                if (cfg.keepInGame && cfg.EmitsLight()) g_fw.pinnedLights.insert(id); else g_fw.pinnedLights.erase(id);
            }
            g_fw.hasPinnedLights.store(!g_fw.pinnedLights.empty()); continue;
        }
        const bool ours = type == kCosaveActorsRecV9 || type == kCosaveActorsRecV8 ||
                          type == kCosaveActorsRecV7 || type == kCosaveActorsRecLegacyV6;
        if (ours && version != 1u) {
            const bool kept=preserveRemaining(type,version,length,{});
            if (g_log) g_log->warn("[Cosave] Future appearance record type={:08X} version={} preserved={}",type,version,kept);
            continue;
        }
        if (ours) {
            std::unordered_map<RE::FormID, metahead_fw::ActorCustomizationState> loaded;
            std::vector<std::uint8_t> consumed;
            consumed.reserve(std::min<std::uint32_t>(length, 1u << 20));
            const bool ok = metahead_fw::ReadActorMapFromCosaveRecord(
                length,
                [a_intfc,&consumed](void* dst, std::uint32_t bytes) {
                    if (a_intfc->ReadRecordData(dst, bytes) != bytes) return false;
                    const auto* raw = static_cast<const std::uint8_t*>(dst);
                    consumed.insert(consumed.end(), raw, raw + bytes);
                    return true;
                },
                loaded,
                [a_intfc](std::uint32_t oldFid, std::uint32_t& outNewFid) noexcept -> bool {
                    RE::FormID resolved = 0u;
                    if (!a_intfc->ResolveFormID(static_cast<RE::FormID>(oldFid), resolved) || resolved == 0u) {
                        return false;
                    }
                    outNewFid = static_cast<std::uint32_t>(resolved);
                    return true;
                }
            );
            if (ok) {
                std::lock_guard<std::mutex> lk(g_fw.mtx);
                g_fw.persistedBaseline.clear();
                std::size_t repaired = 0;
                for (auto& [fid, st] : loaded) {
                    const auto original = st;
                    const auto before = metahead_fw::SerializeActorStateToJson(st);
                    if (!st.packId.empty() && g_registry.FindEntry(st.packId) == nullptr) {
                        // The head pack is not installed this session: show the original head.
                        // The saved selection stays in persistedBaseline until the player edits.
                        st.metaHeadEnabled = false;
                    } else if (auto* act = RE::TESForm::LookupByID<RE::Actor>(fid)) {
                        g_fw.EnsurePackGenderCoherenceLocked(act, st);
                    } else if (const auto* ve = g_registry.FindEntry(st.packId)) {
                        g_fw.SanitizeModularGroomSelectionsLocked(*ve, st);
                    }
                    if (metahead_fw::SerializeActorStateToJson(st) != before) {
                        g_fw.persistedBaseline.emplace(fid, original);
                        ++repaired;
                    }
                }
                g_fw.actorStates = std::move(loaded);
                ++g_fw.uiStateRevision;
                if (g_log) {
                    g_log->info("[Cosave] Loaded {} per-savegame actor state(s) from SKSE Cosave 'MHFW'; {} adjusted for missing content this session (saved selections kept)",
                                g_fw.actorStates.size(), repaired);
                }
            } else {
                const bool kept=preserveRemaining(type,version,length,std::move(consumed));
                if (g_log) g_log->warn("[Cosave] Invalid appearance record bytes={} preserved={}",length,kept);
            }
        }
    }
}

void OnSKSEMessage(SKSE::MessagingInterface::Message* msg) {
    if (!msg) return;
    auto startGameplay=[&] {
        g_gameReady.store(RegisterStudioInput());
        if (g_gameReady.load()) RequestSceneRefresh(true);
    };
    switch (msg->type) {
        case SKSE::MessagingInterface::kPostLoad: {
            (void)g_cfg.LoadFromLooseFile();
            break;
        }
        case SKSE::MessagingInterface::kDataLoaded: {
            std::vector<std::uint8_t> iniBytes;
            if (ReadVirtualAssetBytes("SKSE\\Plugins\\MetaHeadFramework.ini", iniBytes) && !iniBytes.empty()) {
                g_cfg.LoadFromText(std::string_view(reinterpret_cast<const char*>(iniBytes.data()), iniBytes.size()));
            }
            iniBytes.clear();
            if (ReadVirtualAssetBytes("SKSE\\Plugins\\MetaHeadStudioCompatibility.ini",iniBytes) && !iniBytes.empty())
                g_cfg.LoadCompatibility({reinterpret_cast<const char*>(iniBytes.data()),iniBytes.size()});
            iniBytes.clear();
            if (ReadVirtualAssetBytes("SKSE\\Plugins\\MetaHeadStudioInstall.ini",iniBytes) && !iniBytes.empty())
                g_cfg.ApplyInstallOptions({reinterpret_cast<const char*>(iniBytes.data()),iniBytes.size()});
            else {
                std::string optionText;
                const auto optionFile=GetUserPresetDirectory().parent_path() / "MetaHeadStudioInstall.ini";
                if (metahead_fw::ReadSmallTextFile(optionFile,512,optionText)) g_cfg.ApplyInstallOptions(optionText);
            }
            if (auto* ini = RE::INISettingCollection::GetSingleton()) {
                auto* setting = ini->GetSetting("sLanguage:General");
                const char* raw = setting && setting->GetType() == RE::Setting::Type::kString ? setting->GetString() : nullptr;
                std::string language = raw ? raw : "";
                std::transform(language.begin(), language.end(), language.begin(), [](unsigned char ch){ return static_cast<char>(std::tolower(ch)); });
                g_gameHasChineseLanguage = language.find("chinese") != std::string::npos || language == "zh" || language.starts_with("zh-") || language.starts_with("zh_");
            }
            g_uiSession.langEn = g_cfg.uiLanguage == "auto" ? !g_gameHasChineseLanguage : g_cfg.uiLanguage == "en";
            g_studioEnglish.store(g_uiSession.langEn);

            // SKSE's catalogue is complete at DataLoaded. FSMP v2.5.0+ (legacy SE decimal 200500+
            // or packed CommonLibSSE 2.5.0+) installs both the FaceGen metadata clamp and the
            // original-NIF full-palette head skin handler.
            const auto tDataLoadedStart = CrowdClock::now();
            const bool moduleLoaded=GetModuleHandleW(L"hdtSMP64.dll")!=nullptr;
            const auto* fsmp=moduleLoaded && g_skseLoad ? g_skseLoad->GetPluginInfo("hdtsmp64") : nullptr;
            const bool hasFsmp=metahead::loadedFsmpProvider(moduleLoaded,fsmp!=nullptr);
            g_fsmpPresent.store(hasFsmp);
            if (!hasFsmp && g_log) g_log->info("FSMP unavailable; selecting static hair assemblies.");
            g_fsmpExtendedPalette=fsmp && metahead::hasFsmpExtendedPaletteSupport(fsmp->version);
            if (g_log) g_log->info("External hair capability: FSMP={:08X} ({}) extendedPalette={}",
                fsmp ? fsmp->version : 0u, fsmp ? fsmp->version : 0u, g_fsmpExtendedPalette);
            // Defer optional selection until a third-person pick is actually needed.
            if (auto* ui = RE::UI::GetSingleton()) {
                ui->Register(kStudioOverlayMenu, +[]() -> RE::IMenu* { return new StudioOverlayMenuToken(); });
            }
            if (!RegisterStudioInput() && g_log)
                g_log->error("[Startup] Input manager unavailable at DataLoaded; Studio will retry before gameplay.");

            std::string err;
            {
                const bool persisted=g_cfg.ResolveUserHotkey(GetStudioSettingsPaths());
                if (g_log) g_log->info("Studio shortcut '{}' (installer={}, settingsResolved={})",
                    metahead_fw::FormatStudioHotkeyLabel(g_cfg.ToHotkeyBinding()),g_cfg.InstallPresetName(),persisted);
            }
            const auto tRegStart = CrowdClock::now();
            if (!g_registry.InitializeFromVFS(ReadVirtualAssetBytes, err, {}, InspectVirtualAsset,
                    metahead_fw::MultiPackRegistry::initialResidentHeadCount)) {
                if (g_log) g_log->error("MultiPackRegistry::InitializeFromVFS failed: {}", err);
                return;
            }
            const auto tRegEnd = CrowdClock::now();
            auto* data=RE::TESDataHandler::GetSingleton();
            if (!data || !data->LookupLoadedLightModByName(metahead_fw::kResourceCarrier)) {
                g_registry.RemoveHeadsWithMissingCarrier();
            }
            if (g_log) {
                for (const auto& rej : g_registry.rejectedPackWarnings) {
                    g_log->warn("[RegistryReject] Non-compliant HeadPack skipped: {}", rej);
                }
            }
            g_fw.lightCfg.ApplyPreset(metahead_fw::StudioLightConfig::kPresetOff);
            if (g_cfg.defaultStudioLightIntensity > 0.05f) {
                g_fw.lightCfg.intensity = g_cfg.defaultStudioLightIntensity;
            }
            // Game forms, custom makeup, and the GPU composer initialize at their existing
            // first-use entries. Installing only the window hook keeps input available immediately.
            if (auto* renderer = RE::BSGraphics::Renderer::GetSingleton()) {
                auto& rdata = renderer->GetRuntimeData();
                if (HWND hwnd = reinterpret_cast<HWND>(rdata.renderWindows[0].hWnd))
                    EnsureStudioWndProcHookInstalled(hwnd);
            }
            if (g_log) {
                const double regMs=std::chrono::duration<double,std::milli>(tRegEnd-tRegStart).count();
                const double totalMs=std::chrono::duration<double,std::milli>(CrowdClock::now()-tDataLoadedStart).count();
                g_log->info("[StartupTiming] totalMs={:.2f} registryMs={:.2f}",totalMs,regMs);
            }

            if (auto* ui = RE::UI::GetSingleton()) {
                ui->AddEventSink<RE::MenuOpenCloseEvent>(&g_sink);
            }

            TryRegisterSmfBridgeOnce();

            if (auto* sh = RE::ScriptEventSourceHolder::GetSingleton()) {
                sh->AddEventSink<RE::TESObjectLoadedEvent>(&g_sink);
                sh->AddEventSink<RE::TESFormDeleteEvent>(&g_sink);
                sh->AddEventSink<RE::TESEquipEvent>(&g_sink);
            }
            if (auto* ns = SKSE::GetNiNodeUpdateEventSource()) ns->AddEventSink(&g_sink);

            if (g_log) {
                g_log->info(
                    "MetaHead Studio " MHS_PRODUCT_VERSION_STRING " (framework " MHS_VERSION_STRING ", metahead-pack/7 + legacy 6, AGYSC004 + AGYPSD01 Dynamic Neck Muscles, SKSE Cosave 'ACT9') active! Registered {} HeadPacks (rejected={}, hairs={}, brows={}, lashes={}, beards={}, extHairs={}, extBrows={}, extBeards={}, FSMP={}, BTPS={}, Hotkey={} / 0x{:02X})",
                    g_registry.entries.size(),
                    g_registry.rejectedPackWarnings.size(),
                    g_registry.modularHairs.size(),
                    g_registry.modularEyebrows.size(),
                    g_registry.modularEyelashes.size(),
                    g_registry.modularBeards.size(),
                    g_fw.cachedExternalHairs.size(),
                    g_fw.cachedExternalEyebrows.size(),
                    g_fw.cachedExternalBeards.size(),
                    hasFsmp,
                    (g_btpsApi != nullptr),
                    metahead_fw::FormatStudioHotkeyLabel(g_cfg.ToHotkeyBinding()),
                    g_cfg.studioHotkeyDIK
                );
            }
            break;
        }
        case SKSE::MessagingInterface::kPreLoadGame: {
            g_studioOpen.store(false);
            g_uiBridge.SetHotkeyCaptureFromRender(false);
            g_wantToggleStudio.store(false);
            g_wantOpenStudio.store(false);
            g_wantCloseStudio.store(false);
            if (g_log) g_log->info("[GameLoad] phase=begin");
            g_gameReady.store(false);
            g_postMenuResyncDeadlineMs = 0;
            g_nextMainWatchdogMs = 0;
            g_raceMenuGate.clear();
            g_epoch.fetch_add(1);
            g_fw.ClearSessionForLoadOrMainMenu();
            break;
        }
        case SKSE::MessagingInterface::kPostLoadGame: {
            // SKSE sends the boolean result as the pointer value, not an address.
            const bool loaded=msg->data!=nullptr;
            if (g_log) g_log->info("[GameLoad] phase=end success={}",loaded);
            g_gameReady.store(false);
            if (loaded) startGameplay();
            break;
        }
        case SKSE::MessagingInterface::kNewGame: {
            g_raceMenuGate.clear();
            g_epoch.fetch_add(1);
            g_fw.ClearSessionForLoadOrMainMenu();
            g_gameReady.store(false);
            startGameplay();
            break;
        }
        default:
            break;
    }
}

// Extension callbacks run after the framework lock is released, so clients can submit their next request.
std::atomic<unsigned> pendingExtensionRequests{0};

void RunExtensionLocked(const MHS_Request& request,MHS_Result& result) {
    result.actor=request.actor;
    if (request.operation==MHS_LIST_PACK || request.operation==MHS_LIST_PART) {
        metahead_sdk::QueryCatalog(g_registry,request,result);
        return;
    }
    auto* actor=RE::TESForm::LookupByID<RE::Actor>(request.actor);
    if (!actor || actor->IsDeleted()) {result.status=MHS_NOT_FOUND; return;}
    if (request.operation!=MHS_QUERY_ACTOR &&
        (!metahead_fw::StudioTargetAvailable(actor) || !actor->GetFaceNodeSkinned())) {
        result.status=MHS_ACTOR_UNLOADED;
        return;
    }
    if (request.operation==MHS_SKIN_CHANGED) {
        if (!actor->GetFaceNodeSkinned()) {result.status=MHS_ACTOR_UNLOADED;return;}
        const auto it=g_fw.slots.find(request.actor);
        if (it==g_fw.slots.end() || !it->second || !it->second->gpuActive) {result.status=MHS_NOT_READY;return;}
        auto& slot=*it->second;
        slot.receiverEdit=++g_fw.receiverEditSequence;
        slot.receiverRequestKey.clear();
        slot.lastVisualStamp.fill(0);
        // An external edit can replace bytes without changing a TXST path or GPU view.
        // Preserve a hidden live-only override; the next exposed draw supplies its new views.
        if (slot.hadVisibleTorso || std::string_view(slot.cachedBodyOrigin)!="live")
            slot.hasCachedLiveTorsoSkin=false;
        slot.reloadDeclaredSkinFiles=true;
        slot.rim={};
        g_fw.MarkActorForSync(request.actor,decltype(g_fw)::SyncCause::ReceiverMaterial);
    } else if (request.operation==MHS_MATCH_HAIR) {
        if (!actor->GetFaceNodeSkinned()) {result.status=MHS_ACTOR_UNLOADED;return;}
        const auto prior=g_fw.actorStates.find(request.actor);
        if (prior==g_fw.actorStates.end() || !g_fw.MeasureAndApplyHairFitLocked(actor,prior->second)) {
            result.status=MHS_ASSEMBLY_FAILED;
            return;
        }
    } else if (request.operation!=MHS_QUERY_ACTOR) {
        if (!actor->GetFaceNodeSkinned()) {result.status=MHS_ACTOR_UNLOADED; return;}
        auto prior=g_fw.actorStates.find(request.actor);
        metahead_fw::ActorCustomizationState candidate{};
        candidate.metaHeadEnabled=false;
        if (prior!=g_fw.actorStates.end()) candidate=prior->second;
        bool equip=request.operation!=MHS_RESTORE;
        if (request.operation==MHS_SET_EXTERNAL_PART) {
            equip=candidate.metaHeadEnabled;
            if (!equip) candidate.packId.clear();
            g_fw.EnsureExternalGroomsScannedLocked();
            const auto& pool=request.part==MHS_HAIR ? g_fw.cachedExternalHairs :
                request.part==MHS_BROW ? g_fw.cachedExternalEyebrows : g_fw.cachedExternalBeards;
            auto it=std::find_if(pool.begin(),pool.end(),[&](const auto& option){
                return option.localFormID==request.index && metahead_fw::MultiPackRegistry::EqualsCI(option.pluginName,request.key);
            });
            auto& mode=request.part==MHS_HAIR ? candidate.hairMode : request.part==MHS_BROW ? candidate.eyebrowMode : candidate.beardMode;
            const auto mask=1u<<request.part;
            if (request.index) {
                if (it==pool.end() || (request.part!=MHS_BEARD &&
                    !(actor->GetActorBase() && (actor->GetActorBase()->GetSex()==RE::SEX::kMale ? it->isMale : it->isFemale)))) {
                    result.status=MHS_NOT_FOUND;return;
                }
                mode=1;
                auto& plugin=request.part==MHS_HAIR ? candidate.externalHairPlugin : request.part==MHS_BROW ? candidate.externalEyebrowPlugin : candidate.externalBeardPlugin;
                auto& local=request.part==MHS_HAIR ? candidate.externalHairLocalFormID : request.part==MHS_BROW ? candidate.externalEyebrowLocalFormID : candidate.externalBeardLocalFormID;
                auto& editor=request.part==MHS_HAIR ? candidate.externalHairEditorID : request.part==MHS_BROW ? candidate.externalEyebrowEditorID : candidate.externalBeardEditorID;
                plugin=it->pluginName;local=it->localFormID;editor=it->editorID;
                if (!equip) candidate.originalPartMask|=mask;
            } else {
                candidate.originalPartMask&=~mask;
                if (equip) {
                    auto* owner=g_registry.FindEntry(candidate.packId);
                    if (!owner) {result.status=MHS_NOT_FOUND;return;}
                    auto& key=request.part==MHS_HAIR ? candidate.selectedModularHairKey : request.part==MHS_BROW ? candidate.selectedModularEyebrowKey : candidate.selectedModularBeardKey;
                    key=request.part==MHS_HAIR ? owner->defaultEquippedHairKey : request.part==MHS_BROW ? owner->defaultEquippedEyebrowKey : owner->defaultEquippedBeardKey;
                    mode=key.empty() ? 2u : 0u;
                }
            }
            if (request.part==MHS_HAIR) candidate.ResetHairFit();
            candidate.SyncHairFlags();
        } else if (request.operation==MHS_SET_PART) {
            if (prior==g_fw.actorStates.end() || !metahead_sdk::SelectPart(g_registry,request,candidate)) {result.status=MHS_NOT_FOUND; return;}
        } else if (equip) {
            auto* pack=g_registry.FindEntry(request.pack);
            if (!pack) {result.status=MHS_NOT_FOUND; return;}
            if (!candidate.metaHeadEnabled || candidate.packId!=pack->packId) candidate.ApplyPackDefaults(*pack,false);
        }
        candidate.metaHeadEnabled=equip;
        if (request.operation==MHS_RESTORE) candidate.originalPartMask=0;
        if (equip && !metahead_fw::HairFitStyleKey(candidate).empty() &&
            (prior==g_fw.actorStates.end() || !prior->second.metaHeadEnabled ||
             !metahead_fw::SameHairFitTarget(prior->second,candidate))) {
            candidate.ResetHairFit();
            if (candidate.hairMode==0u) metahead_fw::LoadHairFitProfile(GetUserHairFitsDirectory(),candidate);
        }
        std::string id=candidate.packId;
        bool pending=false;
        bool accepted=g_fw.CommitAppearanceLocked(actor,std::move(candidate),id,equip,"extension",pending);
        g_fw.ReportHeadAction(request.actor,accepted,equip,0,pending);
        if (!accepted) result.status=MHS_ASSEMBLY_FAILED;
    }
    auto state=g_fw.actorStates.find(request.actor);
    if (state!=g_fw.actorStates.end() && state->second.metaHeadEnabled) {
        result.assigned=1;
        metahead_sdk::CopySdkText(result.pack,state->second.packId);
    }
    auto lease=g_fw.graftedBackups.find(request.actor);
    if (lease!=g_fw.graftedBackups.end() && lease->second.face && lease->second.face.get()==actor->GetFaceNodeSkinned()) {
        ActorFaceGraph graph{lease->second.face.get()};
        result.geometry_active=lease->second.changes.present(graph);
    }
    auto slot=g_fw.slots.find(request.actor);
    result.material_active=result.geometry_active && slot!=g_fw.slots.end() && slot->second && slot->second->gpuActive;
}

uint32_t SubmitForSession(const MHS_Request* input,MHS_Callback callback,void* user,uint64_t epoch) noexcept {
    return metahead_sdk::Submit(input,callback,user,g_gameReady.load() && g_tasks,pendingExtensionRequests,
        [](auto task){g_tasks->AddTask(std::move(task));},
        [epoch](const MHS_Request& request,MHS_Result& result){
            std::lock_guard lock(g_fw.mtx);
            if (epoch!=g_epoch.load() || !g_gameReady.load()) result.status=MHS_SAVE_CHANGED;
            else RunExtensionLocked(request,result);
        });
}

uint32_t SubmitExtension(const MHS_Request* input,MHS_Callback callback,void* user) noexcept {
    if (g_gameReady.load(std::memory_order_acquire) && !g_cfg.enableStudioExtensions) return MHS_NOT_READY;
    return SubmitForSession(input, callback, user, g_epoch.load());
}

} // namespace

extern "C" __declspec(dllexport) const MHS_API* MetaHeadStudio_GetAPI(uint32_t version) noexcept {
    static const MHS_API api{sizeof(MHS_API),MHS_ABI_V1,&SubmitExtension};
    static const MHS_API2 v2{{sizeof(MHS_API2),MHS_ABI_V2,&SubmitExtension},
        +[](const MHS_Action* a,uint64_t* token)->uint32_t {
            try { return g_extensionActions.Add(a,token); } catch (...) { return MHS_INTERNAL_ERROR; }
        },
        +[](uint64_t token)->uint32_t { return g_extensionActions.Remove(token); }};
    static const MHS_API3 v3{{{sizeof(MHS_API3),MHS_ABI_V3,&SubmitExtension},
        v2.register_action,v2.unregister_action},MHS_CAP_ORIGINAL_FACE_PARTS|MHS_CAP_EXPLICIT_HAIR_FIT|MHS_CAP_SKIN_CHANGED};
    static const MHS_API4 v4{{{{sizeof(MHS_API4),MHS_ABI_V4,&SubmitExtension},
        v2.register_action,v2.unregister_action},v3.capabilities|MHS_CAP_STUDIO_EVENTS},
        +[](const MHS_Subscription* input,uint64_t* token)->uint32_t {
            try { return g_extensionEvents.Add(input,token); } catch (...) { return MHS_INTERNAL_ERROR; }
        },
        +[](uint64_t token)->uint32_t {
            try { return g_extensionEvents.Remove(token); } catch (...) { return MHS_INTERNAL_ERROR; }
        }};
    if (version==MHS_ABI_V4) return &v4.v3.v2.base;
    if (version==MHS_ABI_V3) return &v3.v2.base;
    if (version==MHS_ABI_V2) return &v2.base;
    return version==MHS_ABI_V1 ? &api : nullptr;
}

SKSEPluginVersion = metahead::startup::declaration("MetaHeadFramework",
    REL::Version{MHS_VERSION_MAJOR,MHS_VERSION_MINOR,MHS_VERSION_PATCH,0});
static_assert(metahead_fw::kFrameworkReleaseVersion==std::array<int,3>{MHS_VERSION_MAJOR,MHS_VERSION_MINOR,MHS_VERSION_PATCH},
    "Update kFrameworkReleaseVersion together with include/MetaHeadStudio/FrameworkVersion.txt");

SKSE_EXPORT bool SKSEPlugin_Query(const SKSE::QueryInterface* host,SKSE::PluginInfo* out) {
    return metahead::startup::legacyQuery(SKSEPlugin_Version,host,out);
}

SKSEPluginLoad(const SKSE::LoadInterface* skse) {
    if (!skse) return false;
    namespace startup=metahead::startup;
    if (!startup::supportedExtender(skse)) {
        OutputDebugStringW(L"MetaHead Studio: SKSE 2.0.20 or later is required.");
        return false;
    }
    const auto ver=skse->RuntimeVersion();
    const auto packed=startup::versionOf(ver);
    const auto profile=startup::profile(packed,skse->IsEditor());
    g_gogDiagnosticPath=packed[3]==1;
    if (!startup::admitted(profile)) {
        const char* reason=profile==startup::Profile::editor ? "editor" :
            profile==startup::Profile::unsupportedStore ? "unsupported-store" : "unsupported-version";
        if (g_log) g_log->error("[Startup] {} runtime={} store={}",reason,ver.string("."),packed[3]);
        else OutputDebugStringW(L"MetaHead Studio: unsupported host, store or runtime.");
        return false;
    }
    try {
        const auto file=startup::processFileVersion();
        if (!file || !startup::matchesFile(packed,*file)) {
            if (g_log) g_log->error("[Startup] executable-version-mismatch SKSE reports {}. Check the executable and matching SKSE build.",ver.string("."));
            return false;
        }
        const auto path=startup::databasePath(*file);
        const auto status=startup::checkAddressLibrary(path,*file,startup::sceneEntries(*file),
            &g_receiverFactoryAvailable,&startup::installedServices);
        if (g_log) g_log->info("[Startup] SKSE={} game={} store={} library='{}' status={}",
            REL::Version::unpack(skse->SKSEVersion()).string("."),ver.string("."),packed[3],path.string(),startup::describe(status));
        if (status!=startup::DatabaseStatus::ready) return false;
        if (const char* missing=startup::hostServices(skse,true)) {
            if (g_log) g_log->error("[Startup] unavailable SKSE service '{}'. No callbacks installed.",missing);
            return false;
        }
    } catch (const std::exception& e) {
        if (g_log) g_log->error("[Startup] validation failed before initialization: {}",e.what());
        return false;
    }
    SKSE::Init(skse, false);
    auto* tasks = SKSE::GetTaskInterface();
    auto* ser = SKSE::GetSerializationInterface();
    auto* messaging = SKSE::GetMessagingInterface();
    const auto activation=startup::activate(tasks!=nullptr,ser!=nullptr,messaging!=nullptr,
        [&]{return InstallStudioEngineHooks(*messaging);},[&] {
            g_skseLoad=skse;
            g_tasks=tasks;
            ser->SetUniqueID(kCosavePluginUid);
            ser->SetRevertCallback(OnCosaveRevert);
            ser->SetSaveCallback(OnCosaveSave);
            ser->SetLoadCallback(OnCosaveLoad);
        });
    if (activation!=startup::Activation::started) {
        if (g_log) g_log->error("[Startup] scene activation declined; task={} save={} messaging={} sceneUnavailable={}",
            tasks!=nullptr,ser!=nullptr,messaging!=nullptr,activation==startup::Activation::sceneUnavailable);
        return false;
    }
    const auto* papyrus=static_cast<const SKSE::detail::SKSEPapyrusInterface*>(skse->QueryInterface(SKSE::LoadInterface::kPapyrus));
    if ((!papyrus || !papyrus->Register || !metahead_script::Install(g_epoch, SubmitForSession)) && g_log)
        g_log->warn("Papyrus bridge registration unavailable; native Studio and SDK remain available.");

    if (g_log) {
        g_log->info("MetaHead Studio " MHS_PRODUCT_VERSION_STRING ", framework " MHS_VERSION_STRING ", resource pack/7 + legacy pack/6, reference-scoped FaceGen loaded on runtime {}.{}.{}.{}",
                    ver[0], ver[1], ver[2], ver[3]);
    }
    return true;
}
