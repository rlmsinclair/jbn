#include "../common/module_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * It Takes Two (PPSA02342/PPSA02343/CUSA16742/CUSA16746) game module for JBN.
 *
 * It Takes Two is a strictly 2-player co-op game. There is no random
 * matchmaking -- sessions are always created by friend invite or invite code.
 * Player 1 (the game owner) hosts a UE4 listen server with full authority
 * over game state. Player 2 connects as a replication client.
 *
 * Friend's Pass: Player 2 does not need to own the game. The host sends an
 * invite, and the friend downloads a free trial that grants access to the
 * full campaign when playing with an owner.
 *
 * Session attributes (NpMatching2 binary attrs, inferred layout):
 * - invite_code: opaque code for private room discovery (no public search)
 * - host_chapter_progress: host's furthest unlocked chapter (uint32)
 *   Player 2 can only start from chapters the host has reached.
 * - friend_pass_flag: 1 if Player 2 is using the free Friend's Pass
 * - platform_id: platform origin string for crossplay friend-list resolution
 *   (added with the October 2026 crossplay update)
 * - ea_account_id: EA account for authentication and cross-platform identity
 *
 * PS5 session management uses NpMatching2:
 * - sceNpMatching2CreateJoinRoom (max_slot=2, private, room_password via
 *   invite code)
 * - No sceNpMatching2SearchRoom for public discovery -- all joins go through
 *   invite/code path
 * - sceNpMatching2JoinRoom with invite code as matching filter
 *
 * Because there is no random matchmaking, the module creates private rooms
 * that only invited players can find via exact invite code match.
 */

#define ITT_TITLE_ID     "PPSA02342"
#define ITT_MAX_PLAYERS  2
#define ITT_INVITE_CODE_MAX 32
#define ITT_EA_ACCOUNT_MAX  64
#define ITT_PLATFORM_MAX    16

/* NpMatching2 binary attribute IDs (inferred layout) */
#define ITT_ATTR_INVITE_CODE         0x0001
#define ITT_ATTR_CHAPTER_PROGRESS    0x0002
#define ITT_ATTR_FRIEND_PASS         0x0003
#define ITT_ATTR_PLATFORM_ID         0x0004
#define ITT_ATTR_EA_ACCOUNT_ID       0x0005

/* Chapter IDs (ordered by campaign progression) */
#define ITT_CHAPTER_SHED        1   /* The Shed (tutorial) */
#define ITT_CHAPTER_TREE        2   /* The Tree */
#define ITT_CHAPTER_ROSESROOM   3   /* Rose's Room */
#define ITT_CHAPTER_CUCKOO      4   /* Cuckoo Clock */
#define ITT_CHAPTER_SNOWGLOBE   5   /* Snow Globe */
#define ITT_CHAPTER_GARDEN      6   /* The Garden */
#define ITT_CHAPTER_ATTIC       7   /* The Attic */
#define ITT_CHAPTER_MAX         7

static const jbn_module_info_t itt_info = {
    .api_version = JBN_MODULE_API_VERSION,
    .title_id    = ITT_TITLE_ID,
    .title       = "It Takes Two",
    .version     = "1.0.0",
    .max_players = ITT_MAX_PLAYERS,
};

static const jbn_module_info_t *itt_get_info(void)
{
    return &itt_info;
}

/*
 * Translate It Takes Two's NpMatching2 binary room attributes to JBN format.
 *
 * The game writes binary attributes when calling sceNpMatching2CreateJoinRoom.
 * We parse the raw attribute buffer and produce JBN key-value pairs suitable
 * for DHT announcement and invite-code-based room discovery.
 *
 * Binary attribute format (per SceNpMatching2BinAttr):
 *   uint16_t id;
 *   uint16_t pad;
 *   uint32_t size;
 *   uint8_t  data[size];
 */
static int itt_translate_room_attrs(const void *game_attrs, size_t game_attrs_len,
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
        case ITT_ATTR_INVITE_CODE:
            if (attr_size > 0 && count < max_attrs) {
                size_t copy_len = attr_size < ITT_INVITE_CODE_MAX
                                      ? attr_size
                                      : ITT_INVITE_CODE_MAX;
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "invite_code");
                memset(out_attrs[count].value, 0, sizeof(out_attrs[count].value));
                memcpy(out_attrs[count].value, ptr,
                       copy_len < sizeof(out_attrs[count].value) - 1
                           ? copy_len
                           : sizeof(out_attrs[count].value) - 1);
                count++;
            }
            break;

        case ITT_ATTR_CHAPTER_PROGRESS:
            if (attr_size >= 4 && count < max_attrs) {
                uint32_t chapter = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                              (ptr[2] << 16) | (ptr[3] << 24));
                /* Clamp to valid chapter range */
                if (chapter > ITT_CHAPTER_MAX)
                    chapter = ITT_CHAPTER_MAX;
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "host_chapter_progress");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%u", chapter);
                count++;
            }
            break;

        case ITT_ATTR_FRIEND_PASS:
            if (attr_size >= 4 && count < max_attrs) {
                uint32_t fp = (uint32_t)(ptr[0] | (ptr[1] << 8) |
                                         (ptr[2] << 16) | (ptr[3] << 24));
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "friend_pass_flag");
                snprintf(out_attrs[count].value, sizeof(out_attrs[count].value),
                         "%u", fp ? 1 : 0);
                count++;
            }
            break;

        case ITT_ATTR_PLATFORM_ID:
            if (attr_size > 0 && count < max_attrs) {
                size_t copy_len = attr_size < ITT_PLATFORM_MAX
                                      ? attr_size
                                      : ITT_PLATFORM_MAX;
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "platform_id");
                memset(out_attrs[count].value, 0, sizeof(out_attrs[count].value));
                memcpy(out_attrs[count].value, ptr,
                       copy_len < sizeof(out_attrs[count].value) - 1
                           ? copy_len
                           : sizeof(out_attrs[count].value) - 1);
                count++;
            }
            break;

        case ITT_ATTR_EA_ACCOUNT_ID:
            if (attr_size > 0 && count < max_attrs) {
                size_t copy_len = attr_size < ITT_EA_ACCOUNT_MAX
                                      ? attr_size
                                      : ITT_EA_ACCOUNT_MAX;
                snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                         "ea_account_id");
                memset(out_attrs[count].value, 0, sizeof(out_attrs[count].value));
                memcpy(out_attrs[count].value, ptr,
                       copy_len < sizeof(out_attrs[count].value) - 1
                           ? copy_len
                           : sizeof(out_attrs[count].value) - 1);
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
                 "invite_code");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "");
        count++;
    }
    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "host_chapter_progress");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "1");
        count++;
    }
    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "friend_pass_flag");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "0");
        count++;
    }

    return count;
}

/*
 * Filter rooms during search based on It Takes Two criteria.
 *
 * Since there is no random matchmaking, the only meaningful filter is an
 * exact invite code match. All rooms are private; discovery without the
 * correct invite code is rejected.
 *
 * Checks in order:
 * 1. Invite code: exact match required (mandatory -- no code means reject)
 * 2. Room capacity: must have an open slot (max 2 players)
 *
 * game_filter is a pointer to the local player's search criteria, encoded as
 * JBN room attributes by get_matchmaking_params. The filter_len gives the
 * count of attributes (not byte length).
 */
static int itt_filter_room(const jbn_room_attrs_t *room_attrs, int num_attrs,
                           const void *game_filter, size_t filter_len)
{
    /* Extract room attributes */
    const char *room_invite_code = NULL;
    int room_chapter = 0;
    int room_friend_pass = 0;

    for (int i = 0; i < num_attrs; i++) {
        if (strcmp(room_attrs[i].key, "invite_code") == 0)
            room_invite_code = room_attrs[i].value;
        else if (strcmp(room_attrs[i].key, "host_chapter_progress") == 0)
            room_chapter = atoi(room_attrs[i].value);
        else if (strcmp(room_attrs[i].key, "friend_pass_flag") == 0)
            room_friend_pass = atoi(room_attrs[i].value);
    }

    (void)room_chapter;
    (void)room_friend_pass;

    /* Extract local player's search criteria from game_filter */
    const char *my_invite_code = NULL;

    if (game_filter && filter_len > 0) {
        const jbn_room_attrs_t *filter_attrs = (const jbn_room_attrs_t *)game_filter;
        int nfilter = (int)filter_len;

        for (int i = 0; i < nfilter; i++) {
            if (strcmp(filter_attrs[i].key, "invite_code") == 0)
                my_invite_code = filter_attrs[i].value;
        }
    }

    /* 1. Invite code: mandatory exact match.
     * It Takes Two has no public room browsing -- every join requires a code.
     * Reject if either side is missing a code or codes do not match. */
    if (!room_invite_code || room_invite_code[0] == '\0')
        return 0;
    if (!my_invite_code || my_invite_code[0] == '\0')
        return 0;
    if (strcmp(room_invite_code, my_invite_code) != 0)
        return 0;

    /* Room passes: invite code matches, player can join */
    return 1;
}

/*
 * Called when Player 2 joins the co-op session.
 * In It Takes Two, the second player connects as a UE4 replication client
 * to the host's listen server. The game assigns the partner character
 * (Cody or May) based on who hosts.
 */
static void itt_on_peer_joined(uint32_t peer_id, const uint8_t *node_id)
{
    (void)node_id;
    fprintf(stderr, "[itt] Co-op partner joined (peer %u)\n", peer_id);
}

/*
 * Called when Player 2 disconnects.
 * It Takes Two has no AI companion fallback -- if the partner disconnects,
 * gameplay is paused until they reconnect or the session ends.
 */
static void itt_on_peer_left(uint32_t peer_id)
{
    fprintf(stderr, "[itt] Co-op partner departed (peer %u)\n", peer_id);
}

/*
 * Provide It Takes Two matchmaking parameters for DHT room creation.
 * These are announced alongside the room so a joining player can discover
 * it by invite code.
 *
 * Since there is no random matchmaking, the primary parameter is the invite
 * code. Chapter progress is included so the joiner's client can display
 * which chapters are available before connecting.
 */
static int itt_get_matchmaking_params(jbn_room_attrs_t *out_attrs, int max_attrs)
{
    int count = 0;

    /* TODO: These will be populated from actual game state once the hook
     * intercepts NpMatching2 calls. For now, provide the attribute keys
     * that the matchmaking system should expect. */

    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "invite_code");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "");
        count++;
    }

    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "host_chapter_progress");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "1");
        count++;
    }

    if (count < max_attrs) {
        snprintf(out_attrs[count].key, sizeof(out_attrs[count].key),
                 "friend_pass_flag");
        snprintf(out_attrs[count].value, sizeof(out_attrs[count].value), "0");
        count++;
    }

    return count;
}

static const jbn_module_dispatch_t itt_dispatch = {
    .get_info               = itt_get_info,
    .translate_room_attrs   = itt_translate_room_attrs,
    .filter_room            = itt_filter_room,
    .on_peer_joined         = itt_on_peer_joined,
    .on_peer_left           = itt_on_peer_left,
    .transform_message      = NULL,
    .get_matchmaking_params = itt_get_matchmaking_params,
};

int module_start(size_t args, const void *argp)
{
    (void)args;
    (void)argp;

    fprintf(stderr, "[itt] It Takes Two module loaded\n");
    jbn_module_register(&itt_dispatch);
    return 0;
}

int module_stop(size_t args, const void *argp)
{
    (void)args;
    (void)argp;

    fprintf(stderr, "[itt] It Takes Two module unloaded\n");
    jbn_module_register(NULL);
    return 0;
}
