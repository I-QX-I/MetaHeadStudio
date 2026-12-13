#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <windows.h>
#include <array>
#include <cstring>
#include "../../include/MetaHeadStudio/API.h"
#include "../../src/metahead-framework/runtime_plugin_host.h"

namespace {
const MHS_API2* studio=nullptr;
std::array<uint64_t,5> tokens{};
uint64_t observer=0;

void ShowResult(const MHS_Result* result,void*) {
    auto* console=RE::ConsoleLog::GetSingleton();
    if (console) console->Print("MetaHead %08X: status=%u pack=%s geometry=%u material=%u",result->actor,
        result->status,result->assigned ? result->pack : "(original)",result->geometry_active,result->material_active);
}
void Submit(uint32_t actor,uint32_t operation) {
    MHS_Request request{};
    request.size=sizeof(request);
    request.operation=operation;
    request.actor=actor;
    if (operation==MHS_SET_PART) {
        // This button explicitly advertises the optional example donor chosen by this mod's author.
        request.part=MHS_HAIR;
        strcpy_s(request.key,"default-male:hair");
    }
    const auto status=studio->base.submit(&request,ShowResult,nullptr);
    if (status!=MHS_OK) {
        if (auto* console=RE::ConsoleLog::GetSingleton()) console->Print("MetaHead %08X: rejected=%u",actor,status);
    }
}
void OnMessage(SKSE::MessagingInterface::Message* msg) {
    if (msg->type!=SKSE::MessagingInterface::kPostLoad || tokens[0]) return;
    auto module=GetModuleHandleW(L"MetaHeadFramework.dll");
    auto discover=module ? reinterpret_cast<MHS_GetAPIFn>(GetProcAddress(module,"MetaHeadStudio_GetAPI")) : nullptr;
    studio=discover ? reinterpret_cast<const MHS_API2*>(discover(MHS_ABI_V2)) : nullptr;
    if (!studio || studio->base.size<sizeof(MHS_API2) || studio->base.version!=MHS_ABI_V2 ||
        !studio->register_action || !studio->unregister_action || !studio->base.submit) return;
    const auto* v3=reinterpret_cast<const MHS_API3*>(discover(MHS_ABI_V3));
    const auto* v4=reinterpret_cast<const MHS_API4*>(discover(MHS_ABI_V4));
    const std::array<MHS_Action,5> actions{{
        {sizeof(MHS_Action),"example.inspect","查看当前角色的头包",[](uint32_t a,void*){Submit(a,MHS_QUERY_ACTOR);},nullptr},
        {sizeof(MHS_Action),"example.borrow","为当前角色试戴示例里昂发型",[](uint32_t a,void*){Submit(a,MHS_SET_PART);},nullptr},
        {sizeof(MHS_Action),"example.restore","恢复当前角色的原貌",[](uint32_t a,void*){Submit(a,MHS_RESTORE);},nullptr},
        {sizeof(MHS_Action),"example.refresh","重新读取当前角色的皮肤",[](uint32_t a,void*){Submit(a,MHS_SKIN_CHANGED);},nullptr},
        {sizeof(MHS_Action),"example.fit","匹配当前角色的外部发型",[](uint32_t a,void*){Submit(a,MHS_MATCH_HAIR);},nullptr}
    }};
    constexpr auto needed=MHS_CAP_EXPLICIT_HAIR_FIT|MHS_CAP_SKIN_CHANGED;
    const bool extended=v3 && v3->v2.base.size>=sizeof(*v3) && v3->v2.base.version==MHS_ABI_V3 &&
        (v3->capabilities & needed)==needed;
    for (size_t i=0;i<(extended ? actions.size() : 3u);++i) {
        if (studio->register_action(&actions[i],&tokens[i])!=MHS_OK) {
            while (i>0) { --i; studio->unregister_action(tokens[i]); tokens[i]=0; }
            return;
        }
    }
    // Read-only notification example. The module stays loaded for the life of
    // the game. A reloadable client must unsubscribe before destroying context.
    if (v4 && v4->v3.v2.base.size>=sizeof(*v4) && v4->v3.v2.base.version==MHS_ABI_V4 &&
        (v4->v3.capabilities & MHS_CAP_STUDIO_EVENTS) && v4->subscribe && v4->unsubscribe) {
        const MHS_Subscription watch{sizeof(MHS_Subscription),MHS_STUDIO_OPENED|MHS_TARGET_CHANGED,
            [](const MHS_Event* e,void*) {
                if (e && e->size>=sizeof(*e) && e->actor) Submit(e->actor,MHS_QUERY_ACTOR);
            },nullptr};
        v4->subscribe(&watch,&observer);
    }
}
}
SKSEPluginVersion=metahead::startup::declaration("MetaHeadStudioInspector",REL::Version{1,1,0,0});
SKSE_EXPORT bool SKSEPlugin_Query(const SKSE::QueryInterface* host,SKSE::PluginInfo* out) {
    return metahead::startup::legacyQuery(SKSEPlugin_Version,host,out);
}
SKSEPluginLoad(const SKSE::LoadInterface* skse) {
    namespace startup=metahead::startup;
    if (!startup::supportedExtender(skse)) return false;
    const auto packed=startup::versionOf(skse->RuntimeVersion());
    if (!startup::admitted(startup::profile(packed,skse->IsEditor()))) return false;
    try {
        const auto file=startup::processFileVersion();
        if (!file || !startup::matchesFile(packed,*file) || startup::hostServices(skse,false)) return false;
        const std::array<std::uint64_t,2> console=file->at(1)==5 ?
            std::array<std::uint64_t,2>{515064,50180} : std::array<std::uint64_t,2>{401203,51110};
        if (startup::checkAddressLibrary(startup::databasePath(*file),*file,console)!=startup::DatabaseStatus::ready)
            return false;
    } catch (const std::exception&) {return false;}
    SKSE::Init(skse,false);
    auto* messaging=SKSE::GetMessagingInterface();
    return messaging && messaging->RegisterListener(OnMessage);
}
