#ifndef JBN_RELAY_H
#define JBN_RELAY_H

/*
 * Relay fallback for symmetric NAT pairs.
 *
 * When hole-punching fails (after JBN_NAT_PUNCH_TIMEOUT_MS), the relay
 * system provides a forwarding path through a volunteer relay node.
 *
 * Flow:
 *   1. Both peers search DHT key SHA1("jbn:v1:relay:pool") for relay nodes.
 *   2. Each sends JBN_MSG_RELAY_CONNECT(sender_id, target_id) to a relay.
 *   3. When the relay has both sides, it sends JBN_MSG_RELAY_ACCEPT to each
 *      with a shared session token.
 *   4. Data flows bidirectionally via JBN_MSG_RELAY_DATA(token, payload).
 *   5. The relay enforces JBN_NAT_RELAY_BW_CAP per session and tears down
 *      sessions after JBN_NAT_RELAY_TIMEOUT_S.
 *
 * A node opts in to relaying via config (relay_enabled = true).
 */

#include <stdint.h>
#include <stddef.h>

#include "jbn/config.h"
#include "jbn/dht_node.h"
#include "jbn/identity.h"
#include "jbn/protocol.h"

/* --- Limits --- */

#define JBN_RELAY_MAX_SESSIONS         32  /* Server: max concurrent sessions */
#define JBN_RELAY_MAX_CLIENTS           8  /* Client: max outbound relay conns */
#define JBN_RELAY_MAX_PACKET         1400  /* Max forwarded payload (MTU-safe) */
#define JBN_RELAY_RECV_QUEUE_SIZE      64  /* Inbound packet ring buffer depth */
#define JBN_RELAY_DHT_CANDIDATES        8  /* Max relay nodes from DHT search */
#define JBN_RELAY_CONNECT_TIMEOUT_MS 10000 /* Wait for ACCEPT before retry */
#define JBN_RELAY_ANNOUNCE_INTERVAL    900 /* Re-announce to DHT (seconds) */
#define JBN_RELAY_BW_REFILL_MS         100 /* Token-bucket refill period */
#define JBN_RELAY_HALF_SESSION_TTL_MS 30000 /* Unpaired half-session expiry */
#define JBN_RELAY_CONNECT_MAX_ATTEMPTS  3  /* CONNECT retries per candidate */

/* --- Types --- */

typedef enum jbn_relay_state {
    JBN_RELAY_STATE_IDLE = 0,
    JBN_RELAY_STATE_SEARCHING,   /* DHT search in progress */
    JBN_RELAY_STATE_CONNECTING,  /* RELAY_CONNECT sent, awaiting ACCEPT */
    JBN_RELAY_STATE_CONNECTED,   /* Session paired, data can flow */
    JBN_RELAY_STATE_FAILED,      /* Relay attempt failed */
} jbn_relay_state_t;

typedef enum jbn_relay_disconnect_reason {
    JBN_RELAY_REASON_NORMAL = 0,
    JBN_RELAY_REASON_TIMEOUT,
    JBN_RELAY_REASON_BANDWIDTH,
    JBN_RELAY_REASON_ERROR,
} jbn_relay_disconnect_reason_t;

/* --- Server-side relay session (hosted by this node) --- */

typedef struct jbn_relay_session {
    int                active;
    uint8_t            token[8];          /* Random session identifier */

    uint8_t            peer_a_id[20];
    struct sockaddr_in peer_a_addr;
    int                peer_a_ready;

    uint8_t            peer_b_id[20];
    struct sockaddr_in peer_b_addr;
    int                peer_b_ready;

    uint64_t           created_ms;
    uint64_t           last_activity_ms;

    /* Token-bucket bandwidth cap (refilled at bw_cap bytes/sec) */
    uint32_t           bw_tokens;
    uint64_t           bw_refill_ms;
    uint64_t           bytes_forwarded;
} jbn_relay_session_t;

/* --- Client-side relay connection (we are reaching a peer via relay) --- */

typedef struct jbn_relay_client {
    int                active;
    jbn_relay_state_t  state;

    uint8_t            target_id[20];     /* Peer we want to reach */
    uint8_t            relay_id[20];      /* Relay node's node_id */
    struct sockaddr_in relay_addr;        /* Relay node's UDP address */
    uint8_t            session_token[8];  /* Assigned by relay on ACCEPT */

    uint64_t           request_ms;        /* When CONNECT was last sent */
    int                attempts;          /* CONNECT retransmit count */
    int                candidate_idx;     /* Which DHT candidate we're trying */
} jbn_relay_client_t;

/* --- Received packet (ring-buffered for jbn_relay_recv) --- */

typedef struct jbn_relay_recv_pkt {
    uint8_t  sender_id[20];
    uint8_t  data[JBN_RELAY_MAX_PACKET];
    uint16_t data_len;
    int      valid;
} jbn_relay_recv_pkt_t;

/* --- Callback for async relay request completion --- */

typedef void (*jbn_relay_request_cb)(void *ctx, int success,
                                     const uint8_t target_id[20]);

/* --- Main relay context --- */

typedef struct jbn_relay {
    jbn_dht_node_t       *dht;
    const jbn_identity_t *identity;
    int                   sock;
    int                   port;           /* Bound port (announced to DHT) */
    int                   server_enabled; /* Relay mode from config */
    uint32_t              bw_cap;         /* Bytes/sec per session */
    uint64_t              session_timeout_ms;

    /* Server-side: sessions we are relaying */
    jbn_relay_session_t   sessions[JBN_RELAY_MAX_SESSIONS];
    int                   session_count;

    /* Client-side: connections through relays */
    jbn_relay_client_t    clients[JBN_RELAY_MAX_CLIENTS];
    int                   client_count;

    /* Client-side: inbound packet queue */
    jbn_relay_recv_pkt_t  recv_queue[JBN_RELAY_RECV_QUEUE_SIZE];
    int                   recv_head;
    int                   recv_tail;

    /* DHT relay node candidates (populated by search callback) */
    struct {
        struct sockaddr_in addr;
        uint8_t            id[20];
    } candidates[JBN_RELAY_DHT_CANDIDATES];
    int                   candidate_count;

    /* Pending async request callback */
    jbn_relay_request_cb  request_cb;
    void                 *request_cb_ctx;

    /* Timing */
    uint64_t              last_announce_ms;
    uint32_t              seq;
} jbn_relay_t;

/* --- API --- */

/*
 * Create a relay context.
 *   dht      - DHT node for announcing / searching relay pool
 *   identity - this node's identity (for sender_id in messages)
 *   cfg      - config (relay_enabled, relay_bw_cap, nat_port)
 *
 * When server_enabled, binds to cfg->nat_port + 1; otherwise ephemeral.
 */
jbn_relay_t *jbn_relay_create(jbn_dht_node_t *dht,
                              const jbn_identity_t *identity,
                              const jbn_config_t *cfg);
void         jbn_relay_destroy(jbn_relay_t *relay);

int  jbn_relay_start(jbn_relay_t *relay);
void jbn_relay_stop(jbn_relay_t *relay);

/* Socket fd for poll/select */
int  jbn_relay_fd(const jbn_relay_t *relay);

/*
 * Announce this node as a voluntary relay to the DHT pool.
 * No-op when server_enabled is false.
 * Call periodically (every JBN_RELAY_ANNOUNCE_INTERVAL seconds).
 */
int  jbn_relay_announce(jbn_relay_t *relay);

/*
 * Request a relay for target_id.
 * Searches DHT for relay nodes, then sends RELAY_CONNECT.
 * Callback fires when the session is established or on failure.
 * Returns 0 to indicate the request was started, -1 on immediate failure.
 */
int  jbn_relay_request(jbn_relay_t *relay,
                       const uint8_t target_id[20],
                       jbn_relay_request_cb cb, void *ctx);

/*
 * Main tick: receive packets, forward (server), queue (client),
 * enforce bandwidth caps, expire sessions.  Call from event loop.
 */
void jbn_relay_tick(jbn_relay_t *relay);

/*
 * Send data through relay to target_id.
 * Returns 0 on success, -1 if no active relay session for target.
 */
int  jbn_relay_send(jbn_relay_t *relay,
                    const uint8_t target_id[20],
                    const uint8_t *data, size_t len);

/*
 * Receive data that arrived via relay.
 * Fills sender_id[20] and writes up to max_len bytes into data.
 * Returns bytes received, or 0 if the queue is empty.
 */
int  jbn_relay_recv(jbn_relay_t *relay,
                    uint8_t sender_id[20],
                    uint8_t *data, size_t max_len);

/* Query whether an active relay path exists to target_id */
int  jbn_relay_has_session(const jbn_relay_t *relay,
                           const uint8_t target_id[20]);

/* Tear down a relay session for target_id */
int  jbn_relay_disconnect(jbn_relay_t *relay,
                          const uint8_t target_id[20]);

/* Get relay state for a given target */
jbn_relay_state_t jbn_relay_peer_state(const jbn_relay_t *relay,
                                       const uint8_t target_id[20]);

/* Number of active relay sessions (server + client) */
int  jbn_relay_active_sessions(const jbn_relay_t *relay);

/* Current aggregate bandwidth usage in bytes/sec across all sessions */
int  jbn_relay_bandwidth_usage(const jbn_relay_t *relay);

#endif
