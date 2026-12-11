#pragma once

#include "../src/metahead-framework/runtime_plugin_host.h"
#include <cstdio>
#include <stdexcept>
#include <string_view>

namespace runtime_host_test {
using namespace SKSE;
template<class> struct UnexpectedCall;
template<class Ret,class... Args> struct UnexpectedCall<Ret (*)(Args...)> {
    static Ret invoke(Args...) { throw std::runtime_error("Preflight executed an SKSE service"); }
};
template<class F> void present(F& field) { field=&UnexpectedCall<F>::invoke; }

struct Host {
    detail::SKSEInterface base{};
    detail::SKSEMessagingInterface messages{};
    detail::SKSESerializationInterface save{};
    detail::SKSETaskInterface task{};
    detail::SKSEObjectInterface objects{};
    bool showMessaging=true,showSave=true,showTask=true,showObjects=true;
    unsigned requests=0;
    static inline Host* current=nullptr;
    Host() {
        current=this;
        base.skseVersion=0x02000140u;  // Official packed version of SKSE 2.0.20.
        base.QueryInterface=[](std::uint32_t id)->void* {
            auto& h=*current;
            ++h.requests;
            switch (id) {
            case LoadInterface::kMessaging: return h.showMessaging ? &h.messages : nullptr;
            case LoadInterface::kSerialization: return h.showSave ? &h.save : nullptr;
            case LoadInterface::kTask: return h.showTask ? &h.task : nullptr;
            case LoadInterface::kObject: return h.showObjects ? &h.objects : nullptr;
            default: return nullptr;
            }
        };
        present(base.GetPluginHandle); present(base.GetReleaseIndex); present(base.GetPluginInfo);
        present(messages.RegisterListener); present(messages.GetEventDispatcher);
        present(objects.GetDelayFunctorManager); present(objects.GetObjectRegistry); present(objects.GetPersistentObjectStorage);
        present(task.AddTask);
        present(save.SetUniqueID); present(save.SetLoadCallback); present(save.SetSaveCallback); present(save.SetRevertCallback);
        present(save.WriteRecord); present(save.GetNextRecordInfo); present(save.ReadRecordData); present(save.ResolveFormId);
    }
};

template<class Mutate> void exercise(const char* name, const char* expectedFramework, const char* expectedInspector, Mutate alter) {
    Host fake;
    alter(fake);
    const auto* abi=reinterpret_cast<const LoadInterface*>(&fake.base);
    const auto reason=[&](bool full) {
        const auto* rejected=metahead::startup::hostServices(abi,full);
        return rejected ? std::string_view(rejected) : std::string_view("ready");
    };
    if (reason(true)!=expectedFramework || reason(false)!=expectedInspector) throw std::runtime_error(name);
    std::printf("%s %s %s\n",name,expectedFramework,expectedInspector);
}

inline int run() {
    try {
        if (std::string_view(metahead::startup::hostServices(nullptr,true))!="host-interface") return 1;
        std::puts("null-host host-interface host-interface");
        {
            Host previous;
            previous.base.skseVersion=0x02000130u;
            previous.base.GetPluginInfo=nullptr;
            const auto* abi=reinterpret_cast<const LoadInterface*>(&previous.base);
            for (const bool full:{false,true}) {
                const auto* reason=metahead::startup::hostServices(abi,full);
                if (!reason || std::string_view(reason)!="runtime-extender-too-old" || previous.requests) return 1;
            }
            std::puts("old-version-before-any-service runtime-extender-too-old runtime-extender-too-old");
        }
        exercise("all-services","ready","ready",[](auto&){});
        exercise("no-query","host-interface","host-interface",[](auto& h){h.base.QueryInterface=nullptr;});
        exercise("no-handle","host-interface","host-interface",[](auto& h){h.base.GetPluginHandle=nullptr;});
        exercise("no-release-index","host-interface","host-interface",[](auto& h){h.base.GetReleaseIndex=nullptr;});
        exercise("no-plugin-info","host-interface","host-interface",[](auto& h){h.base.GetPluginInfo=nullptr;});
        exercise("no-messaging","messaging","messaging",[](auto& h){h.showMessaging=false;});
        exercise("no-register-listener","messaging","messaging",[](auto& h){h.messages.RegisterListener=nullptr;});
        exercise("no-dispatcher","messaging","messaging",[](auto& h){h.messages.GetEventDispatcher=nullptr;});
        exercise("optional-objects-absent","ready","ready",[](auto& h){h.showObjects=false;});
        exercise("partial-objects-delay","objects","objects",[](auto& h){h.objects.GetDelayFunctorManager=nullptr;});
        exercise("partial-objects-registry","objects","objects",[](auto& h){h.objects.GetObjectRegistry=nullptr;});
        exercise("partial-objects-storage","objects","objects",[](auto& h){h.objects.GetPersistentObjectStorage=nullptr;});
        exercise("no-tasks","game-thread-tasks","ready",[](auto& h){h.showTask=false;});
        exercise("no-enqueue","game-thread-tasks","ready",[](auto& h){h.task.AddTask=nullptr;});
        exercise("no-serialization","save-serialization","ready",[](auto& h){h.showSave=false;});
        exercise("no-set-id","save-serialization","ready",[](auto& h){h.save.SetUniqueID=nullptr;});
        exercise("no-revert","save-serialization","ready",[](auto& h){h.save.SetRevertCallback=nullptr;});
        exercise("no-save","save-serialization","ready",[](auto& h){h.save.SetSaveCallback=nullptr;});
        exercise("no-load","save-serialization","ready",[](auto& h){h.save.SetLoadCallback=nullptr;});
        exercise("no-write-record","save-serialization","ready",[](auto& h){h.save.WriteRecord=nullptr;});
        exercise("no-next-record","save-serialization","ready",[](auto& h){h.save.GetNextRecordInfo=nullptr;});
        exercise("no-read-record","save-serialization","ready",[](auto& h){h.save.ReadRecordData=nullptr;});
        exercise("no-form-resolution","save-serialization","ready",[](auto& h){h.save.ResolveFormId=nullptr;});
    } catch (const std::exception& e) {
        std::fprintf(stderr,"%s\n",e.what()); return 1;
    }
    return 0;
}
}
