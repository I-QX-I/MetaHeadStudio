#include <windows.h>
#include <string.h>
#include "../../include/MetaHeadStudio/API.h"

static void show_first_head(const MHS_Result* result, void* user) {
    (void)user;
    if (result->status==MHS_OK) OutputDebugStringA(result->pack);
}

/* Call after a playable save has loaded. */
uint32_t list_first_metahead(void) {
    HMODULE module=GetModuleHandleW(L"MetaHeadFramework.dll");
    MHS_GetAPIFn discover=module ? (MHS_GetAPIFn)GetProcAddress(module,"MetaHeadStudio_GetAPI") : NULL;
    const MHS_API* api=discover ? discover(MHS_ABI_V1) : NULL;
    MHS_Request query={0};
    if (!api || api->size<sizeof(*api)) return MHS_NOT_READY;
    query.size=sizeof(query);
    query.operation=MHS_LIST_PACK;
    return api->submit(&query,show_first_head,NULL);
}

/* Wire the two functions to separate user actions. Use the defining plugin and
   its local form ID for the part the player chose, even when two IDs coincide. */
static uint32_t submit_part_action(MHS_Request* request,MHS_Callback callback,void* context,uint64_t required) {
    HMODULE module=GetModuleHandleW(L"MetaHeadFramework.dll");
    MHS_GetAPIFn discover=module ? (MHS_GetAPIFn)GetProcAddress(module,"MetaHeadStudio_GetAPI") : NULL;
    const MHS_API3* api=discover ? (const MHS_API3*)discover(MHS_ABI_V3) : NULL;
    if (!api || api->v2.base.size<sizeof(*api) || !(api->capabilities & required)) return MHS_NOT_READY;
    return api->v2.base.submit(request,callback,context);
}

uint32_t try_local_part(uint32_t actor,uint32_t part,const char* plugin,uint32_t local,MHS_Callback complete,void* context) {
    MHS_Request req={0};
    req.size=sizeof(req);req.operation=MHS_SET_EXTERNAL_PART;req.actor=actor;req.part=part;req.index=local;
    if (!plugin || strlen(plugin)>=sizeof(req.key)) return MHS_BAD_ARGUMENT;
    memcpy(req.key,plugin,strlen(plugin)+1);
    return submit_part_action(&req,complete,context,MHS_CAP_ORIGINAL_FACE_PARTS);
}

uint32_t match_selected_hair(uint32_t actor,MHS_Callback complete,void* context) {
    MHS_Request req={0};
    req.size=sizeof(req);req.operation=MHS_MATCH_HAIR;req.actor=actor;
    return submit_part_action(&req,complete,context,MHS_CAP_EXPLICIT_HAIR_FIT);
}
