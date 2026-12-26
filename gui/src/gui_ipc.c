#include "jbn_gui/gui.h"
#include "jbn_gui/ipc_client.h"

#include <stdio.h>
#include <string.h>

#ifdef JBN_PLATFORM_WINDOWS
#include <windows.h>
#else
#include <unistd.h>
#include <dirent.h>
#endif

static void app_sleep_ms(int ms)
{
#ifdef JBN_PLATFORM_WINDOWS
    Sleep(ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

int gui_connect_daemon(jbn_app_t *app)
{
    if (app->ipc) return 0;

    char path[512];
    jbn_config_path(path, sizeof(path), JBN_IPC_SOCK_NAME);
    app->ipc = jbn_ipc_client_create(path);
    if (!app->ipc) { app->daemon_up = 0; return -1; }

    if (jbn_ipc_client_connect(app->ipc) != 0) {
        jbn_ipc_client_destroy(app->ipc);
        app->ipc = NULL;
        app->daemon_up = 0;
        return -1;
    }

    app->daemon_up = 1;
    return 0;
}

void gui_disconnect_daemon(jbn_app_t *app)
{
    if (app->ipc) {
        jbn_ipc_client_destroy(app->ipc);
        app->ipc = NULL;
    }
    app->daemon_up = 0;
}

json_t *gui_ipc_request(jbn_app_t *app, const char *cmd, const char *extra)
{
    if (!app->ipc) return NULL;

    uint32_t seq = ++app->seq;
    char buf[1024];

    if (extra && extra[0])
        snprintf(buf, sizeof(buf), "{\"cmd\":\"%s\",\"seq\":%u,%s}",
                 cmd, seq, extra);
    else
        snprintf(buf, sizeof(buf), "{\"cmd\":\"%s\",\"seq\":%u}", cmd, seq);

    if (jbn_ipc_client_send(app->ipc, seq, buf) != 0) {
        gui_disconnect_daemon(app);
        return NULL;
    }

    int attempts = APP_IPC_TIMEOUT_MS / APP_IPC_POLL_MS;
    for (int i = 0; i < attempts; i++) {
        jbn_ipc_msg_t msg;
        int rc = jbn_ipc_client_recv(app->ipc, &msg);
        if (rc < 0) { gui_disconnect_daemon(app); return NULL; }
        if (rc > 0) {
            if (msg.seq == seq) {
                json_error_t err;
                json_t *root = json_loads(msg.json, 0, &err);
                jbn_ipc_msg_free(&msg);
                return root;
            }
            jbn_ipc_msg_free(&msg);
        }
        app_sleep_ms(APP_IPC_POLL_MS);
    }
    return NULL;
}

/* --- JSON response parsers --- */

void gui_parse_status(jbn_app_t *app, json_t *r)
{
    if (!r) return;
    json_t *v;

    if ((v = json_object_get(r, "dht_nodes")) && json_is_integer(v))
        app->dht_nodes = (int)json_integer_value(v);
    if ((v = json_object_get(r, "nat_type")) && json_is_string(v))
        snprintf(app->nat_type, sizeof(app->nat_type), "%s",
                 json_string_value(v));
    if ((v = json_object_get(r, "version")) && json_is_string(v))
        snprintf(app->version, sizeof(app->version), "%s",
                 json_string_value(v));
    if ((v = json_object_get(r, "platform")) && json_is_string(v))
        snprintf(app->platform_str, sizeof(app->platform_str), "%s",
                 json_string_value(v));
    if ((v = json_object_get(r, "uptime")) && json_is_integer(v))
        app->uptime_s = (int)json_integer_value(v);

    v = json_object_get(r, "active_room");
    if (json_is_object(v)) {
        app->in_room = 1;
        json_t *f;
        if ((f = json_object_get(v, "room_id")) && json_is_string(f))
            snprintf(app->room_id, sizeof(app->room_id), "%s",
                     json_string_value(f));
        if ((f = json_object_get(v, "title_id")) && json_is_string(f))
            snprintf(app->room_game, sizeof(app->room_game), "%s",
                     json_string_value(f));
        if ((f = json_object_get(v, "players")) && json_is_integer(f))
            app->room_players = (int)json_integer_value(f);
        if ((f = json_object_get(v, "max_players")) && json_is_integer(f))
            app->room_max = (int)json_integer_value(f);
        if ((f = json_object_get(v, "is_host")) && json_is_boolean(f))
            app->is_host = json_is_true(f);
    } else if (json_is_null(v)) {
        app->in_room = 0;
    }
}

void gui_parse_nat_info(jbn_app_t *app, json_t *r)
{
    if (!r) return;
    json_t *v;

    if ((v = json_object_get(r, "nat_type")) && json_is_string(v))
        snprintf(app->nat_type, sizeof(app->nat_type), "%s",
                 json_string_value(v));
    if ((v = json_object_get(r, "public_ip")) && json_is_string(v))
        snprintf(app->public_ip, sizeof(app->public_ip), "%s",
                 json_string_value(v));
    if ((v = json_object_get(r, "public_port")) && json_is_integer(v))
        app->public_port = (int)json_integer_value(v);
}

void gui_parse_peers(jbn_app_t *app, json_t *r)
{
    if (!r) return;
    json_t *v;

    if ((v = json_object_get(r, "peer_count")) && json_is_integer(v))
        app->peer_count = (int)json_integer_value(v);

    json_t *arr = json_object_get(r, "peers");
    if (json_is_array(arr)) {
        app->peer_count = 0;
        size_t n = json_array_size(arr);
        for (size_t i = 0; i < n && app->peer_count < APP_MAX_PEERS; i++) {
            json_t *p = json_array_get(arr, i);
            if (!json_is_object(p)) continue;

            app_peer_t *dst = &app->peers[app->peer_count];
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

            app->peer_count++;
        }
    }
}

void gui_parse_relay_status(jbn_app_t *app, json_t *r)
{
    if (!r) return;
    json_t *v;

    if ((v = json_object_get(r, "relay_enabled")) && json_is_boolean(v))
        app->relay_enabled = json_is_true(v);
    if ((v = json_object_get(r, "active_sessions")) && json_is_integer(v))
        app->relay_sessions = (int)json_integer_value(v);
    if ((v = json_object_get(r, "bandwidth_bps")) && json_is_integer(v))
        app->relay_bw = (int)json_integer_value(v);
}

void gui_parse_rooms(jbn_app_t *app, json_t *r)
{
    if (!r) return;

    json_t *s = json_object_get(r, "searching");
    if (json_is_true(s)) { app->rooms_searching = 1; return; }
    app->rooms_searching = 0;

    json_t *arr = json_object_get(r, "rooms");
    if (!json_is_array(arr)) return;

    app->room_count = 0;
    size_t n = json_array_size(arr);
    for (size_t i = 0; i < n && app->room_count < APP_MAX_ROOMS; i++) {
        json_t *rm = json_array_get(arr, i);
        if (!json_is_object(rm)) continue;

        app_room_t *dst = &app->rooms[app->room_count];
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

        app->room_count++;
    }
}

void gui_parse_player_count(jbn_app_t *app, json_t *r, const char *title_id)
{
    if (!r) return;

    json_t *cnt = json_object_get(r, "count");
    if (json_is_integer(cnt) && title_id) {
        for (int i = 0; i < app->game_count; i++) {
            if (strcmp(app->games[i].title_id, title_id) == 0) {
                app->games[i].player_count = (int)json_integer_value(cnt);
                return;
            }
        }
    }

    json_t *arr = json_object_get(r, "games");
    if (json_is_array(arr)) {
        size_t n = json_array_size(arr);
        for (size_t i = 0; i < n; i++) {
            json_t *e = json_array_get(arr, i);
            const char *tid =
                json_string_value(json_object_get(e, "title_id"));
            json_t *c = json_object_get(e, "count");
            if (!tid || !json_is_integer(c)) continue;
            for (int j = 0; j < app->game_count; j++) {
                if (strcmp(app->games[j].title_id, tid) == 0) {
                    app->games[j].player_count =
                        (int)json_integer_value(c);
                    break;
                }
            }
        }
    }
}

/* --- IPC actions --- */

void gui_fetch_status(jbn_app_t *app)
{
    json_t *r = gui_ipc_request(app, "status", NULL);
    if (r) { gui_parse_status(app, r); json_decref(r); }
}

void gui_fetch_nat_info(jbn_app_t *app)
{
    json_t *r = gui_ipc_request(app, "nat_info", NULL);
    if (r) { gui_parse_nat_info(app, r); json_decref(r); }
}

void gui_fetch_peers(jbn_app_t *app)
{
    json_t *r = gui_ipc_request(app, "peers", NULL);
    if (r) { gui_parse_peers(app, r); json_decref(r); }
}

void gui_fetch_relay(jbn_app_t *app)
{
    json_t *r = gui_ipc_request(app, "relay_status", NULL);
    if (r) { gui_parse_relay_status(app, r); json_decref(r); }
}

void gui_fetch_diag(jbn_app_t *app)
{
    json_t *r = gui_ipc_request(app, "diag", NULL);
    if (r) {
        json_t *v;
        if ((v = json_object_get(r, "transport_peers")) && json_is_integer(v))
            app->diag_transport_peers = (int)json_integer_value(v);
        if ((v = json_object_get(r, "relay_sessions")) && json_is_integer(v))
            app->diag_relay_sessions = (int)json_integer_value(v);
        if ((v = json_object_get(r, "relay_bw")) && json_is_integer(v))
            app->diag_relay_bw = (int)json_integer_value(v);
        json_decref(r);
    }
}

void gui_fetch_rooms(jbn_app_t *app, const char *game)
{
    char extra[64];
    snprintf(extra, sizeof(extra), "\"game\":\"%s\"", game);
    json_t *r = gui_ipc_request(app, "room_search", extra);
    if (r) { gui_parse_rooms(app, r); json_decref(r); }
}

void gui_fetch_player_count(jbn_app_t *app, const char *game)
{
    char extra[64];
    snprintf(extra, sizeof(extra), "\"game\":\"%s\"", game);
    json_t *r = gui_ipc_request(app, "player_count", extra);
    if (r) { gui_parse_player_count(app, r, game); json_decref(r); }
}

void gui_action_create_room(jbn_app_t *app, const char *game, int max_players)
{
    char extra[128];
    snprintf(extra, sizeof(extra),
             "\"game\":\"%s\",\"max_players\":%d", game, max_players);
    json_t *r = gui_ipc_request(app, "room_create", extra);
    if (r) {
        const char *st = json_string_value(json_object_get(r, "status"));
        if (st && strcmp(st, "ok") == 0) {
            const char *rid =
                json_string_value(json_object_get(r, "room_id"));
            if (rid) {
                snprintf(app->room_id, sizeof(app->room_id), "%s", rid);
                snprintf(app->room_game, sizeof(app->room_game), "%s", game);
                app->in_room   = 1;
                app->is_host   = 1;
                app->room_players = 1;
                app->room_max  = max_players;
            }
        }
        json_decref(r);
    }
}

void gui_action_join_room(jbn_app_t *app, const void *room_ptr)
{
    const app_room_t *rm = (const app_room_t *)room_ptr;
    char extra[256];
    snprintf(extra, sizeof(extra),
             "\"room_id\":\"%s\",\"host_ip\":\"%s\",\"host_port\":%d",
             rm->id_hex,
             rm->host_ip[0] ? rm->host_ip : "0.0.0.0",
             rm->host_port);
    json_t *r = gui_ipc_request(app, "room_join", extra);
    if (r) {
        const char *st = json_string_value(json_object_get(r, "status"));
        if (st && strcmp(st, "ok") == 0) {
            snprintf(app->room_id, sizeof(app->room_id), "%s", rm->id_hex);
            snprintf(app->room_game, sizeof(app->room_game), "%s",
                     rm->title_id);
            app->in_room      = 1;
            app->is_host      = 0;
            app->room_players = rm->players + 1;
            app->room_max     = rm->max_players;
        }
        json_decref(r);
    }
}

void gui_action_leave_room(jbn_app_t *app)
{
    json_t *r = gui_ipc_request(app, "room_leave", NULL);
    if (r) json_decref(r);
    app->in_room = 0;
    app->is_host = 0;
    app->room_id[0]   = '\0';
    app->room_game[0] = '\0';
    app->room_players = 0;
    app->room_max     = 0;
}

/* --- Local data loading --- */

void gui_load_config(jbn_app_t *app)
{
    char path[512];
    jbn_config_path(path, sizeof(path), JBN_CONFIG_NAME);
    jbn_config_load(&app->config, path);

    char conf[512];
    jbn_config_path(conf, sizeof(conf), "jbn.conf");
    if (jbn_config_file_load(conf, &app->file_config) != 0)
        app->file_config = jbn_config_file_defaults();
}

void gui_save_config(jbn_app_t *app)
{
    char json_path[512], ini_path[512];
    jbn_config_path(json_path, sizeof(json_path), JBN_CONFIG_NAME);
    jbn_config_path(ini_path,  sizeof(ini_path),  "jbn.conf");
    jbn_config_save(&app->config, json_path);
    jbn_config_file_save(ini_path, &app->file_config);
}

void gui_load_logs(jbn_app_t *app)
{
    char path[512];
    jbn_config_path(path, sizeof(path), JBN_LOG_NAME);

    FILE *f = fopen(path, "r");
    if (!f) return;

    app->log_count = 0;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';
        if (len == 0) continue;

        if (app->log_count < APP_MAX_LOG_LINES) {
            snprintf(app->log_lines[app->log_count],
                     sizeof(app->log_lines[0]), "%s", line);
            app->log_count++;
        } else {
            memmove(&app->log_lines[0], &app->log_lines[1],
                    sizeof(app->log_lines[0]) * (APP_MAX_LOG_LINES - 1));
            snprintf(app->log_lines[APP_MAX_LOG_LINES - 1],
                     sizeof(app->log_lines[0]), "%s", line);
        }
    }
    fclose(f);
}

void gui_scan_modules(jbn_app_t *app)
{
#ifdef JBN_PLATFORM_HAS_POSIX
    char dir[512];
    jbn_config_path(dir, sizeof(dir), JBN_MODULES_NAME);

    DIR *d = opendir(dir);
    if (!d) return;

    app->module_count = 0;
    app->game_count   = 0;

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && app->module_count < APP_MAX_MODULES) {
        if (ent->d_name[0] == '.') continue;

        app_module_t *m = &app->modules[app->module_count];
        memset(m, 0, sizeof(*m));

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
        app->module_count++;

        int found = 0;
        for (int j = 0; j < app->game_count; j++) {
            if (strcmp(app->games[j].title_id, m->title_id) == 0) {
                found = 1;
                break;
            }
        }
        if (!found && app->game_count < APP_MAX_GAMES) {
            snprintf(app->games[app->game_count].title_id,
                     sizeof(app->games[0].title_id), "%s", m->title_id);
            app->games[app->game_count].player_count = 0;
            app->game_count++;
        }
    }
    closedir(d);
#elif defined(JBN_PLATFORM_WINDOWS)
    char dir[512];
    jbn_config_path(dir, sizeof(dir), JBN_MODULES_NAME);

    char pattern[520];
    snprintf(pattern, sizeof(pattern), "%s\\*", dir);

    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    app->module_count = 0;
    app->game_count   = 0;

    do {
        if (fd.cFileName[0] == '.') continue;
        if (app->module_count >= APP_MAX_MODULES) break;

        app_module_t *m = &app->modules[app->module_count];
        memset(m, 0, sizeof(*m));

        char tid[16] = {0}, ver[16] = {0};
        if (sscanf(fd.cFileName, "%15[^_]_v%15[^.]", tid, ver) >= 1) {
            snprintf(m->title_id, sizeof(m->title_id), "%s", tid);
            snprintf(m->version, sizeof(m->version), "%s",
                     ver[0] ? ver : "0.0.0");
        } else {
            snprintf(m->title_id, sizeof(m->title_id), "%.*s",
                     (int)(sizeof(m->title_id) - 1), fd.cFileName);
            snprintf(m->version, sizeof(m->version), "0.0.0");
        }
        app->module_count++;

        int found = 0;
        for (int j = 0; j < app->game_count; j++) {
            if (strcmp(app->games[j].title_id, m->title_id) == 0) {
                found = 1;
                break;
            }
        }
        if (!found && app->game_count < APP_MAX_GAMES) {
            snprintf(app->games[app->game_count].title_id,
                     sizeof(app->games[0].title_id), "%s", m->title_id);
            app->games[app->game_count].player_count = 0;
            app->game_count++;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#endif
}

/* --- Refresh orchestration --- */

void gui_refresh_data(jbn_app_t *app)
{
    if (!app->daemon_up) return;

    gui_fetch_status(app);

    switch (app->screen) {
    case JBN_SCREEN_HOME:
        gui_fetch_nat_info(app);
        gui_fetch_peers(app);
        break;

    case JBN_SCREEN_BROWSER:
        if (app->browser_mode == BROWSER_ROOMS &&
            app->browser_game_idx >= 0 &&
            app->browser_game_idx < app->game_count)
            gui_fetch_rooms(app, app->games[app->browser_game_idx].title_id);
        for (int i = 0; i < app->game_count; i++)
            gui_fetch_player_count(app, app->games[i].title_id);
        break;

    case JBN_SCREEN_DIAGNOSTICS:
        gui_fetch_nat_info(app);
        gui_fetch_peers(app);
        gui_fetch_relay(app);
        gui_fetch_diag(app);
        gui_load_logs(app);
        break;

    case JBN_SCREEN_SETTINGS:
        gui_load_config(app);
        break;

    case JBN_SCREEN_MODULES:
        gui_scan_modules(app);
        break;

    default:
        break;
    }
}
