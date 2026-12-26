#include "../../common/pc_module_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * It Takes Two -- PC (Steam / EA App) module for JBN.
 *
 * Steam AppID: 1426210  (main game)
 *              1504980  (Friend's Pass -- retired)
 *
 * This module translates Steam lobby metadata into the same JBN room
 * attribute format that a PS5 NpMatching2 module would produce, so that
 * both platforms announce and search on identical DHT info-hashes.
 *
 * Platform notes:
 *   - PC authentication routes through EA backend services (EA account
 *     required).  As of May 2024, Steam friends-list integration works
 *     natively -- the EA App launcher is no longer needed.
 *   - Cross-store PC play works across Steam, EA App, Origin, and Epic
 *     via EA account linking.
 *   - UE4 Online Subsystem routes through EA's online service layer.
 *   - This module handles the Steam-side lobby data only; the daemon
 *     bridges to PS5 peers over the shared DHT.
 *
 * Crossplay key design:
 *   - DHT keys use the PS5 title-IDs on BOTH platforms:
 *       SHA1("jbn:v1:rooms:PPSA02342")   US
 *       SHA1("jbn:v1:rooms:PPSA02343")   EU
 *     PS4 title-IDs are NOT used for DHT keys; PS4 clients bridge
 *     through the PS5 IDs for a single matchmaking pool.
 *   - Room attributes are platform-neutral strings so the daemon
 *     can match a PS5 host with a PC cooperator (and vice-versa).
 *
 * Session attributes shared with the PS5 module (MUST match exactly):
 *   invite_code       -- 6-digit code for private sessions (empty = open)
 *   chapter_progress  -- host's story progress as chapter identifier string
 *   friends_pass      -- "0" or "1"; whether joiner uses Friend's Pass
 */

/* ------------------------------------------------------------------ */
/*  Title IDs (PS5) -- used for DHT keys on ALL platforms              */
/* ------------------------------------------------------------------ */

#define ITT_TITLE_ID_US  "PPSA02342"
#define ITT_TITLE_ID_EU  "PPSA02343"

/* PS4 title IDs -- kept for reference only; DHT uses PS5 IDs. */
/* #define ITT_TITLE_ID_PS4_US  "CUSA16742" */
/* #define ITT_TITLE_ID_PS4_EU  "CUSA16746" */

/*
 * The daemon resolves which regional title-ID to use based on the
 * player's configured region.  The module reports the US title-ID
 * as the primary; get_matchmaking_params advertises both so the
 * daemon can search across regions.
 */
#define ITT_TITLE_ID_PRIMARY ITT_TITLE_ID_US

#define ITT_STEAM_APP_ID         1426210
#define ITT_STEAM_APP_ID_FP      1504980   /* Friend's Pass (retired) */
#define ITT_MAX_PLAYERS          2

/* Steam lobby key names the game (or our hook shim) writes. */
#define STEAM_KEY_INVITE_CODE      "itt_invite_code"
#define STEAM_KEY_CHAPTER_PROGRESS "itt_chapter_progress"
#define STEAM_KEY_FRIENDS_PASS     "itt_friends_pass"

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

static const jbn_module_info_t itt_info = {
    .api_version  = JBN_PC_MODULE_API_VERSION,
    .title_id     = ITT_TITLE_ID_PRIMARY,
    .title        = "It Takes Two",
    .version      = "1.0.0",
    .max_players  = ITT_MAX_PLAYERS,
    .steam_app_id = ITT_STEAM_APP_ID,
};

static const jbn_module_info_t *itt_get_info(void)
{
    return &itt_info;
}

/* ------------------------------------------------------------------ */
/*  translate_room_attrs                                               */
/* ------------------------------------------------------------------ */

/*
 * Convert Steam lobby key/value pairs into the canonical JBN room
 * attributes.  The attribute names and value formats are identical to
 * those produced by the PS5 NpMatching2 module -- this is what makes
 * cross-platform room discovery work.
 *
 * It Takes Two is a 2-player co-op game.  The session model is simple:
 * one player hosts, the other joins.  The invite_code is the primary
 * matchmaking discriminator for private sessions.  chapter_progress
 * lets the joiner see what point the host is at.  friends_pass flags
 * whether the joiner is using the (now-retired) Friend's Pass, which
 * the PS5 side may still check.
 */
static int itt_translate_room_attrs(const jbn_steam_lobby_data_t *lobby,
                                    jbn_room_attrs_t *out_attrs,
                                    int max_attrs)
{
    if (!lobby || !out_attrs || max_attrs <= 0)
        return 0;

    int count = 0;
    const char *val;

    /* invite_code -- 6-digit code for private sessions.
     * Empty string means open/public session. */
    val = lobby_find(lobby, STEAM_KEY_INVITE_CODE);
    emit_attr(out_attrs, &count, max_attrs, "invite_code", val ? val : "");

    /* chapter_progress -- host's current chapter/level identifier.
     * This lets the joiner see the host's progress before joining. */
    val = lobby_find(lobby, STEAM_KEY_CHAPTER_PROGRESS);
    emit_attr(out_attrs, &count, max_attrs, "chapter_progress",
              val ? val : "");

    /* friends_pass -- "0" or "1"; whether the joiner slot uses
     * the Friend's Pass entitlement.  The pass is retired but the
     * attribute persists for compatibility with PS5 sessions that
     * may still set it. */
    val = lobby_find(lobby, STEAM_KEY_FRIENDS_PASS);
    emit_attr(out_attrs, &count, max_attrs, "friends_pass",
              val ? val : "0");

    /* platform -- lets peers know the host's platform for UI/stats.
     * This is an extra attribute not present in PS5 module; it does not
     * affect matchmaking since it is not used as a filter key. */
    emit_attr(out_attrs, &count, max_attrs, "platform", "pc");

    return count;
}

/* ------------------------------------------------------------------ */
/*  filter_room                                                        */
/* ------------------------------------------------------------------ */

/*
 * Decide whether a discovered room is eligible for the local player.
 *
 * Rules (identical to PS5 module):
 *   1. Capacity: room must have fewer than 2 members (strict 2-player)
 *   2. Invite code: if room has an invite code, the joiner must supply
 *      the same one; if joiner supplies a code, room must have one too
 *   3. Friends Pass: if the joiner is using Friend's Pass, the room
 *      must accept it (friends_pass = "1" means slot is designated
 *      for a Friend's Pass user)
 */
static int itt_filter_room(const jbn_room_attrs_t *room_attrs, int num_attrs,
                           const jbn_steam_lobby_data_t *filter_lobby)
{
    /* Gather room attributes. */
    const char *room_invite_code    = NULL;
    const char *room_chapter        = NULL;
    int         room_friends_pass   = 0;

    for (int i = 0; i < num_attrs; i++) {
        if (strcmp(room_attrs[i].key, "invite_code") == 0)
            room_invite_code = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "chapter_progress") == 0)
            room_chapter = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "friends_pass") == 0)
            room_friends_pass = atoi(room_attrs[i].value);
    }

    (void)room_chapter; /* Informational only; not a matchmaking filter. */

    /* If the searcher provided lobby context, apply filters. */
    if (filter_lobby) {
        const char *my_invite = lobby_find(filter_lobby, STEAM_KEY_INVITE_CODE);
        const char *my_fp_str = lobby_find(filter_lobby, STEAM_KEY_FRIENDS_PASS);

        int my_friends_pass = my_fp_str ? atoi(my_fp_str) : 0;

        /* 1. Capacity: It Takes Two is strictly 2-player.
         * The lobby must have room for one more. */
        if (filter_lobby->member_count >= ITT_MAX_PLAYERS)
            return 0;

        /* 2. Invite code: exact case-sensitive match required.
         * If the room has an invite code, the joiner must supply the same one.
         * If the joiner supplies an invite code, the room must have one too. */
        if (room_invite_code && room_invite_code[0] != '\0') {
            if (!my_invite || strcmp(room_invite_code, my_invite) != 0)
                return 0;
        } else if (my_invite && my_invite[0] != '\0') {
            return 0;
        }

        /* 3. Friends Pass compatibility.
         * If the joiner is using the Friend's Pass, the room must have the
         * friends_pass slot open (friends_pass = "1"). */
        if (my_friends_pass && !room_friends_pass)
            return 0;
    }

    return 1; /* passes all filters */
}

/* ------------------------------------------------------------------ */
/*  Peer lifecycle callbacks                                           */
/* ------------------------------------------------------------------ */

static void itt_on_peer_joined(uint32_t peer_id, const uint8_t *node_id)
{
    (void)node_id;
    fprintf(stderr, "[it-takes-two-pc] co-op partner joined (peer %u)\n",
            peer_id);
}

static void itt_on_peer_left(uint32_t peer_id)
{
    fprintf(stderr, "[it-takes-two-pc] co-op partner left (peer %u)\n",
            peer_id);
}

/* ------------------------------------------------------------------ */
/*  Steam invite handling                                              */
/* ------------------------------------------------------------------ */

/*
 * When the player accepts a Steam friend-invite for It Takes Two,
 * the hook forwards it here.  We validate the AppID (accepting both
 * the main game and the retired Friend's Pass ID), then derive a
 * deterministic JBN room-ID from the Steam lobby-ID so the daemon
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

static int itt_on_steam_invite(const jbn_steam_invite_t *invite,
                               uint8_t out_room_id[20])
{
    if (!invite)
        return 0;

    /* Handle invites for both the main game and the Friend's Pass AppID.
     * The Friend's Pass is retired, but existing installs may still
     * generate invites with the old AppID. */
    if (invite->app_id != ITT_STEAM_APP_ID &&
        invite->app_id != ITT_STEAM_APP_ID_FP)
        return 0;

    fprintf(stderr, "[it-takes-two-pc] friend invite received "
            "(lobby 0x%llx, app %u)\n",
            (unsigned long long)invite->lobby_id,
            (unsigned)invite->app_id);

    lobby_id_to_room_id(invite->lobby_id, out_room_id);
    return 1;
}

static int itt_lobby_to_room_id(uint64_t lobby_id, uint8_t out_room_id[20])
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
 * Advertise both regional DHT keys so the daemon can search across
 * regions for wider matchmaking.  The daemon builds
 * SHA1("jbn:v1:rooms:<title_id>") for each and searches them all.
 */
static int itt_get_matchmaking_params(jbn_room_attrs_t *out_attrs,
                                      int max_attrs)
{
    int count = 0;

    emit_attr(out_attrs, &count, max_attrs, "title_id_us", ITT_TITLE_ID_US);
    emit_attr(out_attrs, &count, max_attrs, "title_id_eu", ITT_TITLE_ID_EU);
    emit_attr(out_attrs, &count, max_attrs, "steam_app_id", "1426210");
    emit_attr(out_attrs, &count, max_attrs, "max_players", "2");
    emit_attr(out_attrs, &count, max_attrs, "crossplay", "1");

    return count;
}

/* ------------------------------------------------------------------ */
/*  Dispatch table                                                     */
/* ------------------------------------------------------------------ */

static const jbn_pc_module_dispatch_t itt_dispatch = {
    .get_info               = itt_get_info,
    .translate_room_attrs   = itt_translate_room_attrs,
    .filter_room            = itt_filter_room,
    .on_peer_joined         = itt_on_peer_joined,
    .on_peer_left           = itt_on_peer_left,
    .transform_message      = NULL,
    .get_matchmaking_params = itt_get_matchmaking_params,
    .on_steam_invite        = itt_on_steam_invite,
    .lobby_to_room_id       = itt_lobby_to_room_id,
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
        fprintf(stderr, "[it-takes-two-pc] module loaded\n");
        jbn_pc_module_register(&itt_dispatch);
        break;
    case DLL_PROCESS_DETACH:
        fprintf(stderr, "[it-takes-two-pc] module unloaded\n");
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
static void itt_module_init(void)
{
    fprintf(stderr, "[it-takes-two-pc] module loaded\n");
    jbn_pc_module_register(&itt_dispatch);
}

__attribute__((destructor))
static void itt_module_fini(void)
{
    fprintf(stderr, "[it-takes-two-pc] module unloaded\n");
    jbn_pc_module_register(NULL);
}
#endif
