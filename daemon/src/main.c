#include "jbn/config.h"
#include "jbn/identity.h"
#include "jbn/dht_node.h"
#include "jbn/nat.h"
#include "jbn/transport.h"
#include "jbn/ipc.h"
#include "jbn/matchmaking.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/stat.h>
#include <poll.h>
#include <time.h>
#include <jansson.h>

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

    time_t             last_node_save;
    time_t             last_nat_check;
    time_t             last_dht_announce;
} jbn_daemon_t;

static void log_msg(const char *fmt, ...)
{
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char timebuf[32];
    strftime(timebuf, sizeof(timebuf), "%H:%M:%S", tm);

    fprintf(stderr, "[jbn %s] ", timebuf);

    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);

    fprintf(stderr, "\n");
}

static void handle_ipc_msg(void *ctx, int client_fd, const jbn_ipc_msg_t *msg)
{
    jbn_daemon_t *d = ctx;

    json_error_t err;
    json_t *root = json_loads(msg->json, 0, &err);
    if (!root) {
        log_msg("IPC: invalid JSON from fd %d", client_fd);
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
                 "\"version\":\"%s\"}",
                 seq,
                 jbn_dht_good_nodes(d->dht),
                 jbn_nat_type_str(nat_info->type),
                 JBN_VERSION_STRING);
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
            /* Results come asynchronously — for now, return an empty list
             * and push results via events as they arrive */
            char resp[128];
            snprintf(resp, sizeof(resp),
                     "{\"seq\":%u,\"status\":\"ok\",\"searching\":true}",
                     seq);
            jbn_ipc_server_send(d->ipc, client_fd, seq, resp);
        }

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
    }

    json_decref(root);
}

static int ensure_data_dir(void)
{
    mkdir(JBN_DATA_DIR, 0755);
    mkdir(JBN_MODULES_DIR, 0755);
    return 0;
}

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    signal(SIGINT, sighandler);
    signal(SIGTERM, sighandler);

    log_msg("JBN daemon v%s starting", JBN_VERSION_STRING);

    ensure_data_dir();

    /* Load config */
    jbn_daemon_t d;
    memset(&d, 0, sizeof(d));
    jbn_config_load(&d.config, JBN_CONFIG_PATH);

    /* Load or create identity */
    if (jbn_identity_load_or_create(&d.identity, JBN_IDENTITY_PATH) != 0) {
        log_msg("Failed to initialize identity");
        return 1;
    }

    char fingerprint[32];
    jbn_identity_fingerprint(d.identity.pubkey, fingerprint, sizeof(fingerprint));
    log_msg("Node identity: %s", fingerprint);

    /* Initialize DHT */
    d.dht = jbn_dht_create(&d.identity, d.config.dht_port);
    if (!d.dht || jbn_dht_start(d.dht) != 0) {
        log_msg("Failed to start DHT on port %d", d.config.dht_port);
        return 1;
    }
    log_msg("DHT listening on port %d", d.config.dht_port);

    /* Bootstrap DHT */
    int bootstrapped = jbn_dht_bootstrap(d.dht, JBN_NODES_PATH);
    log_msg("DHT bootstrap: pinged %d nodes", bootstrapped);

    /* Initialize NAT engine */
    d.nat = jbn_nat_create(d.dht, d.config.nat_port);
    if (!d.nat || jbn_nat_start(d.nat) != 0) {
        log_msg("Failed to start NAT engine on port %d", d.config.nat_port);
        return 1;
    }
    log_msg("NAT engine listening on port %d", d.config.nat_port);

    /* Initialize transport */
    d.transport = jbn_transport_create(d.config.p2p_port, JBN_MAX_ROOM_MEMBERS);
    if (!d.transport || jbn_transport_start(d.transport) != 0) {
        log_msg("Failed to start transport on port %d", d.config.p2p_port);
        return 1;
    }
    log_msg("ENet transport on port %d", d.config.p2p_port);

    /* Initialize IPC server */
    d.ipc = jbn_ipc_server_create(JBN_IPC_SOCK_PATH, handle_ipc_msg, &d);
    if (!d.ipc) {
        log_msg("Failed to create IPC server at %s", JBN_IPC_SOCK_PATH);
        return 1;
    }
    log_msg("IPC listening at %s", JBN_IPC_SOCK_PATH);

    /* Initialize matchmaking */
    d.mm = jbn_mm_create(d.dht, d.transport);
    if (!d.mm) {
        log_msg("Failed to create matchmaking");
        return 1;
    }

    /* Start NAT discovery */
    jbn_nat_discover(d.nat);
    d.last_nat_check = time(NULL);

    /* Announce to bootstrap hash */
    uint8_t bootstrap_key[20];
    jbn_dht_make_key(bootstrap_key, JBN_DHT_KEY_BOOTSTRAP, NULL, NULL);
    jbn_dht_announce(d.dht, bootstrap_key, d.config.dht_port);

    log_msg("Daemon ready");

    /* Main event loop */
    while (running) {
        struct pollfd fds[3];
        int nfds = 0;

        fds[nfds].fd = jbn_dht_fd(d.dht);
        fds[nfds].events = POLLIN;
        nfds++;

        fds[nfds].fd = jbn_nat_fd(d.nat);
        fds[nfds].events = POLLIN;
        nfds++;

        fds[nfds].fd = jbn_ipc_server_fd(d.ipc);
        fds[nfds].events = POLLIN;
        nfds++;

        int ret = poll(fds, nfds, 1000);

        if (ret > 0) {
            /* DHT */
            if (fds[0].revents & POLLIN)
                jbn_dht_periodic(d.dht, 1);

            /* NAT */
            if (fds[1].revents & POLLIN)
                jbn_nat_process(d.nat);

            /* IPC accept + per-client reads */
            if (fds[2].revents & POLLIN)
                jbn_ipc_server_accept(d.ipc);
        }

        /* Tick DHT even when no data */
        jbn_dht_periodic(d.dht, 0);

        /* Process matchmaking */
        jbn_mm_process(d.mm);

        /* Periodic tasks */
        time_t now = time(NULL);

        if (now - d.last_node_save >= 300) {
            jbn_dht_save_nodes(d.dht, JBN_NODES_PATH);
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
    }

    log_msg("Shutting down");

    jbn_dht_save_nodes(d.dht, JBN_NODES_PATH);
    jbn_mm_destroy(d.mm);
    jbn_ipc_server_destroy(d.ipc);
    jbn_transport_destroy(d.transport);
    jbn_nat_destroy(d.nat);
    jbn_dht_destroy(d.dht);

    log_msg("Goodbye");
    return 0;
}
