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

#ifdef JBN_PLATFORM_HAS_POSIX
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

#ifdef JBN_PLATFORM_WINDOWS
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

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
#define SCE_NP_MATCHING2_ERROR_NOT_IN_ROOM         0x80550C10

/* Additional request structures interpreted by the hook.
 * Layouts derived from RPCN/ShadNet sources and SDK headers. */
typedef struct SceNpMatching2SendRoomMessageRequest {
    SceNpMatching2RoomId         room_id;
    uint8_t                      cast_type;   /* 1=unicast, 2=multicast, 3=broadcast */
    SceNpMatching2RoomMemberId  *dst_members;
    uint32_t                     dst_member_num;
    const void                  *msg;
    size_t                       msg_len;
} SceNpMatching2SendRoomMessageRequest;

typedef struct SceNpMatching2GetRoomDataInternalRequest {
    SceNpMatching2RoomId  room_id;
    void                 *attr_id;
    uint32_t              attr_id_num;
} SceNpMatching2GetRoomDataInternalRequest;

typedef struct SceNpMatching2GetRoomMemberIdListLocalRequest {
    SceNpMatching2RoomId  room_id;
} SceNpMatching2GetRoomMemberIdListLocalRequest;

typedef struct SceNpMatching2KickoutRoomMemberRequest {
    SceNpMatching2RoomId         room_id;
    SceNpMatching2RoomMemberId   member_id;
    uint8_t                      blocklist;
} SceNpMatching2KickoutRoomMemberRequest;

typedef struct SceNpMatching2GrantRoomOwnerRequest {
    SceNpMatching2RoomId         room_id;
    SceNpMatching2RoomMemberId   new_owner;
} SceNpMatching2GrantRoomOwnerRequest;

/* Signaling connection status values */
#define SCE_NP_MATCHING2_SIGNALING_CONN_STATUS_INACTIVE  0
#define SCE_NP_MATCHING2_SIGNALING_CONN_STATUS_PENDING   1
#define SCE_NP_MATCHING2_SIGNALING_CONN_STATUS_ACTIVE    2

/* Signaling connection info types */
#define SCE_NP_MATCHING2_SIGNALING_CONN_INFO_RTT    1
#define SCE_NP_MATCHING2_SIGNALING_CONN_INFO_ADDR   2
#define SCE_NP_MATCHING2_SIGNALING_CONN_INFO_STATUS 3

typedef struct SceNpMatching2SignalingConnectionInfo {
    uint32_t rtt_ms;
    struct {
        uint32_t addr;   /* IPv4, network byte order */
        uint16_t port;
    } address;
} SceNpMatching2SignalingConnectionInfo;

/* NpMatching2 room event IDs (from SDK) */
#define SCE_NP_MATCHING2_ROOM_EVENT_MEMBER_JOINED    0x1101
#define SCE_NP_MATCHING2_ROOM_EVENT_MEMBER_LEFT      0x1102
#define SCE_NP_MATCHING2_ROOM_EVENT_KICKEDOUT        0x1103
#define SCE_NP_MATCHING2_ROOM_EVENT_OWNER_CHANGED    0x1104
#define SCE_NP_MATCHING2_ROOM_EVENT_ROOM_DESTROYED   0x1105

/* NpMatching2 signaling event IDs */
#define SCE_NP_MATCHING2_SIGNALING_EVENT_CONNECTED    0x2101
#define SCE_NP_MATCHING2_SIGNALING_EVENT_DISCONNECTED 0x2102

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

/* --- Local room state machine --- */

typedef struct local_member {
    SceNpMatching2RoomMemberId member_id;
    int active;
} local_member_t;

typedef struct local_room_state {
    int      in_room;
    uint64_t room_id;
    int      is_host;
    uint16_t my_member_id;
    uint16_t max_slot;
    uint16_t cur_members;
    uint32_t flag_attr;
    local_member_t members[JBN_MAX_ROOM_MEMBERS];
    int member_count;
} local_room_state_t;

static local_room_state_t local_room;

/* Cached room data structure returned to the game */
static SceNpMatching2RoomDataInternal cached_room_data;

/* --- Pending async request tracking --- */

#define MAX_PENDING_REQUESTS 32

typedef struct pending_request {
    SceNpMatching2RequestId     req_id;
    SceNpMatching2ContextId     ctx_id;
    uint32_t                    ipc_seq;
    SceNpMatching2RequestCallback cb;
    void                       *cb_arg;
    uint16_t                    event_type;
    int                         active;
} pending_request_t;

static pending_request_t pending_requests[MAX_PENDING_REQUESTS];

static pending_request_t *alloc_pending(SceNpMatching2ContextId ctx_id,
                                        uint16_t event_type,
                                        SceNpMatching2RequestCallback cb,
                                        void *cb_arg)
{
    for (int i = 0; i < MAX_PENDING_REQUESTS; i++) {
        if (!pending_requests[i].active) {
            pending_request_t *p = &pending_requests[i];
            p->req_id = next_req_id++;
            p->ctx_id = ctx_id;
            p->ipc_seq = next_seq;
            p->cb = cb;
            p->cb_arg = cb_arg;
            p->event_type = event_type;
            p->active = 1;
            return p;
        }
    }
    return NULL;
}

static pending_request_t *find_pending_by_seq(uint32_t seq)
{
    for (int i = 0; i < MAX_PENDING_REQUESTS; i++) {
        if (pending_requests[i].active && pending_requests[i].ipc_seq == seq)
            return &pending_requests[i];
    }
    return NULL;
}

static void complete_pending(pending_request_t *p, int status, const void *data)
{
    if (p->cb)
        p->cb(p->ctx_id, p->req_id, p->event_type,
              status == 0 ? SCE_OK : -1, data, p->cb_arg);
    p->active = 0;
}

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
static jbn_detour_t detour_kickout_room_member;
static jbn_detour_t detour_grant_room_owner;
static jbn_detour_t detour_signaling_get_conn_status;
static jbn_detour_t detour_signaling_get_conn_info;

/* --- Helpers --- */

static void hex_encode(const uint8_t *data, size_t len, char *out, size_t out_len)
{
    size_t max = (out_len - 1) / 2;
    if (len > max)
        len = max;
    for (size_t i = 0; i < len; i++)
        snprintf(out + i * 2, 3, "%02x", data[i]);
    out[len * 2] = '\0';
}

static void reset_local_room(void)
{
    memset(&local_room, 0, sizeof(local_room));
    memset(&cached_room_data, 0, sizeof(cached_room_data));
}

static void add_local_member(SceNpMatching2RoomMemberId member_id)
{
    if (local_room.member_count >= JBN_MAX_ROOM_MEMBERS)
        return;
    for (int i = 0; i < local_room.member_count; i++) {
        if (local_room.members[i].member_id == member_id &&
            local_room.members[i].active)
            return; /* already tracked */
    }
    for (int i = 0; i < JBN_MAX_ROOM_MEMBERS; i++) {
        if (!local_room.members[i].active) {
            local_room.members[i].member_id = member_id;
            local_room.members[i].active = 1;
            local_room.member_count++;
            local_room.cur_members = (uint16_t)local_room.member_count;
            return;
        }
    }
}

static void remove_local_member(SceNpMatching2RoomMemberId member_id)
{
    for (int i = 0; i < JBN_MAX_ROOM_MEMBERS; i++) {
        if (local_room.members[i].active &&
            local_room.members[i].member_id == member_id) {
            local_room.members[i].active = 0;
            local_room.members[i].member_id = 0;
            local_room.member_count--;
            if (local_room.member_count < 0)
                local_room.member_count = 0;
            local_room.cur_members = (uint16_t)local_room.member_count;
            return;
        }
    }
}

static void sync_cached_room_data(void)
{
    cached_room_data.room_id = local_room.room_id;
    cached_room_data.max_slot = local_room.max_slot;
    cached_room_data.cur_members = local_room.cur_members;
    cached_room_data.flag_attr = local_room.flag_attr;
}

/* Process an asynchronous event pushed by the daemon (seq==0). */
static void handle_async_event(const char *json_str)
{
    json_error_t err;
    json_t *root = json_loads(json_str, 0, &err);
    if (!root)
        return;

    const char *event = json_string_value(json_object_get(root, "event"));
    if (!event) {
        json_decref(root);
        return;
    }

    if (strcmp(event, "member_joined") == 0) {
        uint16_t mid = (uint16_t)json_integer_value(
            json_object_get(root, "member_id"));
        if (mid > 0) {
            add_local_member(mid);
            sync_cached_room_data();
            if (room_event_cb) {
                room_event_cb(current_ctx, local_room.room_id,
                              SCE_NP_MATCHING2_ROOM_EVENT_MEMBER_JOINED,
                              NULL, room_event_cb_arg);
            }
        }

    } else if (strcmp(event, "member_left") == 0) {
        uint16_t mid = (uint16_t)json_integer_value(
            json_object_get(root, "member_id"));
        if (mid > 0) {
            remove_local_member(mid);
            sync_cached_room_data();
            if (room_event_cb) {
                room_event_cb(current_ctx, local_room.room_id,
                              SCE_NP_MATCHING2_ROOM_EVENT_MEMBER_LEFT,
                              NULL, room_event_cb_arg);
            }
        }

    } else if (strcmp(event, "kicked") == 0) {
        uint16_t mid = (uint16_t)json_integer_value(
            json_object_get(root, "member_id"));
        if (mid == local_room.my_member_id) {
            /* We were kicked */
            if (room_event_cb) {
                room_event_cb(current_ctx, local_room.room_id,
                              SCE_NP_MATCHING2_ROOM_EVENT_KICKEDOUT,
                              NULL, room_event_cb_arg);
            }
            reset_local_room();
        } else {
            remove_local_member(mid);
            sync_cached_room_data();
        }

    } else if (strcmp(event, "owner_changed") == 0) {
        uint16_t new_owner = (uint16_t)json_integer_value(
            json_object_get(root, "new_owner"));
        local_room.is_host = (new_owner == local_room.my_member_id) ? 1 : 0;
        if (room_event_cb) {
            room_event_cb(current_ctx, local_room.room_id,
                          SCE_NP_MATCHING2_ROOM_EVENT_OWNER_CHANGED,
                          NULL, room_event_cb_arg);
        }

    } else if (strcmp(event, "room_destroyed") == 0) {
        if (room_event_cb) {
            room_event_cb(current_ctx, local_room.room_id,
                          SCE_NP_MATCHING2_ROOM_EVENT_ROOM_DESTROYED,
                          NULL, room_event_cb_arg);
        }
        reset_local_room();

    } else if (strcmp(event, "signaling_connected") == 0) {
        uint16_t mid = (uint16_t)json_integer_value(
            json_object_get(root, "member_id"));
        if (signaling_cb) {
            signaling_cb(current_ctx, local_room.room_id, mid,
                         SCE_NP_MATCHING2_SIGNALING_EVENT_CONNECTED,
                         SCE_OK, NULL, signaling_cb_arg);
        }

    } else if (strcmp(event, "signaling_disconnected") == 0) {
        uint16_t mid = (uint16_t)json_integer_value(
            json_object_get(root, "member_id"));
        if (signaling_cb) {
            signaling_cb(current_ctx, local_room.room_id, mid,
                         SCE_NP_MATCHING2_SIGNALING_EVENT_DISCONNECTED,
                         SCE_OK, NULL, signaling_cb_arg);
        }
    }

    json_decref(root);
}

/* Drain any pending async events from the IPC connection. */
static void drain_async_events(void)
{
    if (!ipc_client)
        return;

    for (int i = 0; i < 16; i++) {
        jbn_ipc_msg_t msg;
        int rc = jbn_ipc_client_recv(ipc_client, &msg);
        if (rc <= 0)
            break;

        if (msg.seq == 0 && msg.json) {
            /* Async event from daemon */
            handle_async_event(msg.json);
        } else if (msg.seq != 0) {
            /* Response to a pending request */
            pending_request_t *p = find_pending_by_seq(msg.seq);
            if (p) {
                json_error_t err;
                json_t *root = json_loads(msg.json, 0, &err);
                int status = -1;
                if (root) {
                    const char *st = json_string_value(
                        json_object_get(root, "status"));
                    if (st && strcmp(st, "ok") == 0)
                        status = 0;
                    json_decref(root);
                }
                complete_pending(p, status, NULL);
            }
        }
        jbn_ipc_msg_free(&msg);
    }
}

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

    reset_local_room();
    memset(pending_requests, 0, sizeof(pending_requests));

    return SCE_OK;
}

static int hook_terminate(void)
{
    if (ipc_client) {
        jbn_ipc_client_destroy(ipc_client);
        ipc_client = NULL;
    }
    context_started = 0;
    reset_local_room();
    memset(pending_requests, 0, sizeof(pending_requests));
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
    reset_local_room();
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

    int max_slot = req ? req->max_slot : 4;
    uint32_t flag_attr = req ? req->flag_attr : 0;

    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_create"));
    json_object_set_new(cmd, "game", json_string(""));
    json_object_set_new(cmd, "max_players", json_integer(max_slot));
    if (req && req->room_password)
        json_object_set_new(cmd, "password", json_string((const char *)req->room_password));

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    char resp[512];
    int rc = send_ipc_cmd(cmd_str, resp, sizeof(resp));
    free(cmd_str);

    if (rc == 0) {
        /* Parse response to populate local room state */
        json_error_t err;
        json_t *root = json_loads(resp, 0, &err);
        if (root) {
            const char *status = json_string_value(json_object_get(root, "status"));
            if (status && strcmp(status, "ok") == 0) {
                const char *room_id_hex = json_string_value(
                    json_object_get(root, "room_id"));
                reset_local_room();
                local_room.in_room = 1;
                local_room.is_host = 1;
                local_room.max_slot = (uint16_t)max_slot;
                local_room.flag_attr = flag_attr;
                local_room.my_member_id = 1;
                add_local_member(local_room.my_member_id);

                if (room_id_hex)
                    local_room.room_id = strtoull(room_id_hex, NULL, 16);

                sync_cached_room_data();
            }
            json_decref(root);
        }
    }

    SceNpMatching2RequestId req_id = next_req_id++;
    if (request_cb) {
        request_cb(ctx_id, req_id, 1 /* room created event */,
                   rc == 0 ? SCE_OK : -1,
                   rc == 0 ? &cached_room_data : NULL,
                   request_cb_arg);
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

    request_cb = cb;
    request_cb_arg = cb_arg;

    /* Build room_join IPC command with the target room ID.
     * The daemon resolves the room_id to a host address via DHT
     * and initiates NAT punch + ENet connection. */
    char room_id_hex[32];
    snprintf(room_id_hex, sizeof(room_id_hex), "%016llx",
             (unsigned long long)(req ? req->room_id : 0));

    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_join"));
    json_object_set_new(cmd, "room_id", json_string(room_id_hex));
    if (req && req->room_password)
        json_object_set_new(cmd, "password",
                            json_string((const char *)req->room_password));

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    char resp[512];
    int rc = send_ipc_cmd(cmd_str, resp, sizeof(resp));
    free(cmd_str);

    if (rc == 0) {
        json_error_t err;
        json_t *root = json_loads(resp, 0, &err);
        if (root) {
            const char *status = json_string_value(
                json_object_get(root, "status"));
            if (status && strcmp(status, "ok") == 0) {
                reset_local_room();
                local_room.in_room = 1;
                local_room.is_host = 0;
                local_room.room_id = req ? req->room_id : 0;

                /* Assign a local member ID from response, default to 2 */
                json_t *mid_val = json_object_get(root, "member_id");
                local_room.my_member_id = json_is_integer(mid_val)
                    ? (uint16_t)json_integer_value(mid_val) : 2;
                add_local_member(local_room.my_member_id);

                /* Track host as member 1 if present */
                json_t *host_mid = json_object_get(root, "host_member_id");
                if (json_is_integer(host_mid))
                    add_local_member((uint16_t)json_integer_value(host_mid));
                else
                    add_local_member(1);

                /* Max slot from response or default */
                json_t *ms = json_object_get(root, "max_slot");
                local_room.max_slot = json_is_integer(ms)
                    ? (uint16_t)json_integer_value(ms) : 4;

                sync_cached_room_data();
            } else {
                rc = -1;
            }
            json_decref(root);
        }
    }

    SceNpMatching2RequestId req_id = next_req_id++;
    if (request_cb) {
        request_cb(ctx_id, req_id, 2 /* room joined event */,
                   rc == 0 ? SCE_OK : -1,
                   rc == 0 ? &cached_room_data : NULL,
                   request_cb_arg);
    }

    return SCE_OK;
}

static int hook_leave_room(SceNpMatching2ContextId ctx_id,
                           void *req,
                           const SceNpMatching2RequestCallback cb,
                           void *cb_arg)
{
    (void)req;

    send_ipc_cmd("{\"cmd\":\"room_leave\"}", NULL, 0);
    reset_local_room();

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

    request_cb = cb;
    request_cb_arg = cb_arg;

    /* Build search request with any game-specified filters */
    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_search"));
    json_object_set_new(cmd, "game", json_string(""));

    if (req) {
        json_object_set_new(cmd, "flag_attr",
                            json_integer(req->flag_attr));
        if (req->range_start >= 0)
            json_object_set_new(cmd, "range_start",
                                json_integer(req->range_start));
        if (req->range_size > 0)
            json_object_set_new(cmd, "range_size",
                                json_integer(req->range_size));
    }

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    /* Register as a pending async request so the callback fires
     * when the daemon pushes search results. */
    pending_request_t *p = alloc_pending(ctx_id, 4 /* search result */,
                                         cb, cb_arg);
    if (cmd_str) {
        send_ipc_cmd(cmd_str, NULL, 0);
        free(cmd_str);
    }

    /* If the pending slot was allocated, the callback will fire when
     * drain_async_events() picks up the response. Otherwise fire now. */
    if (!p && cb)
        cb(ctx_id, next_req_id++, 4, SCE_OK, NULL, cb_arg);

    return SCE_OK;
}

static int hook_send_room_message(SceNpMatching2ContextId ctx_id,
                                  void *req,
                                  const SceNpMatching2RequestCallback cb,
                                  void *cb_arg)
{
    if (!local_room.in_room)
        return SCE_NP_MATCHING2_ERROR_NOT_IN_ROOM;

    const SceNpMatching2SendRoomMessageRequest *msg_req =
        (const SceNpMatching2SendRoomMessageRequest *)req;

    /* Build room_message IPC command.
     * Binary game data is hex-encoded for JSON transport.
     * The daemon decodes it and broadcasts via ENet GAME_DATA channel. */
    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_message"));

    char room_id_hex[32];
    snprintf(room_id_hex, sizeof(room_id_hex), "%016llx",
             (unsigned long long)local_room.room_id);
    json_object_set_new(cmd, "room_id", json_string(room_id_hex));

    if (msg_req) {
        json_object_set_new(cmd, "cast_type",
                            json_integer(msg_req->cast_type));

        /* Destination members for unicast/multicast */
        if (msg_req->dst_members && msg_req->dst_member_num > 0) {
            json_t *dsts = json_array();
            for (uint32_t i = 0; i < msg_req->dst_member_num; i++)
                json_array_append_new(dsts,
                    json_integer(msg_req->dst_members[i]));
            json_object_set_new(cmd, "dst_members", dsts);
        }

        /* Hex-encode the binary message payload */
        if (msg_req->msg && msg_req->msg_len > 0) {
            size_t hex_len = msg_req->msg_len * 2 + 1;
            char *hex_buf = malloc(hex_len);
            if (hex_buf) {
                hex_encode((const uint8_t *)msg_req->msg, msg_req->msg_len,
                           hex_buf, hex_len);
                json_object_set_new(cmd, "data", json_string(hex_buf));
                json_object_set_new(cmd, "data_len",
                                    json_integer((json_int_t)msg_req->msg_len));
                free(hex_buf);
            }
        }
    }

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    if (cmd_str) {
        send_ipc_cmd(cmd_str, NULL, 0);
        free(cmd_str);
    }

    /* Drain any pending async events while we're here */
    drain_async_events();

    if (cb)
        cb(ctx_id, next_req_id++, 0, SCE_OK, NULL, cb_arg);

    return SCE_OK;
}

static int hook_get_room_data_internal(SceNpMatching2ContextId ctx_id,
                                       void *req,
                                       const SceNpMatching2RequestCallback cb,
                                       void *cb_arg)
{
    (void)req;

    /* Drain any queued events first so local state is current */
    drain_async_events();

    if (!local_room.in_room) {
        if (cb)
            cb(ctx_id, next_req_id++, 0, SCE_NP_MATCHING2_ERROR_NOT_IN_ROOM,
               NULL, cb_arg);
        return SCE_OK;
    }

    /* Optionally refresh room state from daemon for consistency.
     * Send a room_data request to get the latest snapshot. */
    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_data"));
    char room_id_hex[32];
    snprintf(room_id_hex, sizeof(room_id_hex), "%016llx",
             (unsigned long long)local_room.room_id);
    json_object_set_new(cmd, "room_id", json_string(room_id_hex));

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    char resp[1024];
    int rc = send_ipc_cmd(cmd_str, resp, sizeof(resp));
    free(cmd_str);

    if (rc == 0) {
        /* Update local state from daemon response if available */
        json_error_t err;
        json_t *root = json_loads(resp, 0, &err);
        if (root) {
            json_t *ms = json_object_get(root, "max_slot");
            if (json_is_integer(ms))
                local_room.max_slot = (uint16_t)json_integer_value(ms);

            json_t *cm = json_object_get(root, "cur_members");
            if (json_is_integer(cm))
                local_room.cur_members = (uint16_t)json_integer_value(cm);

            json_t *host = json_object_get(root, "is_host");
            if (json_is_boolean(host))
                local_room.is_host = json_boolean_value(host);

            json_t *flags = json_object_get(root, "flag_attr");
            if (json_is_integer(flags))
                local_room.flag_attr = (uint32_t)json_integer_value(flags);

            /* Rebuild member list from daemon if present */
            json_t *members = json_object_get(root, "members");
            if (json_is_array(members)) {
                /* Clear existing members and rebuild */
                for (int i = 0; i < JBN_MAX_ROOM_MEMBERS; i++) {
                    local_room.members[i].active = 0;
                    local_room.members[i].member_id = 0;
                }
                local_room.member_count = 0;

                size_t idx;
                json_t *val;
                json_array_foreach(members, idx, val) {
                    uint16_t mid = (uint16_t)json_integer_value(val);
                    if (mid > 0)
                        add_local_member(mid);
                }
            }

            json_decref(root);
        }
    }

    sync_cached_room_data();

    if (cb)
        cb(ctx_id, next_req_id++, 0, SCE_OK, &cached_room_data, cb_arg);

    return SCE_OK;
}

static int hook_get_room_member_id_list(SceNpMatching2ContextId ctx_id,
                                        void *req,
                                        const SceNpMatching2RequestCallback cb,
                                        void *cb_arg)
{
    (void)req;

    /* Drain queued events to keep member list current */
    drain_async_events();

    if (!local_room.in_room) {
        if (cb)
            cb(ctx_id, next_req_id++, 0, SCE_NP_MATCHING2_ERROR_NOT_IN_ROOM,
               NULL, cb_arg);
        return SCE_OK;
    }

    /* Build a flat array of active member IDs to return via callback.
     * The game expects a contiguous array of SceNpMatching2RoomMemberId. */
    SceNpMatching2RoomMemberId member_ids[JBN_MAX_ROOM_MEMBERS];
    int count = 0;

    for (int i = 0; i < JBN_MAX_ROOM_MEMBERS && count < local_room.member_count; i++) {
        if (local_room.members[i].active) {
            member_ids[count] = local_room.members[i].member_id;
            count++;
        }
    }

    /* Pack count + array into a small response struct the game can read.
     * Many games read the first uint32 as count, followed by member IDs. */
    struct {
        uint32_t count;
        SceNpMatching2RoomMemberId ids[JBN_MAX_ROOM_MEMBERS];
    } list_response;

    list_response.count = (uint32_t)count;
    memcpy(list_response.ids, member_ids,
           count * sizeof(SceNpMatching2RoomMemberId));

    if (cb)
        cb(ctx_id, next_req_id++, 0, SCE_OK, &list_response, cb_arg);

    return SCE_OK;
}

static int hook_kickout_room_member(SceNpMatching2ContextId ctx_id,
                                    const SceNpMatching2KickoutRoomMemberRequest *req,
                                    const SceNpMatching2RequestCallback cb,
                                    void *cb_arg)
{
    if (!local_room.in_room)
        return SCE_NP_MATCHING2_ERROR_NOT_IN_ROOM;

    if (!local_room.is_host) {
        /* Only the host can kick members */
        if (cb)
            cb(ctx_id, next_req_id++, 0, -1, NULL, cb_arg);
        return SCE_OK;
    }

    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_kick"));
    char room_id_hex[32];
    snprintf(room_id_hex, sizeof(room_id_hex), "%016llx",
             (unsigned long long)local_room.room_id);
    json_object_set_new(cmd, "room_id", json_string(room_id_hex));
    json_object_set_new(cmd, "member_id",
                        json_integer(req ? req->member_id : 0));

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    char resp[256];
    int rc = send_ipc_cmd(cmd_str, resp, sizeof(resp));
    free(cmd_str);

    if (rc == 0) {
        json_error_t err;
        json_t *root = json_loads(resp, 0, &err);
        if (root) {
            const char *status = json_string_value(
                json_object_get(root, "status"));
            if (status && strcmp(status, "ok") == 0 && req) {
                remove_local_member(req->member_id);
                sync_cached_room_data();
            } else {
                rc = -1;
            }
            json_decref(root);
        }
    }

    if (cb)
        cb(ctx_id, next_req_id++, 0, rc == 0 ? SCE_OK : -1, NULL, cb_arg);

    return SCE_OK;
}

static int hook_grant_room_owner(SceNpMatching2ContextId ctx_id,
                                 const SceNpMatching2GrantRoomOwnerRequest *req,
                                 const SceNpMatching2RequestCallback cb,
                                 void *cb_arg)
{
    if (!local_room.in_room)
        return SCE_NP_MATCHING2_ERROR_NOT_IN_ROOM;

    if (!local_room.is_host) {
        if (cb)
            cb(ctx_id, next_req_id++, 0, -1, NULL, cb_arg);
        return SCE_OK;
    }

    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_host_transfer"));
    char room_id_hex[32];
    snprintf(room_id_hex, sizeof(room_id_hex), "%016llx",
             (unsigned long long)local_room.room_id);
    json_object_set_new(cmd, "room_id", json_string(room_id_hex));
    json_object_set_new(cmd, "new_owner",
                        json_integer(req ? req->new_owner : 0));

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    char resp[256];
    int rc = send_ipc_cmd(cmd_str, resp, sizeof(resp));
    free(cmd_str);

    if (rc == 0) {
        json_error_t err;
        json_t *root = json_loads(resp, 0, &err);
        if (root) {
            const char *status = json_string_value(
                json_object_get(root, "status"));
            if (status && strcmp(status, "ok") == 0) {
                local_room.is_host = 0;
                /* Notify game about the owner change */
                if (room_event_cb) {
                    room_event_cb(current_ctx, local_room.room_id,
                                  SCE_NP_MATCHING2_ROOM_EVENT_OWNER_CHANGED,
                                  NULL, room_event_cb_arg);
                }
            } else {
                rc = -1;
            }
            json_decref(root);
        }
    }

    if (cb)
        cb(ctx_id, next_req_id++, 0, rc == 0 ? SCE_OK : -1, NULL, cb_arg);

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
    (void)addr2;

    if (!local_room.in_room) {
        if (conn_status)
            *conn_status = SCE_NP_MATCHING2_SIGNALING_CONN_STATUS_INACTIVE;
        return SCE_OK;
    }

    /* Query the daemon for actual ENet peer connection status.
     * The daemon maps member_id to an ENet peer and reports its state. */
    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("conn_status"));
    char rid_hex[32];
    snprintf(rid_hex, sizeof(rid_hex), "%016llx", (unsigned long long)room_id);
    json_object_set_new(cmd, "room_id", json_string(rid_hex));
    json_object_set_new(cmd, "member_id", json_integer(member_id));

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    char resp[256];
    int rc = send_ipc_cmd(cmd_str, resp, sizeof(resp));
    free(cmd_str);

    int status = SCE_NP_MATCHING2_SIGNALING_CONN_STATUS_INACTIVE;

    if (rc == 0) {
        json_error_t err;
        json_t *root = json_loads(resp, 0, &err);
        if (root) {
            const char *st = json_string_value(
                json_object_get(root, "conn_state"));
            if (st) {
                if (strcmp(st, "connected") == 0)
                    status = SCE_NP_MATCHING2_SIGNALING_CONN_STATUS_ACTIVE;
                else if (strcmp(st, "connecting") == 0)
                    status = SCE_NP_MATCHING2_SIGNALING_CONN_STATUS_PENDING;
            }

            /* Fill address if provided */
            if (addr) {
                const char *ip = json_string_value(
                    json_object_get(root, "peer_ip"));
                int port = (int)json_integer_value(
                    json_object_get(root, "peer_port"));
                if (ip) {
                    struct sockaddr_in *sa = (struct sockaddr_in *)addr;
                    memset(sa, 0, sizeof(*sa));
                    sa->sin_family = AF_INET;
                    sa->sin_port = htons((uint16_t)port);
                    inet_pton(AF_INET, ip, &sa->sin_addr);
                }
            }
            json_decref(root);
        }
    } else {
        /* IPC failed: if the member is tracked locally, report as connected
         * since ENet is managed by the daemon and we got this far. */
        for (int i = 0; i < JBN_MAX_ROOM_MEMBERS; i++) {
            if (local_room.members[i].active &&
                local_room.members[i].member_id == member_id) {
                status = SCE_NP_MATCHING2_SIGNALING_CONN_STATUS_ACTIVE;
                break;
            }
        }
    }

    if (conn_status)
        *conn_status = status;

    return SCE_OK;
}

static int hook_signaling_get_conn_info(SceNpMatching2ContextId ctx_id,
                                        SceNpMatching2RoomId room_id,
                                        SceNpMatching2RoomMemberId member_id,
                                        int info_code,
                                        void *info)
{
    (void)ctx_id;

    if (!info)
        return SCE_OK;

    /* Query daemon for the peer's transport-level connection info.
     * The daemon resolves member_id -> ENet peer and returns RTT,
     * observed IP/port from NAT engine, etc. */
    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("conn_info"));
    char rid_hex[32];
    snprintf(rid_hex, sizeof(rid_hex), "%016llx", (unsigned long long)room_id);
    json_object_set_new(cmd, "room_id", json_string(rid_hex));
    json_object_set_new(cmd, "member_id", json_integer(member_id));
    json_object_set_new(cmd, "info_code", json_integer(info_code));

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    char resp[512];
    int rc = send_ipc_cmd(cmd_str, resp, sizeof(resp));
    free(cmd_str);

    SceNpMatching2SignalingConnectionInfo *ci =
        (SceNpMatching2SignalingConnectionInfo *)info;
    memset(ci, 0, sizeof(*ci));

    if (rc == 0) {
        json_error_t err;
        json_t *root = json_loads(resp, 0, &err);
        if (root) {
            switch (info_code) {
            case SCE_NP_MATCHING2_SIGNALING_CONN_INFO_RTT:
                ci->rtt_ms = (uint32_t)json_integer_value(
                    json_object_get(root, "rtt_ms"));
                break;

            case SCE_NP_MATCHING2_SIGNALING_CONN_INFO_ADDR: {
                const char *ip = json_string_value(
                    json_object_get(root, "peer_ip"));
                int port = (int)json_integer_value(
                    json_object_get(root, "peer_port"));
                if (ip) {
                    struct in_addr ia;
                    inet_pton(AF_INET, ip, &ia);
                    ci->address.addr = ia.s_addr;
                    ci->address.port = htons((uint16_t)port);
                }
                break;
            }

            case SCE_NP_MATCHING2_SIGNALING_CONN_INFO_STATUS:
                /* Return RTT as a rough health indicator */
                ci->rtt_ms = (uint32_t)json_integer_value(
                    json_object_get(root, "rtt_ms"));
                break;

            default:
                break;
            }
            json_decref(root);
        }
    }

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

    fn = resolve_nid(lib, "sceNpMatching2KickoutRoomMember");
    if (fn) jbn_detour_install(&detour_kickout_room_member, fn, hook_kickout_room_member);

    fn = resolve_nid(lib, "sceNpMatching2GrantRoomOwner");
    if (fn) jbn_detour_install(&detour_grant_room_owner, fn, hook_grant_room_owner);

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
    jbn_detour_remove(&detour_kickout_room_member);
    jbn_detour_remove(&detour_grant_room_owner);
    jbn_detour_remove(&detour_register_room_event_cb);
    jbn_detour_remove(&detour_register_signaling_cb);
    jbn_detour_remove(&detour_signaling_get_conn_status);
    jbn_detour_remove(&detour_signaling_get_conn_info);

    if (ipc_client) {
        jbn_ipc_client_destroy(ipc_client);
        ipc_client = NULL;
    }
}
