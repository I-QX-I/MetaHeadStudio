#pragma once
#include "runtime_admission.h"
#include <SKSE/SKSE.h>
#include <SKSE/Impl/Stubs.h>
#include <windows.h>

namespace metahead::startup {
inline constexpr REL::Version minimumExtender{2,0,20,0};
inline bool supportedExtender(const SKSE::QueryInterface* host) {
    // SKSEVersion is the first word even on the short legacy interface.
    return host && host->SKSEVersion()>=minimumExtender.pack();
}
inline Version versionOf(REL::Version v) { return {v[0],v[1],v[2],v[3]}; }

inline constexpr SKSE::PluginVersionData declaration(std::string_view name,REL::Version version) {
    SKSE::PluginVersionData data{};
    data.PluginName(name);
    data.AuthorName("MetaHead Studio");
    data.PluginVersion(version);
    data.UsesAddressLibrary();
    data.UsesNoStructs();  // Runtime-selected layouts on both sides of 1.6.629.
    data.MinimumRequiredXSEVersion(minimumExtender);
    return data;
}

inline bool legacyQuery(const SKSE::PluginVersionData& data,const SKSE::QueryInterface* host,SKSE::PluginInfo* out) {
    if (!out) return false;
    *out={SKSE::PluginInfo::kVersion,data.pluginName,data.pluginVersion};
    return !host || (supportedExtender(host) && admitted(profile(versionOf(host->RuntimeVersion()),host->IsEditor())));
}

inline std::optional<Version> processFileVersion() {
    std::wstring file(32768,L'\0');
    const auto n=GetModuleFileNameW(nullptr,file.data(),static_cast<DWORD>(file.size()));
    if (!n || n>=file.size()) return {};
    file.resize(n);
    if (auto v=REL::GetFileVersion(file.c_str())) return versionOf(*v);
    return {};
}

inline std::filesystem::path databasePath(Version file) {
    // CommonLib opens the virtual Data tree relative to the game working directory.
    return std::filesystem::path("Data")/"SKSE"/"Plugins"/addressLibraryName(file);
}

inline const char* hostServices(const SKSE::LoadInterface* skse,bool needCharacterState) {
    using namespace SKSE;
    const auto* host=reinterpret_cast<const detail::SKSEInterface*>(skse);
    if (!host) return "host-interface";
    if (!supportedExtender(skse)) return "runtime-extender-too-old";
    if (!host->QueryInterface || !host->GetPluginHandle || !host->GetReleaseIndex || !host->GetPluginInfo)
        return "host-interface";
    const auto* messaging=static_cast<const detail::SKSEMessagingInterface*>(skse->QueryInterface(LoadInterface::kMessaging));
    if (!messaging || !messaging->RegisterListener || !messaging->GetEventDispatcher) return "messaging";
    // CommonLib initializes these three optional object services when a host
    // advertises that interface. A partial table cannot be initialized safely.
    const auto* objects=static_cast<const detail::SKSEObjectInterface*>(skse->QueryInterface(LoadInterface::kObject));
    if (objects && (!objects->GetDelayFunctorManager || !objects->GetObjectRegistry || !objects->GetPersistentObjectStorage))
        return "objects";
    if (!needCharacterState) return nullptr;
    const auto* task=static_cast<const detail::SKSETaskInterface*>(skse->QueryInterface(LoadInterface::kTask));
    if (!task || !task->AddTask) return "game-thread-tasks";
    const auto* ser=static_cast<const detail::SKSESerializationInterface*>(skse->QueryInterface(LoadInterface::kSerialization));
    if (!ser || !ser->SetUniqueID || !ser->SetRevertCallback || !ser->SetSaveCallback || !ser->SetLoadCallback ||
        !ser->WriteRecord || !ser->GetNextRecordInfo || !ser->ReadRecordData || !ser->ResolveFormId)
        return "save-serialization";
    return nullptr;
}
}

