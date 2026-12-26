#ifndef JBN_CONFIG_H
#define JBN_CONFIG_H

#include <stddef.h>

#define JBN_VERSION_MAJOR 0
#define JBN_VERSION_MINOR 1
#define JBN_VERSION_PATCH 0
#define JBN_VERSION_STRING "0.1.0"

#define JBN_DHT_PORT        6881
#define JBN_P2P_PORT        6882
#define JBN_NAT_PORT        6883

/*
 * Paths are resolved at runtime via jbn_platform_data_dir().
 * These filenames are appended to the platform-specific data directory:
 *   PS5:     /data/jbn/
 *   macOS:   ~/Library/Application Support/jbn/
 *   Linux:   ~/.local/share/jbn/
 *   Windows: %APPDATA%/jbn/
 */
#define JBN_IPC_SOCK_NAME   "jbn.sock"
#define JBN_NODES_NAME      "nodes.dat"
#define JBN_IDENTITY_NAME   "identity.key"
#define JBN_MODULES_NAME    "modules"
#define JBN_CONFIG_NAME     "config.json"
#define JBN_LOG_NAME        "jbn.log"

#define JBN_DHT_NAMESPACE   "jbn:v1"
#define JBN_DHT_REANNOUNCE_INTERVAL  900   /* 15 minutes */
#define JBN_NAT_RECHECK_INTERVAL     1800  /* 30 minutes */
#define JBN_NAT_REFLECT_COUNT        5
#define JBN_NAT_PUNCH_ATTEMPTS       10
#define JBN_NAT_PUNCH_INTERVAL_MS    200
#define JBN_NAT_PUNCH_TIMEOUT_MS     5000
#define JBN_NAT_RELAY_BW_CAP         16384 /* 128 Kbps = 16 KB/s */
#define JBN_NAT_RELAY_TIMEOUT_S      14400 /* 4 hours */

#define JBN_HOST_HEARTBEAT_MS        1000
#define JBN_HOST_MISS_THRESHOLD      3
#define JBN_HOST_MIGRATION_THRESHOLD 0.20f /* 20% better score triggers migration */

#define JBN_IPC_MAX_MSG_SIZE         65536
#define JBN_MAX_ROOM_MEMBERS         16
#define JBN_MAX_ROOMS_PER_GAME       256

#define JBN_ENET_MAX_CHANNELS        4
#define JBN_ENET_CHANNEL_CONTROL     0
#define JBN_ENET_CHANNEL_RELIABLE    1
#define JBN_ENET_CHANNEL_UNRELIABLE  2
#define JBN_ENET_CHANNEL_VOICE       3

#define JBN_MDNS_SERVICE  "_jbn._udp.local"

/* IPv6 dual-stack: disabled by default, enabled via config */
#define JBN_IPV6_ENABLED_DEFAULT  0

typedef struct jbn_config {
    int dht_port;
    int p2p_port;
    int nat_port;
    int ipv6_enabled;
    int relay_enabled;
    int relay_bw_cap;
    int auto_inject;
    char bootstrap_nodes[2048];
} jbn_config_t;

int  jbn_config_load(jbn_config_t *cfg, const char *path);
int  jbn_config_save(const jbn_config_t *cfg, const char *path);
void jbn_config_defaults(jbn_config_t *cfg);

/* Build a full path: <data_dir>/<name>. Caller provides buffer. */
void jbn_config_path(char *out, size_t out_len, const char *name);

#endif
