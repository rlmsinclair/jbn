#include "jbn/platform.h"
#include "jbn/config.h"
#include "jbn/config_file.h"
#include "jbn/identity.h"
#include "jbn/dht_node.h"
#include "jbn/nat.h"
#include "jbn/transport.h"
#include "jbn/ipc.h"
#include "jbn/matchmaking.h"
#include "jbn/relay.h"
#include "jbn/mdns.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <jansson.h>

#ifdef JBN_PLATFORM_HAS_POSIX
#include <unistd.h>
#include <poll.h>
#include <dirent.h>
#endif

/*
 * Windows Vista+ provides WSAPoll() with the same interface as POSIX poll().
 * struct pollfd, POLLIN etc. are defined in <winsock2.h>.
 */
#ifdef JBN_PLATFORM_WINDOWS
#define poll WSAPoll
#endif

static volatile int running = 1;

static void sighandler(int sig)
{
    (void)sig;
    running = 0;
}

typedef struct jbn_daemon {
    jbn_config_t       config;
    jbn_config_file_t  file_config;
    jbn_identity_t     identity;
    jbn_dht_node_t    *dht;
    jbn_nat_engine_t  *nat;
    jbn_transport_t   *transport;
    jbn_ipc_server_t  *ipc;
    jbn_matchmaking_t *mm;
    jbn_relay_t       *relay;
    jbn_mdns_t        *mdns;

    /* Resolved paths */
    char path_conf[512];
    char path_config[512];
    char path_identity[512];
    char path_nodes[512];
    char path_modules[512];
    char path_ipc[512];
    char path_log[512];

    uint64_t last_node_save;
    uint64_t last_nat_check;
    uint64_t last_dht_announce;
    uint64_t last_relay_announce;
    uint64_t last_mdns_announce;
} jbn_daemon_t;

static void on_mdns_peer(void *ctx, const jbn_mdns_peer_t *peer)
{
    jbn_daemon_t *d = ctx;

    char hex[41];
    for (int i = 0; i < JBN_NODE_ID_SIZE; i++)
        snprintf(hex + i * 2, 3, "%02x", peer->node_id[i]);

    char ip[INET_ADDRSTRLEN] = {0};
    inet_ntop(AF_INET, &peer->addr.sin_addr, ip, sizeof(ip));

    JBN_LOG_INFO("mDNS: discovered LAN peer %s at %s:%d",
                 hex, ip, (int)peer->dht_port);

    /* Ping the peer so the DHT adds it to the routing table */
    jbn_dht_ping_node(d->dht, (const struct sockaddr *)&peer->addr,
                      sizeof(peer->addr));
}

static void handle_ipc_msg(void *ctx, int client_fd, const jbn_ipc_msg_t *msg)
{
    jbn_daemon_t *d = ctx;

    json_error_t err;
    json_t *root = json_loads(msg->json, 0, &err);
    if (!root) {
        JBN_LOG_WARN("IPC: invalid JSON from fd %d", client_fd);
        return;
    }

    const char *cmd = json_string_value(json_object_get(root, "cmd"));
    if (!cmd) {
        json_decref(root);
        return;
    }

    uint32_t seq = 0;
    json_t *seq_val = json_object_get(root, "seq");
    if (json_is_integer(seq_val))
        seq = (uint32_t)json_integer_value(seq_val);

    if (strcmp(cmd, "status") == 0) {
        const jbn_nat_info_t *nat_info = jbn_nat_info(d->nat);
        int nodes6 = jbn_dht_good_nodes6(d->dht);
        char resp[512];
        snprintf(resp, sizeof(resp),
                 "{\"seq\":%u,\"status\":\"ok\","
                 "\"dht_nodes\":%d,"
                 "\"dht_nodes6\":%d,"
                 "\"nat_type\":\"%s\","
                 "\"ipv6\":%s,"
                 "\"version\":\"%s\","
                 "\"platform\":\"%s\"}",
                 seq,
                 jbn_dht_good_nodes(d->dht),
                 nodes6,
                 jbn_nat_type_str(nat_info->type),
                 nat_info->has_ipv6 ? "true" : "false",
                 JBN_VERSION_STRING,
                 JBN_PLATFORM_NAME);
        jbn_ipc_server_send(d->ipc, client_fd, seq, resp);

    } else if (strcmp(cmd, "room_create") == 0) {
        const char *game = json_string_value(json_object_get(root, "game"));
        int max_players = (int)json_integer_value(json_object_get(root, "max_players"));
        const char *password = json_string_value(json_object_get(root, "password"));

        if (!game || max_players <= 0)
            max_players = 4;

        jbn_room_t *room = NULL;
        int rc = jbn_mm_create_room(d->mm, game, (uint8_t)max_players, 0,
                                    password, &room);

        char resp[256];
        if (rc == 0 && room) {
            char room_id_hex[41];
            for (int i = 0; i < JBN_ROOM_ID_SIZE; i++)
                snprintf(room_id_hex + i * 2, 3, "%02x", room->room_id[i]);

            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"ok\",\"room_id\":\"%s\"}",
                     seq, room_id_hex);
        } else {
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"error\",\"msg\":\"create failed\"}",
                     seq);
        }
        jbn_ipc_server_send(d->ipc, client_fd, seq, resp);

    } else if (strcmp(cmd, "room_search") == 0) {
        const char *game = json_string_value(json_object_get(root, "game"));
        if (game) {
            jbn_room_search_result_t results[32];
            jbn_mm_search_rooms(d->mm, game, results, 32, 2000);
            char resp[128];
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"ok\",\"searching\":true}",
                     seq);
            jbn_ipc_server_send(d->ipc, client_fd, seq, resp);
        }

    } else if (strcmp(cmd, "room_join") == 0) {
        const char *room_id_hex = json_string_value(json_object_get(root, "room_id"));
        const char *host_ip = json_string_value(json_object_get(root, "host_ip"));
        int host_port = (int)json_integer_value(json_object_get(root, "host_port"));

        char resp[128];
        if (room_id_hex && host_ip && host_port > 0) {
            uint8_t room_id[JBN_ROOM_ID_SIZE];
            for (int i = 0; i < JBN_ROOM_ID_SIZE && room_id_hex[i*2]; i++) {
                unsigned int byte;
                sscanf(room_id_hex + i * 2, "%2x", &byte);
                room_id[i] = (uint8_t)byte;
            }

            struct sockaddr_in addr = {
                .sin_family = AF_INET,
                .sin_port = htons((uint16_t)host_port),
            };
            inet_pton(AF_INET, host_ip, &addr.sin_addr);

            int rc = jbn_mm_join_room(d->mm, room_id, &addr);
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"%s\"}",
                     seq, rc == 0 ? "ok" : "error");
        } else {
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"error\",\"msg\":\"missing params\"}",
                     seq);
        }
        jbn_ipc_server_send(d->ipc, client_fd, seq, resp);

    } else if (strcmp(cmd, "room_leave") == 0) {
        jbn_mm_leave_room(d->mm);
        char resp[64];
        snprintf(resp, sizeof(resp), "{\"seq\":%u,\"status\":\"ok\"}", seq);
        jbn_ipc_server_send(d->ipc, client_fd, seq, resp);

    } else if (strcmp(cmd, "player_count") == 0) {
        const char *game = json_string_value(json_object_get(root, "game"));
        if (game) {
            int est = jbn_mm_estimate_players(d->mm, game);
            char resp[128];
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"ok\",\"count\":%d}",
                     seq, est);
            jbn_ipc_server_send(d->ipc, client_fd, seq, resp);
        }

    } else if (strcmp(cmd, "nat_info") == 0) {
        const jbn_nat_info_t *ni = jbn_nat_info(d->nat);
        char ip_str[INET_ADDRSTRLEN] = "0.0.0.0";
        inet_ntop(AF_INET, &ni->public_addr.sin_addr, ip_str, sizeof(ip_str));

        char ip6_str[INET6_ADDRSTRLEN] = "::";
        if (ni->has_ipv6)
            inet_ntop(AF_INET6, &ni->public_addr6.sin6_addr, ip6_str, sizeof(ip6_str));

        char resp[512];
        snprintf(resp, sizeof(resp),
                 "{\"seq\":%u,\"status\":\"ok\","
                 "\"nat_type\":\"%s\",\"public_ip\":\"%s\",\"public_port\":%d,"
                 "\"has_ipv6\":%s,\"public_ip6\":\"%s\"}",
                 seq, jbn_nat_type_str(ni->type),
                 ip_str, ntohs(ni->public_addr.sin_port),
                 ni->has_ipv6 ? "true" : "false", ip6_str);
        jbn_ipc_server_send(d->ipc, client_fd, seq, resp);

    } else if (strcmp(cmd, "peers") == 0) {
        int count = jbn_transport_peer_count(d->transport);
        char resp[128];
        snprintf(resp, sizeof(resp),
                 "{\"seq\":%u,\"status\":\"ok\",\"peer_count\":%d}",
                 seq, count);
        jbn_ipc_server_send(d->ipc, client_fd, seq, resp);

    } else if (strcmp(cmd, "relay_status") == 0) {
        int sessions = jbn_relay_active_sessions(d->relay);
        int bw = jbn_relay_bandwidth_usage(d->relay);
        char resp[256];
        snprintf(resp, sizeof(resp),
                 "{\"seq\":%u,\"status\":\"ok\","
                 "\"relay_enabled\":%s,"
                 "\"active_sessions\":%d,"
                 "\"bandwidth_bps\":%d}",
                 seq,
                 d->config.relay_enabled ? "true" : "false",
                 sessions, bw);
        jbn_ipc_server_send(d->ipc, client_fd, seq, resp);

    } else if (strcmp(cmd, "games") == 0) {
        jbn_game_stats_t stats[16];
        int count = jbn_mm_active_games(d->mm, stats, 16);

        json_t *arr = json_array();
        for (int i = 0; i < count; i++) {
            json_t *g = json_object();
            json_object_set_new(g, "title_id", json_string(stats[i].title_id));
            json_object_set_new(g, "player_count",
                                json_integer(stats[i].player_count));
            json_object_set_new(g, "room_count",
                                json_integer(stats[i].room_count));
            json_array_append_new(arr, g);
        }

        json_t *resp_obj = json_object();
        json_object_set_new(resp_obj, "seq", json_integer(seq));
        json_object_set_new(resp_obj, "status", json_string("ok"));
        json_object_set_new(resp_obj, "games", arr);
        char *resp = json_dumps(resp_obj, JSON_COMPACT);
        if (resp) {
            jbn_ipc_server_send(d->ipc, client_fd, seq, resp);
            free(resp);
        }
        json_decref(resp_obj);

    } else if (strcmp(cmd, "diag") == 0) {
        const jbn_nat_info_t *ni = jbn_nat_info(d->nat);
        char ip_str[INET_ADDRSTRLEN] = "0.0.0.0";
        inet_ntop(AF_INET, &ni->public_addr.sin_addr, ip_str, sizeof(ip_str));

        json_t *resp_obj = json_object();
        json_object_set_new(resp_obj, "seq", json_integer(seq));
        json_object_set_new(resp_obj, "status", json_string("ok"));
        json_object_set_new(resp_obj, "dht_nodes",
                            json_integer(jbn_dht_good_nodes(d->dht)));
        json_object_set_new(resp_obj, "dht_nodes6",
                            json_integer(jbn_dht_good_nodes6(d->dht)));
        json_object_set_new(resp_obj, "nat_type",
                            json_string(jbn_nat_type_str(ni->type)));
        json_object_set_new(resp_obj, "public_ip", json_string(ip_str));
        json_object_set_new(resp_obj, "public_port",
                            json_integer(ntohs(ni->public_addr.sin_port)));
        json_object_set_new(resp_obj, "transport_peers",
                            json_integer(jbn_transport_peer_count(d->transport)));
        json_object_set_new(resp_obj, "relay_sessions",
                            json_integer(jbn_relay_active_sessions(d->relay)));
        json_object_set_new(resp_obj, "relay_bw",
                            json_integer(jbn_relay_bandwidth_usage(d->relay)));

        char *resp = json_dumps(resp_obj, JSON_COMPACT);
        if (resp) {
            jbn_ipc_server_send(d->ipc, client_fd, seq, resp);
            free(resp);
        }
        json_decref(resp_obj);

    } else if (strcmp(cmd, "config") == 0) {
        const char *action = json_string_value(json_object_get(root, "action"));

        if (action && strcmp(action, "set") == 0) {
            const char *key = json_string_value(json_object_get(root, "key"));
            json_t *val = json_object_get(root, "value");
            if (key && val) {
                if (strcmp(key, "relay_enabled") == 0 && json_is_boolean(val)) {
                    d->config.relay_enabled = json_is_true(val);
                    d->file_config.relay_enabled = d->config.relay_enabled;
                } else if (strcmp(key, "log_level") == 0 && json_is_integer(val)) {
                    int lvl = (int)json_integer_value(val);
                    if (lvl >= 0 && lvl <= 3)
                        d->file_config.log_level = (jbn_config_log_level_t)lvl;
                } else if (strcmp(key, "auto_update") == 0 && json_is_boolean(val)) {
                    d->file_config.auto_update = json_is_true(val);
                    d->config.auto_inject = d->file_config.auto_update;
                }
                jbn_config_file_save(d->path_conf, &d->file_config);
                jbn_config_save(&d->config, d->path_config);
            }
        }

        json_t *resp_obj = json_object();
        json_object_set_new(resp_obj, "seq", json_integer(seq));
        json_object_set_new(resp_obj, "status", json_string("ok"));
        json_object_set_new(resp_obj, "dht_port",
                            json_integer(d->config.dht_port));
        json_object_set_new(resp_obj, "p2p_port",
                            json_integer(d->config.p2p_port));
        json_object_set_new(resp_obj, "nat_port",
                            json_integer(d->config.nat_port));
        json_object_set_new(resp_obj, "relay_enabled",
                            json_boolean(d->config.relay_enabled));
        json_object_set_new(resp_obj, "auto_update",
                            json_boolean(d->file_config.auto_update));
        json_object_set_new(resp_obj, "log_level",
                            json_integer((int)d->file_config.log_level));

        char *resp = json_dumps(resp_obj, JSON_COMPACT);
        if (resp) {
            jbn_ipc_server_send(d->ipc, client_fd, seq, resp);
            free(resp);
        }
        json_decref(resp_obj);

    } else if (strcmp(cmd, "kick") == 0) {
        const char *peer_hex = json_string_value(json_object_get(root, "peer_id"));
        char resp[128];
        if (peer_hex) {
            uint8_t peer_id[JBN_NODE_ID_SIZE];
            for (int i = 0; i < JBN_NODE_ID_SIZE && peer_hex[i*2]; i++) {
                unsigned int byte;
                sscanf(peer_hex + i * 2, "%2x", &byte);
                peer_id[i] = (uint8_t)byte;
            }
            int rc = jbn_mm_kick_peer(d->mm, peer_id);
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"%s\"}",
                     seq, rc == 0 ? "ok" : "error");
        } else {
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"error\",\"msg\":\"missing peer_id\"}",
                     seq);
        }
        jbn_ipc_server_send(d->ipc, client_fd, seq, resp);

    } else if (strcmp(cmd, "voice") == 0) {
        json_t *enabled = json_object_get(root, "enabled");
        char resp[128];
        if (json_is_boolean(enabled)) {
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"ok\",\"voice_enabled\":%s}",
                     seq, json_is_true(enabled) ? "true" : "false");
        } else {
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"ok\",\"voice_enabled\":false}",
                     seq);
        }
        jbn_ipc_server_send(d->ipc, client_fd, seq, resp);

    } else if (strcmp(cmd, "modules_list") == 0 ||
               strcmp(cmd, "module_list") == 0) {
        json_t *arr = json_array();

#ifdef JBN_PLATFORM_HAS_POSIX
        DIR *dir = opendir(d->path_modules);
        if (dir) {
            struct dirent *ent;
            while ((ent = readdir(dir)) != NULL) {
                if (ent->d_name[0] == '.') continue;
                json_t *m = json_object();
                json_object_set_new(m, "filename", json_string(ent->d_name));

                char tid[16] = {0}, ver[16] = {0};
                if (sscanf(ent->d_name, "%15[^_]_v%15[^.]", tid, ver) >= 1) {
                    json_object_set_new(m, "title_id", json_string(tid));
                    json_object_set_new(m, "version",
                                        json_string(ver[0] ? ver : "0.0.0"));
                } else {
                    json_object_set_new(m, "title_id", json_string(ent->d_name));
                    json_object_set_new(m, "version", json_string("0.0.0"));
                }
                json_array_append_new(arr, m);
            }
            closedir(dir);
        }
#endif

        json_t *resp_obj = json_object();
        json_object_set_new(resp_obj, "seq", json_integer(seq));
        json_object_set_new(resp_obj, "status", json_string("ok"));
        json_object_set_new(resp_obj, "modules", arr);
        char *resp = json_dumps(resp_obj, JSON_COMPACT);
        if (resp) {
            jbn_ipc_server_send(d->ipc, client_fd, seq, resp);
            free(resp);
        }
        json_decref(resp_obj);

    } else if (strcmp(cmd, "modules_search") == 0 ||
               strcmp(cmd, "module_search") == 0) {
        const char *tid = json_string_value(json_object_get(root, "title_id"));
        char resp[256];
        if (tid) {
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"ok\","
                     "\"title_id\":\"%s\",\"latest_version\":\"0.0.0\"}",
                     seq, tid);
        } else {
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"error\",\"msg\":\"missing title_id\"}",
                     seq);
        }
        jbn_ipc_server_send(d->ipc, client_fd, seq, resp);

    } else if (strcmp(cmd, "modules_install") == 0 ||
               strcmp(cmd, "module_install") == 0) {
        const char *tid = json_string_value(json_object_get(root, "title_id"));
        char resp[128];
        if (tid) {
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"ok\",\"msg\":\"installing %s\"}",
                     seq, tid);
        } else {
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"error\",\"msg\":\"missing title_id\"}",
                     seq);
        }
        jbn_ipc_server_send(d->ipc, client_fd, seq, resp);

    } else if (strcmp(cmd, "module_remove") == 0) {
        const char *tid = json_string_value(json_object_get(root, "title_id"));
        char resp[128];
        if (tid) {
            char path[768];
            snprintf(path, sizeof(path), "%s/%s.sprx", d->path_modules, tid);
            int rc = remove(path);
            if (rc != 0) {
                snprintf(path, sizeof(path), "%s/%s.so", d->path_modules, tid);
                rc = remove(path);
            }
            if (rc != 0) {
                snprintf(path, sizeof(path), "%s/%s.dll", d->path_modules, tid);
                rc = remove(path);
            }
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"%s\"}",
                     seq, rc == 0 ? "ok" : "error");
        } else {
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"error\",\"msg\":\"missing title_id\"}",
                     seq);
        }
        jbn_ipc_server_send(d->ipc, client_fd, seq, resp);
    }

    json_decref(root);
}

static void resolve_paths(jbn_daemon_t *d)
{
    jbn_config_path(d->path_conf,     sizeof(d->path_conf),     "jbn.conf");
    jbn_config_path(d->path_config,   sizeof(d->path_config),   JBN_CONFIG_NAME);
    jbn_config_path(d->path_identity, sizeof(d->path_identity), JBN_IDENTITY_NAME);
    jbn_config_path(d->path_nodes,    sizeof(d->path_nodes),    JBN_NODES_NAME);
    jbn_config_path(d->path_modules,  sizeof(d->path_modules),  JBN_MODULES_NAME);
    jbn_config_path(d->path_ipc,      sizeof(d->path_ipc),      JBN_IPC_SOCK_NAME);
    jbn_config_path(d->path_log,      sizeof(d->path_log),      JBN_LOG_NAME);
}

/*
 * Apply INI file_config values into the legacy jbn_config_t struct so that
 * subsystems that consume jbn_config_t see the INI-driven values.
 */
static void sync_config_from_file(jbn_daemon_t *d)
{
    const jbn_config_file_t *fc = &d->file_config;

    d->config.dht_port      = fc->dht_port;
    d->config.p2p_port      = fc->enet_port;
    d->config.nat_port      = fc->nat_port;
    d->config.ipv6_enabled  = fc->ipv6_enabled;
    d->config.relay_enabled = fc->relay_enabled;
    d->config.relay_bw_cap  = fc->relay_bw_cap_kbps * 128; /* Kbps -> B/s */
    d->config.auto_inject   = fc->auto_update;
    snprintf(d->config.bootstrap_nodes, sizeof(d->config.bootstrap_nodes),
             "%s", fc->nodes);

    /* Override identity and module paths from INI if non-default */
    jbn_config_path(d->path_identity, sizeof(d->path_identity), fc->key_file);
    jbn_config_path(d->path_modules,  sizeof(d->path_modules),  fc->modules_dir);
    jbn_config_path(d->path_log,      sizeof(d->path_log),      fc->log_file);
}

static void ensure_data_dirs(void)
{
    const char *data = jbn_platform_data_dir();
    jbn_platform_mkdir(data);

    char modules[512];
    jbn_config_path(modules, sizeof(modules), JBN_MODULES_NAME);
    jbn_platform_mkdir(modules);
}

int jbn_daemon_main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    signal(SIGINT, sighandler);
    signal(SIGTERM, sighandler);

    jbn_net_init();

    JBN_LOG_INFO("JBN daemon v%s starting on %s", JBN_VERSION_STRING, JBN_PLATFORM_NAME);

    ensure_data_dirs();

    jbn_daemon_t d;
    memset(&d, 0, sizeof(d));
    resolve_paths(&d);

    /* Load legacy JSON config as baseline, then overlay INI file values */
    jbn_config_load(&d.config, d.path_config);

    if (jbn_config_file_load(d.path_conf, &d.file_config) == 0) {
        JBN_LOG_INFO("Loaded config from %s", d.path_conf);
    } else {
        JBN_LOG_INFO("No jbn.conf found, using defaults (writing template to %s)",
                     d.path_conf);
        d.file_config = jbn_config_file_defaults();
        jbn_config_file_save(d.path_conf, &d.file_config);
    }
    sync_config_from_file(&d);

    if (jbn_identity_load_or_create(&d.identity, d.path_identity) != 0) {
        JBN_LOG_ERROR("Failed to initialize identity");
        return 1;
    }

    char fingerprint[32];
    jbn_identity_fingerprint(d.identity.pubkey, fingerprint, sizeof(fingerprint));
    JBN_LOG_INFO("Node identity: %s", fingerprint);

    /* DHT */
    d.dht = jbn_dht_create(&d.identity, d.config.dht_port);
    if (!d.dht) {
        JBN_LOG_ERROR("Failed to create DHT node");
        return 1;
    }
    if (d.config.ipv6_enabled) {
        jbn_dht_set_ipv6(d.dht, 1);
        JBN_LOG_INFO("IPv6 dual-stack enabled");
    }
    if (jbn_dht_start(d.dht) != 0) {
        JBN_LOG_ERROR("Failed to start DHT on port %d", d.config.dht_port);
        return 1;
    }
    JBN_LOG_INFO("DHT listening on port %d", d.config.dht_port);

    int bootstrapped = jbn_dht_bootstrap(d.dht, d.path_nodes);
    JBN_LOG_INFO("DHT bootstrap: pinged %d nodes", bootstrapped);

    /* NAT */
    d.nat = jbn_nat_create(d.dht, d.config.nat_port);
    if (!d.nat) {
        JBN_LOG_ERROR("Failed to create NAT engine");
        return 1;
    }
    if (d.config.ipv6_enabled)
        jbn_nat_set_ipv6(d.nat, 1);
    if (jbn_nat_start(d.nat) != 0) {
        JBN_LOG_ERROR("Failed to start NAT engine on port %d", d.config.nat_port);
        return 1;
    }
    JBN_LOG_INFO("NAT engine on port %d", d.config.nat_port);

    /* Transport */
    d.transport = jbn_transport_create(d.config.p2p_port, JBN_MAX_ROOM_MEMBERS);
    if (!d.transport || jbn_transport_start(d.transport) != 0) {
        JBN_LOG_ERROR("Failed to start transport on port %d", d.config.p2p_port);
        return 1;
    }
    JBN_LOG_INFO("ENet transport on port %d", d.config.p2p_port);

    /* IPC */
    d.ipc = jbn_ipc_server_create(d.path_ipc, handle_ipc_msg, &d);
    if (!d.ipc) {
        JBN_LOG_ERROR("Failed to create IPC server at %s", d.path_ipc);
        return 1;
    }
    JBN_LOG_INFO("IPC listening at %s", d.path_ipc);

    /* Matchmaking */
    d.mm = jbn_mm_create(d.dht, d.transport);
    if (!d.mm) {
        JBN_LOG_ERROR("Failed to create matchmaking");
        return 1;
    }

    /* Relay */
    d.relay = jbn_relay_create(d.dht, &d.identity, &d.config);
    if (!d.relay) {
        JBN_LOG_WARN("Failed to create relay context (non-fatal)");
    } else if (d.config.relay_enabled) {
        JBN_LOG_INFO("Relay enabled (bw cap: %d B/s)", d.config.relay_bw_cap);
    }

    /* mDNS LAN discovery */
    d.mdns = jbn_mdns_create(d.config.dht_port, d.identity.node_id);
    if (d.mdns) {
        jbn_mdns_browse(d.mdns, on_mdns_peer, &d);
        jbn_mdns_announce(d.mdns);
        d.last_mdns_announce = jbn_platform_time_s();
        JBN_LOG_INFO("mDNS LAN discovery active on port %d", JBN_MDNS_PORT);
    } else {
        JBN_LOG_WARN("mDNS: failed to create context (non-fatal)");
    }

    jbn_nat_discover(d.nat);
    d.last_nat_check = jbn_platform_time_s();

    uint8_t bootstrap_key[20];
    jbn_dht_make_key(bootstrap_key, JBN_DHT_KEY_BOOTSTRAP, NULL, NULL);
    jbn_dht_announce(d.dht, bootstrap_key, d.config.dht_port);

    JBN_LOG_INFO("Daemon ready (data dir: %s)", jbn_platform_data_dir());

    /*
     * Main event loop.
     * Polls: DHT socket(s), NAT socket(s), IPC listener + all IPC client fds.
     */
    while (running) {
        /* Build pollfd array dynamically to include IPC clients + mDNS + IPv6 */
        struct pollfd fds[6 + 8]; /* 6 fixed (4 base + 2 IPv6) + up to 8 IPC clients */
        int nfds = 0;

        int dht_idx = nfds;
        fds[nfds].fd = jbn_dht_fd(d.dht);
        fds[nfds].events = POLLIN;
        nfds++;

        int nat_idx = nfds;
        fds[nfds].fd = jbn_nat_fd(d.nat);
        fds[nfds].events = POLLIN;
        nfds++;

        int ipc_listen_idx = nfds;
        fds[nfds].fd = jbn_ipc_server_fd(d.ipc);
        fds[nfds].events = POLLIN;
        nfds++;

        int mdns_idx = -1;
        if (d.mdns && jbn_mdns_get_fd(d.mdns) >= 0) {
            mdns_idx = nfds;
            fds[nfds].fd = jbn_mdns_get_fd(d.mdns);
            fds[nfds].events = POLLIN;
            nfds++;
        }

        /* IPv6 sockets (only present when ipv6_enabled) */
        int dht6_idx = -1;
        if (jbn_dht_fd6(d.dht) >= 0) {
            dht6_idx = nfds;
            fds[nfds].fd = jbn_dht_fd6(d.dht);
            fds[nfds].events = POLLIN;
            nfds++;
        }

        int nat6_idx = -1;
        if (jbn_nat_fd6(d.nat) >= 0) {
            nat6_idx = nfds;
            fds[nfds].fd = jbn_nat_fd6(d.nat);
            fds[nfds].events = POLLIN;
            nfds++;
        }

        /* Add IPC client fds */
        int ipc_client_fds[8];
        int ipc_client_count = jbn_ipc_server_get_client_fds(d.ipc, ipc_client_fds, 8);
        int ipc_clients_start = nfds;
        for (int i = 0; i < ipc_client_count; i++) {
            fds[nfds].fd = ipc_client_fds[i];
            fds[nfds].events = POLLIN;
            nfds++;
        }

        int ret = poll(fds, nfds, 100);

        if (ret > 0) {
            if (fds[dht_idx].revents & POLLIN)
                jbn_dht_periodic(d.dht, 1);

            if (fds[nat_idx].revents & POLLIN)
                jbn_nat_process(d.nat);

            if (fds[ipc_listen_idx].revents & POLLIN)
                jbn_ipc_server_accept(d.ipc);

            for (int i = 0; i < ipc_client_count; i++) {
                if (fds[ipc_clients_start + i].revents & POLLIN)
                    jbn_ipc_server_process(d.ipc, ipc_client_fds[i]);
            }

            if (mdns_idx >= 0 && (fds[mdns_idx].revents & POLLIN))
                jbn_mdns_tick(d.mdns);

            /* IPv6 sockets: drain via the same periodic/process handlers
             * which internally check both sockets. */
            if (dht6_idx >= 0 && (fds[dht6_idx].revents & POLLIN))
                jbn_dht_periodic(d.dht, 0);

            if (nat6_idx >= 0 && (fds[nat6_idx].revents & POLLIN))
                jbn_nat_process(d.nat);
        }

        /* Tick DHT even when no data arrives */
        jbn_dht_periodic(d.dht, 0);

        /* Tick NAT engine (retransmit punches, handle timeouts) */
        jbn_nat_tick(d.nat);

        /* Process matchmaking (services ENet events) */
        jbn_mm_process(d.mm);

        /* Tick relay (forward data, expire sessions, enforce bw caps) */
        jbn_relay_tick(d.relay);

        /* Periodic tasks */
        uint64_t now = jbn_platform_time_s();

        if (now - d.last_node_save >= 300) {
            jbn_dht_save_nodes(d.dht, d.path_nodes);
            d.last_node_save = now;
        }

        if (now - d.last_nat_check >= JBN_NAT_RECHECK_INTERVAL) {
            jbn_nat_discover(d.nat);
            d.last_nat_check = now;
        }

        if (now - d.last_dht_announce >= JBN_DHT_REANNOUNCE_INTERVAL) {
            jbn_dht_announce(d.dht, bootstrap_key, d.config.dht_port);
            d.last_dht_announce = now;
        }

        if (d.config.relay_enabled && d.relay &&
            now - d.last_relay_announce >= JBN_DHT_REANNOUNCE_INTERVAL) {
            jbn_relay_announce(d.relay);
            d.last_relay_announce = now;
        }

        if (d.mdns && now - d.last_mdns_announce >= JBN_MDNS_REANNOUNCE_S) {
            jbn_mdns_announce(d.mdns);
            d.last_mdns_announce = now;
        }
    }

    JBN_LOG_INFO("Shutting down");

    jbn_dht_save_nodes(d.dht, d.path_nodes);
    jbn_mdns_destroy(d.mdns);
    jbn_relay_destroy(d.relay);
    jbn_mm_destroy(d.mm);
    jbn_ipc_server_destroy(d.ipc);
    jbn_transport_destroy(d.transport);
    jbn_nat_destroy(d.nat);
    jbn_dht_destroy(d.dht);
    jbn_net_cleanup();

    JBN_LOG_INFO("Goodbye");
    return 0;
}
