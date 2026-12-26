#ifndef JBN_GUI_H
#define JBN_GUI_H

#include "jbn/ipc.h"
#include "jbn/config.h"
#include "jbn/config_file.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>

#define APP_IPC_TIMEOUT_MS     300
#define APP_IPC_POLL_MS        10
#define APP_REFRESH_FRAMES     300
#define APP_RECONNECT_FRAMES   600

#define APP_MAX_ROOMS          32
#define APP_MAX_PEERS          16
#define APP_MAX_MODULES        16
#define APP_MAX_GAMES          8
#define APP_MAX_LOG_LINES      20

typedef enum jbn_app_screen {
    JBN_SCREEN_HOME,
    JBN_SCREEN_BROWSER,
    JBN_SCREEN_MODULES,
    JBN_SCREEN_DIAGNOSTICS,
    JBN_SCREEN_SETTINGS,
    JBN_SCREEN_COUNT,
} jbn_app_screen_t;

typedef enum { BROWSER_GAMES, BROWSER_ROOMS } browser_mode_t;

typedef struct {
    char id_hex[41];
    char title_id[16];
    int  players;
    int  max_players;
    char host_hex[41];
    char host_ip[48];
    int  host_port;
} app_room_t;

typedef struct {
    char id_hex[41];
    char node_id_hex[41];
    int  rtt_ms;
} app_peer_t;

typedef struct {
    char title_id[16];
    char version[16];
    int  size_kb;
    int  update_avail;
    char update_ver[16];
} app_module_t;

typedef struct {
    char title_id[16];
    int  player_count;
} app_game_t;

typedef struct jbn_app {
    jbn_ipc_client_t  *ipc;
    uint32_t           seq;
    int                daemon_up;

    jbn_app_screen_t   screen;
    int                running;
    int                cursor[JBN_SCREEN_COUNT];

    browser_mode_t     browser_mode;
    int                browser_game_idx;

    int    dht_nodes;
    char   nat_type[32];
    char   version[16];
    char   platform_str[16];
    int    uptime_s;

    int    in_room;
    int    is_host;
    char   room_id[41];
    char   room_game[16];
    int    room_players;
    int    room_max;

    char   public_ip[48];
    int    public_port;

    app_peer_t peers[APP_MAX_PEERS];
    int        peer_count;

    int    relay_enabled;
    int    relay_sessions;
    int    relay_bw;
    int    voice_enabled;

    app_game_t games[APP_MAX_GAMES];
    int        game_count;
    app_room_t rooms[APP_MAX_ROOMS];
    int        room_count;
    int        rooms_searching;

    app_module_t modules[APP_MAX_MODULES];
    int          module_count;

    char   log_lines[APP_MAX_LOG_LINES][128];
    int    log_count;

    jbn_config_t      config;
    jbn_config_file_t file_config;

    int    diag_total_lines;
    int    diag_transport_peers;
    int    diag_relay_sessions;
    int    diag_relay_bw;

    int    refresh_ctr;
    int    reconnect_ctr;

    SDL_Window          *window;
    SDL_Renderer        *renderer;
    SDL_GameController  *controller;
    TTF_Font            *font;
    TTF_Font            *font_small;
} jbn_app_t;

extern const char *screen_names[JBN_SCREEN_COUNT];

int gui_main(int argc, char *argv[]);

#endif
