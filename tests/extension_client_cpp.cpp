#include <windows.h>
#include "../include/MetaHeadStudio/API.h"

extern "C" int cpp_client_probe(HMODULE dll) {
    const auto discover=reinterpret_cast<MHS_GetAPIFn>(GetProcAddress(dll,"MetaHeadStudio_GetAPI"));
    const auto* api=discover ? reinterpret_cast<const MHS_API2*>(discover(MHS_ABI_V2)) : nullptr;
    if (!api || api->base.size!=sizeof(*api) || api->base.version!=MHS_ABI_V2) return 0;
    bool invoked=false;
    MHS_Action inspect{sizeof(MHS_Action),"test.cpp.inspect","Inspect original",[](uint32_t,void* user){
        *static_cast<bool*>(user)=true;
    },&invoked};
    uint64_t token{};
    return api->register_action(&inspect,&token)==MHS_OK && token && api->unregister_action(token)==MHS_OK &&
        api->unregister_action(token)==MHS_NOT_FOUND && !invoked;
}
