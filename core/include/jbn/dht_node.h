#ifndef JBN_DHT_NODE_H
#define JBN_DHT_NODE_H

#include <stdint.h>
#include <stddef.h>
#include <netinet/in.h>

#include "jbn/identity.h"

typedef enum jbn_dht_key_type {
    JBN_DHT_KEY_ACTIVE,     /* "jbn:v1:active:<title_id>" */
    JBN_DHT_KEY_ROOMS,      /* "jbn:v1:rooms:<title_id>" */
    JBN_DHT_KEY_ROOM,       /* "jbn:v1:room:<title_id>:<room_id>" */
    JBN_DHT_KEY_MODULE,     /* "jbn:v1:module:<title_id>:<version>" */
    JBN_DHT_KEY_RELAY,      /* "jbn:v1:relay:pool" */
    JBN_DHT_KEY_BOOTSTRAP,  /* "jbn:v1:bootstrap" */
} jbn_dht_key_type_t;

/* Compact room metadata encoded in 20-byte peer ID */
typedef struct jbn_room_meta {
    uint8_t  room_id_prefix[8];
    uint16_t flags;
    uint8_t  cur_players;
    uint8_t  max_players;
    uint16_t region;
    uint16_t mode;
    uint8_t  reserved[4];
} __attribute__((packed)) jbn_room_meta_t;

typedef struct jbn_dht_peer {
    struct sockaddr_storage addr;
    uint8_t                 id[20];
} jbn_dht_peer_t;

typedef void (*jbn_dht_search_cb)(void *ctx,
                                  const uint8_t *info_hash,
                                  const jbn_dht_peer_t *peers,
                                  int num_peers);

typedef struct jbn_dht_node jbn_dht_node_t;

jbn_dht_node_t *jbn_dht_create(const jbn_identity_t *id, int port);
void             jbn_dht_destroy(jbn_dht_node_t *node);

/* Enable IPv6 dual-stack. Must be called before jbn_dht_start(). */
void jbn_dht_set_ipv6(jbn_dht_node_t *node, int enabled);

int  jbn_dht_start(jbn_dht_node_t *node);
void jbn_dht_stop(jbn_dht_node_t *node);

/* Must be called periodically from the event loop */
int  jbn_dht_periodic(jbn_dht_node_t *node, int fd_ready);

/* Returns the DHT socket fd for use with poll/select */
int  jbn_dht_fd(const jbn_dht_node_t *node);

/* Returns the IPv6 DHT socket fd, or -1 if IPv6 is disabled */
int  jbn_dht_fd6(const jbn_dht_node_t *node);

/* Bootstrap from persisted nodes, hardcoded list, and BitTorrent DHT */
int  jbn_dht_bootstrap(jbn_dht_node_t *node, const char *nodes_path);
int  jbn_dht_bootstrap_bittorrent(jbn_dht_node_t *node);

/* Persist routing table */
int  jbn_dht_save_nodes(const jbn_dht_node_t *node, const char *path);

/* Compute info-hash for a JBN namespace key */
void jbn_dht_make_key(uint8_t out[20], jbn_dht_key_type_t type,
                      const char *arg1, const char *arg2);

/* Announce presence at an info-hash */
int  jbn_dht_announce(jbn_dht_node_t *node, const uint8_t info_hash[20],
                      int port);

/* Search for peers at an info-hash */
int  jbn_dht_search(jbn_dht_node_t *node, const uint8_t info_hash[20],
                    jbn_dht_search_cb cb, void *ctx);

/* Ping a node at the given address to add it to the routing table.
 * Used by mDNS LAN discovery to seed DHT with local peers. */
int  jbn_dht_ping_node(jbn_dht_node_t *node,
                       const struct sockaddr *addr, socklen_t addrlen);

/* Get routing table stats */
int  jbn_dht_good_nodes(const jbn_dht_node_t *node);
int  jbn_dht_good_nodes6(const jbn_dht_node_t *node);
int  jbn_dht_total_nodes(const jbn_dht_node_t *node);

/* Get peers from routing table for NAT reflection.
 * Tries to select peers from different /16 subnets.
 * Returns number of peers written to out. */
int  jbn_dht_get_reflect_peers(const jbn_dht_node_t *node,
                                struct sockaddr_in *out, int max);

#endif
