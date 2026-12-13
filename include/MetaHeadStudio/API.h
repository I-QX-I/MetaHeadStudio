#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { MHS_ABI_V1 = 1, MHS_PACK_ID = 65, MHS_PART_ID = 131, MHS_LABEL = 256 };
enum MHS_Operation { MHS_LIST_PACK = 1, MHS_LIST_PART, MHS_QUERY_ACTOR, MHS_EQUIP, MHS_RESTORE, MHS_SET_PART,
    MHS_SET_EXTERNAL_PART, MHS_MATCH_HAIR, MHS_SKIN_CHANGED };
enum MHS_Part { MHS_HAIR = 0, MHS_BROW, MHS_LASH, MHS_BEARD };
enum MHS_Status {
    MHS_OK = 0, MHS_BAD_ARGUMENT, MHS_NOT_READY, MHS_BUSY, MHS_SAVE_CHANGED,
    MHS_NOT_FOUND, MHS_ACTOR_UNLOADED, MHS_ASSEMBLY_FAILED, MHS_INTERNAL_ERROR
};

/* Windows x64, default packing. All strings are NUL-terminated UTF-8.
   For lists, index is zero-based. A past-end result includes the total. */
typedef struct MHS_Request {
    uint32_t size, operation, actor, index, part;
    char pack[MHS_PACK_ID], key[MHS_PART_ID];
} MHS_Request;

typedef struct MHS_Result {
    uint32_t size, status, actor, total, assigned, geometry_active, material_active;
    uint32_t hair_count, brow_count, lash_count, beard_count;
    char pack[MHS_PACK_ID], key[MHS_PART_ID], name[MHS_LABEL];
} MHS_Result;

/* Submit copies the request. An accepted request produces one callback on the
   game thread while the process runs. The result is valid during the callback.
   Keep callback code/context loaded until completion. No exception may escape. */
typedef void (*MHS_Callback)(const MHS_Result* result, void* context);
typedef struct MHS_API {
    uint32_t size, version;
    uint32_t (*submit)(const MHS_Request* request, MHS_Callback complete, void* context);
} MHS_API;
typedef const MHS_API* (*MHS_GetAPIFn)(uint32_t version);

enum { MHS_ABI_V2 = 2 };
/* A registered button appears in Studio > Settings. The callback receives the
   selected reference on the game thread. It can submit V1 requests. Unregister
   before freeing context or unloading code. MHS_BUSY means a callback is still
   running and unregister must be retried. No exception may cross this boundary. */
typedef void (*MHS_ActionCallback)(uint32_t actor, void* context);
typedef struct MHS_Action {
    uint32_t size;
    char id[MHS_PACK_ID], label[MHS_LABEL];
    MHS_ActionCallback run;
    void* context;
} MHS_Action;
typedef struct MHS_API2 {
    MHS_API base;
    uint32_t (*register_action)(const MHS_Action* action, uint64_t* token);
    uint32_t (*unregister_action)(uint64_t token);
} MHS_API2;

enum { MHS_ABI_V3=3, MHS_CAP_ORIGINAL_FACE_PARTS=1, MHS_CAP_EXPLICIT_HAIR_FIT=2, MHS_CAP_SKIN_CHANGED=4 };
/* V3 submit accepts MHS_SET_EXTERNAL_PART with part HAIR/BROW/BEARD, key =
   defining plugin filename, index = local FormID. An empty key and index zero
   restore that slot. MHS_MATCH_HAIR explicitly fits the actor's current external
   hair. MHS_SKIN_CHANGED invalidates the named mounted actor's material after a provider
   changes pixels in place. Submit once per completed skin edit. The normal renderer owns
   continuous rain/sweat. The callback acknowledges invalidation; a bake can finish later. */
typedef struct MHS_API3 {
    MHS_API2 v2;
    uint64_t capabilities;
} MHS_API3;

enum { MHS_ABI_V4=4, MHS_CAP_STUDIO_EVENTS=8 };
enum MHS_EventKind {
    MHS_STUDIO_OPENED=1, MHS_TARGET_CHANGED=2, MHS_STUDIO_CLOSED=4, MHS_ALL_STUDIO_EVENTS=7
};
enum MHS_EventFlag { MHS_PRESERVE_CAMERA=1 };
/* Observational events on the game thread, outside Studio locks. The reference
   is a FormID, never a pointer. Session is transient. A load can cancel a
   session without a close notification. Do not retain actor IDs across saves.
   Callbacks may submit requests. Do not block, change menus or throw here.
   The event pointer expires on return. Unsubscribe before freeing context.
   If busy, retry after the callback returns. */
typedef struct MHS_Event {
    uint32_t size, kind, actor, flags;
    uint64_t session;
} MHS_Event;
typedef void (*MHS_EventCallback)(const MHS_Event* event,void* context);
typedef struct MHS_Subscription {
    uint32_t size, mask;
    MHS_EventCallback receive;
    void* context;
} MHS_Subscription;
typedef struct MHS_API4 {
    MHS_API3 v3;
    uint32_t (*subscribe)(const MHS_Subscription* subscription,uint64_t* token);
    uint32_t (*unsubscribe)(uint64_t token);
} MHS_API4;

#ifdef __cplusplus
}
#endif
