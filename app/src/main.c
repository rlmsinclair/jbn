#include "jbn/ipc.h"
#include "jbn/config.h"
#include "jbn/config_file.h"
#include "jbn/platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jansson.h>

#ifdef JBN_PLATFORM_HAS_POSIX
#include <unistd.h>
#include <dirent.h>
#endif

#ifdef JBN_PLATFORM_WINDOWS
#include <windows.h>
#endif

#ifdef JBN_HAS_SDL
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#endif

/*
 * JBN Companion App.
 *
 * Homebrew application installed on PS5 home screen via ShadowMount+.
 * Provides game browser, module manager, diagnostics, and settings.
 * All network data comes from jbn-daemon via IPC -- this app does no networking.
 */

/* -------------------------------------------------------------------------- */
/* Constants                                                                  */
/* -------------------------------------------------------------------------- */

#define APP_IPC_TIMEOUT_MS     300
#define APP_IPC_POLL_MS        10
#define APP_REFRESH_FRAMES     300    /* ~5 seconds at 60 fps */
#define APP_RECONNECT_FRAMES   600

#define APP_MAX_ROOMS          32
#define APP_MAX_PEERS          16
#define APP_MAX_MODULES        16
#define APP_MAX_GAMES          8
#define APP_MAX_LOG_LINES      20

/* UI layout (1920x1080) */
#define UI_W           1920
#define UI_H           1080
#define UI_TAB_Y       8
#define UI_TAB_H       44
#define UI_X           60
#define UI_Y           70
#define UI_LH          36     /* line height */
#define UI_GAP         12
#define UI_NAV_Y       1030
#define UI_VISIBLE     ((UI_NAV_Y - 10 - UI_Y) / UI_LH)

/* -------------------------------------------------------------------------- */
/* Types                                                                      */
/* -------------------------------------------------------------------------- */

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

/* -------------------------------------------------------------------------- */
/* App state                                                                  */
/* -------------------------------------------------------------------------- */

typedef struct jbn_app {
    jbn_ipc_client_t  *ipc;
    uint32_t           seq;
    int                daemon_up;

    jbn_app_screen_t   screen;
    int                running;
    int                cursor[JBN_SCREEN_COUNT];

    browser_mode_t     browser_mode;
    int                browser_game_idx;

    /* Cached: status */
    int    dht_nodes;
    char   nat_type[32];
    char   version[16];
    char   platform_str[16];
    int    uptime_s;

    /* Cached: active room */
    int    in_room;
    int    is_host;
    char   room_id[41];
    char   room_game[16];
    int    room_players;
    int    room_max;

    /* Cached: NAT */
    char   public_ip[48];
    int    public_port;

    /* Cached: peers */
    app_peer_t peers[APP_MAX_PEERS];
    int        peer_count;

    /* Cached: relay */
    int    relay_enabled;
    int    relay_sessions;
    int    relay_bw;

    /* Games and rooms */
    app_game_t games[APP_MAX_GAMES];
    int        game_count;
    app_room_t rooms[APP_MAX_ROOMS];
    int        room_count;
    int        rooms_searching;

    /* Modules */
    app_module_t modules[APP_MAX_MODULES];
    int          module_count;

    /* Logs */
    char   log_lines[APP_MAX_LOG_LINES][128];
    int    log_count;

    /* Config */
    jbn_config_t      config;
    jbn_config_file_t file_config;

    /* Diagnostics scroll */
    int    diag_total_lines;

    /* Timing */
    int    refresh_ctr;
    int    reconnect_ctr;

#ifdef JBN_HAS_SDL
    SDL_Window          *window;
    SDL_Renderer        *renderer;
    SDL_GameController  *controller;
    TTF_Font            *font;
    TTF_Font            *font_small;
#endif
} jbn_app_t;

static jbn_app_t app;

static const char *screen_names[JBN_SCREEN_COUNT] = {
    "Home", "Browser", "Modules", "Diagnostics", "Settings"
};

/* -------------------------------------------------------------------------- */
/* Helpers                                                                    */
/* -------------------------------------------------------------------------- */

static void app_sleep_ms(int ms)
{
#ifdef JBN_PLATFORM_WINDOWS
    Sleep(ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

static void clamp(int *val, int lo, int hi)
{
    if (*val < lo) *val = lo;
    if (*val > hi) *val = hi;
}

/* -------------------------------------------------------------------------- */
/* IPC                                                                        */
/* -------------------------------------------------------------------------- */

static int app_connect_daemon(void)
{
    if (app.ipc) return 0;

    char path[512];
    jbn_config_path(path, sizeof(path), JBN_IPC_SOCK_NAME);
    app.ipc = jbn_ipc_client_create(path);
    if (!app.ipc) { app.daemon_up = 0; return -1; }

    if (jbn_ipc_client_connect(app.ipc) != 0) {
        jbn_ipc_client_destroy(app.ipc);
        app.ipc = NULL;
        app.daemon_up = 0;
        return -1;
    }

    app.daemon_up = 1;
    return 0;
}

static void app_disconnect_daemon(void)
{
    if (app.ipc) {
        jbn_ipc_client_destroy(app.ipc);
        app.ipc = NULL;
    }
    app.daemon_up = 0;
}

/*
 * Send an IPC request and block until the matching response arrives.
 * Returns a jansson json_t* on success (caller must json_decref), or NULL.
 */
static json_t *app_ipc_request(const char *cmd, const char *extra)
{
    if (!app.ipc) return NULL;

    uint32_t seq = ++app.seq;
    char buf[1024];

    if (extra && extra[0])
        snprintf(buf, sizeof(buf), "{\"cmd\":\"%s\",\"seq\":%u,%s}", cmd, seq, extra);
    else
        snprintf(buf, sizeof(buf), "{\"cmd\":\"%s\",\"seq\":%u}", cmd, seq);

    if (jbn_ipc_client_send(app.ipc, seq, buf) != 0) {
        app_disconnect_daemon();
        return NULL;
    }

    int attempts = APP_IPC_TIMEOUT_MS / APP_IPC_POLL_MS;
    for (int i = 0; i < attempts; i++) {
        jbn_ipc_msg_t msg;
        int rc = jbn_ipc_client_recv(app.ipc, &msg);
        if (rc < 0) { app_disconnect_daemon(); return NULL; }
        if (rc > 0) {
            if (msg.seq == seq) {
                json_error_t err;
                json_t *root = json_loads(msg.json, 0, &err);
                jbn_ipc_msg_free(&msg);
                return root;
            }
            jbn_ipc_msg_free(&msg); /* discard async events */
        }
        app_sleep_ms(APP_IPC_POLL_MS);
    }
    return NULL;
}

/* -------------------------------------------------------------------------- */
/* JSON response parsers                                                      */
/* -------------------------------------------------------------------------- */

static void parse_status(json_t *r)
{
    if (!r) return;
    json_t *v;

    if ((v = json_object_get(r, "dht_nodes")) && json_is_integer(v))
        app.dht_nodes = (int)json_integer_value(v);

    if ((v = json_object_get(r, "nat_type")) && json_is_string(v))
        snprintf(app.nat_type, sizeof(app.nat_type), "%s", json_string_value(v));

    if ((v = json_object_get(r, "version")) && json_is_string(v))
        snprintf(app.version, sizeof(app.version), "%s", json_string_value(v));

    if ((v = json_object_get(r, "platform")) && json_is_string(v))
        snprintf(app.platform_str, sizeof(app.platform_str), "%s",
                 json_string_value(v));

    if ((v = json_object_get(r, "uptime")) && json_is_integer(v))
        app.uptime_s = (int)json_integer_value(v);

    /* Active room (extended status, may not be present) */
    v = json_object_get(r, "active_room");
    if (json_is_object(v)) {
        app.in_room = 1;
        json_t *f;
        if ((f = json_object_get(v, "room_id")) && json_is_string(f))
            snprintf(app.room_id, sizeof(app.room_id), "%s",
                     json_string_value(f));
        if ((f = json_object_get(v, "title_id")) && json_is_string(f))
            snprintf(app.room_game, sizeof(app.room_game), "%s",
                     json_string_value(f));
        if ((f = json_object_get(v, "players")) && json_is_integer(f))
            app.room_players = (int)json_integer_value(f);
        if ((f = json_object_get(v, "max_players")) && json_is_integer(f))
            app.room_max = (int)json_integer_value(f);
        if ((f = json_object_get(v, "is_host")) && json_is_boolean(f))
            app.is_host = json_is_true(f);
    } else if (json_is_null(v)) {
        app.in_room = 0;
    }
}

static void parse_nat_info(json_t *r)
{
    if (!r) return;
    json_t *v;

    if ((v = json_object_get(r, "nat_type")) && json_is_string(v))
        snprintf(app.nat_type, sizeof(app.nat_type), "%s", json_string_value(v));

    if ((v = json_object_get(r, "public_ip")) && json_is_string(v))
        snprintf(app.public_ip, sizeof(app.public_ip), "%s",
                 json_string_value(v));

    if ((v = json_object_get(r, "public_port")) && json_is_integer(v))
        app.public_port = (int)json_integer_value(v);
}

static void parse_peers(json_t *r)
{
    if (!r) return;
    json_t *v;

    if ((v = json_object_get(r, "peer_count")) && json_is_integer(v))
        app.peer_count = (int)json_integer_value(v);

    /* Detailed peer array (extended response) */
    json_t *arr = json_object_get(r, "peers");
    if (json_is_array(arr)) {
        app.peer_count = 0;
        size_t n = json_array_size(arr);
        for (size_t i = 0; i < n && app.peer_count < APP_MAX_PEERS; i++) {
            json_t *p = json_array_get(arr, i);
            if (!json_is_object(p)) continue;

            app_peer_t *dst = &app.peers[app.peer_count];
            memset(dst, 0, sizeof(*dst));

            json_t *f;
            if ((f = json_object_get(p, "id")) && json_is_string(f))
                snprintf(dst->id_hex, sizeof(dst->id_hex), "%s",
                         json_string_value(f));
            if ((f = json_object_get(p, "node_id")) && json_is_string(f))
                snprintf(dst->node_id_hex, sizeof(dst->node_id_hex), "%s",
                         json_string_value(f));
            if ((f = json_object_get(p, "rtt")) && json_is_integer(f))
                dst->rtt_ms = (int)json_integer_value(f);

            app.peer_count++;
        }
    }
}

static void parse_relay_status(json_t *r)
{
    if (!r) return;
    json_t *v;

    if ((v = json_object_get(r, "relay_enabled")) && json_is_boolean(v))
        app.relay_enabled = json_is_true(v);
    if ((v = json_object_get(r, "active_sessions")) && json_is_integer(v))
        app.relay_sessions = (int)json_integer_value(v);
    if ((v = json_object_get(r, "bandwidth_bps")) && json_is_integer(v))
        app.relay_bw = (int)json_integer_value(v);
}

static void parse_rooms(json_t *r)
{
    if (!r) return;

    json_t *s = json_object_get(r, "searching");
    if (json_is_true(s)) { app.rooms_searching = 1; return; }
    app.rooms_searching = 0;

    json_t *arr = json_object_get(r, "rooms");
    if (!json_is_array(arr)) return;

    app.room_count = 0;
    size_t n = json_array_size(arr);
    for (size_t i = 0; i < n && app.room_count < APP_MAX_ROOMS; i++) {
        json_t *rm = json_array_get(arr, i);
        if (!json_is_object(rm)) continue;

        app_room_t *dst = &app.rooms[app.room_count];
        memset(dst, 0, sizeof(*dst));

        json_t *f;
        if ((f = json_object_get(rm, "id")) && json_is_string(f))
            snprintf(dst->id_hex, sizeof(dst->id_hex), "%s",
                     json_string_value(f));
        if ((f = json_object_get(rm, "title_id")) && json_is_string(f))
            snprintf(dst->title_id, sizeof(dst->title_id), "%s",
                     json_string_value(f));
        if ((f = json_object_get(rm, "players")) && json_is_integer(f))
            dst->players = (int)json_integer_value(f);
        if ((f = json_object_get(rm, "max_players")) && json_is_integer(f))
            dst->max_players = (int)json_integer_value(f);
        if ((f = json_object_get(rm, "host")) && json_is_string(f))
            snprintf(dst->host_hex, sizeof(dst->host_hex), "%s",
                     json_string_value(f));
        if ((f = json_object_get(rm, "host_ip")) && json_is_string(f))
            snprintf(dst->host_ip, sizeof(dst->host_ip), "%s",
                     json_string_value(f));
        if ((f = json_object_get(rm, "host_port")) && json_is_integer(f))
            dst->host_port = (int)json_integer_value(f);

        app.room_count++;
    }
}

static void parse_player_count(json_t *r, const char *title_id)
{
    if (!r) return;

    /* Single game: {"count": N} */
    json_t *cnt = json_object_get(r, "count");
    if (json_is_integer(cnt) && title_id) {
        for (int i = 0; i < app.game_count; i++) {
            if (strcmp(app.games[i].title_id, title_id) == 0) {
                app.games[i].player_count = (int)json_integer_value(cnt);
                return;
            }
        }
    }

    /* Per-game array: {"games": [{"title_id":"...","count":N}, ...]} */
    json_t *arr = json_object_get(r, "games");
    if (json_is_array(arr)) {
        size_t n = json_array_size(arr);
        for (size_t i = 0; i < n; i++) {
            json_t *e = json_array_get(arr, i);
            const char *tid =
                json_string_value(json_object_get(e, "title_id"));
            json_t *c = json_object_get(e, "count");
            if (!tid || !json_is_integer(c)) continue;
            for (int j = 0; j < app.game_count; j++) {
                if (strcmp(app.games[j].title_id, tid) == 0) {
                    app.games[j].player_count =
                        (int)json_integer_value(c);
                    break;
                }
            }
        }
    }
}

/* -------------------------------------------------------------------------- */
/* IPC actions                                                                */
/* -------------------------------------------------------------------------- */

static void fetch_status(void)
{
    json_t *r = app_ipc_request("status", NULL);
    if (r) { parse_status(r); json_decref(r); }
}

static void fetch_nat_info(void)
{
    json_t *r = app_ipc_request("nat_info", NULL);
    if (r) { parse_nat_info(r); json_decref(r); }
}

static void fetch_peers(void)
{
    json_t *r = app_ipc_request("peers", NULL);
    if (r) { parse_peers(r); json_decref(r); }
}

static void fetch_relay(void)
{
    json_t *r = app_ipc_request("relay_status", NULL);
    if (r) { parse_relay_status(r); json_decref(r); }
}

static void fetch_rooms(const char *game)
{
    char extra[64];
    snprintf(extra, sizeof(extra), "\"game\":\"%s\"", game);
    json_t *r = app_ipc_request("room_search", extra);
    if (r) { parse_rooms(r); json_decref(r); }
}

static void fetch_player_count(const char *game)
{
    char extra[64];
    snprintf(extra, sizeof(extra), "\"game\":\"%s\"", game);
    json_t *r = app_ipc_request("player_count", extra);
    if (r) { parse_player_count(r, game); json_decref(r); }
}

static void action_create_room(const char *game, int max_players)
{
    char extra[128];
    snprintf(extra, sizeof(extra),
             "\"game\":\"%s\",\"max_players\":%d", game, max_players);
    json_t *r = app_ipc_request("room_create", extra);
    if (r) {
        const char *st = json_string_value(json_object_get(r, "status"));
        if (st && strcmp(st, "ok") == 0) {
            const char *rid =
                json_string_value(json_object_get(r, "room_id"));
            if (rid) {
                snprintf(app.room_id, sizeof(app.room_id), "%s", rid);
                snprintf(app.room_game, sizeof(app.room_game), "%s", game);
                app.in_room   = 1;
                app.is_host   = 1;
                app.room_players = 1;
                app.room_max  = max_players;
            }
        }
        json_decref(r);
    }
}

static void action_join_room(const app_room_t *rm)
{
    char extra[256];
    snprintf(extra, sizeof(extra),
             "\"room_id\":\"%s\",\"host_ip\":\"%s\",\"host_port\":%d",
             rm->id_hex,
             rm->host_ip[0] ? rm->host_ip : "0.0.0.0",
             rm->host_port);
    json_t *r = app_ipc_request("room_join", extra);
    if (r) {
        const char *st = json_string_value(json_object_get(r, "status"));
        if (st && strcmp(st, "ok") == 0) {
            snprintf(app.room_id, sizeof(app.room_id), "%s", rm->id_hex);
            snprintf(app.room_game, sizeof(app.room_game), "%s",
                     rm->title_id);
            app.in_room      = 1;
            app.is_host      = 0;
            app.room_players = rm->players + 1;
            app.room_max     = rm->max_players;
        }
        json_decref(r);
    }
}

static void action_leave_room(void)
{
    json_t *r = app_ipc_request("room_leave", NULL);
    if (r) json_decref(r);
    app.in_room = 0;
    app.is_host = 0;
    app.room_id[0]   = '\0';
    app.room_game[0] = '\0';
    app.room_players = 0;
    app.room_max     = 0;
}

/* -------------------------------------------------------------------------- */
/* Local data loading                                                         */
/* -------------------------------------------------------------------------- */

static void load_config(void)
{
    char path[512];
    jbn_config_path(path, sizeof(path), JBN_CONFIG_NAME);
    jbn_config_load(&app.config, path);

    char conf[512];
    jbn_config_path(conf, sizeof(conf), "jbn.conf");
    if (jbn_config_file_load(conf, &app.file_config) != 0)
        app.file_config = jbn_config_file_defaults();
}

static void save_config(void)
{
    char json_path[512], ini_path[512];
    jbn_config_path(json_path, sizeof(json_path), JBN_CONFIG_NAME);
    jbn_config_path(ini_path,  sizeof(ini_path),  "jbn.conf");
    jbn_config_save(&app.config, json_path);
    jbn_config_file_save(ini_path, &app.file_config);
}

static void load_logs(void)
{
    char path[512];
    jbn_config_path(path, sizeof(path), JBN_LOG_NAME);

    FILE *f = fopen(path, "r");
    if (!f) return;

    app.log_count = 0;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';
        if (len == 0) continue;

        if (app.log_count < APP_MAX_LOG_LINES) {
            snprintf(app.log_lines[app.log_count],
                     sizeof(app.log_lines[0]), "%s", line);
            app.log_count++;
        } else {
            memmove(&app.log_lines[0], &app.log_lines[1],
                    sizeof(app.log_lines[0]) * (APP_MAX_LOG_LINES - 1));
            snprintf(app.log_lines[APP_MAX_LOG_LINES - 1],
                     sizeof(app.log_lines[0]), "%s", line);
        }
    }
    fclose(f);
}

static void scan_modules(void)
{
#ifdef JBN_PLATFORM_HAS_POSIX
    char dir[512];
    jbn_config_path(dir, sizeof(dir), JBN_MODULES_NAME);

    DIR *d = opendir(dir);
    if (!d) return;

    app.module_count = 0;
    app.game_count   = 0;

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && app.module_count < APP_MAX_MODULES) {
        if (ent->d_name[0] == '.') continue;

        app_module_t *m = &app.modules[app.module_count];
        memset(m, 0, sizeof(*m));

        /* Expected filename: <TITLE_ID>_v<VER>.prx (or .so, .dll) */
        char tid[16] = {0}, ver[16] = {0};
        if (sscanf(ent->d_name, "%15[^_]_v%15[^.]", tid, ver) >= 1) {
            snprintf(m->title_id, sizeof(m->title_id), "%s", tid);
            snprintf(m->version, sizeof(m->version), "%s",
                     ver[0] ? ver : "0.0.0");
        } else {
            snprintf(m->title_id, sizeof(m->title_id), "%.*s",
                     (int)(sizeof(m->title_id) - 1), ent->d_name);
            snprintf(m->version, sizeof(m->version), "0.0.0");
        }
        app.module_count++;

        /* Add unique title_id to games list */
        int found = 0;
        for (int j = 0; j < app.game_count; j++) {
            if (strcmp(app.games[j].title_id, m->title_id) == 0) {
                found = 1;
                break;
            }
        }
        if (!found && app.game_count < APP_MAX_GAMES) {
            snprintf(app.games[app.game_count].title_id,
                     sizeof(app.games[0].title_id), "%s", m->title_id);
            app.games[app.game_count].player_count = 0;
            app.game_count++;
        }
    }
    closedir(d);
#endif
}

/* -------------------------------------------------------------------------- */
/* Refresh orchestration                                                      */
/* -------------------------------------------------------------------------- */

static void refresh_data(void)
{
    if (!app.daemon_up) return;

    fetch_status();

    switch (app.screen) {
    case JBN_SCREEN_HOME:
        fetch_nat_info();
        fetch_peers();
        break;

    case JBN_SCREEN_BROWSER:
        if (app.browser_mode == BROWSER_ROOMS &&
            app.browser_game_idx >= 0 &&
            app.browser_game_idx < app.game_count)
            fetch_rooms(app.games[app.browser_game_idx].title_id);
        for (int i = 0; i < app.game_count; i++)
            fetch_player_count(app.games[i].title_id);
        break;

    case JBN_SCREEN_DIAGNOSTICS:
        fetch_nat_info();
        fetch_peers();
        fetch_relay();
        load_logs();
        break;

    case JBN_SCREEN_SETTINGS:
        load_config();
        break;

    case JBN_SCREEN_MODULES:
        scan_modules();
        break;

    default:
        break;
    }
}

/* -------------------------------------------------------------------------- */
/* SDL setup                                                                  */
/* -------------------------------------------------------------------------- */

#ifdef JBN_HAS_SDL

static int app_init_sdl(void)
{
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) < 0) {
        fprintf(stderr, "[jbn-app] SDL_Init failed: %s\n", SDL_GetError());
        return -1;
    }
    if (TTF_Init() < 0) {
        fprintf(stderr, "[jbn-app] TTF_Init failed: %s\n", TTF_GetError());
        SDL_Quit();
        return -1;
    }

    app.window = SDL_CreateWindow("JBN",
                                  SDL_WINDOWPOS_CENTERED,
                                  SDL_WINDOWPOS_CENTERED,
                                  UI_W, UI_H, SDL_WINDOW_SHOWN);
    if (!app.window) {
        fprintf(stderr, "[jbn-app] Window failed: %s\n", SDL_GetError());
        TTF_Quit(); SDL_Quit();
        return -1;
    }

    app.renderer = SDL_CreateRenderer(app.window, -1,
                                      SDL_RENDERER_ACCELERATED |
                                      SDL_RENDERER_PRESENTVSYNC);
    if (!app.renderer) {
        SDL_DestroyWindow(app.window);
        TTF_Quit(); SDL_Quit();
        return -1;
    }

    app.font       = TTF_OpenFont("/data/jbn/assets/fonts/default.ttf", 28);
    app.font_small = TTF_OpenFont("/data/jbn/assets/fonts/default.ttf", 20);

    /* Open first available game controller (DualSense) */
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (SDL_IsGameController(i)) {
            app.controller = SDL_GameControllerOpen(i);
            if (app.controller) {
                fprintf(stderr, "[jbn-app] Controller: %s\n",
                        SDL_GameControllerName(app.controller));
                break;
            }
        }
    }

    return 0;
}

static void app_cleanup_sdl(void)
{
    if (app.controller) SDL_GameControllerClose(app.controller);
    if (app.font_small) TTF_CloseFont(app.font_small);
    if (app.font)       TTF_CloseFont(app.font);
    if (app.renderer)   SDL_DestroyRenderer(app.renderer);
    if (app.window)     SDL_DestroyWindow(app.window);
    TTF_Quit();
    SDL_Quit();
}

/* -------------------------------------------------------------------------- */
/* Render helpers                                                             */
/* -------------------------------------------------------------------------- */

static void r_text(const char *s, int x, int y, TTF_Font *f,
                   uint8_t r, uint8_t g, uint8_t b)
{
    if (!f || !s || !s[0]) return;
    SDL_Color c = {r, g, b, 255};
    SDL_Surface *sf = TTF_RenderText_Blended(f, s, c);
    if (!sf) return;
    SDL_Texture *tx = SDL_CreateTextureFromSurface(app.renderer, sf);
    if (tx) {
        SDL_Rect d = {x, y, sf->w, sf->h};
        SDL_RenderCopy(app.renderer, tx, NULL, &d);
        SDL_DestroyTexture(tx);
    }
    SDL_FreeSurface(sf);
}

static void r_rect(int x, int y, int w, int h,
                   uint8_t r, uint8_t g, uint8_t b)
{
    SDL_SetRenderDrawColor(app.renderer, r, g, b, 255);
    SDL_Rect rc = {x, y, w, h};
    SDL_RenderFillRect(app.renderer, &rc);
}

static void r_title(const char *s, int *y)
{
    r_text(s, UI_X, *y, app.font, 255, 255, 255);
    *y += UI_LH + 8;
}

static void r_section(const char *s, int *y)
{
    r_text(s, UI_X, *y, app.font, 100, 200, 255);
    *y += UI_LH + 2;
}

static void r_info(const char *s, int *y)
{
    r_text(s, UI_X + 20, *y, app.font_small, 200, 200, 200);
    *y += UI_LH - 4;
}

static void r_info_c(const char *s, int *y, uint8_t r, uint8_t g, uint8_t b)
{
    r_text(s, UI_X + 20, *y, app.font_small, r, g, b);
    *y += UI_LH - 4;
}

static void r_item(const char *s, int idx, int sel, int *y)
{
    int active = (idx == sel);
    if (active) {
        r_rect(UI_X - 10, *y - 2, UI_W - 2 * (UI_X - 10), UI_LH, 40, 40, 70);
        r_text(">", UI_X - 2, *y, app.font_small, 100, 200, 255);
    }
    r_text(s, UI_X + 20, *y, app.font_small,
           active ? 255 : 180, active ? 255 : 180, active ? 255 : 180);
    *y += UI_LH;
}

static void r_gap(int *y) { *y += UI_GAP; }

/* -------------------------------------------------------------------------- */
/* Tab bar                                                                    */
/* -------------------------------------------------------------------------- */

static void render_tabs(void)
{
    int tw = UI_W / JBN_SCREEN_COUNT;
    for (int i = 0; i < JBN_SCREEN_COUNT; i++) {
        int act = (i == (int)app.screen);
        r_rect(i * tw, UI_TAB_Y, tw - 2, UI_TAB_H,
               act ? 60 : 40, act ? 60 : 40, act ? 90 : 60);

        /* Rough centering: measure text width if possible, else guess */
        int tx = i * tw + tw / 2 - 30;
        r_text(screen_names[i], tx, UI_TAB_Y + 12, app.font_small,
               act ? 100 : 150, act ? 200 : 150, act ? 255 : 150);
    }
}

static void render_nav(const char *hints)
{
    r_rect(0, UI_NAV_Y - 5, UI_W, 55, 40, 40, 60);
    r_text(hints, UI_X, UI_NAV_Y + 2, app.font_small, 128, 128, 128);
}

/* -------------------------------------------------------------------------- */
/* Screen: Home                                                               */
/* -------------------------------------------------------------------------- */

static int home_max(void) { return app.in_room ? 4 : 3; }

static void render_home(void)
{
    int y = UI_Y, sel = app.cursor[JBN_SCREEN_HOME];
    char buf[256];

    r_title("JBN - Jailbreak Network", &y);

    /* --- Network Status --- */
    r_section("Network Status", &y);
    if (app.daemon_up) {
        snprintf(buf, sizeof(buf), "DHT Nodes: %d", app.dht_nodes);
        r_info(buf, &y);
        snprintf(buf, sizeof(buf), "NAT Type: %s", app.nat_type);
        r_info(buf, &y);
        if (app.public_ip[0]) {
            snprintf(buf, sizeof(buf), "Public: %s:%d",
                     app.public_ip, app.public_port);
            r_info(buf, &y);
        }
        snprintf(buf, sizeof(buf), "Peers: %d", app.peer_count);
        r_info(buf, &y);
        if (app.uptime_s > 0) {
            snprintf(buf, sizeof(buf), "Uptime: %dh %dm",
                     app.uptime_s / 3600, (app.uptime_s % 3600) / 60);
            r_info(buf, &y);
        }
        r_info_c("Daemon: connected", &y, 100, 255, 100);
    } else {
        r_info_c("Daemon: offline", &y, 255, 100, 100);
    }
    r_gap(&y);

    /* --- Active Session --- */
    if (app.in_room) {
        r_section("Active Session", &y);
        snprintf(buf, sizeof(buf), "Game: %s", app.room_game);
        r_info(buf, &y);
        snprintf(buf, sizeof(buf), "Room: %.12s...", app.room_id);
        r_info(buf, &y);
        snprintf(buf, sizeof(buf), "Players: %d/%d  %s",
                 app.room_players, app.room_max,
                 app.is_host ? "(Hosting)" : "(Joined)");
        r_info(buf, &y);
        r_gap(&y);
    }

    /* --- Quick Actions --- */
    r_section("Quick Actions", &y);
    int idx = 0;
    if (app.in_room) {
        r_item("Leave Room", idx, sel, &y);
        idx++;
    }
    r_item("Browse Games", idx, sel, &y);   idx++;
    r_item("Manage Modules", idx, sel, &y); idx++;
    r_item("Run Diagnostics", idx, sel, &y);

    snprintf(buf, sizeof(buf), "v%s", JBN_VERSION_STRING);
    r_text(buf, UI_W - 140, UI_H - 40, app.font_small, 80, 80, 80);

    render_nav("[X] Select  [O] Quit  [Triangle] Refresh  [L1/R1] Tabs");
}

/* -------------------------------------------------------------------------- */
/* Screen: Browser                                                            */
/* -------------------------------------------------------------------------- */

static int browser_max(void)
{
    if (app.browser_mode == BROWSER_GAMES)
        return app.game_count > 0 ? app.game_count : 0;
    return app.room_count > 0 ? app.room_count : 0;
}

static void render_browser(void)
{
    int y = UI_Y, sel = app.cursor[JBN_SCREEN_BROWSER];
    char buf[256];

    if (app.browser_mode == BROWSER_GAMES) {
        r_title("Game Browser", &y);

        if (app.game_count == 0) {
            r_section("No Modules Installed", &y);
            r_info("Install game modules to browse available games.", &y);
            r_info("Go to the Modules tab to manage installations.", &y);
        } else {
            r_section("Installed Games", &y);

            /* Column headers */
            r_text("Title ID", UI_X + 30, y, app.font_small, 150, 150, 150);
            r_text("Players Online", UI_X + 400, y, app.font_small,
                   150, 150, 150);
            y += UI_LH;

            for (int i = 0; i < app.game_count; i++) {
                r_item(app.games[i].title_id, i, sel, &y);
                /* Player count on same row */
                snprintf(buf, sizeof(buf), "%d",
                         app.games[i].player_count);
                r_text(buf, UI_X + 420, y - UI_LH, app.font_small,
                       100, 200, 255);
            }
        }

        render_nav("[X] View Rooms  [O] Home  [Triangle] Refresh  "
                   "[L1/R1] Tabs");
    } else {
        /* --- Room list for selected game --- */
        const char *game =
            (app.browser_game_idx >= 0 &&
             app.browser_game_idx < app.game_count)
                ? app.games[app.browser_game_idx].title_id
                : "???";

        snprintf(buf, sizeof(buf), "Rooms - %s", game);
        r_title(buf, &y);

        if (app.rooms_searching) {
            r_info_c("Searching for rooms...", &y, 255, 200, 100);
        } else if (app.room_count == 0) {
            r_section("No Rooms Found", &y);
            r_info("No active rooms for this game.", &y);
            r_gap(&y);
            r_info("Press [Square] to create a new room.", &y);
        } else {
            r_section("Available Rooms", &y);

            r_text("Room ID", UI_X + 30, y, app.font_small, 150, 150, 150);
            r_text("Players", UI_X + 350, y, app.font_small, 150, 150, 150);
            r_text("Host", UI_X + 500, y, app.font_small, 150, 150, 150);
            y += UI_LH;

            for (int i = 0; i < app.room_count; i++) {
                snprintf(buf, sizeof(buf), "%.12s...", app.rooms[i].id_hex);
                r_item(buf, i, sel, &y);

                int ry = y - UI_LH;
                snprintf(buf, sizeof(buf), "%d/%d",
                         app.rooms[i].players, app.rooms[i].max_players);
                r_text(buf, UI_X + 360, ry, app.font_small, 200, 200, 200);

                if (app.rooms[i].host_hex[0]) {
                    snprintf(buf, sizeof(buf), "%.8s...",
                             app.rooms[i].host_hex);
                    r_text(buf, UI_X + 510, ry, app.font_small,
                           150, 150, 150);
                }
            }
        }

        render_nav("[X] Join  [O] Back  [Triangle] Refresh  "
                   "[Square] Create Room");
    }
}

/* -------------------------------------------------------------------------- */
/* Screen: Modules                                                            */
/* -------------------------------------------------------------------------- */

static int modules_max(void)
{
    return app.module_count > 0 ? app.module_count : 0;
}

static void render_modules(void)
{
    int y = UI_Y, sel = app.cursor[JBN_SCREEN_MODULES];
    char buf[256];

    r_title("Module Manager", &y);

    if (app.module_count == 0) {
        r_section("No Modules Installed", &y);
        r_info("No game modules found in the modules directory.", &y);
        r_info("Modules are distributed via the DHT network.", &y);
        r_gap(&y);
        r_info("Press [Triangle] to search the network for modules.", &y);
    } else {
        r_section("Installed Modules", &y);

        r_text("Title ID", UI_X + 30, y, app.font_small, 150, 150, 150);
        r_text("Version", UI_X + 300, y, app.font_small, 150, 150, 150);
        r_text("Status", UI_X + 500, y, app.font_small, 150, 150, 150);
        y += UI_LH;

        for (int i = 0; i < app.module_count; i++) {
            r_item(app.modules[i].title_id, i, sel, &y);

            int ry = y - UI_LH;
            r_text(app.modules[i].version, UI_X + 310, ry,
                   app.font_small, 200, 200, 200);

            if (app.modules[i].update_avail) {
                snprintf(buf, sizeof(buf), "Update: %s",
                         app.modules[i].update_ver);
                r_text(buf, UI_X + 510, ry, app.font_small,
                       255, 200, 100);
            } else {
                r_text("Up to date", UI_X + 510, ry, app.font_small,
                       100, 255, 100);
            }
        }
    }

    render_nav("[X] Install Update  [O] Home  [Triangle] Check Updates  "
               "[Square] Remove  [L1/R1] Tabs");
}

/* -------------------------------------------------------------------------- */
/* Screen: Diagnostics                                                        */
/* -------------------------------------------------------------------------- */

static void render_diagnostics(void)
{
    int scroll = app.cursor[JBN_SCREEN_DIAGNOSTICS];
    int y = UI_Y - scroll * UI_LH;
    int lines = 0;
    char buf[256];

    /* Set clip rect for scrollable content */
    SDL_Rect clip = {0, UI_Y, UI_W, UI_NAV_Y - 10 - UI_Y};
    SDL_RenderSetClipRect(app.renderer, &clip);

    /* Title */
    r_text("Diagnostics", UI_X, y, app.font, 255, 255, 255);
    y += UI_LH + 8;
    lines += 2;

    /* --- NAT Test Results --- */
    r_section("NAT Test Results", &y); lines++;
    snprintf(buf, sizeof(buf), "Type: %s", app.nat_type);
    r_info(buf, &y); lines++;
    if (app.public_ip[0]) {
        snprintf(buf, sizeof(buf), "Public IP: %s", app.public_ip);
        r_info(buf, &y); lines++;
        snprintf(buf, sizeof(buf), "Public Port: %d", app.public_port);
        r_info(buf, &y); lines++;
    } else {
        r_info("Public address: not yet determined", &y); lines++;
    }
    r_gap(&y); lines++;

    /* --- DHT Health --- */
    r_section("DHT Health", &y); lines++;
    snprintf(buf, sizeof(buf), "Good Nodes: %d", app.dht_nodes);
    r_info(buf, &y); lines++;
    if (app.daemon_up) {
        r_info_c("DHT: operational", &y, 100, 255, 100);
    } else {
        r_info_c("DHT: daemon offline", &y, 255, 100, 100);
    }
    lines++;
    r_gap(&y); lines++;

    /* --- Connection Test (peers with RTT) --- */
    r_section("Connection Test", &y); lines++;
    snprintf(buf, sizeof(buf), "Connected Peers: %d", app.peer_count);
    r_info(buf, &y); lines++;

    if (app.peer_count > 0 && app.peers[0].id_hex[0]) {
        /* Show up to 3 nearest peers sorted by RTT */
        /* Simple: just show first 3 from the array */
        int show = app.peer_count < 3 ? app.peer_count : 3;
        for (int i = 0; i < show; i++) {
            if (app.peers[i].rtt_ms > 0)
                snprintf(buf, sizeof(buf), "Peer %.8s...  RTT: %d ms",
                         app.peers[i].id_hex, app.peers[i].rtt_ms);
            else
                snprintf(buf, sizeof(buf), "Peer %.8s...  RTT: --",
                         app.peers[i].id_hex);
            r_info(buf, &y); lines++;
        }
        if (app.peer_count > 3) {
            snprintf(buf, sizeof(buf), "... and %d more peers",
                     app.peer_count - 3);
            r_info_c(buf, &y, 150, 150, 150); lines++;
        }
    } else if (app.peer_count > 0) {
        r_info("Detailed peer info not available", &y); lines++;
    } else {
        r_info("No peers connected", &y); lines++;
    }
    r_gap(&y); lines++;

    /* --- Relay Status --- */
    r_section("Relay Status", &y); lines++;
    snprintf(buf, sizeof(buf), "Relay Opt-in: %s",
             app.relay_enabled ? "ON" : "OFF");
    r_info_c(buf, &y,
             app.relay_enabled ? 100 : 200,
             app.relay_enabled ? 255 : 200,
             app.relay_enabled ? 100 : 200);
    lines++;
    snprintf(buf, sizeof(buf), "Active Sessions: %d", app.relay_sessions);
    r_info(buf, &y); lines++;
    if (app.relay_bw > 0) {
        snprintf(buf, sizeof(buf), "Bandwidth: %d B/s", app.relay_bw);
    } else {
        snprintf(buf, sizeof(buf), "Bandwidth: idle");
    }
    r_info(buf, &y); lines++;
    r_gap(&y); lines++;

    /* --- Recent Logs --- */
    r_section("Recent Logs", &y); lines++;
    if (app.log_count == 0) {
        r_info("No log entries found", &y); lines++;
    } else {
        for (int i = 0; i < app.log_count; i++) {
            r_text(app.log_lines[i], UI_X + 20, y, app.font_small,
                   150, 150, 150);
            y += UI_LH - 4;
            lines++;
        }
    }

    SDL_RenderSetClipRect(app.renderer, NULL);

    /* Store total for scroll clamping */
    app.diag_total_lines = lines;

    render_nav("[D-pad] Scroll  [O] Home  [Triangle] Refresh  "
               "[L1/R1] Tabs");
}

/* -------------------------------------------------------------------------- */
/* Screen: Settings                                                           */
/* -------------------------------------------------------------------------- */

/*
 * Settings items:
 *  0  DHT Port         (display)
 *  1  P2P Port         (display)
 *  2  NAT Port         (display)
 *  3  Relay Opt-in     (toggle)
 *  4  Auto-inject      (toggle)
 *  5  Log Level        (cycle)
 *  6  Bootstrap Nodes  (display)
 */
#define SETTINGS_COUNT 7

static const char *log_level_names[] = {"DEBUG", "INFO", "WARN", "ERROR"};

static void render_settings(void)
{
    int y = UI_Y, sel = app.cursor[JBN_SCREEN_SETTINGS];
    char buf[256];

    r_title("Settings", &y);

    r_section("Network", &y);

    snprintf(buf, sizeof(buf), "DHT Port: %d", app.config.dht_port);
    r_item(buf, 0, sel, &y);

    snprintf(buf, sizeof(buf), "P2P Port: %d", app.config.p2p_port);
    r_item(buf, 1, sel, &y);

    snprintf(buf, sizeof(buf), "NAT Port: %d", app.config.nat_port);
    r_item(buf, 2, sel, &y);

    r_gap(&y);
    r_section("Options", &y);

    snprintf(buf, sizeof(buf), "Relay Opt-in: %s",
             app.config.relay_enabled ? "ON" : "OFF");
    r_item(buf, 3, sel, &y);
    if (sel == 3)
        r_text("[X to toggle]", UI_X + 500, y - UI_LH, app.font_small,
               100, 200, 255);

    snprintf(buf, sizeof(buf), "Auto-inject: %s",
             app.config.auto_inject ? "ON" : "OFF");
    r_item(buf, 4, sel, &y);
    if (sel == 4)
        r_text("[X to toggle]", UI_X + 500, y - UI_LH, app.font_small,
               100, 200, 255);

    int lvl = (int)app.file_config.log_level;
    if (lvl < 0 || lvl > 3) lvl = 1;
    snprintf(buf, sizeof(buf), "Log Level: %s", log_level_names[lvl]);
    r_item(buf, 5, sel, &y);
    if (sel == 5)
        r_text("[X to cycle]", UI_X + 500, y - UI_LH, app.font_small,
               100, 200, 255);

    r_gap(&y);
    r_section("Bootstrap Nodes", &y);

    if (app.config.bootstrap_nodes[0]) {
        /* Show first 80 chars of bootstrap list */
        snprintf(buf, sizeof(buf), "%.80s%s",
                 app.config.bootstrap_nodes,
                 strlen(app.config.bootstrap_nodes) > 80 ? "..." : "");
        r_item(buf, 6, sel, &y);
    } else {
        r_item("(none configured)", 6, sel, &y);
    }
    if (sel == 6)
        r_text("[edit config file to change]", UI_X + 20, y, app.font_small,
               150, 150, 150);

    r_gap(&y);
    r_text("Changes take full effect on daemon restart.",
           UI_X, y, app.font_small, 150, 150, 150);

    render_nav("[X] Toggle/Cycle  [O] Home  [L1/R1] Tabs");
}

static void handle_settings_action(void)
{
    int sel = app.cursor[JBN_SCREEN_SETTINGS];

    switch (sel) {
    case 3: /* Relay toggle */
        app.config.relay_enabled = !app.config.relay_enabled;
        app.file_config.relay_enabled = app.config.relay_enabled;
        save_config();
        break;
    case 4: /* Auto-inject toggle */
        app.config.auto_inject = !app.config.auto_inject;
        app.file_config.auto_update = app.config.auto_inject;
        save_config();
        break;
    case 5: /* Log level cycle */
        app.file_config.log_level =
            (jbn_config_log_level_t)((app.file_config.log_level + 1) % 4);
        save_config();
        break;
    default:
        break;
    }
}

/* -------------------------------------------------------------------------- */
/* Main render                                                                */
/* -------------------------------------------------------------------------- */

static void app_render(void)
{
    SDL_SetRenderDrawColor(app.renderer, 20, 20, 30, 255);
    SDL_RenderClear(app.renderer);

    render_tabs();

    switch (app.screen) {
    case JBN_SCREEN_HOME:        render_home();        break;
    case JBN_SCREEN_BROWSER:     render_browser();     break;
    case JBN_SCREEN_MODULES:     render_modules();     break;
    case JBN_SCREEN_DIAGNOSTICS: render_diagnostics(); break;
    case JBN_SCREEN_SETTINGS:    render_settings();    break;
    default: break;
    }

    SDL_RenderPresent(app.renderer);
}

/* -------------------------------------------------------------------------- */
/* Max items for cursor clamping                                              */
/* -------------------------------------------------------------------------- */

static int max_items_for_screen(jbn_app_screen_t s)
{
    switch (s) {
    case JBN_SCREEN_HOME:        return home_max();
    case JBN_SCREEN_BROWSER:     return browser_max();
    case JBN_SCREEN_MODULES:     return modules_max();
    case JBN_SCREEN_DIAGNOSTICS: {
        int max_scroll = app.diag_total_lines - (int)UI_VISIBLE;
        return max_scroll > 0 ? max_scroll : 0;
    }
    case JBN_SCREEN_SETTINGS:    return SETTINGS_COUNT;
    default: return 0;
    }
}

/* -------------------------------------------------------------------------- */
/* Input                                                                      */
/* -------------------------------------------------------------------------- */

static void switch_screen(int delta)
{
    int s = (int)app.screen + delta;
    if (s < 0) s = JBN_SCREEN_COUNT - 1;
    if (s >= JBN_SCREEN_COUNT) s = 0;
    app.screen = (jbn_app_screen_t)s;
    app.cursor[app.screen] = 0;

    /* Reset browser sub-state when navigating away */
    if (app.screen != JBN_SCREEN_BROWSER)
        app.browser_mode = BROWSER_GAMES;

    refresh_data();
}

static void handle_up(void)
{
    int *c = &app.cursor[app.screen];
    if (*c > 0) (*c)--;
}

static void handle_down(void)
{
    int *c = &app.cursor[app.screen];
    int mx = max_items_for_screen(app.screen);
    if (mx > 0 && *c < mx - 1) (*c)++;
}

static void handle_cross(void)
{
    int sel = app.cursor[app.screen];

    switch (app.screen) {
    case JBN_SCREEN_HOME: {
        int idx = 0;
        if (app.in_room) {
            if (sel == idx) { action_leave_room(); return; }
            idx++;
        }
        if (sel == idx)     { app.screen = JBN_SCREEN_BROWSER;
                              app.cursor[JBN_SCREEN_BROWSER] = 0;
                              app.browser_mode = BROWSER_GAMES;
                              refresh_data(); return; }
        idx++;
        if (sel == idx)     { app.screen = JBN_SCREEN_MODULES;
                              app.cursor[JBN_SCREEN_MODULES] = 0;
                              scan_modules(); return; }
        idx++;
        if (sel == idx)     { app.screen = JBN_SCREEN_DIAGNOSTICS;
                              app.cursor[JBN_SCREEN_DIAGNOSTICS] = 0;
                              refresh_data(); return; }
        break;
    }
    case JBN_SCREEN_BROWSER:
        if (app.browser_mode == BROWSER_GAMES) {
            if (sel >= 0 && sel < app.game_count) {
                app.browser_game_idx = sel;
                app.browser_mode = BROWSER_ROOMS;
                app.cursor[JBN_SCREEN_BROWSER] = 0;
                app.room_count = 0;
                app.rooms_searching = 0;
                fetch_rooms(app.games[sel].title_id);
            }
        } else {
            if (sel >= 0 && sel < app.room_count) {
                action_join_room(&app.rooms[sel]);
                if (app.in_room) {
                    app.screen = JBN_SCREEN_HOME;
                    app.cursor[JBN_SCREEN_HOME] = 0;
                }
            }
        }
        break;

    case JBN_SCREEN_MODULES:
        /* If a module has an update, pressing X could trigger install */
        if (sel >= 0 && sel < app.module_count &&
            app.modules[sel].update_avail) {
            /* Send update request to daemon */
            char extra[128];
            snprintf(extra, sizeof(extra),
                     "\"title_id\":\"%s\",\"version\":\"%s\"",
                     app.modules[sel].title_id,
                     app.modules[sel].update_ver);
            json_t *r = app_ipc_request("module_install", extra);
            if (r) json_decref(r);
        }
        break;

    case JBN_SCREEN_SETTINGS:
        handle_settings_action();
        break;

    default:
        break;
    }
}

static void handle_circle(void)
{
    switch (app.screen) {
    case JBN_SCREEN_HOME:
        app.running = 0;
        break;
    case JBN_SCREEN_BROWSER:
        if (app.browser_mode == BROWSER_ROOMS) {
            app.browser_mode = BROWSER_GAMES;
            app.cursor[JBN_SCREEN_BROWSER] = app.browser_game_idx;
        } else {
            app.screen = JBN_SCREEN_HOME;
            app.cursor[JBN_SCREEN_HOME] = 0;
        }
        break;
    default:
        app.screen = JBN_SCREEN_HOME;
        app.cursor[JBN_SCREEN_HOME] = 0;
        break;
    }
}

static void handle_triangle(void)
{
    /* Refresh current screen data */
    refresh_data();

    /* Screen-specific refresh actions */
    if (app.screen == JBN_SCREEN_MODULES) {
        /* Check for updates: send module_search for each installed module */
        for (int i = 0; i < app.module_count; i++) {
            char extra[64];
            snprintf(extra, sizeof(extra), "\"title_id\":\"%s\"",
                     app.modules[i].title_id);
            json_t *r = app_ipc_request("module_search", extra);
            if (r) {
                /* Parse search results for newer versions */
                json_t *ver = json_object_get(r, "latest_version");
                if (json_is_string(ver)) {
                    const char *lv = json_string_value(ver);
                    if (strcmp(lv, app.modules[i].version) != 0) {
                        app.modules[i].update_avail = 1;
                        snprintf(app.modules[i].update_ver,
                                 sizeof(app.modules[i].update_ver),
                                 "%s", lv);
                    }
                }
                json_decref(r);
            }
        }
    }
}

static void handle_square(void)
{
    if (app.screen == JBN_SCREEN_BROWSER &&
        app.browser_mode == BROWSER_ROOMS &&
        app.browser_game_idx >= 0 &&
        app.browser_game_idx < app.game_count) {
        /* Create a room for the current game */
        action_create_room(
            app.games[app.browser_game_idx].title_id, 4);
        if (app.in_room) {
            app.screen = JBN_SCREEN_HOME;
            app.cursor[JBN_SCREEN_HOME] = 0;
        }
    } else if (app.screen == JBN_SCREEN_MODULES) {
        /* Remove selected module */
        int sel = app.cursor[JBN_SCREEN_MODULES];
        if (sel >= 0 && sel < app.module_count) {
            char extra[64];
            snprintf(extra, sizeof(extra), "\"title_id\":\"%s\"",
                     app.modules[sel].title_id);
            json_t *r = app_ipc_request("module_remove", extra);
            if (r) json_decref(r);
            scan_modules(); /* rescan after removal */
            clamp(&app.cursor[JBN_SCREEN_MODULES], 0,
                  app.module_count > 0 ? app.module_count - 1 : 0);
        }
    }
}

static void app_handle_input(void)
{
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        switch (ev.type) {
        case SDL_QUIT:
            app.running = 0;
            return;

        case SDL_CONTROLLERDEVICEADDED:
            if (!app.controller) {
                app.controller =
                    SDL_GameControllerOpen(ev.cdevice.which);
            }
            break;

        case SDL_CONTROLLERDEVICEREMOVED:
            if (app.controller) {
                SDL_GameControllerClose(app.controller);
                app.controller = NULL;
            }
            break;

        case SDL_CONTROLLERBUTTONDOWN:
            switch (ev.cbutton.button) {
            case SDL_CONTROLLER_BUTTON_A:              /* Cross */
                handle_cross();
                break;
            case SDL_CONTROLLER_BUTTON_B:              /* Circle */
                handle_circle();
                break;
            case SDL_CONTROLLER_BUTTON_Y:              /* Triangle */
                handle_triangle();
                break;
            case SDL_CONTROLLER_BUTTON_X:              /* Square */
                handle_square();
                break;
            case SDL_CONTROLLER_BUTTON_DPAD_UP:
                handle_up();
                break;
            case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
                handle_down();
                break;
            case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:   /* L1 */
                switch_screen(-1);
                break;
            case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:   /* R1 */
                switch_screen(1);
                break;
            }
            break;

        case SDL_KEYDOWN:
            /* Keyboard fallback for desktop development */
            switch (ev.key.keysym.sym) {
            case SDLK_RETURN:    handle_cross();     break;
            case SDLK_ESCAPE:
            case SDLK_BACKSPACE: handle_circle();    break;
            case SDLK_r:         handle_triangle();  break;
            case SDLK_SPACE:     handle_square();    break;
            case SDLK_UP:        handle_up();        break;
            case SDLK_DOWN:      handle_down();      break;
            case SDLK_LEFT:      switch_screen(-1);  break;
            case SDLK_RIGHT:     switch_screen(1);   break;
            case SDLK_q:         app.running = 0;    break;
            }
            break;
        }
    }

    /* Clamp cursor after all input */
    int mx = max_items_for_screen(app.screen);
    if (mx > 0)
        clamp(&app.cursor[app.screen], 0, mx - 1);
    else
        app.cursor[app.screen] = 0;
}

#endif /* JBN_HAS_SDL */

/* -------------------------------------------------------------------------- */
/* Main                                                                       */
/* -------------------------------------------------------------------------- */

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    memset(&app, 0, sizeof(app));
    app.running = 1;
    app.seq     = 0;
    snprintf(app.nat_type, sizeof(app.nat_type), "unknown");

    fprintf(stderr, "[jbn-app] Starting v%s\n", JBN_VERSION_STRING);

    /* Load local config and scan modules */
    load_config();
    scan_modules();

    /* Connect to daemon */
    if (app_connect_daemon() == 0) {
        fprintf(stderr, "[jbn-app] Connected to daemon\n");
        fetch_status();
        fetch_nat_info();
        fetch_peers();
    } else {
        fprintf(stderr, "[jbn-app] Daemon not running\n");
    }

#ifdef JBN_HAS_SDL
    if (app_init_sdl() != 0) {
        fprintf(stderr, "[jbn-app] SDL init failed, running headless\n");
        goto cleanup;
    }

    while (app.running) {
        app_handle_input();
        app_render();

        /* Periodic data refresh */
        if (++app.refresh_ctr >= APP_REFRESH_FRAMES) {
            app.refresh_ctr = 0;
            if (app.daemon_up) {
                refresh_data();
            }
        }

        /* Periodic daemon reconnection attempt */
        if (!app.daemon_up) {
            if (++app.reconnect_ctr >= APP_RECONNECT_FRAMES) {
                app.reconnect_ctr = 0;
                if (app_connect_daemon() == 0) {
                    fprintf(stderr, "[jbn-app] Reconnected to daemon\n");
                    refresh_data();
                }
            }
        }
    }

    app_cleanup_sdl();
cleanup:
#else
    fprintf(stderr, "[jbn-app] Built without SDL, no UI available\n");
#endif

    if (app.ipc)
        jbn_ipc_client_destroy(app.ipc);

    return 0;
}
