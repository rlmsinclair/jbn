#include "../common/module_api.h"

#include <stdio.h>
#include <string.h>

/*
 * Bloodborne (CUSA03171) game module for JBN.
 *
 * Bloodborne's multiplayer uses a bell-based summoning system:
 * - Beckoning Bell: host requests co-op help (creates a room)
 * - Small Resonant Bell: cooperator offers help (searches for rooms)
 * - Sinister Bell: invader seeks PvP (searches/creates invasion rooms)
 *
 * Room attributes derived from ShadNet's SummonBroker implementation:
 * - password: 8-char co-op password for private matching
 * - level: host's character level (used for level-range matching)
 * - area: current game area ID (match only within same area)
 * - bell_type: "beckoning", "resonant", or "sinister"
 *
 * Level matching formula (from Bloodborne wiki):
 *   Co-op range: [level - (10 + 0.1*level), level + (10 + 0.1*level)]
 *   Invasion range: [level - (10 + 0.2*level), level + (10 + 0.2*level)]
 */

#define BB_TITLE_ID   "CUSA03171"
#define BB_MAX_PLAYERS 3

#define BB_BELL_BECKONING "beckoning"
#define BB_BELL_RESONANT  "resonant"
#define BB_BELL_SINISTER  "sinister"

static const jbn_module_info_t bb_info = {
    .api_version = JBN_MODULE_API_VERSION,
    .title_id    = BB_TITLE_ID,
    .title       = "Bloodborne",
    .version     = "1.0.0",
    .max_players = BB_MAX_PLAYERS,
};

static const jbn_module_info_t *bb_get_info(void)
{
    return &bb_info;
}

/*
 * Translate Bloodborne's NpMatching2 binary room attributes to JBN format.
 *
 * Bloodborne uses room binary attributes to encode:
 * - Attribute 0x0001: Area ID (uint32)
 * - Attribute 0x0002: Character level (uint32)
 * - Attribute 0x0003: Password (8 bytes, null-padded)
 * - Attribute 0x0004: Bell type (uint32: 0=beckoning, 1=resonant, 2=sinister)
 *
 * These attribute IDs and formats come from ShadNet's Bloodborne SummonBroker.
 */
static int bb_translate_room_attrs(const void *game_attrs, size_t game_attrs_len,
                                   jbn_room_attrs_t *out_attrs, int max_attrs)
{
    (void)game_attrs_len;

    int count = 0;

    /* TODO: Parse the actual binary attribute format from NpMatching2.
     * For now, provide a skeleton that will be filled in during Phase 4
     * when we reverse-engineer the exact binary layout on PS5. */

    if (count < max_attrs && game_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key), "area");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "unknown");
        count++;
    }

    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key), "level");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "0");
        count++;
    }

    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key), "bell_type");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), BB_BELL_BECKONING);
        count++;
    }

    return count;
}

static int in_level_range(int host_level, int joiner_level, int is_invasion)
{
    float modifier = is_invasion ? 0.2f : 0.1f;
    int range = 10 + (int)(host_level * modifier);
    return (joiner_level >= host_level - range) &&
           (joiner_level <= host_level + range);
}

static int bb_filter_room(const jbn_room_attrs_t *room_attrs, int num_attrs,
                          const void *game_filter, size_t filter_len)
{
    (void)game_filter;
    (void)filter_len;

    /* Find relevant attributes */
    const char *room_area = NULL;
    const char *room_password = NULL;
    int room_level = 0;
    const char *bell_type = NULL;

    for (int i = 0; i < num_attrs; i++) {
        if (strcmp(room_attrs[i].key, "area") == 0)
            room_area = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "level") == 0)
            room_level = atoi(room_attrs[i].value);
        else if (strcmp(room_attrs[i].key, "password") == 0)
            room_password = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "bell_type") == 0)
            bell_type = room_attrs[i].value;
    }

    /* TODO: Compare against local player's area, level, password, and bell type.
     * This requires storing local player state, which will be set up in Phase 4. */

    (void)room_area;
    (void)room_password;
    (void)room_level;
    (void)bell_type;
    (void)in_level_range;

    return 1; /* Accept all for now */
}

static void bb_on_peer_joined(uint32_t peer_id, const uint8_t *node_id)
{
    (void)node_id;
    fprintf(stderr, "[bb] Phantom summoned (peer %u)\n", peer_id);
}

static void bb_on_peer_left(uint32_t peer_id)
{
    fprintf(stderr, "[bb] Phantom departed (peer %u)\n", peer_id);
}

static const jbn_module_dispatch_t bb_dispatch = {
    .get_info             = bb_get_info,
    .translate_room_attrs = bb_translate_room_attrs,
    .filter_room          = bb_filter_room,
    .on_peer_joined       = bb_on_peer_joined,
    .on_peer_left         = bb_on_peer_left,
    .transform_message    = NULL,
    .get_matchmaking_params = NULL,
};

int module_start(size_t args, const void *argp)
{
    (void)args;
    (void)argp;

    fprintf(stderr, "[bb] Bloodborne module loaded\n");
    jbn_module_register(&bb_dispatch);
    return 0;
}

int module_stop(size_t args, const void *argp)
{
    (void)args;
    (void)argp;

    fprintf(stderr, "[bb] Bloodborne module unloaded\n");
    jbn_module_register(NULL);
    return 0;
}
