#include "../../common/pc_module_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Elden Ring Nightreign -- PC (Steam) module for JBN.
 *
 * Steam AppID: 2622380
 *
 * This module translates Steam lobby metadata into the same JBN room
 * attribute format that the PS5 NpMatching2 module produces, so that
 * both platforms announce and search on identical DHT info-hashes.
 *
 * Crossplay key design:
 *   - DHT keys use the PS5 title-IDs on BOTH platforms:
 *       SHA1("jbn:v1:rooms:PPSA25380")   North America
 *       SHA1("jbn:v1:rooms:PPSA25381")   Europe
 *       SHA1("jbn:v1:rooms:PPSA23083")   Japan
 *   - Room attributes are platform-neutral strings so the daemon
 *     can match a PS5 host with a PC cooperator (and vice-versa).
 *
 * Session attributes shared with the PS5 module (MUST match exactly):
 *   password         -- session password (empty string = open)
 *   player_level     -- host's character level
 *   party_size       -- 1=solo, 2=duo, 3=trio
 *   run_type         -- "expedition" or "remembrance"
 *   region_pref      -- "world" or "japan"
 *   quest_active     -- "0" or "1"
 *   class_selection  -- class ID as decimal string
 *   run_day          -- "1", "2", or "3"
 *   boss_target      -- boss ID as decimal string
 *
 * Steam lobby key naming convention (set by the game / our hook):
 *   "nr_password", "nr_player_level", "nr_party_size", "nr_run_type",
 *   "nr_region", "nr_quest_active", "nr_class", "nr_run_day", "nr_boss"
 */

/* ------------------------------------------------------------------ */
/*  Title IDs (PS5) -- used for DHT keys on ALL platforms              */
/* ------------------------------------------------------------------ */

#define NR_TITLE_ID_NA   "PPSA25380"
#define NR_TITLE_ID_EU   "PPSA25381"
#define NR_TITLE_ID_JP   "PPSA23083"

/*
 * The daemon resolves which regional title-ID to use based on the
 * player's configured region.  The module reports the NA title-ID as
 * the primary; get_matchmaking_params advertises all three so the
 * daemon can search across regions.
 */
#define NR_TITLE_ID_PRIMARY NR_TITLE_ID_NA

#define NR_STEAM_APP_ID  2622380
#define NR_MAX_PLAYERS   3

/* Steam lobby key names the game (or our hook shim) writes. */
#define STEAM_KEY_PASSWORD     "nr_password"
#define STEAM_KEY_PLAYER_LEVEL "nr_player_level"
#define STEAM_KEY_PARTY_SIZE   "nr_party_size"
#define STEAM_KEY_RUN_TYPE     "nr_run_type"
#define STEAM_KEY_REGION       "nr_region"
#define STEAM_KEY_QUEST_ACTIVE "nr_quest_active"
#define STEAM_KEY_CLASS        "nr_class"
#define STEAM_KEY_RUN_DAY      "nr_run_day"
#define STEAM_KEY_BOSS         "nr_boss"

/* Run type values -- must match PS5 module exactly */
#define NR_RUN_EXPEDITION   "expedition"
#define NR_RUN_REMEMBRANCE  "remembrance"

/* Region preference values -- must match PS5 module exactly */
#define NR_REGION_WORLD "world"
#define NR_REGION_JAPAN "japan"

/* ------------------------------------------------------------------ */
/*  Helpers                                                            */
/* ------------------------------------------------------------------ */

/*
 * Find a value in the Steam lobby key/value snapshot.
 * Returns the value string, or NULL if the key is absent.
 */
static const char *lobby_find(const jbn_steam_lobby_data_t *lobby,
                              const char *key)
{
    if (!lobby)
        return NULL;
    for (int i = 0; i < lobby->kv_count; i++) {
        if (strcmp(lobby->kv[i].key, key) == 0)
            return lobby->kv[i].value;
    }
    return NULL;
}

/*
 * Write a single room attribute, respecting capacity.
 * Returns 1 if written, 0 if out of space.
 */
static int emit_attr(jbn_room_attrs_t *out, int *idx, int max,
                     const char *key, const char *value)
{
    if (*idx >= max)
        return 0;
    snprintf(out[*idx].key,   sizeof(out[*idx].key),   "%s", key);
    snprintf(out[*idx].value, sizeof(out[*idx].value), "%s", value);
    (*idx)++;
    return 1;
}

/* ------------------------------------------------------------------ */
/*  Module info                                                        */
/* ------------------------------------------------------------------ */

static const jbn_module_info_t nr_info = {
    .api_version  = JBN_PC_MODULE_API_VERSION,
    .title_id     = NR_TITLE_ID_PRIMARY,
    .title        = "Elden Ring Nightreign",
    .version      = "1.0.0",
    .max_players  = NR_MAX_PLAYERS,
    .steam_app_id = NR_STEAM_APP_ID,
};

static const jbn_module_info_t *nr_get_info(void)
{
    return &nr_info;
}

/* ------------------------------------------------------------------ */
/*  translate_room_attrs                                               */
/* ------------------------------------------------------------------ */

/*
 * Convert Steam lobby key/value pairs into the canonical JBN room
 * attributes.  The attribute names and value formats are identical to
 * those produced by the PS5 NpMatching2 module -- this is what makes
 * cross-platform room discovery work.
 */
static int nr_translate_room_attrs(const jbn_steam_lobby_data_t *lobby,
                                   jbn_room_attrs_t *out_attrs,
                                   int max_attrs)
{
    if (!lobby || !out_attrs || max_attrs <= 0)
        return 0;

    int count = 0;
    const char *val;

    /* password -- empty string means no password (open session). */
    val = lobby_find(lobby, STEAM_KEY_PASSWORD);
    emit_attr(out_attrs, &count, max_attrs, "password", val ? val : "");

    /* player_level -- decimal string of the host's character level. */
    val = lobby_find(lobby, STEAM_KEY_PLAYER_LEVEL);
    emit_attr(out_attrs, &count, max_attrs, "player_level", val ? val : "0");

    /* party_size -- 1=solo, 2=duo, 3=trio. Must match PS5 module. */
    val = lobby_find(lobby, STEAM_KEY_PARTY_SIZE);
    emit_attr(out_attrs, &count, max_attrs, "party_size", val ? val : "3");

    /* run_type -- "expedition" or "remembrance". Must match PS5 values. */
    val = lobby_find(lobby, STEAM_KEY_RUN_TYPE);
    emit_attr(out_attrs, &count, max_attrs, "run_type",
              val ? val : NR_RUN_EXPEDITION);

    /* region_pref -- "world" or "japan". Must match PS5 module. */
    val = lobby_find(lobby, STEAM_KEY_REGION);
    emit_attr(out_attrs, &count, max_attrs, "region_pref",
              val ? val : NR_REGION_WORLD);

    /* quest_active -- "0" or "1". */
    val = lobby_find(lobby, STEAM_KEY_QUEST_ACTIVE);
    emit_attr(out_attrs, &count, max_attrs, "quest_active", val ? val : "0");

    /* class_selection -- class ID as decimal string. */
    val = lobby_find(lobby, STEAM_KEY_CLASS);
    if (val)
        emit_attr(out_attrs, &count, max_attrs, "class_selection", val);

    /* run_day -- 1-3. */
    val = lobby_find(lobby, STEAM_KEY_RUN_DAY);
    if (val)
        emit_attr(out_attrs, &count, max_attrs, "run_day", val);

    /* boss_target -- boss ID. */
    val = lobby_find(lobby, STEAM_KEY_BOSS);
    if (val)
        emit_attr(out_attrs, &count, max_attrs, "boss_target", val);

    /* platform -- lets peers know the host's platform for UI/stats.
     * This is an extra attribute not present in PS5 module; it does not
     * affect matchmaking since it is not used as a filter key. */
    emit_attr(out_attrs, &count, max_attrs, "platform", "pc");

    return count;
}

/* ------------------------------------------------------------------ */
/*  Level-range matching (FromSoftware formula -- matches PS5 module)  */
/* ------------------------------------------------------------------ */

/*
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

/* ------------------------------------------------------------------ */
/*  filter_room                                                        */
/* ------------------------------------------------------------------ */

/*
 * Decide whether a discovered room is eligible for the local player.
 *
 * Rules (identical to PS5 module):
 *   1. Password: exact case-sensitive match required
 *   2. Run type: must match (expedition vs remembrance)
 *   3. Party size: must match requested party size
 *   4. Region preference: must match if either side restricts to japan
 *   5. Level range: FromSoft co-op formula (bidirectional)
 *   6. Quest active: quest-active rooms excluded from random matchmaking
 *   7. Class uniqueness: joiner's class must not duplicate existing
 *   8. Cannot join mid-run: run_day > 1 means expedition in progress
 */
static int nr_filter_room(const jbn_room_attrs_t *room_attrs, int num_attrs,
                           const jbn_steam_lobby_data_t *filter_lobby)
{
    /* Gather room attributes. */
    const char *room_password     = NULL;
    const char *room_level_str    = NULL;
    const char *room_run_type     = NULL;
    const char *room_region       = NULL;
    int room_party_size           = 3;
    int room_quest_active         = 0;
    int room_class                = -1;
    int room_run_day              = 0;

    for (int i = 0; i < num_attrs; i++) {
        if (strcmp(room_attrs[i].key, "password") == 0)
            room_password = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "player_level") == 0)
            room_level_str = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "run_type") == 0)
            room_run_type = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "region_pref") == 0)
            room_region = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "party_size") == 0)
            room_party_size = atoi(room_attrs[i].value);
        else if (strcmp(room_attrs[i].key, "quest_active") == 0)
            room_quest_active = atoi(room_attrs[i].value);
        else if (strcmp(room_attrs[i].key, "class_selection") == 0)
            room_class = atoi(room_attrs[i].value);
        else if (strcmp(room_attrs[i].key, "run_day") == 0)
            room_run_day = atoi(room_attrs[i].value);
    }

    /* If the searcher provided lobby context, apply filters. */
    if (filter_lobby) {
        const char *my_pw        = lobby_find(filter_lobby, STEAM_KEY_PASSWORD);
        const char *my_level_str = lobby_find(filter_lobby, STEAM_KEY_PLAYER_LEVEL);
        const char *my_run_type  = lobby_find(filter_lobby, STEAM_KEY_RUN_TYPE);
        const char *my_region    = lobby_find(filter_lobby, STEAM_KEY_REGION);
        const char *my_ps_str    = lobby_find(filter_lobby, STEAM_KEY_PARTY_SIZE);
        const char *my_qa_str    = lobby_find(filter_lobby, STEAM_KEY_QUEST_ACTIVE);
        const char *my_cls_str   = lobby_find(filter_lobby, STEAM_KEY_CLASS);

        int my_party_size   = my_ps_str  ? atoi(my_ps_str)  : 3;
        int my_quest_active = my_qa_str  ? atoi(my_qa_str)  : 0;
        int my_class        = my_cls_str ? atoi(my_cls_str)  : -1;

        /* 1. Password check: exact case-sensitive match.
         * If the room has a password, the joiner must supply the same one.
         * If the joiner supplies a password, the room must have one too. */
        if (room_password && room_password[0] != '\0') {
            if (!my_pw || strcmp(room_password, my_pw) != 0)
                return 0;
        } else if (my_pw && my_pw[0] != '\0') {
            return 0;
        }

        /* 2. Run type: must match */
        if (my_run_type && my_run_type[0] != '\0' && room_run_type) {
            if (strcmp(room_run_type, my_run_type) != 0)
                return 0;
        }

        /* 3. Party size: must match */
        if (room_party_size != my_party_size)
            return 0;

        /* 4. Region preference: if either side is japan-only, both must be */
        if (my_region && room_region) {
            if (strcmp(room_region, my_region) != 0)
                return 0;
        }

        /* 5. Level range: FromSoft co-op formula (bidirectional check). */
        if (my_level_str && room_level_str) {
            int my_level   = atoi(my_level_str);
            int room_level = atoi(room_level_str);
            if (my_level > 0 && room_level > 0) {
                if (!in_level_range(room_level, my_level) ||
                    !in_level_range(my_level, room_level))
                    return 0;
            }
        }

        /* 6. Quest active: quest-active rooms excluded from random match.
         * Password bypass is allowed (same as PS5). */
        if (my_quest_active && room_quest_active) {
            if (!my_pw || my_pw[0] == '\0')
                return 0;
        }

        /* 7. Class uniqueness: joiner's class must not match existing. */
        if (my_class >= 0 && room_class >= 0) {
            if (my_class == room_class)
                return 0;
        }
    }

    /* 8. Cannot join mid-run: run_day > 1 means expedition in progress. */
    if (room_run_day > 1)
        return 0;

    return 1; /* passes all filters */
}

/* ------------------------------------------------------------------ */
/*  Peer lifecycle callbacks                                           */
/* ------------------------------------------------------------------ */

static void nr_on_peer_joined(uint32_t peer_id, const uint8_t *node_id)
{
    (void)node_id;
    fprintf(stderr, "[nightreign-pc] Nightfarer joined expedition (peer %u)\n",
            peer_id);
}

static void nr_on_peer_left(uint32_t peer_id)
{
    fprintf(stderr, "[nightreign-pc] Nightfarer departed expedition (peer %u)\n",
            peer_id);
}

/* ------------------------------------------------------------------ */
/*  Steam invite handling                                              */
/* ------------------------------------------------------------------ */

/*
 * When the player accepts a Steam friend-invite for Nightreign,
 * the hook forwards it here.  We validate the AppID, then derive
 * a deterministic JBN room-ID from the Steam lobby-ID so the daemon
 * can join the correct room.
 *
 * Room-ID derivation: we treat the 64-bit lobby_id as the first 8
 * bytes of the 20-byte room-ID, with the remaining 12 bytes set to a
 * fixed tag so collisions with randomly-generated room-IDs are
 * vanishingly unlikely.
 */
static const uint8_t ROOM_ID_STEAM_TAG[12] = {
    0x4A, 0x42, 0x4E, 0x2D,  /* "JBN-" */
    0x53, 0x54, 0x4D, 0x2D,  /* "STM-" */
    0x58, 0x50, 0x4C, 0x59   /* "XPLY" */
};

static void lobby_id_to_room_id(uint64_t lobby_id, uint8_t out[20])
{
    /* Little-endian encoding of the lobby ID in the first 8 bytes. */
    for (int i = 0; i < 8; i++)
        out[i] = (uint8_t)(lobby_id >> (i * 8));
    memcpy(out + 8, ROOM_ID_STEAM_TAG, 12);
}

static int nr_on_steam_invite(const jbn_steam_invite_t *invite,
                              uint8_t out_room_id[20])
{
    if (!invite)
        return 0;

    /* Only handle invites for our AppID. */
    if (invite->app_id != NR_STEAM_APP_ID)
        return 0;

    fprintf(stderr, "[nightreign-pc] friend invite received "
            "(lobby 0x%llx)\n",
            (unsigned long long)invite->lobby_id);

    lobby_id_to_room_id(invite->lobby_id, out_room_id);
    return 1;
}

static int nr_lobby_to_room_id(uint64_t lobby_id, uint8_t out_room_id[20])
{
    if (lobby_id == 0)
        return -1;
    lobby_id_to_room_id(lobby_id, out_room_id);
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Matchmaking parameters                                             */
/* ------------------------------------------------------------------ */

/*
 * Advertise all three regional DHT keys so the daemon can search
 * across regions for wider matchmaking.  The daemon builds
 * SHA1("jbn:v1:rooms:<title_id>") for each and searches them all.
 */
static int nr_get_matchmaking_params(jbn_room_attrs_t *out_attrs,
                                     int max_attrs)
{
    int count = 0;

    emit_attr(out_attrs, &count, max_attrs, "title_id_na", NR_TITLE_ID_NA);
    emit_attr(out_attrs, &count, max_attrs, "title_id_eu", NR_TITLE_ID_EU);
    emit_attr(out_attrs, &count, max_attrs, "title_id_jp", NR_TITLE_ID_JP);
    emit_attr(out_attrs, &count, max_attrs, "steam_app_id", "2622380");
    emit_attr(out_attrs, &count, max_attrs, "max_players", "3");
    emit_attr(out_attrs, &count, max_attrs, "crossplay", "1");

    return count;
}

/* ------------------------------------------------------------------ */
/*  Dispatch table                                                     */
/* ------------------------------------------------------------------ */

static const jbn_pc_module_dispatch_t nr_dispatch = {
    .get_info               = nr_get_info,
    .translate_room_attrs   = nr_translate_room_attrs,
    .filter_room            = nr_filter_room,
    .on_peer_joined         = nr_on_peer_joined,
    .on_peer_left           = nr_on_peer_left,
    .transform_message      = NULL,
    .get_matchmaking_params = nr_get_matchmaking_params,
    .on_steam_invite        = nr_on_steam_invite,
    .lobby_to_room_id       = nr_lobby_to_room_id,
};

/* ------------------------------------------------------------------ */
/*  Module registration (shared-library helpers)                       */
/* ------------------------------------------------------------------ */

/*
 * Registration state.  On PC these are plain global pointers managed by
 * the hook that loads the DLL, rather than the SPRX module_start/stop
 * mechanism used on PS5.
 */
static const jbn_pc_module_dispatch_t *active_dispatch = NULL;

void jbn_pc_module_register(const jbn_pc_module_dispatch_t *dispatch)
{
    active_dispatch = dispatch;
}

const jbn_pc_module_dispatch_t *jbn_pc_module_get_dispatch(void)
{
    return active_dispatch;
}

/* ------------------------------------------------------------------ */
/*  DLL entry points                                                   */
/* ------------------------------------------------------------------ */

#ifdef _WIN32
#include <windows.h>

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved)
{
    (void)hinstDLL;
    (void)lpvReserved;

    switch (fdwReason) {
    case DLL_PROCESS_ATTACH:
        fprintf(stderr, "[nightreign-pc] module loaded\n");
        jbn_pc_module_register(&nr_dispatch);
        break;
    case DLL_PROCESS_DETACH:
        fprintf(stderr, "[nightreign-pc] module unloaded\n");
        jbn_pc_module_register(NULL);
        break;
    default:
        break;
    }
    return TRUE;
}
#else
/* POSIX: use constructor/destructor attributes for .so loading. */

__attribute__((constructor))
static void nr_module_init(void)
{
    fprintf(stderr, "[nightreign-pc] module loaded\n");
    jbn_pc_module_register(&nr_dispatch);
}

__attribute__((destructor))
static void nr_module_fini(void)
{
    fprintf(stderr, "[nightreign-pc] module unloaded\n");
    jbn_pc_module_register(NULL);
}
#endif
