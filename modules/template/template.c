#include "../common/module_api.h"

#include <stdio.h>

/*
 * JBN Game Module Template.
 *
 * Copy this directory and rename for your game. Fill in:
 * 1. module.json with your game's title_id, features, and room attributes
 * 2. The dispatch table functions below
 * 3. CMakeLists.txt with the correct output name
 */

#define GAME_TITLE_ID   "CUSAXXXXX"
#define GAME_MAX_PLAYERS 4

static const jbn_module_info_t game_info = {
    .api_version = JBN_MODULE_API_VERSION,
    .title_id    = GAME_TITLE_ID,
    .title       = "Game Title",
    .version     = "1.0.0",
    .max_players = GAME_MAX_PLAYERS,
};

static const jbn_module_info_t *game_get_info(void)
{
    return &game_info;
}

static int game_translate_room_attrs(const void *game_attrs, size_t game_attrs_len,
                                     jbn_room_attrs_t *out_attrs, int max_attrs)
{
    (void)game_attrs;
    (void)game_attrs_len;
    (void)out_attrs;
    (void)max_attrs;
    return 0;
}

static int game_filter_room(const jbn_room_attrs_t *room_attrs, int num_attrs,
                            const void *game_filter, size_t filter_len)
{
    (void)room_attrs;
    (void)num_attrs;
    (void)game_filter;
    (void)filter_len;
    return 1;
}

static const jbn_module_dispatch_t game_dispatch = {
    .get_info             = game_get_info,
    .translate_room_attrs = game_translate_room_attrs,
    .filter_room          = game_filter_room,
    .on_peer_joined       = NULL,
    .on_peer_left         = NULL,
    .transform_message    = NULL,
    .get_matchmaking_params = NULL,
};

int module_start(size_t args, const void *argp)
{
    (void)args;
    (void)argp;

    fprintf(stderr, "[game-mod] Module loaded\n");
    jbn_module_register(&game_dispatch);
    return 0;
}

int module_stop(size_t args, const void *argp)
{
    (void)args;
    (void)argp;

    jbn_module_register(NULL);
    return 0;
}
