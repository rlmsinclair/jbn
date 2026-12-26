#include "../common/module_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Elden Ring Nightreign (PPSA25380/PPSA25381/PPSA23083) game module for JBN.
 *
 * Nightreign is a 3-player co-op roguelite spinoff from Elden Ring.
 * Each expedition is a timed session of three in-game nights (~30-45 min).
 *
 * Matchmaking modes:
 * - Random: auto-fill a trio from the matchmaking pool
 * - Password: private lobby with exact case-sensitive password match
 * - Friend invite: platform-specific (handled outside JBN)
 *
 * Party size: 1 (solo), 2 (duo, added in patch 1.02), or 3 (trio, default).
 *
 * Run types:
 * - "expedition": standard roguelite runs
 * - "remembrance": boss-replay mode with quest-state constraints
 *
 * Region preference: "japan" or "world" (binary split).
 *
 * Class selection: each Nightfarer class can only be chosen by one player
 * per trio; uniqueness enforced during join.
 *
 * Level matching formula (FromSoftware standard):
 *   Range: [level - (10 + 0.1 * level), level + (10 + 0.1 * level)]
 *
 * PS5 uses NpMatching2 for session lifecycle:
 * - sceNpMatching2CreateJoinRoom (max_slot=3, password via room_password)
 * - sceNpMatching2SearchRoom for discovery
 * - sceNpMatching2JoinRoom to join
 * Room binary attributes carry run metadata (run type, password hash, region,
 * quest state, class selection, boss target).
 *
 * NpMatching2 binary attribute layout (inferred):
 * - Attribute 0x0001: Player level (uint32)
 * - Attribute 0x0002: Password (32 bytes, null-padded)
 * - Attribute 0x0003: Party size (uint32: 1=solo, 2=duo, 3=trio)
 * - Attribute 0x0004: Run type (uint32: 0=expedition, 1=remembrance)
 * - Attribute 0x0005: Region preference (uint32: 0=world, 1=japan)
 * - Attribute 0x0006: Quest active (uint32: 0=no, 1=yes)
 * - Attribute 0x0007: Class selection (uint32: class ID)
 * - Attribute 0x0008: Run day (uint32: 1-3)
 * - Attribute 0x0009: Boss target (uint32: boss ID)
 */

#define NR_TITLE_ID    "PPSA25380"
#define NR_MAX_PLAYERS 3
#define NR_PASSWORD_MAX 32

/* Run types */
#define NR_RUN_EXPEDITION   "expedition"
#define NR_RUN_REMEMBRANCE  "remembrance"

/* Region preferences */
#define NR_REGION_WORLD "world"
#define NR_REGION_JAPAN "japan"

/* NpMatching2 binary attribute IDs (inferred layout) */
#define NR_ATTR_PLAYER_LEVEL    0x0001
#define NR_ATTR_PASSWORD        0x0002
#define NR_ATTR_PARTY_SIZE      0x0003
#define NR_ATTR_RUN_TYPE        0x0004
#define NR_ATTR_REGION_PREF     0x0005
#define NR_ATTR_QUEST_ACTIVE    0x0006
#define NR_ATTR_CLASS_SELECTION 0x0007
#define NR_ATTR_RUN_DAY         0x0008
#define NR_ATTR_BOSS_TARGET     0x0009

static const jbn_module_info_t nr_info = {
    .api_version = JBN_MODULE_API_VERSION,
    .title_id    = NR_TITLE_ID,
    .title       = "Elden Ring Nightreign",
    .version     = "1.0.0",
    .max_players = NR_MAX_PLAYERS,
};

static const jbn_module_info_t *nr_get_info(void)
{
    return &nr_info;
}

/*
 * Translate Nightreign's NpMatching2 binary room attributes to JBN format.
 *
 * The game writes binary attributes when calling sceNpMatching2CreateJoinRoom.
 * We parse the raw attribute buffer and produce JBN key-value pairs suitable
 * for DHT announcement and room search filtering.
 *
 * Binary attribute format (per SceNpMatching2BinAttr):
 *   uint16_t id;
 *   uint16_t pad;
 *   uint32_t size;
 *   uint8_t  data[size];
 */
static int nr_translate_room_attrs(const void *game_attrs, size_t game_attrs_len,
                                   jbn_room_attrs_t *out_attrs, int max_attrs)
{
    const uint8_t *ptr = (const uint8_t *)game_attrs;
    const uint8_t *end = ptr + game_attrs_len;
    int count = 0;

    /* TODO: Parse the actual binary attribute format from NpMatching2.
     * The layout below is inferred and will be validated during on-console
     * testing. For now, walk the attribute buffer if present. */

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
        case NR_ATTR_PLAYER_LEVEL:
            if (attr_size >= 4) {
                uint32_t level = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                            (ptr[2] << 16) | (ptr[3] << 24));
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "player_level");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%u", level);
                count++;
            }
            break;

        case NR_ATTR_PASSWORD:
            if (attr_size > 0 && count < max_attrs) {
                size_t copy_len = attr_size < NR_PASSWORD_MAX ? attr_size : NR_PASSWORD_MAX;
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

        case NR_ATTR_PARTY_SIZE:
            if (attr_size >= 4 && count < max_attrs) {
                uint32_t ps = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                         (ptr[2] << 16) | (ptr[3] << 24));
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "party_size");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%u", ps);
                count++;
            }
            break;

        case NR_ATTR_RUN_TYPE:
            if (attr_size >= 4 && count < max_attrs) {
                uint32_t rt = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                         (ptr[2] << 16) | (ptr[3] << 24));
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "run_type");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%s", rt == 1 ? NR_RUN_REMEMBRANCE : NR_RUN_EXPEDITION);
                count++;
            }
            break;

        case NR_ATTR_REGION_PREF:
            if (attr_size >= 4 && count < max_attrs) {
                uint32_t rp = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                         (ptr[2] << 16) | (ptr[3] << 24));
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "region_pref");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%s", rp == 1 ? NR_REGION_JAPAN : NR_REGION_WORLD);
                count++;
            }
            break;

        case NR_ATTR_QUEST_ACTIVE:
            if (attr_size >= 4 && count < max_attrs) {
                uint32_t qa = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                         (ptr[2] << 16) | (ptr[3] << 24));
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "quest_active");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%u", qa);
                count++;
            }
            break;

        case NR_ATTR_CLASS_SELECTION:
            if (attr_size >= 4 && count < max_attrs) {
                uint32_t cs = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                         (ptr[2] << 16) | (ptr[3] << 24));
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "class_selection");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%u", cs);
                count++;
            }
            break;

        case NR_ATTR_RUN_DAY:
            if (attr_size >= 4 && count < max_attrs) {
                uint32_t rd = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                         (ptr[2] << 16) | (ptr[3] << 24));
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "run_day");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%u", rd);
                count++;
            }
            break;

        case NR_ATTR_BOSS_TARGET:
            if (attr_size >= 4 && count < max_attrs) {
                uint32_t bt = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                         (ptr[2] << 16) | (ptr[3] << 24));
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "boss_target");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%u", bt);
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
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "player_level");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "0");
        count++;
    }
    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "party_size");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "3");
        count++;
    }
    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "run_type");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                 NR_RUN_EXPEDITION);
        count++;
    }

    return count;
}

/*
 * FromSoftware level-range matching formula.
 * Co-op range: [level - (10 + 0.1 * level), level + (10 + 0.1 * level)]
 *
 * Returns 1 if joiner_level falls within host_level's matchmaking range.
 */
static int in_level_range(int host_level, int joiner_level)
{
    int range = 10 + (int)(host_level * 0.1f);
    return (joiner_level >= host_level - range) &&
           (joiner_level <= host_level + range);
}

/*
 * Filter rooms during search based on Nightreign-specific criteria.
 *
 * Checks in order of priority:
 * 1. Password: if room has a password, joiner must supply an exact match
 * 2. Run type: must match (expedition vs remembrance)
 * 3. Party size: must match requested party size
 * 4. Region preference: must match if either side restricts to japan
 * 5. Level range: joiner level must be within FromSoft formula range
 * 6. Quest active: remembrance quest-active rooms excluded from random match
 * 7. Class uniqueness: joiner's selected class must not duplicate existing
 *
 * game_filter is a pointer to the local player's search criteria, encoded as
 * JBN room attributes by get_matchmaking_params. The filter_len gives the
 * count of attributes (not byte length).
 */
static int nr_filter_room(const jbn_room_attrs_t *room_attrs, int num_attrs,
                          const void *game_filter, size_t filter_len)
{
    /* Extract room attributes */
    const char *room_password = NULL;
    int room_level = 0;
    int room_party_size = 3;
    const char *room_run_type = NULL;
    const char *room_region = NULL;
    int room_quest_active = 0;
    int room_class = -1;
    int room_run_day = 0;

    for (int i = 0; i < num_attrs; i++) {
        if (strcmp(room_attrs[i].key, "password") == 0)
            room_password = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "player_level") == 0)
            room_level = atoi(room_attrs[i].value);
        else if (strcmp(room_attrs[i].key, "party_size") == 0)
            room_party_size = atoi(room_attrs[i].value);
        else if (strcmp(room_attrs[i].key, "run_type") == 0)
            room_run_type = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "region_pref") == 0)
            room_region = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "quest_active") == 0)
            room_quest_active = atoi(room_attrs[i].value);
        else if (strcmp(room_attrs[i].key, "class_selection") == 0)
            room_class = atoi(room_attrs[i].value);
        else if (strcmp(room_attrs[i].key, "run_day") == 0)
            room_run_day = atoi(room_attrs[i].value);
    }

    /* Extract local player's search criteria from game_filter.
     * game_filter points to an array of jbn_room_attrs_t, with filter_len
     * giving the number of entries. */
    const char *my_password = NULL;
    int my_level = 0;
    int my_party_size = 3;
    const char *my_run_type = NULL;
    const char *my_region = NULL;
    int my_quest_active = 0;
    int my_class = -1;

    if (game_filter && filter_len > 0) {
        const jbn_room_attrs_t *filter_attrs = (const jbn_room_attrs_t *)game_filter;
        int nfilter = (int)filter_len;

        for (int i = 0; i < nfilter; i++) {
            if (strcmp(filter_attrs[i].key, "password") == 0)
                my_password = filter_attrs[i].value;
            else if (strcmp(filter_attrs[i].key, "player_level") == 0)
                my_level = atoi(filter_attrs[i].value);
            else if (strcmp(filter_attrs[i].key, "party_size") == 0)
                my_party_size = atoi(filter_attrs[i].value);
            else if (strcmp(filter_attrs[i].key, "run_type") == 0)
                my_run_type = filter_attrs[i].value;
            else if (strcmp(filter_attrs[i].key, "region_pref") == 0)
                my_region = filter_attrs[i].value;
            else if (strcmp(filter_attrs[i].key, "quest_active") == 0)
                my_quest_active = atoi(filter_attrs[i].value);
            else if (strcmp(filter_attrs[i].key, "class_selection") == 0)
                my_class = atoi(filter_attrs[i].value);
        }
    }

    /* 1. Password matching: exact case-sensitive match required.
     * If the room has a password, the joiner must supply the same one.
     * If the joiner supplies a password, the room must have one too. */
    if (room_password && room_password[0] != '\0') {
        if (!my_password || strcmp(room_password, my_password) != 0)
            return 0;
    } else if (my_password && my_password[0] != '\0') {
        /* Joiner wants password match but room has none */
        return 0;
    }

    /* 2. Run type: must match */
    if (room_run_type && my_run_type) {
        if (strcmp(room_run_type, my_run_type) != 0)
            return 0;
    }

    /* 3. Party size: must match */
    if (room_party_size != my_party_size)
        return 0;

    /* 4. Region preference: if either side is japan-only, both must be */
    if (room_region && my_region) {
        if (strcmp(room_region, my_region) != 0)
            return 0;
    }

    /* 5. Level range: FromSoft co-op formula.
     * Both players must be within each other's range (bidirectional check). */
    if (room_level > 0 && my_level > 0) {
        if (!in_level_range(room_level, my_level) ||
            !in_level_range(my_level, room_level))
            return 0;
    }

    /* 6. Quest active: players with active remembrance quests cannot join
     * other quest-active lobbies via random matchmaking (password bypass). */
    if (my_quest_active && room_quest_active) {
        if (!my_password || my_password[0] == '\0')
            return 0;
    }

    /* 7. Class uniqueness: joiner's class must not match any existing class
     * in the room. Only checked when both values are known. */
    if (my_class >= 0 && room_class >= 0) {
        if (my_class == room_class)
            return 0;
    }

    /* 8. Cannot join mid-run: if run_day > 1, the expedition is in progress */
    if (room_run_day > 1)
        return 0;

    return 1; /* Room passes all filters */
}

/*
 * Called when a peer joins the expedition.
 * Nightreign events: "Nightfarer has joined the expedition"
 */
static void nr_on_peer_joined(uint32_t peer_id, const uint8_t *node_id)
{
    (void)node_id;
    fprintf(stderr, "[nr] Nightfarer joined expedition (peer %u)\n", peer_id);
}

/*
 * Called when a peer leaves or disconnects.
 * In Nightreign, disconnected players are replaced by NPC companions
 * (Spirit Ashes summons) until another player joins or the run ends.
 */
static void nr_on_peer_left(uint32_t peer_id)
{
    fprintf(stderr, "[nr] Nightfarer departed expedition (peer %u)\n", peer_id);
}

/*
 * Provide Nightreign-specific matchmaking parameters for DHT room creation.
 * These are announced alongside the room so searchers can filter.
 */
static int nr_get_matchmaking_params(jbn_room_attrs_t *out_attrs, int max_attrs)
{
    int count = 0;

    /* TODO: These will be populated from actual game state once the hook
     * intercepts NpMatching2 calls. For now, provide the attribute keys
     * that the matchmaking system should expect. */

    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "party_size");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "3");
        count++;
    }

    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "run_type");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                 NR_RUN_EXPEDITION);
        count++;
    }

    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "region_pref");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                 NR_REGION_WORLD);
        count++;
    }

    return count;
}

static const jbn_module_dispatch_t nr_dispatch = {
    .get_info               = nr_get_info,
    .translate_room_attrs   = nr_translate_room_attrs,
    .filter_room            = nr_filter_room,
    .on_peer_joined         = nr_on_peer_joined,
    .on_peer_left           = nr_on_peer_left,
    .transform_message      = NULL,
    .get_matchmaking_params = nr_get_matchmaking_params,
};

int module_start(size_t args, const void *argp)
{
    (void)args;
    (void)argp;

    fprintf(stderr, "[nr] Elden Ring Nightreign module loaded\n");
    jbn_module_register(&nr_dispatch);
    return 0;
}

int module_stop(size_t args, const void *argp)
{
    (void)args;
    (void)argp;

    fprintf(stderr, "[nr] Elden Ring Nightreign module unloaded\n");
    jbn_module_register(NULL);
    return 0;
}
