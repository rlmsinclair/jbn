#ifndef JBN_TRANSPORT_H
#define JBN_TRANSPORT_H

#include <stdint.h>
#include <stddef.h>
#include <netinet/in.h>

#include "jbn/config.h"

typedef struct jbn_transport jbn_transport_t;

typedef enum jbn_peer_state {
    JBN_PEER_CONNECTING,
    JBN_PEER_CONNECTED,
    JBN_PEER_DISCONNECTING,
    JBN_PEER_DISCONNECTED,
} jbn_peer_state_t;

typedef struct jbn_peer {
    uint32_t          id;
    uint8_t           node_id[20];
    jbn_peer_state_t  state;
    uint32_t          rtt_ms;
    uint64_t          bytes_sent;
    uint64_t          bytes_recv;
    void             *enet_peer;  /* ENetPeer* */
} jbn_peer_t;

typedef enum jbn_transport_event_type {
    JBN_TRANSPORT_CONNECT,
    JBN_TRANSPORT_DISCONNECT,
    JBN_TRANSPORT_RECEIVE,
} jbn_transport_event_type_t;

typedef struct jbn_transport_event {
    jbn_transport_event_type_t type;
    jbn_peer_t                *peer;
    uint8_t                    channel;
    uint8_t                   *data;
    size_t                     data_len;
} jbn_transport_event_t;

jbn_transport_t *jbn_transport_create(int port, int max_peers);
void             jbn_transport_destroy(jbn_transport_t *t);

int  jbn_transport_start(jbn_transport_t *t);
void jbn_transport_stop(jbn_transport_t *t);

/* Service ENet events. timeout_ms=0 for non-blocking. Returns number of events. */
int  jbn_transport_service(jbn_transport_t *t, int timeout_ms,
                           jbn_transport_event_t *events, int max_events);

/* Connect to a peer (after NAT hole punch succeeds) */
jbn_peer_t *jbn_transport_connect(jbn_transport_t *t,
                                  const struct sockaddr_in *addr,
                                  const uint8_t node_id[20]);

/* Disconnect a peer */
void jbn_transport_disconnect(jbn_transport_t *t, jbn_peer_t *peer);

/* Send data on a channel */
int  jbn_transport_send(jbn_transport_t *t, jbn_peer_t *peer,
                        uint8_t channel, const uint8_t *data, size_t len,
                        int reliable);

/* Send to all peers in a room */
int  jbn_transport_broadcast(jbn_transport_t *t,
                             uint8_t channel, const uint8_t *data, size_t len,
                             int reliable);

/* Get peer by ID */
jbn_peer_t *jbn_transport_peer_by_id(jbn_transport_t *t, uint32_t id);

/* Get connected peer count */
int  jbn_transport_peer_count(const jbn_transport_t *t);

/* Get all peers */
int  jbn_transport_get_peers(const jbn_transport_t *t,
                             jbn_peer_t **peers, int max);

/* Disconnect a specific peer by ID */
int  jbn_transport_disconnect_peer(jbn_transport_t *t, uint32_t peer_id);

#endif
