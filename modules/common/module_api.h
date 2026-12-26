#ifndef JBN_MODULE_API_H
#define JBN_MODULE_API_H

#include <stdint.h>
#include <stddef.h>

/*
 * JBN Game Module API.
 *
 * Game modules are SPRX plugins loaded by jbn-hook after injection.
 * They register override functions via this dispatch table to customize
 * matchmaking behavior for specific games.
 */

#define JBN_MODULE_API_VERSION 1

typedef struct jbn_room_attrs {
    char    key[32];
    char    value[64];
} jbn_room_attrs_t;

typedef struct jbn_module_info {
    int         api_version;
    const char *title_id;
    const char *title;
    const char *version;
    int         max_players;
} jbn_module_info_t;

/*
 * Module dispatch table. Game modules fill in function pointers
 * for behaviors they want to override. NULL = use default.
 */
typedef struct jbn_module_dispatch {
    /* Return module metadata */
    const jbn_module_info_t *(*get_info)(void);

    /* Translate game-specific room attributes to JBN DHT-searchable format.
     * Called when creating a room.
     * game_attrs: raw binary attributes from NpMatching2 CreateJoinRoom request
     * out_attrs: JBN key-value pairs for DHT announcement
     * Returns number of attributes written to out_attrs. */
    int (*translate_room_attrs)(const void *game_attrs, size_t game_attrs_len,
                                jbn_room_attrs_t *out_attrs, int max_attrs);

    /* Filter rooms during search based on game-specific criteria.
     * Returns 1 if room passes filter, 0 to exclude. */
    int (*filter_room)(const jbn_room_attrs_t *room_attrs, int num_attrs,
                       const void *game_filter, size_t filter_len);

    /* Called when a peer joins the room.
     * Can trigger game-specific behavior (e.g., Bloodborne phantom spawn). */
    void (*on_peer_joined)(uint32_t peer_id, const uint8_t *node_id);

    /* Called when a peer leaves the room. */
    void (*on_peer_left)(uint32_t peer_id);

    /* Transform an outgoing room message before sending.
     * Returns new data and length, or NULL to send as-is. */
    const uint8_t *(*transform_message)(const uint8_t *data, size_t *len);

    /* Get game-specific matchmaking parameters.
     * Written to out_attrs, returns count. */
    int (*get_matchmaking_params)(jbn_room_attrs_t *out_attrs, int max_attrs);

} jbn_module_dispatch_t;

/* Called by game module's module_start to register its dispatch table */
void jbn_module_register(const jbn_module_dispatch_t *dispatch);

/* Called by hook to get the active module dispatch (NULL if no module loaded) */
const jbn_module_dispatch_t *jbn_module_get_dispatch(void);

#endif
