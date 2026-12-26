#include "../common/module_api.h"

#include <stdio.h>
#include <stdlib.h>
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
 * - password: up to 32-byte co-op password for private matching
 * - level: host's character level (used for level-range matching)
 * - area: current game area ID (match only within same area)
 * - bell_type: "beckoning", "resonant", or "sinister"
 * - weapon_level: upgrade level of highest weapon (matchmaking factor)
 * - ng_cycle: New Game Plus cycle number (must match)
 *
 * Level matching formula (from Bloodborne wiki):
 *   Co-op range: [level - (10 + 0.1*level), level + (10 + 0.1*level)]
 *   Invasion range: [level - (10 + 0.2*level), level + (10 + 0.2*level)]
 *
 * Weapon level matching: within +/- 3 of each other.
 */

#define BB_TITLE_ID   "CUSA03171"
#define BB_MAX_PLAYERS 3
#define BB_PASSWORD_MAX 32
#define BB_WEAPON_LEVEL_RANGE 3

#define BB_BELL_BECKONING "beckoning"
#define BB_BELL_RESONANT  "resonant"
#define BB_BELL_SINISTER  "sinister"

/* Bell type numeric values from NpMatching2 binary attributes */
#define BB_BELL_TYPE_BECKONING 0
#define BB_BELL_TYPE_RESONANT  1
#define BB_BELL_TYPE_SINISTER  2

/* NpMatching2 binary attribute IDs (from ShadNet reverse engineering) */
#define BB_ATTR_AREA_ID       0x0001
#define BB_ATTR_PLAYER_LEVEL  0x0002
#define BB_ATTR_PASSWORD      0x0003
#define BB_ATTR_BELL_TYPE     0x0004
#define BB_ATTR_WEAPON_LEVEL  0x0005
#define BB_ATTR_NG_CYCLE      0x0006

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
 * Binary attribute format (per SceNpMatching2BinAttr):
 *   uint16_t id;
 *   uint16_t pad;
 *   uint32_t size;
 *   uint8_t  data[size];
 *
 * Bloodborne attributes (from ShadNet reverse engineering):
 * - Attribute 0x0001: Area ID (uint32)
 * - Attribute 0x0002: Player Level (uint32)
 * - Attribute 0x0003: Password (32 bytes, null-padded)
 * - Attribute 0x0004: Bell Type (uint32: 0=beckoning, 1=resonant, 2=sinister)
 * - Attribute 0x0005: Weapon Level (uint32)
 * - Attribute 0x0006: NG+ Cycle (uint32)
 */
static int bb_translate_room_attrs(const void *game_attrs, size_t game_attrs_len,
                                   jbn_room_attrs_t *out_attrs, int max_attrs)
{
    const uint8_t *ptr = (const uint8_t *)game_attrs;
    const uint8_t *end = ptr + game_attrs_len;
    int count = 0;

    if (!game_attrs || game_attrs_len == 0)
        goto defaults;

    while (ptr + 8 <= end && count < max_attrs) {
        uint16_t attr_id = (uint16_t)(ptr[0] | (ptr[1] << 8));
        /* ptr[2..3] = padding */
        uint32_t attr_size = (uint32_t)(ptr[4] | (ptr[5] << 8) |
                                        (ptr[6] << 16) | (ptr[7] << 24));
        ptr += 8;

        if (ptr + attr_size > end)
            break;

        switch (attr_id) {
        case BB_ATTR_AREA_ID:
            if (attr_size >= 4) {
                uint32_t area = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                           (ptr[2] << 16) | (ptr[3] << 24));
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "area");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%u", area);
                count++;
            }
            break;

        case BB_ATTR_PLAYER_LEVEL:
            if (attr_size >= 4 && count < max_attrs) {
                uint32_t level = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                            (ptr[2] << 16) | (ptr[3] << 24));
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "level");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%u", level);
                count++;
            }
            break;

        case BB_ATTR_PASSWORD:
            if (attr_size > 0 && count < max_attrs) {
                size_t copy_len = attr_size < BB_PASSWORD_MAX
                                      ? attr_size : BB_PASSWORD_MAX;
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "password");
                memset(out_attrs[count].value, 0, sizeof(out_attrs[count].value));
                memcpy(out_attrs[count].value, ptr,
                       copy_len < sizeof(out_attrs[count].value) - 1
                           ? copy_len
                           : sizeof(out_attrs[count].value) - 1);
                count++;
            }
            break;

        case BB_ATTR_BELL_TYPE:
            if (attr_size >= 4 && count < max_attrs) {
                uint32_t bt = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                         (ptr[2] << 16) | (ptr[3] << 24));
                const char *bell_str;
                switch (bt) {
                case BB_BELL_TYPE_RESONANT:
                    bell_str = BB_BELL_RESONANT;
                    break;
                case BB_BELL_TYPE_SINISTER:
                    bell_str = BB_BELL_SINISTER;
                    break;
                default:
                    bell_str = BB_BELL_BECKONING;
                    break;
                }
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "bell_type");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%s", bell_str);
                count++;
            }
            break;

        case BB_ATTR_WEAPON_LEVEL:
            if (attr_size >= 4 && count < max_attrs) {
                uint32_t wl = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                          (ptr[2] << 16) | (ptr[3] << 24));
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "weapon_level");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%u", wl);
                count++;
            }
            break;

        case BB_ATTR_NG_CYCLE:
            if (attr_size >= 4 && count < max_attrs) {
                uint32_t ng = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                          (ptr[2] << 16) | (ptr[3] << 24));
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "ng_cycle");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%u", ng);
                count++;
            }
            break;

        default:
            /* Unknown attribute, skip */
            break;
        }

        ptr += attr_size;
    }

    if (count > 0)
        return count;

defaults:
    /* Fallback: produce skeleton attributes when buffer is absent or empty.
     * These will be overwritten once on-console attribute layout is confirmed. */
    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key), "area");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "0");
        count++;
    }
    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key), "level");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "0");
        count++;
    }
    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "bell_type");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                 BB_BELL_BECKONING);
        count++;
    }
    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "weapon_level");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "0");
        count++;
    }
    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "ng_cycle");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "0");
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

/*
 * Filter rooms during search based on Bloodborne-specific criteria.
 *
 * Checks in order of priority:
 * 1. Password: exact match required (if either side has one)
 * 2. Bell type compatibility: Beckoning<->Resonant (co-op), Beckoning<->Sinister (invasion)
 * 3. Area: must match exactly (players must be in same area)
 * 4. Level range: co-op +(10 + 0.1*level), invasion +(10 + 0.2*level)
 * 5. Weapon level: must be within +/- 3
 * 6. NG+ cycle: must match exactly
 *
 * game_filter is a pointer to the local player's search criteria, encoded as
 * JBN room attributes by get_matchmaking_params. The filter_len gives the
 * count of attributes (not byte length).
 */
static int bb_filter_room(const jbn_room_attrs_t *room_attrs, int num_attrs,
                          const void *game_filter, size_t filter_len)
{
    /* Extract room attributes */
    const char *room_area = NULL;
    const char *room_password = NULL;
    int room_level = 0;
    const char *room_bell = NULL;
    int room_weapon_level = -1;
    int room_ng_cycle = -1;

    for (int i = 0; i < num_attrs; i++) {
        if (strcmp(room_attrs[i].key, "area") == 0)
            room_area = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "level") == 0)
            room_level = atoi(room_attrs[i].value);
        else if (strcmp(room_attrs[i].key, "password") == 0)
            room_password = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "bell_type") == 0)
            room_bell = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "weapon_level") == 0)
            room_weapon_level = atoi(room_attrs[i].value);
        else if (strcmp(room_attrs[i].key, "ng_cycle") == 0)
            room_ng_cycle = atoi(room_attrs[i].value);
    }

    /* Extract local player's search criteria from game_filter.
     * game_filter points to an array of jbn_room_attrs_t, with filter_len
     * giving the number of entries. */
    const char *my_area = NULL;
    const char *my_password = NULL;
    int my_level = 0;
    const char *my_bell = NULL;
    int my_weapon_level = -1;
    int my_ng_cycle = -1;

    if (game_filter && filter_len > 0) {
        const jbn_room_attrs_t *filter_attrs = (const jbn_room_attrs_t *)game_filter;
        int nfilter = (int)filter_len;

        for (int i = 0; i < nfilter; i++) {
            if (strcmp(filter_attrs[i].key, "area") == 0)
                my_area = filter_attrs[i].value;
            else if (strcmp(filter_attrs[i].key, "level") == 0)
                my_level = atoi(filter_attrs[i].value);
            else if (strcmp(filter_attrs[i].key, "password") == 0)
                my_password = filter_attrs[i].value;
            else if (strcmp(filter_attrs[i].key, "bell_type") == 0)
                my_bell = filter_attrs[i].value;
            else if (strcmp(filter_attrs[i].key, "weapon_level") == 0)
                my_weapon_level = atoi(filter_attrs[i].value);
            else if (strcmp(filter_attrs[i].key, "ng_cycle") == 0)
                my_ng_cycle = atoi(filter_attrs[i].value);
        }
    }

    /* 1. Password: exact match required.
     * If the room has a password, the joiner must supply the same one.
     * If the joiner supplies a password, the room must have one too. */
    if (room_password && room_password[0] != '\0') {
        if (!my_password || strcmp(room_password, my_password) != 0)
            return 0;
    } else if (my_password && my_password[0] != '\0') {
        return 0;
    }

    /* 2. Bell type compatibility.
     * Beckoning Bell (host) can be matched by:
     *   - Small Resonant Bell (co-op helper)
     *   - Sinister Bell (invader)
     * Resonant and Sinister bells cannot match each other directly;
     * they both seek a Beckoning host. */
    if (room_bell && my_bell) {
        int compatible = 0;

        if (strcmp(room_bell, BB_BELL_BECKONING) == 0) {
            /* Host room: accepts resonant (co-op) or sinister (invasion) */
            if (strcmp(my_bell, BB_BELL_RESONANT) == 0 ||
                strcmp(my_bell, BB_BELL_SINISTER) == 0)
                compatible = 1;
        } else if (strcmp(my_bell, BB_BELL_BECKONING) == 0) {
            /* Searcher is host looking for helpers: match resonant/sinister rooms */
            if (strcmp(room_bell, BB_BELL_RESONANT) == 0 ||
                strcmp(room_bell, BB_BELL_SINISTER) == 0)
                compatible = 1;
        }
        /* Resonant<->Resonant and Sinister<->Sinister: not compatible */

        if (!compatible)
            return 0;
    }

    /* 3. Area: must match exactly (players must be in the same game area) */
    if (room_area && my_area) {
        if (strcmp(room_area, my_area) != 0)
            return 0;
    }

    /* 4. Level range: use co-op or invasion formula depending on bell type.
     * Determine if this is an invasion based on the searcher's bell type.
     * Both players must be within each other's range (bidirectional check). */
    if (room_level > 0 && my_level > 0) {
        int is_invasion = 0;
        if (my_bell && strcmp(my_bell, BB_BELL_SINISTER) == 0)
            is_invasion = 1;
        else if (room_bell && strcmp(room_bell, BB_BELL_SINISTER) == 0)
            is_invasion = 1;

        if (!in_level_range(room_level, my_level, is_invasion) ||
            !in_level_range(my_level, room_level, is_invasion))
            return 0;
    }

    /* 5. Weapon level: must be within +/- BB_WEAPON_LEVEL_RANGE */
    if (room_weapon_level >= 0 && my_weapon_level >= 0) {
        int diff = room_weapon_level - my_weapon_level;
        if (diff < 0)
            diff = -diff;
        if (diff > BB_WEAPON_LEVEL_RANGE)
            return 0;
    }

    /* 6. NG+ cycle: must match exactly.
     * NG (cycle 0) and NG+ (cycle 1+) players cannot match. */
    if (room_ng_cycle >= 0 && my_ng_cycle >= 0) {
        if (room_ng_cycle != my_ng_cycle)
            return 0;
    }

    return 1; /* Room passes all filters */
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

/*
 * Provide Bloodborne-specific matchmaking parameters for DHT room creation.
 * These are announced alongside the room so searchers can filter by area,
 * level, bell type, weapon level, password, and NG+ cycle.
 *
 * Values are populated from actual game state once the hook intercepts
 * NpMatching2 calls. For now, provide the attribute keys the matchmaking
 * system should expect with placeholder defaults.
 */
static int bb_get_matchmaking_params(jbn_room_attrs_t *out_attrs, int max_attrs)
{
    int count = 0;

    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key), "area");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "0");
        count++;
    }

    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key), "level");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "0");
        count++;
    }

    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "bell_type");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                 BB_BELL_BECKONING);
        count++;
    }

    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "weapon_level");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "0");
        count++;
    }

    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "ng_cycle");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "0");
        count++;
    }

    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "password");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "");
        count++;
    }

    return count;
}

static const jbn_module_dispatch_t bb_dispatch = {
    .get_info               = bb_get_info,
    .translate_room_attrs   = bb_translate_room_attrs,
    .filter_room            = bb_filter_room,
    .on_peer_joined         = bb_on_peer_joined,
    .on_peer_left           = bb_on_peer_left,
    .transform_message      = NULL,
    .get_matchmaking_params = bb_get_matchmaking_params,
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
