#ifndef JBN_STEAM_HOOK_H
#define JBN_STEAM_HOOK_H

/*
 * JBN Steam Hook -- PC equivalent of jbn-hook.sprx.
 *
 * Provides Steam-compatible type definitions and declares the vtable
 * interception layer that translates Steamworks matchmaking and P2P
 * networking into JBN IPC commands to jbn-daemon.
 *
 * The proxy DLL (steam_proxy.c) calls jbn_steam_hook_init() at load
 * time and returns our custom vtable pointers from the accessor
 * functions (SteamMatchmaking(), SteamNetworkingSockets(), etc.).
 */

#include <stdint.h>
#include <stddef.h>

#ifdef _WIN32
    #define JBN_EXPORT __declspec(dllexport)
    #define JBN_CALL   __cdecl
#else
    #define JBN_EXPORT __attribute__((visibility("default")))
    #define JBN_CALL
#endif

/* ------------------------------------------------------------------ */
/* Steam type definitions                                             */
/* Minimal subset needed for matchmaking + P2P interception.          */
/* Layouts match Steamworks SDK v1.57+ (Flat API / versioned ifaces). */
/* ------------------------------------------------------------------ */

typedef uint64_t CSteamID;
typedef int32_t  HSteamPipe;
typedef int32_t  HSteamUser;

/* Synthetic SteamID construction.
 * Layout: low 32 bits = account id, bits [32..51] = instance,
 *         bits [52..55] = type (1=individual), bits [56..63] = universe (1=public).
 * We generate account ids deterministically from JBN Ed25519 identity. */
#define JBN_STEAM_UNIVERSE_PUBLIC  1
#define JBN_STEAM_ACCOUNT_TYPE_INDIVIDUAL 1
#define JBN_STEAM_INSTANCE_DESKTOP 1

static inline CSteamID jbn_make_steam_id(uint32_t account_id)
{
    return (CSteamID)account_id
         | ((CSteamID)JBN_STEAM_INSTANCE_DESKTOP << 32)
         | ((CSteamID)JBN_STEAM_ACCOUNT_TYPE_INDIVIDUAL << 52)
         | ((CSteamID)JBN_STEAM_UNIVERSE_PUBLIC << 56);
}

/* Lobby types (k_ELobbyType*) */
typedef enum {
    k_ELobbyTypePrivate     = 0,
    k_ELobbyTypeFriendsOnly = 1,
    k_ELobbyTypePublic      = 2,
    k_ELobbyTypeInvisible   = 3,
} ELobbyType;

/* Lobby comparison ops for AddRequestLobbyList*Filter */
typedef enum {
    k_ELobbyComparisonEqualToOrLessThan    = -2,
    k_ELobbyComparisonLessThan             = -1,
    k_ELobbyComparisonEqual                = 0,
    k_ELobbyComparisonGreaterThan          = 1,
    k_ELobbyComparisonEqualToOrGreaterThan = 2,
    k_ELobbyComparisonNotEqual             = 3,
} ELobbyComparison;

/* ISteamNetworkingSockets connection handle + identity */
typedef uint32_t HSteamNetConnection;
typedef uint32_t HSteamListenSocket;

#define k_HSteamNetConnection_Invalid 0
#define k_HSteamListenSocket_Invalid  0

/* Networking send flags */
#define k_nSteamNetworkingSend_Unreliable     0
#define k_nSteamNetworkingSend_NoNagle        1
#define k_nSteamNetworkingSend_UnreliableNoNagle 0
#define k_nSteamNetworkingSend_NoDelay        4
#define k_nSteamNetworkingSend_Reliable       8
#define k_nSteamNetworkingSend_ReliableNoNagle 9

/* SteamNetworkingIdentity -- simplified to hold a SteamID */
typedef struct {
    int      type;      /* 1 = SteamID */
    CSteamID steam_id;
    char     _pad[120]; /* match SDK struct size */
} SteamNetworkingIdentity;

/* Connection state */
typedef enum {
    k_ESteamNetworkingConnectionState_None               = 0,
    k_ESteamNetworkingConnectionState_Connecting          = 1,
    k_ESteamNetworkingConnectionState_FindingRoute        = 2,
    k_ESteamNetworkingConnectionState_Connected           = 3,
    k_ESteamNetworkingConnectionState_ClosedByPeer        = 4,
    k_ESteamNetworkingConnectionState_ProblemDetectedLocally = 5,
} ESteamNetworkingConnectionState;

/* SteamNetConnectionInfo_t -- subset */
typedef struct {
    SteamNetworkingIdentity          identity_remote;
    int64_t                          user_data;
    HSteamListenSocket               listen_socket;
    int /* SteamNetworkingIPAddr */   addr_remote_placeholder;
    uint16_t                         _pad0;
    int /* SteamNetworkingPOPID */   pop_remote;
    int                              pop_relay;
    ESteamNetworkingConnectionState  state;
    int                              end_reason;
    char                             end_debug[128];
    char                             connection_description[128];
    int                              reserved_1;
} SteamNetConnectionInfo_t;

/* SteamNetworkingMessage_t -- simplified for receive path */
typedef struct SteamNetworkingMessage_t {
    void                    *data;
    int                      size;
    HSteamNetConnection      conn;
    SteamNetworkingIdentity  identity_peer;
    int64_t                  conn_user_data;
    int64_t                  time_received;
    int64_t                  message_number;
    void (*release)(struct SteamNetworkingMessage_t *);
    int                      channel;
    int                      send_flags;
    int64_t                  user_data;
} SteamNetworkingMessage_t;

/* Steam API call result handle */
typedef uint64_t SteamAPICall_t;
#define k_uAPICallInvalid ((SteamAPICall_t)0)

/* ------------------------------------------------------------------ */
/* Callback IDs (from steam_api headers)                              */
/* ------------------------------------------------------------------ */

#define k_iSteamMatchmakingCallbacks 500

typedef struct {
    int      result; /* EResult */
    CSteamID lobby_steam_id;
} LobbyCreated_t;
#define LobbyCreated_t_k_iCallback (k_iSteamMatchmakingCallbacks + 13)

typedef struct {
    CSteamID lobby_steam_id;
    uint32_t chat_permissions;
    int      locked;        /* bool */
    uint32_t chat_result;   /* EChatRoomEnterResponse */
} LobbyEnter_t;
#define LobbyEnter_t_k_iCallback (k_iSteamMatchmakingCallbacks + 4)

typedef struct {
    uint32_t lobbies_matching;
} LobbyMatchList_t;
#define LobbyMatchList_t_k_iCallback (k_iSteamMatchmakingCallbacks + 10)

typedef struct {
    CSteamID lobby_steam_id;
    CSteamID user_steam_id;
    int      type; /* cycled through lobby data update types */
} LobbyDataUpdate_t;
#define LobbyDataUpdate_t_k_iCallback (k_iSteamMatchmakingCallbacks + 5)

typedef struct {
    CSteamID lobby_steam_id;
    CSteamID user_steam_id;
    uint8_t  member_state_change;
} LobbyChatUpdate_t;
#define LobbyChatUpdate_t_k_iCallback (k_iSteamMatchmakingCallbacks + 6)

/* ------------------------------------------------------------------ */
/* CCallbackBase -- game registers these; we fire synthetic ones.     */
/* ------------------------------------------------------------------ */

/* Minimal CCallbackBase layout matching Steamworks SDK */
typedef struct CCallbackBase {
    void   *vtable;      /* vptr: Run, GetCallbackSizeBytes */
    uint8_t flags;       /* 0 = unregistered, 1 = registered */
    int     callback_id; /* matches *_k_iCallback constants */
} CCallbackBase;

/* ------------------------------------------------------------------ */
/* Lobby search filter accumulator                                    */
/* ------------------------------------------------------------------ */

#define JBN_MAX_LOBBY_FILTERS 32
#define JBN_LOBBY_KEY_MAX     256
#define JBN_LOBBY_VAL_MAX     256

typedef struct {
    char key[JBN_LOBBY_KEY_MAX];
    char str_value[JBN_LOBBY_VAL_MAX];
    int  int_value;
    int  comparison; /* ELobbyComparison */
    int  is_string;  /* 1 = string filter, 0 = numerical */
    int  is_near;    /* 1 = near-value filter */
} jbn_lobby_filter_t;

/* ------------------------------------------------------------------ */
/* Lobby data cache                                                   */
/* ------------------------------------------------------------------ */

#define JBN_MAX_LOBBY_DATA_KEYS 64
#define JBN_MAX_CACHED_LOBBIES  128
#define JBN_MAX_LOBBY_MEMBERS   16

typedef struct {
    char key[JBN_LOBBY_KEY_MAX];
    char value[JBN_LOBBY_VAL_MAX];
} jbn_lobby_kv_t;

typedef struct {
    CSteamID   steam_id;        /* Synthetic CSteamID for this member */
    uint8_t    node_id[20];     /* JBN peer node ID */
    int        active;
} jbn_lobby_member_t;

typedef struct {
    CSteamID           lobby_id;        /* Synthetic lobby CSteamID */
    uint8_t            room_id[20];     /* JBN room ID (SHA1) */
    int                active;
    int                is_owner;
    int                max_members;
    int                member_count;
    jbn_lobby_member_t members[JBN_MAX_LOBBY_MEMBERS];
    jbn_lobby_kv_t     data[JBN_MAX_LOBBY_DATA_KEYS];
    int                data_count;
} jbn_cached_lobby_t;

/* ------------------------------------------------------------------ */
/* P2P connection map                                                 */
/* ------------------------------------------------------------------ */

#define JBN_MAX_P2P_CONNECTIONS 32
#define JBN_P2P_RECV_QUEUE_SIZE 256

typedef struct {
    void  *data;
    int    size;
    int    channel;
} jbn_p2p_queued_msg_t;

typedef struct {
    HSteamNetConnection             handle;
    CSteamID                        remote_id;
    uint8_t                         remote_node_id[20];
    ESteamNetworkingConnectionState state;
    int                             active;
    /* Per-connection receive queue (ring buffer) */
    jbn_p2p_queued_msg_t            recv_queue[JBN_P2P_RECV_QUEUE_SIZE];
    int                             recv_head;
    int                             recv_tail;
} jbn_p2p_conn_t;

/* ------------------------------------------------------------------ */
/* Hook lifecycle                                                     */
/* ------------------------------------------------------------------ */

/* Initialize the JBN Steam hook layer.
 * Connects to jbn-daemon IPC, sets up vtable shims, loads game module.
 * Returns 0 on success, -1 on failure. */
int  jbn_steam_hook_init(void);

/* Shut down the hook layer, disconnect IPC. */
void jbn_steam_hook_shutdown(void);

/* Must be called from RunCallbacks proxy to pump JBN async events. */
void jbn_steam_hook_run_callbacks(void);

/* ------------------------------------------------------------------ */
/* Vtable accessors -- return custom interface pointers               */
/* ------------------------------------------------------------------ */

void *jbn_get_steam_matchmaking(void);
void *jbn_get_steam_networking_sockets(void);
void *jbn_get_steam_user(void);

/* ------------------------------------------------------------------ */
/* Callback registration                                              */
/* ------------------------------------------------------------------ */

/* Register a CCallbackBase so we can fire synthetic callbacks to it. */
void jbn_steam_register_callback(CCallbackBase *cb, int callback_id);
void jbn_steam_unregister_callback(CCallbackBase *cb);

/* Register an API call result callback. */
void jbn_steam_register_call_result(CCallbackBase *cb, SteamAPICall_t api_call);
void jbn_steam_unregister_call_result(CCallbackBase *cb, SteamAPICall_t api_call);

#endif /* JBN_STEAM_HOOK_H */
