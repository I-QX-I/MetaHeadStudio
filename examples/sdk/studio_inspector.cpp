#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <windows.h>
#include <array>
#include <cstring>
#include "../../include/MetaHeadStudio/API.h"
#include "../../src/metahead-framework/runtime_plugin_host.h"

namespace {
const MHS_API2* studio=nullptr;
std::array<uint64_t,3> tokens{};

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
    if (!studio || studio->base.size<sizeof(MHS_API2)) return;
    const std::array<MHS_Action,3> actions{{
        {sizeof(MHS_Action),"example.inspect","查看当前角色的头包",[](uint32_t a,void*){Submit(a,MHS_QUERY_ACTOR);},nullptr},
        {sizeof(MHS_Action),"example.borrow","为当前角色试戴示例里昂发型",[](uint32_t a,void*){Submit(a,MHS_SET_PART);},nullptr},
        {sizeof(MHS_Action),"example.restore","恢复当前角色的原貌",[](uint32_t a,void*){Submit(a,MHS_RESTORE);},nullptr}
    }};
    for (size_t i=0;i<actions.size();++i) {
        if (studio->register_action(&actions[i],&tokens[i])!=MHS_OK) {
            while (i>0) { --i; studio->unregister_action(tokens[i]); tokens[i]=0; }
            return;
        }
    }
}
}
SKSEPluginVersion=metahead::startup::declaration("MetaHeadStudioInspector",REL::Version{1,0,0,0});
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
