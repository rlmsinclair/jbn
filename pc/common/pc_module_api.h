#ifndef JBN_PC_MODULE_API_H
#define JBN_PC_MODULE_API_H

#include <stdint.h>
#include <stddef.h>

/*
 * JBN PC Game Module API.
 *
 * PC equivalent of modules/common/module_api.h.  Game modules are shared
 * libraries (.dll / .so) loaded by the Steam hook at runtime.  They register
 * override functions via this dispatch table to customize matchmaking for
 * specific games.
 *
 * Semantics are identical to the PS5 module API; only the platform-specific
 * input types differ:
 *   PS5  -> NpMatching2 binary attributes   (const void *)
 *   PC   -> Steam lobby key/value pairs     (jbn_steam_lobby_data_t)
 *
 * When both a PS5 and a PC module exist for the same title, they MUST produce
 * the same jbn_room_attrs_t values for equivalent game state.  This is what
 * allows cross-platform matchmaking via shared DHT info-hashes.
 */

#define JBN_PC_MODULE_API_VERSION 1

/* Maximum number of key/value pairs we copy from a Steam lobby. */
#define JBN_STEAM_LOBBY_MAX_KV 32

/* Maximum key/value string lengths for Steam lobby metadata. */
#define JBN_STEAM_LOBBY_KEY_MAX   64
#define JBN_STEAM_LOBBY_VALUE_MAX 256

/* ------------------------------------------------------------------ */
/*  Steam-side types (lightweight mirrors; no Steamworks SDK needed)   */
/* ------------------------------------------------------------------ */

/* A single key/value pair from ISteamMatchmaking::GetLobbyData. */
typedef struct jbn_steam_lobby_kv {
    char key[JBN_STEAM_LOBBY_KEY_MAX];
    char value[JBN_STEAM_LOBBY_VALUE_MAX];
} jbn_steam_lobby_kv_t;

/* Snapshot of a Steam lobby that the hook passes to the module. */
typedef struct jbn_steam_lobby_data {
    uint64_t             lobby_id;
    uint64_t             owner_steam_id;
    int                  member_count;
    int                  member_limit;
    jbn_steam_lobby_kv_t kv[JBN_STEAM_LOBBY_MAX_KV];
    int                  kv_count;
} jbn_steam_lobby_data_t;

/* A Steam friend-invite event forwarded from the hook. */
typedef struct jbn_steam_invite {
    uint64_t from_steam_id;
    uint64_t lobby_id;
    uint32_t app_id;
} jbn_steam_invite_t;

/* ------------------------------------------------------------------ */
/*  Shared types  (identical to module_api.h)                          */
/* ------------------------------------------------------------------ */

typedef struct jbn_room_attrs {
    char key[32];
    char value[64];
} jbn_room_attrs_t;

typedef struct jbn_module_info {
    int         api_version;
    const char *title_id;       /* PS5 title-ID used for DHT keys */
    const char *title;
    const char *version;
    int         max_players;
    uint32_t    steam_app_id;   /* PC-only: Steam AppID */
} jbn_module_info_t;

/* ------------------------------------------------------------------ */
/*  Dispatch table                                                     */
/* ------------------------------------------------------------------ */

typedef struct jbn_pc_module_dispatch {
    /* Return module metadata. */
    const jbn_module_info_t *(*get_info)(void);

    /*
     * Translate Steam lobby data to JBN DHT-searchable room attributes.
     * Called when creating or joining a lobby.
     *
     * lobby:     snapshot of the Steam lobby key/value pairs.
     * out_attrs: JBN key-value pairs for DHT announcement.
     * max_attrs: capacity of out_attrs.
     * Returns:   number of attributes written to out_attrs.
     *
     * The output MUST match what the PS5 module's translate_room_attrs
     * produces for the same logical game state.
     */
    int (*translate_room_attrs)(const jbn_steam_lobby_data_t *lobby,
                                jbn_room_attrs_t *out_attrs, int max_attrs);

    /*
     * Filter rooms during search based on game-specific criteria.
     * Returns 1 if room passes filter, 0 to exclude.
     *
     * filter_lobby: local player's lobby (or NULL if searching without one).
     */
    int (*filter_room)(const jbn_room_attrs_t *room_attrs, int num_attrs,
                       const jbn_steam_lobby_data_t *filter_lobby);

    /* Called when a peer joins the room. */
    void (*on_peer_joined)(uint32_t peer_id, const uint8_t *node_id);

    /* Called when a peer leaves the room. */
    void (*on_peer_left)(uint32_t peer_id);

    /* Transform an outgoing room message before sending.
     * Returns new data and updated *len, or NULL to send as-is. */
    const uint8_t *(*transform_message)(const uint8_t *data, size_t *len);

    /* Get game-specific matchmaking parameters.
     * Written to out_attrs; returns count. */
    int (*get_matchmaking_params)(jbn_room_attrs_t *out_attrs, int max_attrs);

    /*
     * Handle an incoming Steam friend-invite.
     * Returns 1 if the module handled it (triggers JBN room join),
     * 0 to ignore.
     */
    int (*on_steam_invite)(const jbn_steam_invite_t *invite,
                           uint8_t out_room_id[20]);

    /*
     * Map a Steam lobby ID to the JBN room ID that the daemon should join.
     * Called when the hook intercepts ISteamMatchmaking::JoinLobby.
     * Returns 0 on success, -1 if mapping is not possible.
     */
    int (*lobby_to_room_id)(uint64_t lobby_id, uint8_t out_room_id[20]);

} jbn_pc_module_dispatch_t;

/* Called by the module's DLL entry point to register its dispatch table. */
void jbn_pc_module_register(const jbn_pc_module_dispatch_t *dispatch);

/* Called by the hook to retrieve the active dispatch (NULL if none loaded). */
const jbn_pc_module_dispatch_t *jbn_pc_module_get_dispatch(void);

#endif /* JBN_PC_MODULE_API_H */
