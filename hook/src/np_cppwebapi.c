#include "np_cppwebapi.h"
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
 * CppWebApi hook implementations.
 *
 * The sce::Np::CppWebApi::Matchmaking::V1 API is used by newer PS5 games
 * (2023+, e.g. ASTRO BOT) instead of the older NpMatching2 interface. It
 * wraps PSN RESTful matchmaking with a C++ layer exported from
 * libSceNpCppWebApi.sprx.
 *
 * Key differences from NpMatching2:
 *   - Sessions (UUID strings) instead of rooms (uint64 IDs)
 *   - Account IDs (uint64) instead of member slot indices
 *   - JSON-style attributes instead of binary attribute blobs
 *   - Completion callbacks instead of request+event callbacks
 *   - Single session event callback instead of separate room/signaling callbacks
 *
 * Despite the different API surface, the underlying operations are identical.
 * We translate every CppWebApi call into the same IPC commands the daemon
 * already handles from NpMatching2 hooks (room_create, room_join, etc.).
 *
 * NIDs are resolved at runtime from the loaded SPRX. The NID values below are
 * placeholders that need to be populated from firmware analysis or the
 * ps5-payload-sdk NID tables for the target firmware version.
 */

#define SCE_OK 0
#define SCE_NP_CPPWEBAPI_ERROR_NOT_INITIALIZED   0x80550D01
#define SCE_NP_CPPWEBAPI_ERROR_INVALID_SESSION    0x80550D02
#define SCE_NP_CPPWEBAPI_ERROR_SESSION_NOT_FOUND  0x80550D03
#define SCE_NP_CPPWEBAPI_ERROR_NOT_IN_SESSION     0x80550D04
#define SCE_NP_CPPWEBAPI_ERROR_SESSION_FULL       0x80550D05

/* --- IPC connection --- */

static jbn_ipc_client_t *ipc_client;
static uint32_t next_seq = 1;
static int initialized;

/* --- Registered callbacks --- */

static SceNpCppWebApiSessionCallback    session_event_cb;
static void                            *session_event_cb_arg;
static SceNpCppWebApiCompletionCallback completion_cb;
static void                            *completion_cb_arg;

/* --- Synthetic request IDs --- */

static SceNpCppWebApiRequestId next_req_id = 1;

/* --- Local session state machine ---
 *
 * Mirrors the local_room_state in np_matching2.c but uses session semantics.
 * We map session_id (UUID string) to room_id (uint64 derived from first 8
 * bytes of the UUID) for IPC commands, since the daemon is room-id-centric.
 */

typedef struct local_member {
    uint64_t account_id;
    int      active;
} local_member_t;

typedef struct local_session_state {
    int      in_session;
    char     session_id[SCE_NP_CPPWEBAPI_SESSION_ID_MAX];
    uint64_t room_id;          /* Derived from session_id for daemon IPC */
    int      is_host;
    uint64_t my_account_id;
    uint32_t max_members;
    uint32_t cur_members;
    uint32_t flag_attr;
    local_member_t members[SCE_NP_CPPWEBAPI_MAX_MEMBERS];
    int      member_count;
} local_session_state_t;

static local_session_state_t local_session;

/* --- Pending async request tracking --- */

#define MAX_PENDING_REQUESTS 32

typedef struct pending_request {
    SceNpCppWebApiRequestId          req_id;
    uint32_t                         ipc_seq;
    SceNpCppWebApiCompletionCallback cb;
    void                            *cb_arg;
    int                              active;
} pending_request_t;

static pending_request_t pending_requests[MAX_PENDING_REQUESTS];

static pending_request_t *alloc_pending(SceNpCppWebApiCompletionCallback cb,
                                        void *cb_arg)
{
    for (int i = 0; i < MAX_PENDING_REQUESTS; i++) {
        if (!pending_requests[i].active) {
            pending_request_t *p = &pending_requests[i];
            p->req_id = next_req_id++;
            p->ipc_seq = next_seq;
            p->cb = cb;
            p->cb_arg = cb_arg;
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

static void complete_pending(pending_request_t *p, int error_code,
                             const void *result, size_t result_len)
{
    if (p->cb)
        p->cb(p->req_id, error_code, result, result_len, p->cb_arg);
    p->active = 0;
}

/* --- Helpers --- */

static void hex_encode(const uint8_t *data, size_t len,
                       char *out, size_t out_len)
{
    size_t max = (out_len - 1) / 2;
    if (len > max)
        len = max;
    for (size_t i = 0; i < len; i++)
        snprintf(out + i * 2, 3, "%02x", data[i]);
    out[len * 2] = '\0';
}

/*
 * Derive a uint64 room_id from a session UUID string.
 * We hash the UUID to produce a stable 64-bit value the daemon can use.
 * Uses FNV-1a for simplicity and good distribution.
 */
static uint64_t session_id_to_room_id(const char *session_id)
{
    uint64_t hash = 0xcbf29ce484222325ULL;  /* FNV-1a offset basis */
    for (const char *p = session_id; *p; p++) {
        hash ^= (uint64_t)(unsigned char)*p;
        hash *= 0x100000001b3ULL;            /* FNV-1a prime */
    }
    return hash;
}

static void reset_local_session(void)
{
    memset(&local_session, 0, sizeof(local_session));
}

static void add_local_member(uint64_t account_id)
{
    if (local_session.member_count >= SCE_NP_CPPWEBAPI_MAX_MEMBERS)
        return;
    for (int i = 0; i < local_session.member_count; i++) {
        if (local_session.members[i].account_id == account_id &&
            local_session.members[i].active)
            return; /* already tracked */
    }
    for (int i = 0; i < SCE_NP_CPPWEBAPI_MAX_MEMBERS; i++) {
        if (!local_session.members[i].active) {
            local_session.members[i].account_id = account_id;
            local_session.members[i].active = 1;
            local_session.member_count++;
            local_session.cur_members = (uint32_t)local_session.member_count;
            return;
        }
    }
}

static void remove_local_member(uint64_t account_id)
{
    for (int i = 0; i < SCE_NP_CPPWEBAPI_MAX_MEMBERS; i++) {
        if (local_session.members[i].active &&
            local_session.members[i].account_id == account_id) {
            local_session.members[i].active = 0;
            local_session.members[i].account_id = 0;
            local_session.member_count--;
            if (local_session.member_count < 0)
                local_session.member_count = 0;
            local_session.cur_members = (uint32_t)local_session.member_count;
            return;
        }
    }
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
        uint64_t aid = (uint64_t)json_integer_value(
            json_object_get(root, "account_id"));
        /* Fall back to member_id for compatibility with daemon */
        if (aid == 0)
            aid = (uint64_t)json_integer_value(
                json_object_get(root, "member_id"));
        if (aid > 0) {
            add_local_member(aid);
            if (session_event_cb) {
                session_event_cb(local_session.session_id,
                                 SCE_NP_CPPWEBAPI_SESSION_EVENT_MEMBER_JOINED,
                                 &aid, sizeof(aid),
                                 session_event_cb_arg);
            }
        }

    } else if (strcmp(event, "member_left") == 0) {
        uint64_t aid = (uint64_t)json_integer_value(
            json_object_get(root, "account_id"));
        if (aid == 0)
            aid = (uint64_t)json_integer_value(
                json_object_get(root, "member_id"));
        if (aid > 0) {
            remove_local_member(aid);
            if (session_event_cb) {
                session_event_cb(local_session.session_id,
                                 SCE_NP_CPPWEBAPI_SESSION_EVENT_MEMBER_LEFT,
                                 &aid, sizeof(aid),
                                 session_event_cb_arg);
            }
        }

    } else if (strcmp(event, "kicked") == 0) {
        uint64_t aid = (uint64_t)json_integer_value(
            json_object_get(root, "account_id"));
        if (aid == 0)
            aid = (uint64_t)json_integer_value(
                json_object_get(root, "member_id"));
        if (aid == local_session.my_account_id || aid == 0) {
            /* We were kicked */
            if (session_event_cb) {
                session_event_cb(local_session.session_id,
                                 SCE_NP_CPPWEBAPI_SESSION_EVENT_KICKED,
                                 NULL, 0,
                                 session_event_cb_arg);
            }
            reset_local_session();
        } else {
            remove_local_member(aid);
        }

    } else if (strcmp(event, "owner_changed") == 0) {
        uint64_t new_owner = (uint64_t)json_integer_value(
            json_object_get(root, "new_owner"));
        local_session.is_host =
            (new_owner == local_session.my_account_id) ? 1 : 0;
        if (session_event_cb) {
            session_event_cb(local_session.session_id,
                             SCE_NP_CPPWEBAPI_SESSION_EVENT_HOST_CHANGED,
                             &new_owner, sizeof(new_owner),
                             session_event_cb_arg);
        }

    } else if (strcmp(event, "room_destroyed") == 0) {
        if (session_event_cb) {
            session_event_cb(local_session.session_id,
                             SCE_NP_CPPWEBAPI_SESSION_EVENT_SESSION_DELETED,
                             NULL, 0,
                             session_event_cb_arg);
        }
        reset_local_session();

    } else if (strcmp(event, "session_message") == 0) {
        /* Incoming game data message from another member */
        const char *hex_data = json_string_value(
            json_object_get(root, "data"));
        if (hex_data && session_event_cb) {
            /* Decode hex to binary for the callback */
            size_t hex_len = strlen(hex_data);
            size_t bin_len = hex_len / 2;
            uint8_t *bin = malloc(bin_len);
            if (bin) {
                for (size_t i = 0; i < bin_len; i++) {
                    unsigned int byte;
                    sscanf(hex_data + i * 2, "%2x", &byte);
                    bin[i] = (uint8_t)byte;
                }
                session_event_cb(local_session.session_id,
                                 SCE_NP_CPPWEBAPI_SESSION_EVENT_MESSAGE,
                                 bin, bin_len,
                                 session_event_cb_arg);
                free(bin);
            }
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
            handle_async_event(msg.json);
        } else if (msg.seq != 0) {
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
                complete_pending(p, status == 0 ? SCE_OK : -1, NULL, 0);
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

/* --- Detours for each hooked function --- */

static jbn_detour_t detour_create_session;
static jbn_detour_t detour_delete_session;
static jbn_detour_t detour_update_session;
static jbn_detour_t detour_join_session;
static jbn_detour_t detour_leave_session;
static jbn_detour_t detour_get_session_list;
static jbn_detour_t detour_send_session_message;
static jbn_detour_t detour_get_session_members;
static jbn_detour_t detour_register_session_cb;

/* --- Hook implementations --- */

/*
 * CreateSession -> room_create IPC
 *
 * Maps the CppWebApi session creation to the daemon's room_create command.
 * The daemon returns a room_id which we convert back to a session UUID.
 */
static int hook_create_session(const SceNpCppWebApiCreateSessionRequest *req,
                               SceNpCppWebApiCreateSessionResponse *resp,
                               SceNpCppWebApiCompletionCallback cb,
                               void *cb_arg)
{
    if (!initialized)
        return SCE_NP_CPPWEBAPI_ERROR_NOT_INITIALIZED;

    uint32_t max_members = (req && req->max_members > 0) ? req->max_members : 4;

    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_create"));
    json_object_set_new(cmd, "game", json_string(""));
    json_object_set_new(cmd, "max_players", json_integer(max_members));
    json_object_set_new(cmd, "api", json_string("cppwebapi"));

    /* Include session attributes as JSON metadata the daemon can store */
    if (req && req->attrs && req->attr_count > 0) {
        json_t *attrs = json_object();
        for (uint32_t i = 0; i < req->attr_count; i++) {
            json_object_set_new(attrs,
                                req->attrs[i].key,
                                json_string(req->attrs[i].value));
        }
        json_object_set_new(cmd, "attrs", attrs);
    }

    if (req && req->session_type)
        json_object_set_new(cmd, "session_type",
                            json_string(req->session_type));

    if (req && req->session_name)
        json_object_set_new(cmd, "session_name",
                            json_string(req->session_name));

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    char resp_buf[512];
    int rc = send_ipc_cmd(cmd_str, resp_buf, sizeof(resp_buf));
    free(cmd_str);

    if (rc == 0) {
        json_error_t err;
        json_t *root = json_loads(resp_buf, 0, &err);
        if (root) {
            const char *status = json_string_value(
                json_object_get(root, "status"));
            if (status && strcmp(status, "ok") == 0) {
                const char *room_id_hex = json_string_value(
                    json_object_get(root, "room_id"));

                reset_local_session();
                local_session.in_session = 1;
                local_session.is_host = 1;
                local_session.max_members = max_members;
                local_session.flag_attr = req ? req->flag_attr : 0;

                /* Use room_id hex as a pseudo-UUID session ID.
                 * Format it as a UUID-like string for the game:
                 * xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx */
                if (room_id_hex) {
                    local_session.room_id = strtoull(room_id_hex, NULL, 16);
                    /* Pad/format the hex as a UUID for the game's benefit */
                    snprintf(local_session.session_id,
                             sizeof(local_session.session_id),
                             "%.8s-%.4s-%.4s-%.4s-%.12s",
                             room_id_hex,
                             room_id_hex + 8  < room_id_hex + strlen(room_id_hex) ? room_id_hex + 8  : "0000",
                             room_id_hex + 12 < room_id_hex + strlen(room_id_hex) ? room_id_hex + 12 : "0000",
                             "4000", /* version nibble */
                             "000000000000");
                }

                /* Generate a synthetic account ID for ourselves */
                local_session.my_account_id = local_session.room_id ^ 0x1;
                add_local_member(local_session.my_account_id);

                /* Fill the response structure if provided */
                if (resp) {
                    strncpy(resp->session_id, local_session.session_id,
                            sizeof(resp->session_id) - 1);
                    resp->session_id[sizeof(resp->session_id) - 1] = '\0';
                    resp->account_id = local_session.my_account_id;
                    resp->is_host = 1;
                }
            } else {
                rc = -1;
            }
            json_decref(root);
        }
    }

    SceNpCppWebApiRequestId req_id = next_req_id++;
    if (cb)
        cb(req_id, rc == 0 ? SCE_OK : -1,
           resp, resp ? sizeof(*resp) : 0, cb_arg);

    return SCE_OK;
}

/*
 * DeleteSession -> room_leave IPC (host destroys room)
 *
 * Only the session host can delete a session. This maps to the daemon
 * destroying the room and notifying all members.
 */
static int hook_delete_session(const SceNpCppWebApiDeleteSessionRequest *req,
                               SceNpCppWebApiCompletionCallback cb,
                               void *cb_arg)
{
    if (!initialized)
        return SCE_NP_CPPWEBAPI_ERROR_NOT_INITIALIZED;

    if (!local_session.in_session) {
        if (cb) cb(next_req_id++, SCE_NP_CPPWEBAPI_ERROR_NOT_IN_SESSION,
                   NULL, 0, cb_arg);
        return SCE_OK;
    }

    /* Verify we're in the right session if a specific one was requested */
    if (req && req->session_id[0] != '\0' &&
        strcmp(req->session_id, local_session.session_id) != 0) {
        if (cb) cb(next_req_id++, SCE_NP_CPPWEBAPI_ERROR_SESSION_NOT_FOUND,
                   NULL, 0, cb_arg);
        return SCE_OK;
    }

    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_leave"));
    char room_id_hex[32];
    snprintf(room_id_hex, sizeof(room_id_hex), "%016llx",
             (unsigned long long)local_session.room_id);
    json_object_set_new(cmd, "room_id", json_string(room_id_hex));
    json_object_set_new(cmd, "destroy", json_true());

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    char resp_buf[256];
    int rc = send_ipc_cmd(cmd_str, resp_buf, sizeof(resp_buf));
    free(cmd_str);

    reset_local_session();

    if (cb)
        cb(next_req_id++, rc == 0 ? SCE_OK : -1, NULL, 0, cb_arg);

    return SCE_OK;
}

/*
 * UpdateSession -> room_update IPC
 *
 * Updates session attributes and properties. The daemon stores these
 * and re-announces to the DHT if searchable attributes changed.
 */
static int hook_update_session(const SceNpCppWebApiUpdateSessionRequest *req,
                               SceNpCppWebApiCompletionCallback cb,
                               void *cb_arg)
{
    if (!initialized)
        return SCE_NP_CPPWEBAPI_ERROR_NOT_INITIALIZED;

    if (!local_session.in_session) {
        if (cb) cb(next_req_id++, SCE_NP_CPPWEBAPI_ERROR_NOT_IN_SESSION,
                   NULL, 0, cb_arg);
        return SCE_OK;
    }

    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_update"));
    char room_id_hex[32];
    snprintf(room_id_hex, sizeof(room_id_hex), "%016llx",
             (unsigned long long)local_session.room_id);
    json_object_set_new(cmd, "room_id", json_string(room_id_hex));

    if (req) {
        if (req->max_members > 0) {
            json_object_set_new(cmd, "max_players",
                                json_integer(req->max_members));
            local_session.max_members = req->max_members;
        }

        if (req->joinable >= 0)
            json_object_set_new(cmd, "joinable",
                                json_boolean(req->joinable));

        if (req->attrs && req->attr_count > 0) {
            json_t *attrs = json_object();
            for (uint32_t i = 0; i < req->attr_count; i++) {
                json_object_set_new(attrs,
                                    req->attrs[i].key,
                                    json_string(req->attrs[i].value));
            }
            json_object_set_new(cmd, "attrs", attrs);
        }
    }

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    char resp_buf[256];
    int rc = send_ipc_cmd(cmd_str, resp_buf, sizeof(resp_buf));
    free(cmd_str);

    /* Notify the game about the update via session event callback */
    if (rc == 0 && session_event_cb) {
        session_event_cb(local_session.session_id,
                         SCE_NP_CPPWEBAPI_SESSION_EVENT_SESSION_UPDATED,
                         NULL, 0,
                         session_event_cb_arg);
    }

    if (cb)
        cb(next_req_id++, rc == 0 ? SCE_OK : -1, NULL, 0, cb_arg);

    return SCE_OK;
}

/*
 * JoinSession -> room_join IPC
 *
 * Maps the session ID back to a room_id for the daemon. The daemon handles
 * DHT lookup, NAT punch, and ENet connection establishment.
 */
static int hook_join_session(const SceNpCppWebApiJoinSessionRequest *req,
                             SceNpCppWebApiCompletionCallback cb,
                             void *cb_arg)
{
    if (!initialized)
        return SCE_NP_CPPWEBAPI_ERROR_NOT_INITIALIZED;

    if (!req || req->session_id[0] == '\0') {
        if (cb) cb(next_req_id++, SCE_NP_CPPWEBAPI_ERROR_INVALID_SESSION,
                   NULL, 0, cb_arg);
        return SCE_OK;
    }

    /* Convert session UUID to room_id for the daemon */
    uint64_t room_id = session_id_to_room_id(req->session_id);
    char room_id_hex[32];
    snprintf(room_id_hex, sizeof(room_id_hex), "%016llx",
             (unsigned long long)room_id);

    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_join"));
    json_object_set_new(cmd, "room_id", json_string(room_id_hex));
    json_object_set_new(cmd, "api", json_string("cppwebapi"));

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    char resp_buf[512];
    int rc = send_ipc_cmd(cmd_str, resp_buf, sizeof(resp_buf));
    free(cmd_str);

    if (rc == 0) {
        json_error_t err;
        json_t *root = json_loads(resp_buf, 0, &err);
        if (root) {
            const char *status = json_string_value(
                json_object_get(root, "status"));
            if (status && strcmp(status, "ok") == 0) {
                reset_local_session();
                local_session.in_session = 1;
                local_session.is_host = 0;
                local_session.room_id = room_id;
                strncpy(local_session.session_id, req->session_id,
                        sizeof(local_session.session_id) - 1);
                local_session.session_id[sizeof(local_session.session_id) - 1] = '\0';

                /* Assign account ID from response, default to synthetic */
                json_t *aid_val = json_object_get(root, "account_id");
                if (json_is_integer(aid_val))
                    local_session.my_account_id =
                        (uint64_t)json_integer_value(aid_val);
                else
                    local_session.my_account_id = room_id ^ 0x2;

                add_local_member(local_session.my_account_id);

                /* Track host as a member */
                json_t *host_aid = json_object_get(root, "host_account_id");
                if (json_is_integer(host_aid))
                    add_local_member(
                        (uint64_t)json_integer_value(host_aid));

                /* Max members from response */
                json_t *ms = json_object_get(root, "max_slot");
                local_session.max_members = json_is_integer(ms)
                    ? (uint32_t)json_integer_value(ms) : 4;
            } else {
                rc = -1;
            }
            json_decref(root);
        }
    }

    SceNpCppWebApiRequestId req_id = next_req_id++;
    if (cb)
        cb(req_id, rc == 0 ? SCE_OK : -1, NULL, 0, cb_arg);

    return SCE_OK;
}

/*
 * LeaveSession -> room_leave IPC
 */
static int hook_leave_session(const SceNpCppWebApiLeaveSessionRequest *req,
                              SceNpCppWebApiCompletionCallback cb,
                              void *cb_arg)
{
    if (!local_session.in_session) {
        if (cb) cb(next_req_id++, SCE_NP_CPPWEBAPI_ERROR_NOT_IN_SESSION,
                   NULL, 0, cb_arg);
        return SCE_OK;
    }

    /* Verify session ID if provided */
    if (req && req->session_id[0] != '\0' &&
        strcmp(req->session_id, local_session.session_id) != 0) {
        if (cb) cb(next_req_id++, SCE_NP_CPPWEBAPI_ERROR_SESSION_NOT_FOUND,
                   NULL, 0, cb_arg);
        return SCE_OK;
    }

    send_ipc_cmd("{\"cmd\":\"room_leave\"}", NULL, 0);
    reset_local_session();

    if (cb)
        cb(next_req_id++, SCE_OK, NULL, 0, cb_arg);

    return SCE_OK;
}

/*
 * GetSessionList -> room_search IPC
 *
 * Translates CppWebApi session search parameters to a room_search query.
 * Results are mapped back to CppWebApi session list entries.
 */
static int hook_get_session_list(
    const SceNpCppWebApiGetSessionListRequest *req,
    SceNpCppWebApiGetSessionListResponse *resp,
    SceNpCppWebApiCompletionCallback cb,
    void *cb_arg)
{
    if (!initialized)
        return SCE_NP_CPPWEBAPI_ERROR_NOT_INITIALIZED;

    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_search"));
    json_object_set_new(cmd, "game", json_string(""));
    json_object_set_new(cmd, "api", json_string("cppwebapi"));

    if (req) {
        if (req->session_type)
            json_object_set_new(cmd, "session_type",
                                json_string(req->session_type));

        if (req->offset >= 0)
            json_object_set_new(cmd, "range_start",
                                json_integer(req->offset));
        if (req->limit > 0)
            json_object_set_new(cmd, "range_size",
                                json_integer(req->limit));

        if (req->filter_attrs && req->filter_attr_count > 0) {
            json_t *filters = json_object();
            for (uint32_t i = 0; i < req->filter_attr_count; i++) {
                json_object_set_new(filters,
                                    req->filter_attrs[i].key,
                                    json_string(req->filter_attrs[i].value));
            }
            json_object_set_new(cmd, "filters", filters);
        }
    }

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    char resp_buf[4096];
    int rc = send_ipc_cmd(cmd_str, resp_buf, sizeof(resp_buf));
    free(cmd_str);

    /* Parse search results and populate the response */
    if (rc == 0 && resp) {
        json_error_t err;
        json_t *root = json_loads(resp_buf, 0, &err);
        if (root) {
            json_t *rooms = json_object_get(root, "rooms");
            if (json_is_array(rooms)) {
                size_t count = json_array_size(rooms);
                /* Allocate entries if the caller gave us a pointer */
                if (resp->entries && count > resp->count)
                    count = resp->count;  /* Respect caller's buffer limit */

                resp->total_count = (uint32_t)json_array_size(rooms);
                resp->count = (uint32_t)count;

                for (size_t i = 0; i < count && resp->entries; i++) {
                    json_t *room = json_array_get(rooms, i);
                    SceNpCppWebApiSessionListEntry *entry = &resp->entries[i];
                    memset(entry, 0, sizeof(*entry));

                    /* Convert room_id back to a session UUID */
                    const char *rid = json_string_value(
                        json_object_get(room, "room_id"));
                    if (rid) {
                        snprintf(entry->session_id,
                                 sizeof(entry->session_id),
                                 "%.8s-%.4s-%.4s-4000-000000000000",
                                 rid,
                                 strlen(rid) > 8  ? rid + 8  : "0000",
                                 strlen(rid) > 12 ? rid + 12 : "0000");
                    }

                    json_t *ms = json_object_get(room, "max_slot");
                    entry->max_members = json_is_integer(ms)
                        ? (uint32_t)json_integer_value(ms) : 4;

                    json_t *cm = json_object_get(room, "cur_members");
                    entry->cur_members = json_is_integer(cm)
                        ? (uint32_t)json_integer_value(cm) : 0;

                    entry->joinable = 1;  /* rooms in search are joinable */

                    const char *name = json_string_value(
                        json_object_get(room, "session_name"));
                    if (name) {
                        strncpy(entry->session_name, name,
                                sizeof(entry->session_name) - 1);
                        entry->session_name[sizeof(entry->session_name) - 1] = '\0';
                    }
                }
            }
            json_decref(root);
        }
    }

    SceNpCppWebApiRequestId req_id = next_req_id++;
    if (cb)
        cb(req_id, rc == 0 ? SCE_OK : -1,
           resp, resp ? sizeof(*resp) : 0, cb_arg);

    return SCE_OK;
}

/*
 * SendSessionMessage -> room_message IPC
 *
 * Binary game data is hex-encoded for JSON transport, same as NpMatching2.
 */
static int hook_send_session_message(
    const SceNpCppWebApiSendSessionMessageRequest *req,
    SceNpCppWebApiCompletionCallback cb,
    void *cb_arg)
{
    if (!local_session.in_session)
        return SCE_NP_CPPWEBAPI_ERROR_NOT_IN_SESSION;

    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_message"));

    char room_id_hex[32];
    snprintf(room_id_hex, sizeof(room_id_hex), "%016llx",
             (unsigned long long)local_session.room_id);
    json_object_set_new(cmd, "room_id", json_string(room_id_hex));

    if (req) {
        /* Determine cast type from destination list */
        if (!req->dst_account_ids || req->dst_count == 0)
            json_object_set_new(cmd, "cast_type", json_integer(3));  /* broadcast */
        else if (req->dst_count == 1)
            json_object_set_new(cmd, "cast_type", json_integer(1));  /* unicast */
        else
            json_object_set_new(cmd, "cast_type", json_integer(2));  /* multicast */

        /* Destination account IDs (daemon maps these to member IDs) */
        if (req->dst_account_ids && req->dst_count > 0) {
            json_t *dsts = json_array();
            for (uint32_t i = 0; i < req->dst_count; i++)
                json_array_append_new(dsts,
                    json_integer((json_int_t)req->dst_account_ids[i]));
            json_object_set_new(cmd, "dst_members", dsts);
        }

        /* Hex-encode the binary message payload */
        if (req->data && req->data_len > 0) {
            size_t hex_len = req->data_len * 2 + 1;
            char *hex_buf = malloc(hex_len);
            if (hex_buf) {
                hex_encode((const uint8_t *)req->data, req->data_len,
                           hex_buf, hex_len);
                json_object_set_new(cmd, "data", json_string(hex_buf));
                json_object_set_new(cmd, "data_len",
                                    json_integer((json_int_t)req->data_len));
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

    drain_async_events();

    if (cb)
        cb(next_req_id++, SCE_OK, NULL, 0, cb_arg);

    return SCE_OK;
}

/*
 * GetSessionMembers -> player_count / room_data IPC
 *
 * Queries the daemon for the current member list and maps member IDs
 * to CppWebApi session member structures.
 */
static int hook_get_session_members(
    const char *session_id,
    SceNpCppWebApiGetSessionMembersResponse *resp,
    SceNpCppWebApiCompletionCallback cb,
    void *cb_arg)
{
    if (!local_session.in_session) {
        if (cb) cb(next_req_id++, SCE_NP_CPPWEBAPI_ERROR_NOT_IN_SESSION,
                   NULL, 0, cb_arg);
        return SCE_OK;
    }

    /* Drain events to ensure member list is current */
    drain_async_events();

    /* Query daemon for authoritative member list */
    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_data"));
    char room_id_hex[32];
    snprintf(room_id_hex, sizeof(room_id_hex), "%016llx",
             (unsigned long long)local_session.room_id);
    json_object_set_new(cmd, "room_id", json_string(room_id_hex));

    char *cmd_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    char resp_buf[1024];
    int rc = send_ipc_cmd(cmd_str, resp_buf, sizeof(resp_buf));
    free(cmd_str);

    if (rc == 0) {
        json_error_t err;
        json_t *root = json_loads(resp_buf, 0, &err);
        if (root) {
            /* Rebuild member list from daemon response */
            json_t *members = json_object_get(root, "members");
            if (json_is_array(members)) {
                for (int i = 0; i < SCE_NP_CPPWEBAPI_MAX_MEMBERS; i++) {
                    local_session.members[i].active = 0;
                    local_session.members[i].account_id = 0;
                }
                local_session.member_count = 0;

                size_t idx;
                json_t *val;
                json_array_foreach(members, idx, val) {
                    uint64_t aid = (uint64_t)json_integer_value(val);
                    if (aid > 0)
                        add_local_member(aid);
                }
            }

            json_t *host = json_object_get(root, "is_host");
            if (json_is_boolean(host))
                local_session.is_host = json_boolean_value(host);

            json_decref(root);
        }
    }

    /* Populate the response from local state */
    if (resp) {
        memset(resp, 0, sizeof(*resp));
        uint32_t count = 0;
        for (int i = 0; i < SCE_NP_CPPWEBAPI_MAX_MEMBERS && count < SCE_NP_CPPWEBAPI_MAX_MEMBERS; i++) {
            if (local_session.members[i].active) {
                resp->members[count].account_id =
                    local_session.members[i].account_id;
                /* Mark host member */
                resp->members[count].is_host =
                    (local_session.is_host &&
                     local_session.members[i].account_id ==
                         local_session.my_account_id) ? 1 : 0;
                /* online_id left as empty; daemon doesn't track PSN names */
                count++;
            }
        }
        resp->count = count;
    }

    SceNpCppWebApiRequestId req_id = next_req_id++;
    if (cb)
        cb(req_id, SCE_OK, resp, resp ? sizeof(*resp) : 0, cb_arg);

    (void)session_id;  /* validated via local_session state */
    return SCE_OK;
}

/*
 * RegisterSessionCallback -> store callback for event delivery
 */
static int hook_register_session_cb(SceNpCppWebApiSessionCallback cb,
                                    void *user_arg)
{
    session_event_cb = cb;
    session_event_cb_arg = user_arg;

    fprintf(stderr, "[jbn-hook] CppWebApi session callback registered\n");
    return SCE_OK;
}

/* --- NID resolution and hook installation --- */

static void *resolve_nid(void *lib, const char *nid)
{
    return dlsym(lib, nid);
}

int jbn_np_cppwebapi_available(void)
{
    void *lib = dlopen("libSceNpCppWebApi.sprx", RTLD_LAZY | RTLD_NOLOAD);
    if (lib) {
        dlclose(lib);
        return 1;
    }
    return 0;
}

int jbn_np_cppwebapi_init(void)
{
    void *lib = dlopen("libSceNpCppWebApi.sprx", RTLD_LAZY);
    if (!lib) {
        fprintf(stderr, "[jbn-hook] libSceNpCppWebApi.sprx not found\n");
        return -1;
    }

    fprintf(stderr, "[jbn-hook] libSceNpCppWebApi.sprx loaded, "
            "installing CppWebApi hooks\n");

    /* Connect to daemon IPC */
    char ipc_path[512];
    jbn_config_path(ipc_path, sizeof(ipc_path), JBN_IPC_SOCK_NAME);
    ipc_client = jbn_ipc_client_create(ipc_path);
    if (!ipc_client) {
        fprintf(stderr, "[jbn-hook] CppWebApi: failed to create IPC client\n");
        return -1;
    }

    if (jbn_ipc_client_connect(ipc_client) != 0) {
        fprintf(stderr, "[jbn-hook] CppWebApi: failed to connect IPC\n");
        jbn_ipc_client_destroy(ipc_client);
        ipc_client = NULL;
        return -1;
    }

    reset_local_session();
    memset(pending_requests, 0, sizeof(pending_requests));

    /*
     * Resolve CppWebApi functions by NID and install detours.
     *
     * The CppWebApi exports are C++ mangled symbols from:
     *   sce::Np::CppWebApi::Matchmaking::V1::*
     *
     * On PS5 these are resolved by NID hash. The NIDs below are placeholder
     * names that need to be populated from ps5-payload-sdk NID tables or
     * binary analysis of libSceNpCppWebApi.sprx for the target firmware.
     *
     * The string names below work with some firmware versions via RTLD_LAZY.
     * Production builds will use the actual NID hashes.
     */

    void *fn;

    fn = resolve_nid(lib, "sceNpCppWebApiMatchmakingCreateSession");
    if (fn) jbn_detour_install(&detour_create_session, fn, hook_create_session);

    fn = resolve_nid(lib, "sceNpCppWebApiMatchmakingDeleteSession");
    if (fn) jbn_detour_install(&detour_delete_session, fn, hook_delete_session);

    fn = resolve_nid(lib, "sceNpCppWebApiMatchmakingUpdateSession");
    if (fn) jbn_detour_install(&detour_update_session, fn, hook_update_session);

    fn = resolve_nid(lib, "sceNpCppWebApiMatchmakingJoinSession");
    if (fn) jbn_detour_install(&detour_join_session, fn, hook_join_session);

    fn = resolve_nid(lib, "sceNpCppWebApiMatchmakingLeaveSession");
    if (fn) jbn_detour_install(&detour_leave_session, fn, hook_leave_session);

    fn = resolve_nid(lib, "sceNpCppWebApiMatchmakingGetSessionList");
    if (fn) jbn_detour_install(&detour_get_session_list, fn, hook_get_session_list);

    fn = resolve_nid(lib, "sceNpCppWebApiMatchmakingSendSessionMessage");
    if (fn) jbn_detour_install(&detour_send_session_message, fn, hook_send_session_message);

    fn = resolve_nid(lib, "sceNpCppWebApiMatchmakingGetSessionMembers");
    if (fn) jbn_detour_install(&detour_get_session_members, fn, hook_get_session_members);

    fn = resolve_nid(lib, "sceNpCppWebApiMatchmakingRegisterSessionCallback");
    if (fn) jbn_detour_install(&detour_register_session_cb, fn, hook_register_session_cb);

    initialized = 1;

    fprintf(stderr, "[jbn-hook] CppWebApi hooks installed\n");
    return 0;
}

void jbn_np_cppwebapi_cleanup(void)
{
    jbn_detour_remove(&detour_create_session);
    jbn_detour_remove(&detour_delete_session);
    jbn_detour_remove(&detour_update_session);
    jbn_detour_remove(&detour_join_session);
    jbn_detour_remove(&detour_leave_session);
    jbn_detour_remove(&detour_get_session_list);
    jbn_detour_remove(&detour_send_session_message);
    jbn_detour_remove(&detour_get_session_members);
    jbn_detour_remove(&detour_register_session_cb);

    if (ipc_client) {
        jbn_ipc_client_destroy(ipc_client);
        ipc_client = NULL;
    }

    initialized = 0;
    reset_local_session();
    memset(pending_requests, 0, sizeof(pending_requests));

    fprintf(stderr, "[jbn-hook] CppWebApi hooks removed\n");
}
