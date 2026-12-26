#ifndef JBN_MDNS_H
#define JBN_MDNS_H

/*
 * mDNS LAN discovery for zero-config peer finding.
 *
 * Announces and browses for "_jbn._udp.local" services on the local
 * network using raw UDP multicast to 224.0.0.251:5353.  No external
 * library required -- minimal DNS packet encoding/decoding is built in.
 *
 * Used during bootstrap when no persisted DHT nodes are available.
 * When a peer is discovered, its address can be fed to jbn_dht_ping_node()
 * to seed the routing table.
 */

#include <stdint.h>
#include <stddef.h>

#include "jbn/platform.h"
#include "jbn/identity.h"

/* mDNS multicast group and port (RFC 6762) */
#define JBN_MDNS_MCAST_ADDR    "224.0.0.251"
#define JBN_MDNS_PORT          5353

/* How often to re-announce (seconds) */
#define JBN_MDNS_REANNOUNCE_S  300

/* Maximum peers tracked in the seen-peers cache */
#define JBN_MDNS_MAX_PEERS     32

/* Discovered LAN peer */
typedef struct jbn_mdns_peer {
    uint8_t            node_id[JBN_NODE_ID_SIZE];
    struct sockaddr_in addr;       /* Source IP, port set to dht_port */
    uint16_t           dht_port;
} jbn_mdns_peer_t;

/* Callback fired for each newly discovered peer */
typedef void (*jbn_mdns_browse_cb)(void *ctx, const jbn_mdns_peer_t *peer);

typedef struct jbn_mdns jbn_mdns_t;

/*
 * Create an mDNS context.
 *   dht_port  - local DHT listen port (published in TXT record)
 *   node_id   - 20-byte node identity  (published in TXT record)
 *
 * Opens a UDP socket bound to 0.0.0.0:5353 and joins the mDNS
 * multicast group.  Returns NULL on failure.
 */
jbn_mdns_t *jbn_mdns_create(int dht_port, const uint8_t node_id[JBN_NODE_ID_SIZE]);
void        jbn_mdns_destroy(jbn_mdns_t *m);

/*
 * Send an mDNS announcement (unsolicited response).
 * Publishes PTR, SRV, TXT and A records for this node.
 */
int jbn_mdns_announce(jbn_mdns_t *m);

/*
 * Start browsing for peers.
 * Registers a callback and sends a PTR query for _jbn._udp.local.
 * The callback fires from jbn_mdns_tick() each time a new peer is seen.
 */
int jbn_mdns_browse(jbn_mdns_t *m, jbn_mdns_browse_cb cb, void *ctx);

/*
 * Process incoming mDNS packets.
 * Call when jbn_mdns_get_fd() is readable (POLLIN).
 * Parses responses and fires the browse callback; also replies to
 * incoming queries for our service.
 */
int jbn_mdns_tick(jbn_mdns_t *m);

/* Return the socket fd for poll/select integration */
int jbn_mdns_get_fd(const jbn_mdns_t *m);

#endif
