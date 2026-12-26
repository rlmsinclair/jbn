#include "jbn/platform.h"
#include "jbn/config.h"
#include "jbn/identity.h"
#include "jbn/dht_node.h"
#include "jbn/nat.h"
#include "jbn/transport.h"
#include "jbn/ipc.h"
#include "jbn/matchmaking.h"
#include "jbn/relay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <jansson.h>

#ifdef JBN_PLATFORM_HAS_POSIX
#include <unistd.h>
#include <poll.h>
#endif

static volatile int running = 1;

static void sighandler(int sig)
{
    (void)sig;
    running = 0;
}

typedef struct jbn_daemon {
    jbn_config_t       config;
    jbn_identity_t     identity;
    jbn_dht_node_t    *dht;
    jbn_nat_engine_t  *nat;
    jbn_transport_t   *transport;
    jbn_ipc_server_t  *ipc;
    jbn_matchmaking_t *mm;
    jbn_relay_ctx_t   *relay;

    /* Resolved paths */
    char path_config[512];
    char path_identity[512];
    char path_nodes[512];
    char path_modules[512];
    char path_ipc[512];

    uint64_t last_node_save;
    uint64_t last_nat_check;
    uint64_t last_dht_announce;
    uint64_t last_relay_announce;
} jbn_daemon_t;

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
        char resp[512];
        snprintf(resp, sizeof(resp),
                 "{\"seq\":%u,\"status\":\"ok\","
                 "\"dht_nodes\":%d,"
                 "\"nat_type\":\"%s\","
                 "\"version\":\"%s\","
                 "\"platform\":\"%s\"}",
                 seq,
                 jbn_dht_good_nodes(d->dht),
                 jbn_nat_type_str(nat_info->type),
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
        char resp[256];
        snprintf(resp, sizeof(resp),
                 "{\"seq\":%u,\"status\":\"ok\","
                 "\"nat_type\":\"%s\",\"public_ip\":\"%s\",\"public_port\":%d}",
                 seq, jbn_nat_type_str(ni->type),
                 ip_str, ntohs(ni->public_addr.sin_port));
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
    }

    json_decref(root);
}

static void resolve_paths(jbn_daemon_t *d)
{
    jbn_config_path(d->path_config,   sizeof(d->path_config),   JBN_CONFIG_NAME);
    jbn_config_path(d->path_identity, sizeof(d->path_identity), JBN_IDENTITY_NAME);
    jbn_config_path(d->path_nodes,    sizeof(d->path_nodes),    JBN_NODES_NAME);
    jbn_config_path(d->path_modules,  sizeof(d->path_modules),  JBN_MODULES_NAME);
    jbn_config_path(d->path_ipc,      sizeof(d->path_ipc),      JBN_IPC_SOCK_NAME);
}

static void ensure_data_dirs(void)
{
    const char *data = jbn_platform_data_dir();
    jbn_platform_mkdir(data);

    char modules[512];
    jbn_config_path(modules, sizeof(modules), JBN_MODULES_NAME);
    jbn_platform_mkdir(modules);
}

int main(int argc, char *argv[])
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

    jbn_config_load(&d.config, d.path_config);

    if (jbn_identity_load_or_create(&d.identity, d.path_identity) != 0) {
        JBN_LOG_ERROR("Failed to initialize identity");
        return 1;
    }

    char fingerprint[32];
    jbn_identity_fingerprint(d.identity.pubkey, fingerprint, sizeof(fingerprint));
    JBN_LOG_INFO("Node identity: %s", fingerprint);

    /* DHT */
    d.dht = jbn_dht_create(&d.identity, d.config.dht_port);
    if (!d.dht || jbn_dht_start(d.dht) != 0) {
        JBN_LOG_ERROR("Failed to start DHT on port %d", d.config.dht_port);
        return 1;
    }
    JBN_LOG_INFO("DHT listening on port %d", d.config.dht_port);

    int bootstrapped = jbn_dht_bootstrap(d.dht, d.path_nodes);
    JBN_LOG_INFO("DHT bootstrap: pinged %d nodes", bootstrapped);

    /* NAT */
    d.nat = jbn_nat_create(d.dht, d.config.nat_port);
    if (!d.nat || jbn_nat_start(d.nat) != 0) {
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
    d.relay = jbn_relay_create(d.dht, d.transport, d.config.relay_bw_cap);
    if (!d.relay) {
        JBN_LOG_WARN("Failed to create relay context (non-fatal)");
    } else if (d.config.relay_enabled) {
        JBN_LOG_INFO("Relay enabled (bw cap: %d B/s)", d.config.relay_bw_cap);
    }

    jbn_nat_discover(d.nat);
    d.last_nat_check = jbn_platform_time_s();

    uint8_t bootstrap_key[20];
    jbn_dht_make_key(bootstrap_key, JBN_DHT_KEY_BOOTSTRAP, NULL, NULL);
    jbn_dht_announce(d.dht, bootstrap_key, d.config.dht_port);

    JBN_LOG_INFO("Daemon ready (data dir: %s)", jbn_platform_data_dir());

    /*
     * Main event loop.
     * Polls: DHT socket, NAT socket, IPC listener + all IPC client fds.
     */
    while (running) {
        /* Build pollfd array dynamically to include IPC clients */
        struct pollfd fds[3 + 8]; /* 3 fixed + up to 8 IPC clients */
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
    }

    JBN_LOG_INFO("Shutting down");

    jbn_dht_save_nodes(d.dht, d.path_nodes);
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
