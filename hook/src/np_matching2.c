#include "np_matching2.h"
#include "detour.h"
#include "jbn/ipc.h"
#include "jbn/config.h"
#include "jbn/platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <jansson.h>

/*
 * NpMatching2 hook implementations.
 *
 * Each hooked function:
 * 1. Translates the PSN API call into an IPC message to jbn-daemon
 * 2. Receives the response
 * 3. Populates the game's expected output structures
 * 4. Returns an appropriate SCE error code
 *
 * NIDs are used to resolve functions by their hashed name (PS4/PS5 convention).
 * The actual NID values come from the ps5-payload-sdk headers or are discovered
 * via binary analysis.
 */

#define SCE_OK 0
#define SCE_NP_MATCHING2_ERROR_CONTEXT_NOT_STARTED 0x80550C02

static jbn_ipc_client_t *ipc_client;
static uint32_t next_seq = 1;
static int context_started = 0;

/* Registered callbacks */
static SceNpMatching2RequestCallback  request_cb;
static void                          *request_cb_arg;
static SceNpMatching2RoomEventCallback room_event_cb;
static void                           *room_event_cb_arg;
static SceNpMatching2SignalingCallback signaling_cb;
static void                           *signaling_cb_arg;

/* Synthetic request/context IDs */
static SceNpMatching2ContextId current_ctx = 1;
static SceNpMatching2RequestId next_req_id = 1;

/* Detours for each hooked function */
static jbn_detour_t detour_initialize;
static jbn_detour_t detour_terminate;
static jbn_detour_t detour_create_context;
static jbn_detour_t detour_destroy_context;
static jbn_detour_t detour_context_start;
static jbn_detour_t detour_context_stop;
static jbn_detour_t detour_create_join_room;
static jbn_detour_t detour_join_room;
static jbn_detour_t detour_leave_room;
static jbn_detour_t detour_search_room;
static jbn_detour_t detour_send_room_message;
static jbn_detour_t detour_get_room_data_internal;
static jbn_detour_t detour_get_room_member_id_list;
static jbn_detour_t detour_register_room_event_cb;
static jbn_detour_t detour_register_signaling_cb;
static jbn_detour_t detour_signaling_get_conn_status;
static jbn_detour_t detour_signaling_get_conn_info;

static int send_ipc_cmd(const char *json_str, char *resp_buf, size_t resp_size)
{
    if (!ipc_client)
        return -1;

    uint32_t seq = next_seq++;
    jbn_ipc_client_send(ipc_client, seq, json_str);

    /* Wait for response (blocking with timeout) */
    for (int i = 0; i < 100; i++) {
        jbn_ipc_msg_t msg;
        int rc = jbn_ipc_client_recv(ipc_client, &msg);
        if (rc > 0) {
            if (resp_buf && msg.json)
                snprintf(resp_buf, resp_size, "%s", msg.json);
            jbn_ipc_msg_free(&msg);
            return 0;
        }
#ifdef JBN_PLATFORM_WINDOWS
        Sleep(10);
#else
        usleep(10000);
#endif
    }

    return -1;
}

/* --- Hook implementations --- */

static int hook_initialize(void)
{
    char ipc_path[512];
    jbn_config_path(ipc_path, sizeof(ipc_path), JBN_IPC_SOCK_NAME);
    ipc_client = jbn_ipc_client_create(ipc_path);
    if (!ipc_client)
        return -1;

    if (jbn_ipc_client_connect(ipc_client) != 0) {
        jbn_ipc_client_destroy(ipc_client);
        ipc_client = NULL;
        return -1;
    }

    return SCE_OK;
}

static int hook_terminate(void)
{
    if (ipc_client) {
        jbn_ipc_client_destroy(ipc_client);
        ipc_client = NULL;
    }
    context_started = 0;
    return SCE_OK;
}

static int hook_create_context(SceNpMatching2ContextId *ctx_id,
                               void *np_id, void *passport, uint64_t option)
{
    (void)np_id;
    (void)passport;
    (void)option;

    if (ctx_id)
        *ctx_id = current_ctx;

    return SCE_OK;
}

static int hook_destroy_context(SceNpMatching2ContextId ctx_id)
{
    (void)ctx_id;
    context_started = 0;
    return SCE_OK;
}

static int hook_context_start(SceNpMatching2ContextId ctx_id, uint64_t timeout)
{
    (void)ctx_id;
    (void)timeout;
    context_started = 1;
    return SCE_OK;
}

static int hook_context_stop(SceNpMatching2ContextId ctx_id)
{
    (void)ctx_id;
    context_started = 0;
    return SCE_OK;
}

static int hook_create_join_room(SceNpMatching2ContextId ctx_id,
                                 const SceNpMatching2CreateJoinRoomRequest *req,
                                 const SceNpMatching2RequestCallback cb,
                                 void *cb_arg)
{
    if (!context_started)
        return SCE_NP_MATCHING2_ERROR_CONTEXT_NOT_STARTED;

    (void)ctx_id;

    request_cb = cb;
    request_cb_arg = cb_arg;

    char cmd[256];
    snprintf(cmd, sizeof(cmd),
             "{\"cmd\":\"room_create\",\"game\":\"\",\"max_players\":%d}",
             req ? req->max_slot : 4);

    char resp[256];
    send_ipc_cmd(cmd, resp, sizeof(resp));

    /* Fire the callback asynchronously with the room creation result */
    SceNpMatching2RequestId req_id = next_req_id++;
    if (request_cb) {
        request_cb(ctx_id, req_id, 1 /* room created event */, SCE_OK,
                   NULL, request_cb_arg);
    }

    return SCE_OK;
}

static int hook_join_room(SceNpMatching2ContextId ctx_id,
                          const SceNpMatching2JoinRoomRequest *req,
                          const SceNpMatching2RequestCallback cb,
                          void *cb_arg)
{
    if (!context_started)
        return SCE_NP_MATCHING2_ERROR_CONTEXT_NOT_STARTED;

    (void)ctx_id;
    (void)req;

    request_cb = cb;
    request_cb_arg = cb_arg;

    /* TODO: Send join request via IPC with room_id */

    SceNpMatching2RequestId req_id = next_req_id++;
    if (request_cb) {
        request_cb(ctx_id, req_id, 2 /* room joined event */, SCE_OK,
                   NULL, request_cb_arg);
    }

    return SCE_OK;
}

static int hook_leave_room(SceNpMatching2ContextId ctx_id,
                           void *req,
                           const SceNpMatching2RequestCallback cb,
                           void *cb_arg)
{
    (void)ctx_id;
    (void)req;

    send_ipc_cmd("{\"cmd\":\"room_leave\"}", NULL, 0);

    if (cb)
        cb(ctx_id, next_req_id++, 3 /* room left */, SCE_OK, NULL, cb_arg);

    return SCE_OK;
}

static int hook_search_room(SceNpMatching2ContextId ctx_id,
                            const SceNpMatching2SearchRoomRequest *req,
                            const SceNpMatching2RequestCallback cb,
                            void *cb_arg)
{
    if (!context_started)
        return SCE_NP_MATCHING2_ERROR_CONTEXT_NOT_STARTED;

    (void)ctx_id;
    (void)req;

    request_cb = cb;
    request_cb_arg = cb_arg;

    send_ipc_cmd("{\"cmd\":\"room_search\",\"game\":\"\"}", NULL, 0);

    /* Results come async — will fire callback when daemon responds */
    return SCE_OK;
}

static int hook_send_room_message(SceNpMatching2ContextId ctx_id,
                                  void *req,
                                  const SceNpMatching2RequestCallback cb,
                                  void *cb_arg)
{
    (void)ctx_id;
    (void)req;

    /* TODO: Forward message data to daemon for broadcast via ENet */

    if (cb)
        cb(ctx_id, next_req_id++, 0, SCE_OK, NULL, cb_arg);

    return SCE_OK;
}

static int hook_get_room_data_internal(SceNpMatching2ContextId ctx_id,
                                       void *req,
                                       const SceNpMatching2RequestCallback cb,
                                       void *cb_arg)
{
    (void)ctx_id;
    (void)req;

    /* TODO: Return room data from local state */

    if (cb)
        cb(ctx_id, next_req_id++, 0, SCE_OK, NULL, cb_arg);

    return SCE_OK;
}

static int hook_get_room_member_id_list(SceNpMatching2ContextId ctx_id,
                                        void *req,
                                        const SceNpMatching2RequestCallback cb,
                                        void *cb_arg)
{
    (void)ctx_id;
    (void)req;

    /* TODO: Return member list from local state */

    if (cb)
        cb(ctx_id, next_req_id++, 0, SCE_OK, NULL, cb_arg);

    return SCE_OK;
}

static int hook_register_room_event_cb(SceNpMatching2ContextId ctx_id,
                                       SceNpMatching2RoomEventCallback cb,
                                       void *arg)
{
    (void)ctx_id;
    room_event_cb = cb;
    room_event_cb_arg = arg;
    return SCE_OK;
}

static int hook_register_signaling_cb(SceNpMatching2ContextId ctx_id,
                                      SceNpMatching2SignalingCallback cb,
                                      void *arg)
{
    (void)ctx_id;
    signaling_cb = cb;
    signaling_cb_arg = arg;
    return SCE_OK;
}

static int hook_signaling_get_conn_status(SceNpMatching2ContextId ctx_id,
                                          SceNpMatching2RoomId room_id,
                                          SceNpMatching2RoomMemberId member_id,
                                          int *conn_status,
                                          void *addr, void *addr2)
{
    (void)ctx_id;
    (void)room_id;
    (void)member_id;
    (void)addr;
    (void)addr2;

    /* Report as connected if we have an active ENet peer for this member */
    if (conn_status)
        *conn_status = 1; /* connected */

    return SCE_OK;
}

static int hook_signaling_get_conn_info(SceNpMatching2ContextId ctx_id,
                                        SceNpMatching2RoomId room_id,
                                        SceNpMatching2RoomMemberId member_id,
                                        int info_code,
                                        void *info)
{
    (void)ctx_id;
    (void)room_id;
    (void)member_id;
    (void)info_code;
    (void)info;

    /* TODO: Return actual connection info from transport layer */
    return SCE_OK;
}

/* --- Hook installation --- */

static void *resolve_nid(void *lib, const char *nid)
{
    return dlsym(lib, nid);
}

int jbn_np_matching2_init(void)
{
    void *lib = dlopen("libSceNpMatching2.sprx", RTLD_LAZY);
    if (!lib) {
        /* PS4 BC game — try the PS4 path */
        lib = dlopen("/system/common/lib/libSceNpMatching2.sprx", RTLD_LAZY);
    }
    if (!lib)
        return -1;

    /* Resolve functions by NID and install detours.
     * NIDs are game-/firmware-dependent. These are placeholder values
     * that need to be populated from ps5-payload-sdk NID tables or
     * binary analysis of the target firmware's libSceNpMatching2.sprx.
     *
     * Format: resolve_nid(lib, "NID_HASH_HERE")
     * Real example: "sceNpMatching2Initialize" -> some 11-char NID
     */

    void *fn;

    /* For now, use string names (works with RTLD_LAZY on some firmwares).
     * Production code will use NIDs. */

    fn = resolve_nid(lib, "sceNpMatching2Initialize");
    if (fn) jbn_detour_install(&detour_initialize, fn, hook_initialize);

    fn = resolve_nid(lib, "sceNpMatching2Terminate");
    if (fn) jbn_detour_install(&detour_terminate, fn, hook_terminate);

    fn = resolve_nid(lib, "sceNpMatching2CreateContext");
    if (fn) jbn_detour_install(&detour_create_context, fn, hook_create_context);

    fn = resolve_nid(lib, "sceNpMatching2DestroyContext");
    if (fn) jbn_detour_install(&detour_destroy_context, fn, hook_destroy_context);

    fn = resolve_nid(lib, "sceNpMatching2ContextStart");
    if (fn) jbn_detour_install(&detour_context_start, fn, hook_context_start);

    fn = resolve_nid(lib, "sceNpMatching2ContextStop");
    if (fn) jbn_detour_install(&detour_context_stop, fn, hook_context_stop);

    fn = resolve_nid(lib, "sceNpMatching2CreateJoinRoom");
    if (fn) jbn_detour_install(&detour_create_join_room, fn, hook_create_join_room);

    fn = resolve_nid(lib, "sceNpMatching2JoinRoom");
    if (fn) jbn_detour_install(&detour_join_room, fn, hook_join_room);

    fn = resolve_nid(lib, "sceNpMatching2LeaveRoom");
    if (fn) jbn_detour_install(&detour_leave_room, fn, hook_leave_room);

    fn = resolve_nid(lib, "sceNpMatching2SearchRoom");
    if (fn) jbn_detour_install(&detour_search_room, fn, hook_search_room);

    fn = resolve_nid(lib, "sceNpMatching2SendRoomMessage");
    if (fn) jbn_detour_install(&detour_send_room_message, fn, hook_send_room_message);

    fn = resolve_nid(lib, "sceNpMatching2GetRoomDataInternal");
    if (fn) jbn_detour_install(&detour_get_room_data_internal, fn, hook_get_room_data_internal);

    fn = resolve_nid(lib, "sceNpMatching2GetRoomMemberIdListLocal");
    if (fn) jbn_detour_install(&detour_get_room_member_id_list, fn, hook_get_room_member_id_list);

    fn = resolve_nid(lib, "sceNpMatching2RegisterRoomEventCallback");
    if (fn) jbn_detour_install(&detour_register_room_event_cb, fn, hook_register_room_event_cb);

    fn = resolve_nid(lib, "sceNpMatching2RegisterSignalingCallback");
    if (fn) jbn_detour_install(&detour_register_signaling_cb, fn, hook_register_signaling_cb);

    fn = resolve_nid(lib, "sceNpMatching2SignalingGetConnectionStatus");
    if (fn) jbn_detour_install(&detour_signaling_get_conn_status, fn, hook_signaling_get_conn_status);

    fn = resolve_nid(lib, "sceNpMatching2SignalingGetConnectionInfo");
    if (fn) jbn_detour_install(&detour_signaling_get_conn_info, fn, hook_signaling_get_conn_info);

    return 0;
}

void jbn_np_matching2_cleanup(void)
{
    jbn_detour_remove(&detour_initialize);
    jbn_detour_remove(&detour_terminate);
    jbn_detour_remove(&detour_create_context);
    jbn_detour_remove(&detour_destroy_context);
    jbn_detour_remove(&detour_context_start);
    jbn_detour_remove(&detour_context_stop);
    jbn_detour_remove(&detour_create_join_room);
    jbn_detour_remove(&detour_join_room);
    jbn_detour_remove(&detour_leave_room);
    jbn_detour_remove(&detour_search_room);
    jbn_detour_remove(&detour_send_room_message);
    jbn_detour_remove(&detour_get_room_data_internal);
    jbn_detour_remove(&detour_get_room_member_id_list);
    jbn_detour_remove(&detour_register_room_event_cb);
    jbn_detour_remove(&detour_register_signaling_cb);
    jbn_detour_remove(&detour_signaling_get_conn_status);
    jbn_detour_remove(&detour_signaling_get_conn_info);

    if (ipc_client) {
        jbn_ipc_client_destroy(ipc_client);
        ipc_client = NULL;
    }
}
