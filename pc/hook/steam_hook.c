/*
 * JBN Steam Hook -- ISteamMatchmaking + ISteamNetworkingSockets interception.
 *
 * PC equivalent of hook/src/np_matching2.c.  Translates Steamworks lobby
 * and P2P operations into the same JSON IPC commands that the PS5 hook
 * sends to jbn-daemon (room_create, room_search, room_join, room_leave,
 * room_data_set, room_data_get, p2p_connect, p2p_send, etc.).
 *
 * The game sees standard ISteamMatchmaking / ISteamNetworkingSockets
 * vtables and never knows it is talking to JBN instead of Steam.
 */

#include "steam_hook.h"

#include "jbn/ipc.h"
#include "jbn/config.h"
#include "jbn/platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef JBN_PLATFORM_WINDOWS
    #include <windows.h>
#else
    #include <unistd.h>
    #include <dlfcn.h>
#endif

/* Use jansson for JSON (same dependency as the PS5 hook) */
#include <jansson.h>

/* ================================================================== */
/* Internal state                                                     */
/* ================================================================== */

static jbn_ipc_client_t *ipc_client;
static uint32_t          next_seq        = 1;
static int               hook_ready      = 0;

/* Local identity -- derived from JBN Ed25519 pubkey on first connect */
static CSteamID          local_steam_id  = 0;
static uint8_t           local_node_id[20];

/* Lobby search filters -- accumulated between filter calls and consumed
 * by the next RequestLobbyList. */
static jbn_lobby_filter_t pending_filters[JBN_MAX_LOBBY_FILTERS];
static int                pending_filter_count = 0;

/* Lobby cache */
static jbn_cached_lobby_t lobby_cache[JBN_MAX_CACHED_LOBBIES];
static int                lobby_cache_count = 0;

/* Search results from the last RequestLobbyList */
static CSteamID           search_results[JBN_MAX_CACHED_LOBBIES];
static int                search_result_count = 0;

/* P2P connection table */
static jbn_p2p_conn_t     p2p_conns[JBN_MAX_P2P_CONNECTIONS];
static HSteamNetConnection next_conn_handle = 1;
static HSteamListenSocket  listen_socket    = 0;

/* Callback registry (games register CCallbackBase objects) */
#define MAX_CALLBACKS 128
static CCallbackBase *registered_callbacks[MAX_CALLBACKS];
static int            registered_callback_count = 0;

/* API call result registry */
typedef struct {
    CCallbackBase *cb;
    SteamAPICall_t api_call;
    int            callback_id;
} jbn_call_result_t;

#define MAX_CALL_RESULTS 64
static jbn_call_result_t call_results[MAX_CALL_RESULTS];
static int               call_result_count = 0;
static SteamAPICall_t    next_api_call     = 1;

/* Pending synthetic callbacks to deliver on next RunCallbacks */
#define MAX_PENDING_CALLBACKS 64
typedef struct {
    int   callback_id;
    void *data;
    int   data_size;
    SteamAPICall_t api_call; /* 0 = global callback, nonzero = call result */
} jbn_pending_cb_t;

static jbn_pending_cb_t pending_cbs[MAX_PENDING_CALLBACKS];
static int              pending_cb_count = 0;

/* ================================================================== */
/* Helpers                                                            */
/* ================================================================== */

/* Send an IPC command to jbn-daemon and optionally wait for a response.
 * Mirrors send_ipc_cmd() in np_matching2.c. */
static int send_ipc_cmd(const char *json_str, char *resp_buf, size_t resp_size)
{
    if (!ipc_client)
        return -1;

    uint32_t seq = next_seq++;
    jbn_ipc_client_send(ipc_client, seq, json_str);

    /* Blocking wait with timeout (~1 second) */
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

    return -1; /* timeout */
}

/* Queue a synthetic callback for delivery on next RunCallbacks. */
static void queue_callback(int callback_id, const void *data, int data_size,
                           SteamAPICall_t api_call)
{
    if (pending_cb_count >= MAX_PENDING_CALLBACKS)
        return;

    jbn_pending_cb_t *p = &pending_cbs[pending_cb_count++];
    p->callback_id = callback_id;
    p->api_call    = api_call;
    p->data_size   = data_size;
    p->data        = malloc((size_t)data_size);
    if (p->data)
        memcpy(p->data, data, (size_t)data_size);
}

/* Look up a cached lobby by its synthetic CSteamID. */
static jbn_cached_lobby_t *find_lobby(CSteamID lobby_id)
{
    for (int i = 0; i < lobby_cache_count; i++) {
        if (lobby_cache[i].active && lobby_cache[i].lobby_id == lobby_id)
            return &lobby_cache[i];
    }
    return NULL;
}

/* Allocate a slot in the lobby cache. */
static jbn_cached_lobby_t *alloc_lobby(void)
{
    /* Reuse an inactive slot first */
    for (int i = 0; i < lobby_cache_count; i++) {
        if (!lobby_cache[i].active)
            return &lobby_cache[i];
    }
    if (lobby_cache_count < JBN_MAX_CACHED_LOBBIES)
        return &lobby_cache[lobby_cache_count++];
    return NULL;
}

/* Convert a 20-byte JBN room ID to a deterministic CSteamID for lobby. */
static CSteamID room_id_to_lobby_id(const uint8_t room_id[20])
{
    /* Use first 4 bytes as account id -- collisions are acceptable for
     * the small lobby sets a single client sees at a time. */
    uint32_t acct = ((uint32_t)room_id[0])
                  | ((uint32_t)room_id[1] << 8)
                  | ((uint32_t)room_id[2] << 16)
                  | ((uint32_t)room_id[3] << 24);
    /* Mark as chat/lobby type (type 3 in Steamworks) instead of individual */
    return (CSteamID)acct
         | ((CSteamID)0x000FFFFFu << 32)   /* max instance for lobbies */
         | ((CSteamID)3 << 52)             /* account type = chat */
         | ((CSteamID)JBN_STEAM_UNIVERSE_PUBLIC << 56);
}

/* Convert a 20-byte JBN node ID to a synthetic CSteamID for a player. */
static CSteamID node_id_to_steam_id(const uint8_t node_id[20])
{
    uint32_t acct = ((uint32_t)node_id[0])
                  | ((uint32_t)node_id[1] << 8)
                  | ((uint32_t)node_id[2] << 16)
                  | ((uint32_t)node_id[3] << 24);
    return jbn_make_steam_id(acct);
}

/* Find or allocate a P2P connection slot. */
static jbn_p2p_conn_t *alloc_p2p_conn(void)
{
    for (int i = 0; i < JBN_MAX_P2P_CONNECTIONS; i++) {
        if (!p2p_conns[i].active) {
            memset(&p2p_conns[i], 0, sizeof(jbn_p2p_conn_t));
            p2p_conns[i].handle = next_conn_handle++;
            p2p_conns[i].active = 1;
            return &p2p_conns[i];
        }
    }
    return NULL;
}

static jbn_p2p_conn_t *find_p2p_conn(HSteamNetConnection h)
{
    for (int i = 0; i < JBN_MAX_P2P_CONNECTIONS; i++) {
        if (p2p_conns[i].active && p2p_conns[i].handle == h)
            return &p2p_conns[i];
    }
    return NULL;
}

/* Find a lobby data key-value pair. */
static const char *lobby_get_data(const jbn_cached_lobby_t *lobby,
                                  const char *key)
{
    for (int i = 0; i < lobby->data_count; i++) {
        if (strcmp(lobby->data[i].key, key) == 0)
            return lobby->data[i].value;
    }
    return "";
}

/* Set a lobby data key-value pair. */
static void lobby_set_data(jbn_cached_lobby_t *lobby,
                           const char *key, const char *value)
{
    for (int i = 0; i < lobby->data_count; i++) {
        if (strcmp(lobby->data[i].key, key) == 0) {
            snprintf(lobby->data[i].value, JBN_LOBBY_VAL_MAX, "%s", value);
            return;
        }
    }
    if (lobby->data_count < JBN_MAX_LOBBY_DATA_KEYS) {
        jbn_lobby_kv_t *kv = &lobby->data[lobby->data_count++];
        snprintf(kv->key,   JBN_LOBBY_KEY_MAX, "%s", key);
        snprintf(kv->value, JBN_LOBBY_VAL_MAX, "%s", value);
    }
}

/* ================================================================== */
/* ISteamMatchmaking vtable implementation                            */
/* ================================================================== */

/*
 * We build a flat array of function pointers that matches the
 * ISteamMatchmaking vtable layout (SteamMatchmaking005 / 009).
 * Only methods JBN needs to intercept have real implementations;
 * the rest are stubs that return benign defaults.
 *
 * Vtable indices are based on ISteamMatchmaking009 (Steamworks 1.57):
 *   0  GetFavoriteGameCount
 *   1  GetFavoriteGame
 *   2  AddFavoriteGame
 *   3  RemoveFavoriteGame
 *   4  RequestLobbyList
 *   5  AddRequestLobbyListStringFilter
 *   6  AddRequestLobbyListNumericalFilter
 *   7  AddRequestLobbyListNearValueFilter
 *   8  AddRequestLobbyListFilterSlotsAvailable
 *   9  AddRequestLobbyListDistanceFilter
 *  10  AddRequestLobbyListResultCountFilter
 *  11  AddRequestLobbyListCompatibleMembersFilter
 *  12  GetLobbyByIndex
 *  13  CreateLobby
 *  14  JoinLobby
 *  15  LeaveLobby
 *  16  InviteUserToLobby
 *  17  GetNumLobbyMembers
 *  18  GetLobbyMemberByIndex
 *  19  GetLobbyData
 *  20  SetLobbyData
 *  21  GetLobbyDataCount
 *  22  GetLobbyDataByIndex
 *  23  DeleteLobbyData
 *  24  GetLobbyMemberData
 *  25  SetLobbyMemberData
 *  26  SendLobbyChatMsg
 *  27  GetLobbyChatEntry
 *  28  RequestLobbyData
 *  29  SetLobbyGameServer
 *  30  GetLobbyGameServer
 *  31  SetLobbyMemberLimit
 *  32  GetLobbyMemberLimit
 *  33  SetLobbyType
 *  34  SetLobbyJoinable
 *  35  GetLobbyOwner
 *  36  SetLobbyOwner
 *  37  SetLinkedLobby
 */

/* --- Stubs --- */

static int      JBN_CALL mm_GetFavoriteGameCount(void *self) { (void)self; return 0; }
static int      JBN_CALL mm_GetFavoriteGame(void *self, int game, uint32_t *appid,
                    uint32_t *ip, uint16_t *connPort, uint16_t *queryPort,
                    uint32_t *flags, uint32_t *time32) {
    (void)self; (void)game; (void)appid; (void)ip; (void)connPort;
    (void)queryPort; (void)flags; (void)time32; return 0;
}
static int      JBN_CALL mm_AddFavoriteGame(void *self, uint32_t appid,
                    uint32_t ip, uint16_t connPort, uint16_t queryPort,
                    uint32_t flags, uint32_t time32) {
    (void)self; (void)appid; (void)ip; (void)connPort;
    (void)queryPort; (void)flags; (void)time32; return 0;
}
static int      JBN_CALL mm_RemoveFavoriteGame(void *self, uint32_t appid,
                    uint32_t ip, uint16_t connPort, uint16_t queryPort,
                    uint32_t flags) {
    (void)self; (void)appid; (void)ip; (void)connPort;
    (void)queryPort; (void)flags; return 0;
}

/* --- RequestLobbyList (index 4) --- */
static SteamAPICall_t JBN_CALL mm_RequestLobbyList(void *self)
{
    (void)self;

    SteamAPICall_t api_call = next_api_call++;

    /* Build IPC command with accumulated filters */
    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd", json_string("room_search"));
    json_object_set_new(cmd, "game", json_string(""));

    if (pending_filter_count > 0) {
        json_t *filters = json_array();
        for (int i = 0; i < pending_filter_count; i++) {
            json_t *f = json_object();
            json_object_set_new(f, "key", json_string(pending_filters[i].key));
            if (pending_filters[i].is_string) {
                json_object_set_new(f, "value",
                    json_string(pending_filters[i].str_value));
            } else {
                json_object_set_new(f, "value",
                    json_integer(pending_filters[i].int_value));
            }
            json_object_set_new(f, "cmp",
                json_integer(pending_filters[i].comparison));
            if (pending_filters[i].is_near)
                json_object_set_new(f, "near", json_true());
            json_array_append_new(filters, f);
        }
        json_object_set_new(cmd, "filters", filters);
    }

    /* Reset accumulated filters */
    pending_filter_count = 0;

    char *json_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    char resp[4096];
    int rc = send_ipc_cmd(json_str, resp, sizeof(resp));
    free(json_str);

    search_result_count = 0;

    if (rc == 0) {
        /* Parse response: {"rooms":[{"room_id":"hex","players":N,"max":N,...}]} */
        json_error_t err;
        json_t *root = json_loads(resp, 0, &err);
        if (root) {
            json_t *rooms = json_object_get(root, "rooms");
            size_t idx;
            json_t *room;
            json_array_foreach(rooms, idx, room) {
                if (search_result_count >= JBN_MAX_CACHED_LOBBIES)
                    break;

                const char *rid_hex = json_string_value(
                    json_object_get(room, "room_id"));
                if (!rid_hex)
                    continue;

                /* Decode hex room ID */
                uint8_t rid[20];
                memset(rid, 0, sizeof(rid));
                for (int b = 0; b < 20 && rid_hex[b * 2]; b++) {
                    unsigned int byte;
                    if (sscanf(&rid_hex[b * 2], "%02x", &byte) == 1)
                        rid[b] = (uint8_t)byte;
                }

                /* Create or update cache entry */
                CSteamID lid = room_id_to_lobby_id(rid);
                jbn_cached_lobby_t *cached = find_lobby(lid);
                if (!cached)
                    cached = alloc_lobby();
                if (!cached)
                    break;

                cached->lobby_id = lid;
                memcpy(cached->room_id, rid, 20);
                cached->active      = 1;
                cached->is_owner    = 0;
                cached->max_members = (int)json_integer_value(
                    json_object_get(room, "max"));
                cached->member_count = (int)json_integer_value(
                    json_object_get(room, "players"));

                /* Cache room attributes */
                json_t *attrs = json_object_get(room, "attrs");
                if (attrs && json_is_object(attrs)) {
                    const char *akey;
                    json_t *aval;
                    cached->data_count = 0;
                    json_object_foreach(attrs, akey, aval) {
                        const char *sv = json_string_value(aval);
                        if (sv)
                            lobby_set_data(cached, akey, sv);
                    }
                }

                search_results[search_result_count++] = lid;
            }
            json_decref(root);
        }
    }

    /* Queue LobbyMatchList_t callback */
    LobbyMatchList_t result;
    result.lobbies_matching = (uint32_t)search_result_count;
    queue_callback(LobbyMatchList_t_k_iCallback, &result, sizeof(result),
                   api_call);

    return api_call;
}

/* --- Filter accumulators (indices 5-11) --- */

static void JBN_CALL mm_AddRequestLobbyListStringFilter(void *self,
    const char *key, const char *value, int comparison)
{
    (void)self;
    if (pending_filter_count >= JBN_MAX_LOBBY_FILTERS)
        return;
    jbn_lobby_filter_t *f = &pending_filters[pending_filter_count++];
    snprintf(f->key, JBN_LOBBY_KEY_MAX, "%s", key);
    snprintf(f->str_value, JBN_LOBBY_VAL_MAX, "%s", value);
    f->comparison = comparison;
    f->is_string  = 1;
    f->is_near    = 0;
}

static void JBN_CALL mm_AddRequestLobbyListNumericalFilter(void *self,
    const char *key, int value, int comparison)
{
    (void)self;
    if (pending_filter_count >= JBN_MAX_LOBBY_FILTERS)
        return;
    jbn_lobby_filter_t *f = &pending_filters[pending_filter_count++];
    snprintf(f->key, JBN_LOBBY_KEY_MAX, "%s", key);
    f->int_value  = value;
    f->comparison = comparison;
    f->is_string  = 0;
    f->is_near    = 0;
}

static void JBN_CALL mm_AddRequestLobbyListNearValueFilter(void *self,
    const char *key, int value)
{
    (void)self;
    if (pending_filter_count >= JBN_MAX_LOBBY_FILTERS)
        return;
    jbn_lobby_filter_t *f = &pending_filters[pending_filter_count++];
    snprintf(f->key, JBN_LOBBY_KEY_MAX, "%s", key);
    f->int_value  = value;
    f->comparison = k_ELobbyComparisonEqual; /* "near" has no comparison op */
    f->is_string  = 0;
    f->is_near    = 1;
}

static void JBN_CALL mm_AddRequestLobbyListFilterSlotsAvailable(void *self,
    int slots) { (void)self; (void)slots; }

static void JBN_CALL mm_AddRequestLobbyListDistanceFilter(void *self,
    int filter) { (void)self; (void)filter; }

static void JBN_CALL mm_AddRequestLobbyListResultCountFilter(void *self,
    int max) { (void)self; (void)max; }

static void JBN_CALL mm_AddRequestLobbyListCompatibleMembersFilter(void *self,
    CSteamID lobby) { (void)self; (void)lobby; }

/* --- GetLobbyByIndex (index 12) --- */
static CSteamID JBN_CALL mm_GetLobbyByIndex(void *self, int idx)
{
    (void)self;
    if (idx >= 0 && idx < search_result_count)
        return search_results[idx];
    return 0;
}

/* --- CreateLobby (index 13) --- */
static SteamAPICall_t JBN_CALL mm_CreateLobby(void *self,
    int lobby_type, int max_members)
{
    (void)self;
    (void)lobby_type;

    SteamAPICall_t api_call = next_api_call++;

    char cmd[256];
    snprintf(cmd, sizeof(cmd),
             "{\"cmd\":\"room_create\",\"game\":\"\",\"max_players\":%d}",
             max_members > 0 ? max_members : 4);

    char resp[1024];
    int rc = send_ipc_cmd(cmd, resp, sizeof(resp));

    CSteamID lobby_id = 0;
    if (rc == 0) {
        json_error_t err;
        json_t *root = json_loads(resp, 0, &err);
        if (root) {
            const char *rid_hex = json_string_value(
                json_object_get(root, "room_id"));
            if (rid_hex) {
                uint8_t rid[20];
                memset(rid, 0, sizeof(rid));
                for (int b = 0; b < 20 && rid_hex[b * 2]; b++) {
                    unsigned int byte;
                    if (sscanf(&rid_hex[b * 2], "%02x", &byte) == 1)
                        rid[b] = (uint8_t)byte;
                }

                lobby_id = room_id_to_lobby_id(rid);

                /* Create cache entry */
                jbn_cached_lobby_t *cached = alloc_lobby();
                if (cached) {
                    memset(cached, 0, sizeof(*cached));
                    cached->lobby_id     = lobby_id;
                    memcpy(cached->room_id, rid, 20);
                    cached->active       = 1;
                    cached->is_owner     = 1;
                    cached->max_members  = max_members;
                    cached->member_count = 1;

                    /* Add self as first member */
                    cached->members[0].steam_id = local_steam_id;
                    memcpy(cached->members[0].node_id, local_node_id, 20);
                    cached->members[0].active = 1;
                }
            }
            json_decref(root);
        }
    }

    /* Queue LobbyCreated_t callback */
    LobbyCreated_t result;
    result.result         = (lobby_id != 0) ? 1 : 2; /* k_EResultOK / Fail */
    result.lobby_steam_id = lobby_id;
    queue_callback(LobbyCreated_t_k_iCallback, &result, sizeof(result),
                   api_call);

    return api_call;
}

/* --- JoinLobby (index 14) --- */
static SteamAPICall_t JBN_CALL mm_JoinLobby(void *self, CSteamID lobby_id)
{
    (void)self;

    SteamAPICall_t api_call = next_api_call++;

    /* Find cached lobby to get the JBN room ID */
    jbn_cached_lobby_t *cached = find_lobby(lobby_id);
    int success = 0;

    if (cached) {
        /* Build hex room_id string */
        char rid_hex[41];
        for (int b = 0; b < 20; b++)
            snprintf(&rid_hex[b * 2], 3, "%02x", cached->room_id[b]);
        rid_hex[40] = '\0';

        char cmd[256];
        snprintf(cmd, sizeof(cmd),
                 "{\"cmd\":\"room_join\",\"room_id\":\"%s\"}", rid_hex);

        char resp[1024];
        if (send_ipc_cmd(cmd, resp, sizeof(resp)) == 0) {
            /* Add self to member list */
            if (cached->member_count < JBN_MAX_LOBBY_MEMBERS) {
                jbn_lobby_member_t *m =
                    &cached->members[cached->member_count++];
                m->steam_id = local_steam_id;
                memcpy(m->node_id, local_node_id, 20);
                m->active = 1;
            }
            success = 1;
        }
    }

    /* Queue LobbyEnter_t callback */
    LobbyEnter_t result;
    result.lobby_steam_id  = lobby_id;
    result.chat_permissions = 0;
    result.locked           = 0;
    result.chat_result      = success ? 1 : 2; /* EChatRoomEnterResponseSuccess/Error */
    queue_callback(LobbyEnter_t_k_iCallback, &result, sizeof(result), api_call);

    return api_call;
}

/* --- LeaveLobby (index 15) --- */
static void JBN_CALL mm_LeaveLobby(void *self, CSteamID lobby_id)
{
    (void)self;

    send_ipc_cmd("{\"cmd\":\"room_leave\"}", NULL, 0);

    /* Mark lobby inactive */
    jbn_cached_lobby_t *cached = find_lobby(lobby_id);
    if (cached)
        cached->active = 0;
}

/* --- InviteUserToLobby (index 16) --- */
static int JBN_CALL mm_InviteUserToLobby(void *self, CSteamID lobby_id,
    CSteamID user_id)
{
    (void)self; (void)lobby_id; (void)user_id;
    return 1; /* pretend success */
}

/* --- GetNumLobbyMembers (index 17) --- */
static int JBN_CALL mm_GetNumLobbyMembers(void *self, CSteamID lobby_id)
{
    (void)self;
    jbn_cached_lobby_t *cached = find_lobby(lobby_id);
    return cached ? cached->member_count : 0;
}

/* --- GetLobbyMemberByIndex (index 18) --- */
static CSteamID JBN_CALL mm_GetLobbyMemberByIndex(void *self,
    CSteamID lobby_id, int idx)
{
    (void)self;
    jbn_cached_lobby_t *cached = find_lobby(lobby_id);
    if (cached && idx >= 0 && idx < cached->member_count)
        return cached->members[idx].steam_id;
    return 0;
}

/* --- GetLobbyData (index 19) --- */
static const char * JBN_CALL mm_GetLobbyData(void *self,
    CSteamID lobby_id, const char *key)
{
    (void)self;
    jbn_cached_lobby_t *cached = find_lobby(lobby_id);
    if (!cached)
        return "";
    return lobby_get_data(cached, key);
}

/* --- SetLobbyData (index 20) --- */
static int JBN_CALL mm_SetLobbyData(void *self, CSteamID lobby_id,
    const char *key, const char *value)
{
    (void)self;

    jbn_cached_lobby_t *cached = find_lobby(lobby_id);
    if (!cached)
        return 0;

    lobby_set_data(cached, key, value);

    /* Forward to daemon so it updates DHT-announced attributes */
    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd",   json_string("room_data_set"));
    json_object_set_new(cmd, "key",   json_string(key));
    json_object_set_new(cmd, "value", json_string(value));
    char *json_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    send_ipc_cmd(json_str, NULL, 0);
    free(json_str);

    return 1; /* success */
}

/* --- GetLobbyDataCount (index 21) --- */
static int JBN_CALL mm_GetLobbyDataCount(void *self, CSteamID lobby_id)
{
    (void)self;
    jbn_cached_lobby_t *cached = find_lobby(lobby_id);
    return cached ? cached->data_count : 0;
}

/* --- GetLobbyDataByIndex (index 22) --- */
static int JBN_CALL mm_GetLobbyDataByIndex(void *self, CSteamID lobby_id,
    int idx, char *key, int key_len, char *value, int value_len)
{
    (void)self;
    jbn_cached_lobby_t *cached = find_lobby(lobby_id);
    if (!cached || idx < 0 || idx >= cached->data_count)
        return 0;
    snprintf(key,   (size_t)key_len,   "%s", cached->data[idx].key);
    snprintf(value, (size_t)value_len, "%s", cached->data[idx].value);
    return 1;
}

/* --- DeleteLobbyData (index 23) --- */
static int JBN_CALL mm_DeleteLobbyData(void *self, CSteamID lobby_id,
    const char *key)
{
    (void)self;
    jbn_cached_lobby_t *cached = find_lobby(lobby_id);
    if (!cached) return 0;
    for (int i = 0; i < cached->data_count; i++) {
        if (strcmp(cached->data[i].key, key) == 0) {
            /* Swap with last */
            cached->data[i] = cached->data[cached->data_count - 1];
            cached->data_count--;
            return 1;
        }
    }
    return 0;
}

/* --- GetLobbyMemberData / SetLobbyMemberData (indices 24-25) --- */
static const char * JBN_CALL mm_GetLobbyMemberData(void *self,
    CSteamID lobby_id, CSteamID user_id, const char *key)
{
    (void)self;
    jbn_cached_lobby_t *lobby = find_cached_lobby(lobby_id);
    if (!lobby)
        return "";
    for (int i = 0; i < lobby->member_count; i++) {
        if (lobby->members[i].steam_id == user_id) {
            /* Member data stored as lobby data with "member:<id>:<key>" prefix */
            char compound_key[JBN_LOBBY_KEY_MAX];
            snprintf(compound_key, sizeof(compound_key),
                     "member:%llu:%s", (unsigned long long)user_id, key);
            for (int j = 0; j < lobby->data_count; j++) {
                if (strcmp(lobby->data[j].key, compound_key) == 0)
                    return lobby->data[j].value;
            }
            break;
        }
    }
    return "";
}

static void JBN_CALL mm_SetLobbyMemberData(void *self,
    CSteamID lobby_id, const char *key, const char *value)
{
    (void)self; (void)lobby_id;

    /* Broadcast per-member data to JBN peers */
    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd",   json_string("room_member_data_set"));
    json_object_set_new(cmd, "key",   json_string(key));
    json_object_set_new(cmd, "value", json_string(value));
    char *json_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    send_ipc_cmd(json_str, NULL, 0);
    free(json_str);
}

/* --- SendLobbyChatMsg (index 26) --- */
static int JBN_CALL mm_SendLobbyChatMsg(void *self, CSteamID lobby_id,
    const void *msg_body, int msg_body_size)
{
    (void)self; (void)lobby_id;

    /* Forward via JBN reliable channel */
    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd",     json_string("room_message"));
    json_object_set_new(cmd, "channel", json_integer(JBN_ENET_CHANNEL_RELIABLE));

    /* Base64-encode the message body for JSON transport */
    /* Simplified: send as hex for now */
    char *hex = (char *)malloc((size_t)(msg_body_size * 2 + 1));
    if (hex) {
        const uint8_t *bytes = (const uint8_t *)msg_body;
        for (int i = 0; i < msg_body_size; i++)
            snprintf(&hex[i * 2], 3, "%02x", bytes[i]);
        hex[msg_body_size * 2] = '\0';
        json_object_set_new(cmd, "data", json_string(hex));
        free(hex);
    }

    char *json_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    send_ipc_cmd(json_str, NULL, 0);
    free(json_str);

    return 1;
}

/* --- GetLobbyChatEntry (index 27) --- */
static int JBN_CALL mm_GetLobbyChatEntry(void *self, CSteamID lobby_id,
    int chat_id, CSteamID *user_id, void *data, int data_max,
    int *chat_entry_type)
{
    (void)self; (void)lobby_id; (void)chat_id; (void)user_id;
    (void)data; (void)data_max; (void)chat_entry_type;
    return 0;
}

/* --- RequestLobbyData (index 28) --- */
static int JBN_CALL mm_RequestLobbyData(void *self, CSteamID lobby_id)
{
    (void)self; (void)lobby_id;
    /* Data was already cached from search results; fire update callback */
    LobbyDataUpdate_t upd;
    upd.lobby_steam_id = lobby_id;
    upd.user_steam_id  = lobby_id;
    upd.type           = 1;
    queue_callback(LobbyDataUpdate_t_k_iCallback, &upd, sizeof(upd), 0);
    return 1;
}

/* --- Remaining stubs (indices 29-37) --- */
static void JBN_CALL mm_SetLobbyGameServer(void *self, CSteamID lobby,
    uint32_t ip, uint16_t port, CSteamID server_id)
{ (void)self; (void)lobby; (void)ip; (void)port; (void)server_id; }

static int JBN_CALL mm_GetLobbyGameServer(void *self, CSteamID lobby,
    uint32_t *ip, uint16_t *port, CSteamID *server_id)
{ (void)self; (void)lobby; (void)ip; (void)port; (void)server_id; return 0; }

static int JBN_CALL mm_SetLobbyMemberLimit(void *self, CSteamID lobby, int max)
{ (void)self; (void)lobby; (void)max; return 1; }

static int JBN_CALL mm_GetLobbyMemberLimit(void *self, CSteamID lobby)
{
    (void)self;
    jbn_cached_lobby_t *cached = find_lobby(lobby);
    return cached ? cached->max_members : 0;
}

static int JBN_CALL mm_SetLobbyType(void *self, CSteamID lobby, int type)
{ (void)self; (void)lobby; (void)type; return 1; }

static int JBN_CALL mm_SetLobbyJoinable(void *self, CSteamID lobby, int joinable)
{ (void)self; (void)lobby; (void)joinable; return 1; }

static CSteamID JBN_CALL mm_GetLobbyOwner(void *self, CSteamID lobby)
{
    (void)self;
    jbn_cached_lobby_t *cached = find_lobby(lobby);
    if (cached && cached->member_count > 0)
        return cached->members[0].steam_id;
    return 0;
}

static int JBN_CALL mm_SetLobbyOwner(void *self, CSteamID lobby,
    CSteamID new_owner)
{ (void)self; (void)lobby; (void)new_owner; return 1; }

static int JBN_CALL mm_SetLinkedLobby(void *self, CSteamID lobby,
    CSteamID dependent)
{ (void)self; (void)lobby; (void)dependent; return 1; }

/* ISteamMatchmaking vtable -- 38 entries for ISteamMatchmaking009 */
static void *mm_vtable[38];

static void build_mm_vtable(void)
{
    mm_vtable[ 0] = (void *)mm_GetFavoriteGameCount;
    mm_vtable[ 1] = (void *)mm_GetFavoriteGame;
    mm_vtable[ 2] = (void *)mm_AddFavoriteGame;
    mm_vtable[ 3] = (void *)mm_RemoveFavoriteGame;
    mm_vtable[ 4] = (void *)mm_RequestLobbyList;
    mm_vtable[ 5] = (void *)mm_AddRequestLobbyListStringFilter;
    mm_vtable[ 6] = (void *)mm_AddRequestLobbyListNumericalFilter;
    mm_vtable[ 7] = (void *)mm_AddRequestLobbyListNearValueFilter;
    mm_vtable[ 8] = (void *)mm_AddRequestLobbyListFilterSlotsAvailable;
    mm_vtable[ 9] = (void *)mm_AddRequestLobbyListDistanceFilter;
    mm_vtable[10] = (void *)mm_AddRequestLobbyListResultCountFilter;
    mm_vtable[11] = (void *)mm_AddRequestLobbyListCompatibleMembersFilter;
    mm_vtable[12] = (void *)mm_GetLobbyByIndex;
    mm_vtable[13] = (void *)mm_CreateLobby;
    mm_vtable[14] = (void *)mm_JoinLobby;
    mm_vtable[15] = (void *)mm_LeaveLobby;
    mm_vtable[16] = (void *)mm_InviteUserToLobby;
    mm_vtable[17] = (void *)mm_GetNumLobbyMembers;
    mm_vtable[18] = (void *)mm_GetLobbyMemberByIndex;
    mm_vtable[19] = (void *)mm_GetLobbyData;
    mm_vtable[20] = (void *)mm_SetLobbyData;
    mm_vtable[21] = (void *)mm_GetLobbyDataCount;
    mm_vtable[22] = (void *)mm_GetLobbyDataByIndex;
    mm_vtable[23] = (void *)mm_DeleteLobbyData;
    mm_vtable[24] = (void *)mm_GetLobbyMemberData;
    mm_vtable[25] = (void *)mm_SetLobbyMemberData;
    mm_vtable[26] = (void *)mm_SendLobbyChatMsg;
    mm_vtable[27] = (void *)mm_GetLobbyChatEntry;
    mm_vtable[28] = (void *)mm_RequestLobbyData;
    mm_vtable[29] = (void *)mm_SetLobbyGameServer;
    mm_vtable[30] = (void *)mm_GetLobbyGameServer;
    mm_vtable[31] = (void *)mm_SetLobbyMemberLimit;
    mm_vtable[32] = (void *)mm_GetLobbyMemberLimit;
    mm_vtable[33] = (void *)mm_SetLobbyType;
    mm_vtable[34] = (void *)mm_SetLobbyJoinable;
    mm_vtable[35] = (void *)mm_GetLobbyOwner;
    mm_vtable[36] = (void *)mm_SetLobbyOwner;
    mm_vtable[37] = (void *)mm_SetLinkedLobby;
}

/* Fake ISteamMatchmaking instance: a struct whose first pointer is the vtable */
static void *mm_instance_vtptr;

/* ================================================================== */
/* ISteamNetworkingSockets vtable implementation                      */
/* ================================================================== */

/*
 * Vtable indices for ISteamNetworkingSockets (v12):
 *   0  CreateListenSocketIP
 *   1  ConnectByIPAddress
 *   2  CreateListenSocketP2P
 *   3  ConnectP2P
 *   4  AcceptConnection
 *   5  CloseConnection
 *   6  CloseListenSocket
 *   7  SetConnectionUserData
 *   8  GetConnectionUserData
 *   9  SetConnectionName
 *  10  GetConnectionName
 *  11  SendMessageToConnection
 *  12  SendMessages
 *  13  FlushMessagesOnConnection
 *  14  ReceiveMessagesOnConnection
 *  15  GetConnectionInfo
 *  16  GetConnectionRealTimeStatus     (new in later versions)
 *  ...
 *
 * We only implement the subset FromSoft titles actually call.
 */

static HSteamListenSocket JBN_CALL ns_CreateListenSocketIP(void *self,
    void *addr, int opts_count, void *opts)
{ (void)self; (void)addr; (void)opts_count; (void)opts; return 0; }

static HSteamNetConnection JBN_CALL ns_ConnectByIPAddress(void *self,
    void *addr, int opts_count, void *opts)
{ (void)self; (void)addr; (void)opts_count; (void)opts; return 0; }

/* --- CreateListenSocketP2P (index 2) --- */
static HSteamListenSocket JBN_CALL ns_CreateListenSocketP2P(void *self,
    int virtual_port, int opts_count, void *opts)
{
    (void)self; (void)virtual_port; (void)opts_count; (void)opts;

    /* Tell daemon to start listening for inbound P2P connections */
    send_ipc_cmd("{\"cmd\":\"p2p_listen\"}", NULL, 0);

    listen_socket = 1; /* only one listen socket supported */
    return listen_socket;
}

/* --- ConnectP2P (index 3) --- */
static HSteamNetConnection JBN_CALL ns_ConnectP2P(void *self,
    const SteamNetworkingIdentity *identity, int virtual_port,
    int opts_count, void *opts)
{
    (void)self; (void)virtual_port; (void)opts_count; (void)opts;

    if (!identity)
        return k_HSteamNetConnection_Invalid;

    jbn_p2p_conn_t *conn = alloc_p2p_conn();
    if (!conn)
        return k_HSteamNetConnection_Invalid;

    conn->remote_id = identity->steam_id;
    conn->state     = k_ESteamNetworkingConnectionState_Connecting;

    /* Request NAT traversal + ENet connection via IPC */
    char cmd[256];
    snprintf(cmd, sizeof(cmd),
             "{\"cmd\":\"p2p_connect\",\"peer_id\":\"%llu\"}",
             (unsigned long long)identity->steam_id);

    char resp[512];
    if (send_ipc_cmd(cmd, resp, sizeof(resp)) == 0) {
        conn->state = k_ESteamNetworkingConnectionState_Connected;
    }

    return conn->handle;
}

/* --- AcceptConnection (index 4) --- */
static int JBN_CALL ns_AcceptConnection(void *self, HSteamNetConnection conn)
{
    (void)self;
    jbn_p2p_conn_t *c = find_p2p_conn(conn);
    if (!c) return -1; /* k_EResultInvalidParam */
    c->state = k_ESteamNetworkingConnectionState_Connected;

    char cmd[128];
    snprintf(cmd, sizeof(cmd),
             "{\"cmd\":\"p2p_accept\",\"conn\":%u}", conn);
    send_ipc_cmd(cmd, NULL, 0);

    return 1; /* k_EResultOK */
}

/* --- CloseConnection (index 5) --- */
static int JBN_CALL ns_CloseConnection(void *self, HSteamNetConnection conn,
    int reason, const char *debug, int linger)
{
    (void)self; (void)reason; (void)debug; (void)linger;

    jbn_p2p_conn_t *c = find_p2p_conn(conn);
    if (!c) return 0;

    char cmd[128];
    snprintf(cmd, sizeof(cmd),
             "{\"cmd\":\"p2p_disconnect\",\"conn\":%u}", conn);
    send_ipc_cmd(cmd, NULL, 0);

    /* Free receive queue */
    for (int i = c->recv_head; i != c->recv_tail;
         i = (i + 1) % JBN_P2P_RECV_QUEUE_SIZE) {
        free(c->recv_queue[i].data);
    }

    c->active = 0;
    return 1;
}

/* --- CloseListenSocket (index 6) --- */
static int JBN_CALL ns_CloseListenSocket(void *self, HSteamListenSocket sock)
{
    (void)self; (void)sock;
    listen_socket = 0;
    return 1;
}

/* --- Connection user data (indices 7-8) --- */
static int JBN_CALL ns_SetConnectionUserData(void *self,
    HSteamNetConnection conn, int64_t user_data)
{ (void)self; (void)conn; (void)user_data; return 1; }

static int64_t JBN_CALL ns_GetConnectionUserData(void *self,
    HSteamNetConnection conn)
{ (void)self; (void)conn; return 0; }

/* --- Connection name (indices 9-10) --- */
static void JBN_CALL ns_SetConnectionName(void *self,
    HSteamNetConnection conn, const char *name)
{ (void)self; (void)conn; (void)name; }

static int JBN_CALL ns_GetConnectionName(void *self,
    HSteamNetConnection conn, char *name, int max_len)
{
    (void)self; (void)conn;
    if (name && max_len > 0) name[0] = '\0';
    return 0;
}

/* --- SendMessageToConnection (index 11) --- */
static int JBN_CALL ns_SendMessageToConnection(void *self,
    HSteamNetConnection conn, const void *data, uint32_t size,
    int send_flags, int64_t *out_message_number)
{
    (void)self;

    jbn_p2p_conn_t *c = find_p2p_conn(conn);
    if (!c || c->state != k_ESteamNetworkingConnectionState_Connected)
        return -1;

    /* Determine JBN channel from Steam send flags */
    int channel = JBN_ENET_CHANNEL_UNRELIABLE;
    if (send_flags & k_nSteamNetworkingSend_Reliable)
        channel = JBN_ENET_CHANNEL_RELIABLE;

    /* Build IPC command with hex-encoded payload */
    json_t *cmd = json_object();
    json_object_set_new(cmd, "cmd",     json_string("p2p_send"));
    json_object_set_new(cmd, "conn",    json_integer(conn));
    json_object_set_new(cmd, "channel", json_integer(channel));
    json_object_set_new(cmd, "reliable",
        json_boolean(send_flags & k_nSteamNetworkingSend_Reliable));

    /* Hex encode data */
    char *hex = (char *)malloc((size_t)(size * 2 + 1));
    if (hex) {
        const uint8_t *bytes = (const uint8_t *)data;
        for (uint32_t i = 0; i < size; i++)
            snprintf(&hex[i * 2], 3, "%02x", bytes[i]);
        hex[size * 2] = '\0';
        json_object_set_new(cmd, "data", json_string(hex));
        free(hex);
    }

    char *json_str = json_dumps(cmd, JSON_COMPACT);
    json_decref(cmd);

    send_ipc_cmd(json_str, NULL, 0);
    free(json_str);

    if (out_message_number)
        *out_message_number = 0; /* not tracked yet */

    return 1; /* k_EResultOK */
}

/* --- SendMessages (index 12) --- */
static void JBN_CALL ns_SendMessages(void *self, int count,
    SteamNetworkingMessage_t *const *messages, int64_t *out_message_numbers)
{
    (void)self;
    for (int i = 0; i < count; i++) {
        const SteamNetworkingMessage_t *msg = messages[i];
        ns_SendMessageToConnection(self, msg->conn, msg->data,
            (uint32_t)msg->size, msg->send_flags, NULL);
        if (out_message_numbers)
            out_message_numbers[i] = 0;
    }
}

/* --- FlushMessagesOnConnection (index 13) --- */
static int JBN_CALL ns_FlushMessagesOnConnection(void *self,
    HSteamNetConnection conn)
{ (void)self; (void)conn; return 1; }

/* --- ReceiveMessagesOnConnection (index 14) --- */
static int JBN_CALL ns_ReceiveMessagesOnConnection(void *self,
    HSteamNetConnection conn, SteamNetworkingMessage_t **out_messages,
    int max_messages)
{
    (void)self;

    jbn_p2p_conn_t *c = find_p2p_conn(conn);
    if (!c)
        return 0;

    int count = 0;
    while (count < max_messages && c->recv_head != c->recv_tail) {
        jbn_p2p_queued_msg_t *q = &c->recv_queue[c->recv_head];

        /* Allocate a SteamNetworkingMessage_t for the caller.
         * The game calls msg->release(msg) when done. */
        SteamNetworkingMessage_t *msg =
            (SteamNetworkingMessage_t *)calloc(1, sizeof(*msg));
        if (!msg)
            break;

        msg->data     = q->data;
        msg->size     = q->size;
        msg->conn     = conn;
        msg->channel  = q->channel;
        msg->release  = NULL; /* caller must free msg->data and msg */

        /* Simple release function pointer -- set up inline */
        msg->release = (void (*)(SteamNetworkingMessage_t *))free;

        out_messages[count++] = msg;

        q->data = NULL;
        c->recv_head = (c->recv_head + 1) % JBN_P2P_RECV_QUEUE_SIZE;
    }

    return count;
}

/* --- GetConnectionInfo (index 15) --- */
static int JBN_CALL ns_GetConnectionInfo(void *self,
    HSteamNetConnection conn, SteamNetConnectionInfo_t *info)
{
    (void)self;

    jbn_p2p_conn_t *c = find_p2p_conn(conn);
    if (!c || !info) return 0;

    memset(info, 0, sizeof(*info));
    info->identity_remote.type     = 1; /* SteamID type */
    info->identity_remote.steam_id = c->remote_id;
    info->state                    = c->state;

    return 1;
}

/* ISteamNetworkingSockets vtable */
#define NS_VTABLE_SIZE 32
static void *ns_vtable[NS_VTABLE_SIZE];

static void build_ns_vtable(void)
{
    memset(ns_vtable, 0, sizeof(ns_vtable));
    ns_vtable[ 0] = (void *)ns_CreateListenSocketIP;
    ns_vtable[ 1] = (void *)ns_ConnectByIPAddress;
    ns_vtable[ 2] = (void *)ns_CreateListenSocketP2P;
    ns_vtable[ 3] = (void *)ns_ConnectP2P;
    ns_vtable[ 4] = (void *)ns_AcceptConnection;
    ns_vtable[ 5] = (void *)ns_CloseConnection;
    ns_vtable[ 6] = (void *)ns_CloseListenSocket;
    ns_vtable[ 7] = (void *)ns_SetConnectionUserData;
    ns_vtable[ 8] = (void *)ns_GetConnectionUserData;
    ns_vtable[ 9] = (void *)ns_SetConnectionName;
    ns_vtable[10] = (void *)ns_GetConnectionName;
    ns_vtable[11] = (void *)ns_SendMessageToConnection;
    ns_vtable[12] = (void *)ns_SendMessages;
    ns_vtable[13] = (void *)ns_FlushMessagesOnConnection;
    ns_vtable[14] = (void *)ns_ReceiveMessagesOnConnection;
    ns_vtable[15] = (void *)ns_GetConnectionInfo;
}

static void *ns_instance_vtptr;

/* ================================================================== */
/* ISteamUser vtable (minimal -- only GetSteamID)                     */
/* ================================================================== */

static CSteamID JBN_CALL su_GetSteamID(void *self)
{
    (void)self;
    return local_steam_id;
}

/* ISteamUser vtable -- only slot 2 (GetSteamID) is populated.
 * Slot 0 = GetHSteamUser, Slot 1 = BLoggedOn */
static int JBN_CALL su_GetHSteamUser(void *self)
{ (void)self; return 1; }

static int JBN_CALL su_BLoggedOn(void *self)
{ (void)self; return 1; }

#define SU_VTABLE_SIZE 16
static void *su_vtable[SU_VTABLE_SIZE];

static void build_su_vtable(void)
{
    memset(su_vtable, 0, sizeof(su_vtable));
    su_vtable[0] = (void *)su_GetHSteamUser;
    su_vtable[1] = (void *)su_BLoggedOn;
    su_vtable[2] = (void *)su_GetSteamID;
}

static void *su_instance_vtptr;

/* ================================================================== */
/* Callback registration                                              */
/* ================================================================== */

void jbn_steam_register_callback(CCallbackBase *cb, int callback_id)
{
    if (!cb)
        return;
    cb->callback_id = callback_id;
    cb->flags       = 1; /* registered */

    /* Add to registry if not already present */
    for (int i = 0; i < registered_callback_count; i++) {
        if (registered_callbacks[i] == cb)
            return;
    }
    if (registered_callback_count < MAX_CALLBACKS)
        registered_callbacks[registered_callback_count++] = cb;
}

void jbn_steam_unregister_callback(CCallbackBase *cb)
{
    if (!cb)
        return;
    cb->flags = 0;
    for (int i = 0; i < registered_callback_count; i++) {
        if (registered_callbacks[i] == cb) {
            registered_callbacks[i] =
                registered_callbacks[registered_callback_count - 1];
            registered_callback_count--;
            return;
        }
    }
}

void jbn_steam_register_call_result(CCallbackBase *cb, SteamAPICall_t api_call)
{
    if (!cb || call_result_count >= MAX_CALL_RESULTS)
        return;
    jbn_call_result_t *cr = &call_results[call_result_count++];
    cr->cb          = cb;
    cr->api_call    = api_call;
    cr->callback_id = cb->callback_id;
}

void jbn_steam_unregister_call_result(CCallbackBase *cb, SteamAPICall_t api_call)
{
    for (int i = 0; i < call_result_count; i++) {
        if (call_results[i].cb == cb && call_results[i].api_call == api_call) {
            call_results[i] = call_results[call_result_count - 1];
            call_result_count--;
            return;
        }
    }
}

/* ================================================================== */
/* RunCallbacks -- deliver queued synthetic callbacks                  */
/* ================================================================== */

/*
 * CCallbackBase vtable layout (Steamworks SDK):
 *   [0] Run(void *param_block)
 *   [1] Run(void *param_block, bool io_failure, SteamAPICall_t api_call)
 *   [2] GetCallbackSizeBytes()
 *
 * For global callbacks we call slot 0.
 * For call results we call slot 1.
 */

typedef void (*CCallbackBase_Run)(CCallbackBase *self, void *param);
typedef void (*CCallbackBase_RunResult)(CCallbackBase *self, void *param,
    int io_failure, SteamAPICall_t api_call);

void jbn_steam_hook_run_callbacks(void)
{
    if (!hook_ready)
        return;

    /* Process any async events from daemon (non-blocking recv) */
    if (ipc_client) {
        jbn_ipc_msg_t msg;
        while (jbn_ipc_client_recv(ipc_client, &msg) > 0) {
            if (msg.seq == 0 && msg.json) {
                /* Async event from daemon -- parse and handle */
                json_error_t err;
                json_t *root = json_loads(msg.json, 0, &err);
                if (root) {
                    const char *event = json_string_value(
                        json_object_get(root, "event"));

                    if (event && strcmp(event, "peer_joined") == 0) {
                        const char *room_id_hex = json_string_value(
                            json_object_get(root, "room_id"));
                        const char *node_id_hex = json_string_value(
                            json_object_get(root, "node_id"));
                        uint32_t peer_id = (uint32_t)json_integer_value(
                            json_object_get(root, "peer_id"));
                        if (room_id_hex) {
                            jbn_cached_lobby_t *lobby = NULL;
                            for (int li = 0; li < lobby_cache_count; li++) {
                                char rid[41];
                                for (int b = 0; b < 20; b++)
                                    snprintf(rid + b*2, 3, "%02x",
                                             lobby_cache[li].room_id[b]);
                                if (strcmp(rid, room_id_hex) == 0) {
                                    lobby = &lobby_cache[li];
                                    break;
                                }
                            }
                            if (lobby && lobby->member_count < JBN_MAX_LOBBY_MEMBERS) {
                                jbn_lobby_member_t *m =
                                    &lobby->members[lobby->member_count++];
                                m->steam_id = jbn_make_steam_id(peer_id);
                                m->active = 1;
                                if (node_id_hex) {
                                    for (int b = 0; b < 20 && node_id_hex[b*2]; b++) {
                                        unsigned int v;
                                        sscanf(node_id_hex + b*2, "%02x", &v);
                                        m->node_id[b] = (uint8_t)v;
                                    }
                                }
                            }
                        }
                    } else if (event && strcmp(event, "peer_left") == 0) {
                        uint32_t peer_id = (uint32_t)json_integer_value(
                            json_object_get(root, "peer_id"));
                        CSteamID leaving = jbn_make_steam_id(peer_id);
                        for (int li = 0; li < lobby_cache_count; li++) {
                            jbn_cached_lobby_t *lobby = &lobby_cache[li];
                            for (int mi = 0; mi < lobby->member_count; mi++) {
                                if (lobby->members[mi].steam_id == leaving) {
                                    lobby->members[mi] =
                                        lobby->members[--lobby->member_count];
                                    break;
                                }
                            }
                        }
                    } else if (event && strcmp(event, "p2p_data") == 0) {
                        /* Enqueue received data into connection recv queue */
                        uint32_t conn_handle = (uint32_t)json_integer_value(
                            json_object_get(root, "conn"));
                        jbn_p2p_conn_t *c = find_p2p_conn(conn_handle);
                        if (c) {
                            const char *hex_data = json_string_value(
                                json_object_get(root, "data"));
                            int channel = (int)json_integer_value(
                                json_object_get(root, "channel"));
                            if (hex_data) {
                                size_t hex_len = strlen(hex_data);
                                size_t data_len = hex_len / 2;
                                uint8_t *buf = (uint8_t *)malloc(data_len);
                                if (buf) {
                                    for (size_t i = 0; i < data_len; i++) {
                                        unsigned int byte;
                                        sscanf(&hex_data[i * 2], "%02x",
                                               &byte);
                                        buf[i] = (uint8_t)byte;
                                    }
                                    int next = (c->recv_tail + 1)
                                             % JBN_P2P_RECV_QUEUE_SIZE;
                                    if (next != c->recv_head) {
                                        c->recv_queue[c->recv_tail].data    = buf;
                                        c->recv_queue[c->recv_tail].size    = (int)data_len;
                                        c->recv_queue[c->recv_tail].channel = channel;
                                        c->recv_tail = next;
                                    } else {
                                        free(buf); /* queue full */
                                    }
                                }
                            }
                        }
                    }

                    json_decref(root);
                }
            }
            jbn_ipc_msg_free(&msg);
        }
    }

    /* Deliver all queued callbacks */
    for (int p = 0; p < pending_cb_count; p++) {
        jbn_pending_cb_t *pend = &pending_cbs[p];

        if (pend->api_call != 0) {
            /* Call result -- find matching registration */
            for (int i = 0; i < call_result_count; i++) {
                if (call_results[i].api_call == pend->api_call) {
                    CCallbackBase *cb = call_results[i].cb;
                    if (cb && cb->vtable) {
                        void **vt = (void **)cb->vtable;
                        CCallbackBase_RunResult fn =
                            (CCallbackBase_RunResult)vt[1];
                        if (fn)
                            fn(cb, pend->data, 0, pend->api_call);
                    }
                    /* Consume the registration */
                    call_results[i] = call_results[call_result_count - 1];
                    call_result_count--;
                    break;
                }
            }
        }

        /* Global callbacks -- fire all registered callbacks with matching ID */
        for (int i = 0; i < registered_callback_count; i++) {
            CCallbackBase *cb = registered_callbacks[i];
            if (cb && cb->flags && cb->callback_id == pend->callback_id) {
                if (cb->vtable) {
                    void **vt = (void **)cb->vtable;
                    CCallbackBase_Run fn = (CCallbackBase_Run)vt[0];
                    if (fn)
                        fn(cb, pend->data);
                }
            }
        }

        free(pend->data);
        pend->data = NULL;
    }
    pending_cb_count = 0;
}

/* ================================================================== */
/* Hook lifecycle                                                     */
/* ================================================================== */

int jbn_steam_hook_init(void)
{
    JBN_LOG_INFO("steam hook: initializing");

    /* Connect to jbn-daemon IPC */
    char ipc_path[512];
    jbn_config_path(ipc_path, sizeof(ipc_path), JBN_IPC_SOCK_NAME);
    ipc_client = jbn_ipc_client_create(ipc_path);
    if (!ipc_client) {
        JBN_LOG_ERROR("steam hook: failed to create IPC client");
        return -1;
    }

    if (jbn_ipc_client_connect(ipc_client) != 0) {
        JBN_LOG_ERROR("steam hook: failed to connect to daemon");
        jbn_ipc_client_destroy(ipc_client);
        ipc_client = NULL;
        return -1;
    }

    JBN_LOG_INFO("steam hook: connected to daemon");

    /* Request our identity from the daemon */
    char resp[512];
    if (send_ipc_cmd("{\"cmd\":\"get_identity\"}", resp, sizeof(resp)) == 0) {
        json_error_t err;
        json_t *root = json_loads(resp, 0, &err);
        if (root) {
            const char *nid_hex = json_string_value(
                json_object_get(root, "node_id"));
            if (nid_hex) {
                for (int b = 0; b < 20 && nid_hex[b * 2]; b++) {
                    unsigned int byte;
                    if (sscanf(&nid_hex[b * 2], "%02x", &byte) == 1)
                        local_node_id[b] = (uint8_t)byte;
                }
                local_steam_id = node_id_to_steam_id(local_node_id);
            }
            json_decref(root);
        }
    }

    if (local_steam_id == 0) {
        /* Fallback: generate a random-ish identity */
        jbn_platform_random(local_node_id, 20);
        local_steam_id = node_id_to_steam_id(local_node_id);
    }

    /* Build vtables */
    build_mm_vtable();
    build_ns_vtable();
    build_su_vtable();

    /* Point instance vptrs at the vtables.
     * Games access interfaces as: (*iface)->Method(iface, ...)
     * So iface -> &vtable, and *iface -> vtable[0], vtable[1], etc. */
    mm_instance_vtptr = mm_vtable;
    ns_instance_vtptr = ns_vtable;
    su_instance_vtptr = su_vtable;

    /* Clear state */
    memset(lobby_cache, 0, sizeof(lobby_cache));
    lobby_cache_count   = 0;
    search_result_count = 0;
    pending_filter_count = 0;
    memset(p2p_conns, 0, sizeof(p2p_conns));
    next_conn_handle    = 1;
    listen_socket       = 0;

    hook_ready = 1;
    JBN_LOG_INFO("steam hook: ready (local ID %llu)",
                 (unsigned long long)local_steam_id);

    return 0;
}

void jbn_steam_hook_shutdown(void)
{
    hook_ready = 0;

    /* Close all P2P connections */
    for (int i = 0; i < JBN_MAX_P2P_CONNECTIONS; i++) {
        if (p2p_conns[i].active) {
            for (int j = p2p_conns[i].recv_head;
                 j != p2p_conns[i].recv_tail;
                 j = (j + 1) % JBN_P2P_RECV_QUEUE_SIZE) {
                free(p2p_conns[i].recv_queue[j].data);
            }
            p2p_conns[i].active = 0;
        }
    }

    /* Free pending callbacks */
    for (int i = 0; i < pending_cb_count; i++)
        free(pending_cbs[i].data);
    pending_cb_count = 0;

    if (ipc_client) {
        jbn_ipc_client_destroy(ipc_client);
        ipc_client = NULL;
    }

    JBN_LOG_INFO("steam hook: shutdown");
}

/* ================================================================== */
/* Vtable accessors                                                   */
/* ================================================================== */

void *jbn_get_steam_matchmaking(void)
{
    return &mm_instance_vtptr;
}

void *jbn_get_steam_networking_sockets(void)
{
    return &ns_instance_vtptr;
}

void *jbn_get_steam_user(void)
{
    return &su_instance_vtptr;
}
