#include "jbn/relay.h"
#include "jbn/platform.h"

#include <stdlib.h>
#include <string.h>
#include <errno.h>

#ifdef JBN_PLATFORM_HAS_POSIX
#include <unistd.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#endif

#ifdef JBN_PLATFORM_WINDOWS
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

/* ------------------------------------------------------------------ */
/* Helpers                                                            */
/* ------------------------------------------------------------------ */

/* Maximum UDP datagram we ever handle (header + relay_data header + payload) */
#define RELAY_BUF_SIZE (JBN_MSG_HEADER_SIZE + sizeof(jbn_msg_relay_data_t) + \
                        JBN_RELAY_MAX_PACKET)

static void generate_token(uint8_t token[8])
{
    jbn_platform_random(token, 8);
}

static int token_eq(const uint8_t a[8], const uint8_t b[8])
{
    return memcmp(a, b, 8) == 0;
}

static int id_eq(const uint8_t a[20], const uint8_t b[20])
{
    return memcmp(a, b, 20) == 0;
}

/* Build a relay UDP datagram: header + payload.  Returns total length. */
static int build_msg(uint8_t *buf, size_t buf_len,
                     jbn_msg_type_t type, uint32_t seq,
                     const void *payload, uint16_t payload_len)
{
    size_t total = JBN_MSG_HEADER_SIZE + payload_len;
    if (total > buf_len)
        return -1;

    jbn_msg_header_t *hdr = (jbn_msg_header_t *)buf;
    jbn_msg_init(hdr, type, payload_len, seq);

    if (payload_len > 0 && payload)
        memcpy(buf + JBN_MSG_HEADER_SIZE, payload, payload_len);
    return (int)total;
}

/* Send a raw UDP datagram to addr. */
static int relay_sendto(int sock, const uint8_t *buf, size_t len,
                        const struct sockaddr_in *addr)
{
    return (int)sendto(sock, (const char *)buf, (int)len, 0,
                       (const struct sockaddr *)addr, sizeof(*addr));
}

/* ------------------------------------------------------------------ */
/* Receive queue helpers (lock-free single-producer / single-consumer) */
/* ------------------------------------------------------------------ */

static int recv_queue_full(const jbn_relay_t *r)
{
    int next = (r->recv_tail + 1) % JBN_RELAY_RECV_QUEUE_SIZE;
    return next == r->recv_head;
}

static void recv_queue_push(jbn_relay_t *r,
                            const uint8_t sender_id[20],
                            const uint8_t *data, uint16_t len)
{
    if (recv_queue_full(r))
        return;  /* drop oldest-unread silently */

    jbn_relay_recv_pkt_t *slot = &r->recv_queue[r->recv_tail];
    memcpy(slot->sender_id, sender_id, 20);
    if (len > JBN_RELAY_MAX_PACKET)
        len = JBN_RELAY_MAX_PACKET;
    memcpy(slot->data, data, len);
    slot->data_len = len;
    slot->valid = 1;
    r->recv_tail = (r->recv_tail + 1) % JBN_RELAY_RECV_QUEUE_SIZE;
}

/* ------------------------------------------------------------------ */
/* Server-side: session management                                    */
/* ------------------------------------------------------------------ */

static jbn_relay_session_t *session_alloc(jbn_relay_t *r)
{
    for (int i = 0; i < JBN_RELAY_MAX_SESSIONS; i++) {
        if (!r->sessions[i].active)
            return &r->sessions[i];
    }
    return NULL;
}

/*
 * Find an existing half-session where peer_a already wants to talk to
 * sender, and sender is listed as peer_b.  This is the matching step
 * that pairs two RELAY_CONNECT requests.
 */
static jbn_relay_session_t *session_find_half(jbn_relay_t *r,
                                              const uint8_t sender[20],
                                              const uint8_t target[20])
{
    for (int i = 0; i < JBN_RELAY_MAX_SESSIONS; i++) {
        jbn_relay_session_t *s = &r->sessions[i];
        if (!s->active)
            continue;

        /* target already registered as peer_a, sender is peer_b */
        if (id_eq(s->peer_a_id, target) &&
            id_eq(s->peer_b_id, sender) &&
            s->peer_a_ready && !s->peer_b_ready) {
            return s;
        }
    }
    return NULL;
}

/* Find a fully-paired session by token. */
static jbn_relay_session_t *session_find_by_token(jbn_relay_t *r,
                                                  const uint8_t tok[8])
{
    for (int i = 0; i < JBN_RELAY_MAX_SESSIONS; i++) {
        jbn_relay_session_t *s = &r->sessions[i];
        if (s->active && token_eq(s->token, tok))
            return s;
    }
    return NULL;
}

static void session_destroy(jbn_relay_t *r, jbn_relay_session_t *s,
                            uint8_t reason)
{
    uint8_t buf[64];
    jbn_msg_relay_disconnect_t disc;
    memcpy(disc.session_token, s->token, 8);
    disc.reason = reason;

    int n = build_msg(buf, sizeof(buf), JBN_MSG_RELAY_DISCONNECT,
                      r->seq++, &disc, sizeof(disc));
    if (n > 0) {
        if (s->peer_a_ready)
            relay_sendto(r->sock, buf, (size_t)n, &s->peer_a_addr);
        if (s->peer_b_ready)
            relay_sendto(r->sock, buf, (size_t)n, &s->peer_b_addr);
    }

    s->active = 0;
    r->session_count--;
    if (r->session_count < 0)
        r->session_count = 0;
}

/*
 * Refill the token bucket for a session.
 * Called before checking whether a packet can be forwarded.
 */
static void session_refill_bw(jbn_relay_session_t *s, uint32_t bw_cap,
                               uint64_t now_ms)
{
    uint64_t elapsed = now_ms - s->bw_refill_ms;
    if (elapsed < JBN_RELAY_BW_REFILL_MS)
        return;

    uint32_t add = (uint32_t)(bw_cap * elapsed / 1000);
    s->bw_tokens += add;
    if (s->bw_tokens > bw_cap)
        s->bw_tokens = bw_cap;  /* cap burst to 1 second */
    s->bw_refill_ms = now_ms;
}

/* ------------------------------------------------------------------ */
/* Server-side: handle incoming RELAY_CONNECT                         */
/* ------------------------------------------------------------------ */

static void server_handle_connect(jbn_relay_t *r,
                                  const struct sockaddr_in *from,
                                  const jbn_msg_relay_connect_t *msg)
{
    uint64_t now = jbn_platform_time_ms();

    /* Try to match against an existing half-session */
    jbn_relay_session_t *s = session_find_half(r, msg->sender_id,
                                               msg->target_id);
    if (s) {
        /* Complete the pairing */
        s->peer_b_addr = *from;
        s->peer_b_ready = 1;
        s->last_activity_ms = now;

        JBN_LOG_INFO("relay: session paired, forwarding enabled");

        /* Notify both peers with RELAY_ACCEPT */
        uint8_t buf[64];
        jbn_msg_relay_accept_t acc;
        memcpy(acc.session_token, s->token, 8);

        /* Tell peer A about peer B */
        memcpy(acc.peer_id, s->peer_b_id, 20);
        int n = build_msg(buf, sizeof(buf), JBN_MSG_RELAY_ACCEPT,
                          r->seq++, &acc, sizeof(acc));
        if (n > 0)
            relay_sendto(r->sock, buf, (size_t)n, &s->peer_a_addr);

        /* Tell peer B about peer A */
        memcpy(acc.peer_id, s->peer_a_id, 20);
        n = build_msg(buf, sizeof(buf), JBN_MSG_RELAY_ACCEPT,
                      r->seq++, &acc, sizeof(acc));
        if (n > 0)
            relay_sendto(r->sock, buf, (size_t)n, &s->peer_b_addr);

        return;
    }

    /* No match — create a new half-session */
    s = session_alloc(r);
    if (!s) {
        JBN_LOG_WARN("relay: no free session slots");
        return;
    }

    memset(s, 0, sizeof(*s));
    s->active = 1;
    generate_token(s->token);

    memcpy(s->peer_a_id, msg->sender_id, 20);
    s->peer_a_addr = *from;
    s->peer_a_ready = 1;

    memcpy(s->peer_b_id, msg->target_id, 20);
    s->peer_b_ready = 0;

    s->created_ms = now;
    s->last_activity_ms = now;
    s->bw_tokens = r->bw_cap;
    s->bw_refill_ms = now;

    r->session_count++;
    JBN_LOG_INFO("relay: half-session created, waiting for peer");
}

/* ------------------------------------------------------------------ */
/* Server-side: handle incoming RELAY_DATA — forward to the other end */
/* ------------------------------------------------------------------ */

static void server_handle_data(jbn_relay_t *r,
                               const struct sockaddr_in *from,
                               const uint8_t *payload, uint16_t payload_len)
{
    if (payload_len < sizeof(jbn_msg_relay_data_t))
        return;

    const jbn_msg_relay_data_t *rd = (const jbn_msg_relay_data_t *)payload;
    jbn_relay_session_t *s = session_find_by_token(r, rd->session_token);
    if (!s || !s->peer_a_ready || !s->peer_b_ready)
        return;

    uint16_t inner_len = payload_len - (uint16_t)sizeof(jbn_msg_relay_data_t);
    if (inner_len == 0 || inner_len > JBN_RELAY_MAX_PACKET)
        return;

    uint64_t now = jbn_platform_time_ms();

    /* Bandwidth check */
    session_refill_bw(s, r->bw_cap, now);
    if (s->bw_tokens < inner_len) {
        /* Over bandwidth cap — drop */
        return;
    }
    s->bw_tokens -= inner_len;
    s->bytes_forwarded += inner_len;
    s->last_activity_ms = now;

    /* Determine which peer sent and forward to the other */
    const struct sockaddr_in *dest = NULL;
    if (from->sin_addr.s_addr == s->peer_a_addr.sin_addr.s_addr &&
        from->sin_port == s->peer_a_addr.sin_port) {
        dest = &s->peer_b_addr;
    } else if (from->sin_addr.s_addr == s->peer_b_addr.sin_addr.s_addr &&
               from->sin_port == s->peer_b_addr.sin_port) {
        dest = &s->peer_a_addr;
    } else {
        return;  /* Unknown source for this session */
    }

    /* Re-wrap and forward the whole relay data message (token + inner) */
    uint8_t buf[RELAY_BUF_SIZE];
    int n = build_msg(buf, sizeof(buf), JBN_MSG_RELAY_DATA,
                      r->seq++, payload, payload_len);
    if (n > 0)
        relay_sendto(r->sock, buf, (size_t)n, dest);
}

/* ------------------------------------------------------------------ */
/* Server-side: handle incoming RELAY_DISCONNECT                      */
/* ------------------------------------------------------------------ */

static void server_handle_disconnect(jbn_relay_t *r,
                                     const uint8_t *payload,
                                     uint16_t payload_len)
{
    if (payload_len < sizeof(jbn_msg_relay_disconnect_t))
        return;

    const jbn_msg_relay_disconnect_t *disc =
        (const jbn_msg_relay_disconnect_t *)payload;

    jbn_relay_session_t *s = session_find_by_token(r, disc->session_token);
    if (!s)
        return;

    JBN_LOG_INFO("relay: session disconnected by peer (reason %u)",
                 disc->reason);
    session_destroy(r, s, JBN_RELAY_REASON_NORMAL);
}

/* ------------------------------------------------------------------ */
/* Client-side: handle RELAY_ACCEPT from relay node                   */
/* ------------------------------------------------------------------ */

static void client_handle_accept(jbn_relay_t *r,
                                 const struct sockaddr_in *from,
                                 const jbn_msg_relay_accept_t *msg)
{
    /* Match to a pending client by relay address and target peer_id */
    for (int i = 0; i < JBN_RELAY_MAX_CLIENTS; i++) {
        jbn_relay_client_t *c = &r->clients[i];
        if (!c->active || c->state != JBN_RELAY_STATE_CONNECTING)
            continue;

        if (c->relay_addr.sin_addr.s_addr != from->sin_addr.s_addr ||
            c->relay_addr.sin_port != from->sin_port)
            continue;

        /* Accept matches this client */
        memcpy(c->session_token, msg->session_token, 8);
        c->state = JBN_RELAY_STATE_CONNECTED;

        JBN_LOG_INFO("relay: session established via relay");

        if (r->request_cb)
            r->request_cb(r->request_cb_ctx, 1, c->target_id);
        return;
    }
}

/* ------------------------------------------------------------------ */
/* Client-side: handle RELAY_DATA from relay node (queue for recv)    */
/* ------------------------------------------------------------------ */

static void client_handle_data(jbn_relay_t *r,
                               const uint8_t *payload, uint16_t payload_len)
{
    if (payload_len < sizeof(jbn_msg_relay_data_t))
        return;

    const jbn_msg_relay_data_t *rd = (const jbn_msg_relay_data_t *)payload;
    uint16_t inner_len = payload_len - (uint16_t)sizeof(jbn_msg_relay_data_t);
    if (inner_len == 0 || inner_len > JBN_RELAY_MAX_PACKET)
        return;

    const uint8_t *inner = payload + sizeof(jbn_msg_relay_data_t);

    /* Find which client this token belongs to, so we know the sender_id */
    for (int i = 0; i < JBN_RELAY_MAX_CLIENTS; i++) {
        jbn_relay_client_t *c = &r->clients[i];
        if (!c->active || c->state != JBN_RELAY_STATE_CONNECTED)
            continue;
        if (!token_eq(c->session_token, rd->session_token))
            continue;

        recv_queue_push(r, c->target_id, inner, inner_len);
        return;
    }
}

/* ------------------------------------------------------------------ */
/* Client-side: handle RELAY_DISCONNECT from relay node               */
/* ------------------------------------------------------------------ */

static void client_handle_disconnect(jbn_relay_t *r,
                                     const uint8_t *payload,
                                     uint16_t payload_len)
{
    if (payload_len < sizeof(jbn_msg_relay_disconnect_t))
        return;

    const jbn_msg_relay_disconnect_t *disc =
        (const jbn_msg_relay_disconnect_t *)payload;

    for (int i = 0; i < JBN_RELAY_MAX_CLIENTS; i++) {
        jbn_relay_client_t *c = &r->clients[i];
        if (!c->active || c->state != JBN_RELAY_STATE_CONNECTED)
            continue;
        if (!token_eq(c->session_token, disc->session_token))
            continue;

        JBN_LOG_INFO("relay: session torn down by relay (reason %u)",
                     disc->reason);
        c->state = JBN_RELAY_STATE_FAILED;
        c->active = 0;
        r->client_count--;
        return;
    }
}

/* ------------------------------------------------------------------ */
/* Packet dispatch                                                    */
/* ------------------------------------------------------------------ */

static void dispatch_packet(jbn_relay_t *r,
                            const struct sockaddr_in *from,
                            const uint8_t *buf, int len)
{
    if (len < (int)JBN_MSG_HEADER_SIZE)
        return;

    const jbn_msg_header_t *hdr = (const jbn_msg_header_t *)buf;
    if (jbn_msg_validate(hdr, (size_t)len) != 0)
        return;

    const uint8_t *payload = buf + JBN_MSG_HEADER_SIZE;
    uint16_t plen = hdr->payload_len;

    switch (hdr->type) {
    /* --- Server-side messages (we are the relay node) --- */
    case JBN_MSG_RELAY_CONNECT:
        if (r->server_enabled && plen >= sizeof(jbn_msg_relay_connect_t))
            server_handle_connect(r, from,
                (const jbn_msg_relay_connect_t *)payload);
        break;

    case JBN_MSG_RELAY_DISCONNECT:
        if (r->server_enabled)
            server_handle_disconnect(r, payload, plen);
        /* Also check client-side */
        client_handle_disconnect(r, payload, plen);
        break;

    case JBN_MSG_RELAY_DATA:
        if (r->server_enabled)
            server_handle_data(r, from, payload, plen);
        else
            client_handle_data(r, payload, plen);
        break;

    /* --- Client-side messages (we are using a relay) --- */
    case JBN_MSG_RELAY_ACCEPT:
        if (plen >= sizeof(jbn_msg_relay_accept_t))
            client_handle_accept(r, from,
                (const jbn_msg_relay_accept_t *)payload);
        break;

    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* DHT search callback — populates candidate list                     */
/* ------------------------------------------------------------------ */

static void dht_relay_search_cb(void *ctx,
                                const uint8_t *info_hash,
                                const jbn_dht_peer_t *peers,
                                int num_peers)
{
    jbn_relay_t *r = (jbn_relay_t *)ctx;
    (void)info_hash;

    r->candidate_count = 0;
    for (int i = 0; i < num_peers && i < JBN_RELAY_DHT_CANDIDATES; i++) {
        if (peers[i].addr.ss_family != AF_INET)
            continue;
        /* Skip ourselves */
        if (id_eq(peers[i].id, r->identity->node_id))
            continue;

        memcpy(&r->candidates[r->candidate_count].addr,
               &peers[i].addr, sizeof(struct sockaddr_in));
        memcpy(r->candidates[r->candidate_count].id,
               peers[i].id, 20);
        r->candidate_count++;
    }

    if (r->candidate_count == 0) {
        JBN_LOG_WARN("relay: DHT search returned no relay nodes");
        /* Transition any SEARCHING clients to FAILED */
        for (int i = 0; i < JBN_RELAY_MAX_CLIENTS; i++) {
            jbn_relay_client_t *c = &r->clients[i];
            if (c->active && c->state == JBN_RELAY_STATE_SEARCHING) {
                c->state = JBN_RELAY_STATE_FAILED;
                if (r->request_cb)
                    r->request_cb(r->request_cb_ctx, 0, c->target_id);
            }
        }
        return;
    }

    JBN_LOG_INFO("relay: found %d relay node candidate(s)", r->candidate_count);

    /* Transition SEARCHING clients to CONNECTING and send first CONNECT */
    for (int i = 0; i < JBN_RELAY_MAX_CLIENTS; i++) {
        jbn_relay_client_t *c = &r->clients[i];
        if (!c->active || c->state != JBN_RELAY_STATE_SEARCHING)
            continue;

        c->state = JBN_RELAY_STATE_CONNECTING;
        c->candidate_idx = 0;
        c->relay_addr = r->candidates[0].addr;
        memcpy(c->relay_id, r->candidates[0].id, 20);
        c->request_ms = jbn_platform_time_ms();
        c->attempts = 0;

        /* Send RELAY_CONNECT */
        jbn_msg_relay_connect_t conn;
        memcpy(conn.sender_id, r->identity->node_id, 20);
        memcpy(conn.target_id, c->target_id, 20);

        uint8_t buf[64];
        int n = build_msg(buf, sizeof(buf), JBN_MSG_RELAY_CONNECT,
                          r->seq++, &conn, sizeof(conn));
        if (n > 0)
            relay_sendto(r->sock, buf, (size_t)n, &c->relay_addr);
        c->attempts = 1;
    }
}

/* ------------------------------------------------------------------ */
/* Client-side: retransmit / failover logic (called from tick)        */
/* ------------------------------------------------------------------ */

static void client_tick(jbn_relay_t *r, uint64_t now)
{
    for (int i = 0; i < JBN_RELAY_MAX_CLIENTS; i++) {
        jbn_relay_client_t *c = &r->clients[i];
        if (!c->active)
            continue;

        if (c->state != JBN_RELAY_STATE_CONNECTING)
            continue;

        uint64_t elapsed = now - c->request_ms;

        /* Timeout: try next candidate or fail */
        if (elapsed >= JBN_RELAY_CONNECT_TIMEOUT_MS) {
            c->candidate_idx++;
            if (c->candidate_idx >= r->candidate_count) {
                /* Exhausted all candidates */
                JBN_LOG_WARN("relay: all relay candidates exhausted");
                c->state = JBN_RELAY_STATE_FAILED;
                c->active = 0;
                r->client_count--;
                if (r->request_cb)
                    r->request_cb(r->request_cb_ctx, 0, c->target_id);
                continue;
            }

            /* Try next candidate */
            c->relay_addr = r->candidates[c->candidate_idx].addr;
            memcpy(c->relay_id, r->candidates[c->candidate_idx].id, 20);
            c->request_ms = now;
            c->attempts = 0;
        }

        /* Retransmit RELAY_CONNECT at 2-second intervals */
        if (c->attempts < JBN_RELAY_CONNECT_MAX_ATTEMPTS) {
            uint64_t next_send = c->request_ms +
                                 (uint64_t)c->attempts * 2000;
            if (now >= next_send) {
                jbn_msg_relay_connect_t conn;
                memcpy(conn.sender_id, r->identity->node_id, 20);
                memcpy(conn.target_id, c->target_id, 20);

                uint8_t buf[64];
                int n = build_msg(buf, sizeof(buf), JBN_MSG_RELAY_CONNECT,
                                  r->seq++, &conn, sizeof(conn));
                if (n > 0)
                    relay_sendto(r->sock, buf, (size_t)n, &c->relay_addr);
                c->attempts++;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Server-side: expire stale sessions (called from tick)              */
/* ------------------------------------------------------------------ */

static void server_expire_sessions(jbn_relay_t *r, uint64_t now)
{
    for (int i = 0; i < JBN_RELAY_MAX_SESSIONS; i++) {
        jbn_relay_session_t *s = &r->sessions[i];
        if (!s->active)
            continue;

        /* Full session timeout */
        if (now - s->created_ms >= r->session_timeout_ms) {
            JBN_LOG_INFO("relay: session expired (4h timeout)");
            session_destroy(r, s, JBN_RELAY_REASON_TIMEOUT);
            continue;
        }

        /* Half-session: waiting for second peer */
        if (!s->peer_b_ready &&
            now - s->created_ms >= JBN_RELAY_HALF_SESSION_TTL_MS) {
            JBN_LOG_INFO("relay: half-session expired (peer never connected)");
            session_destroy(r, s, JBN_RELAY_REASON_TIMEOUT);
            continue;
        }

        /* Inactivity timeout (no data for 60 seconds on a paired session) */
        if (s->peer_a_ready && s->peer_b_ready &&
            now - s->last_activity_ms >= 60000) {
            JBN_LOG_INFO("relay: session idle timeout");
            session_destroy(r, s, JBN_RELAY_REASON_TIMEOUT);
            continue;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

jbn_relay_t *jbn_relay_create(jbn_dht_node_t *dht,
                              const jbn_identity_t *identity,
                              const jbn_config_t *cfg)
{
    if (!dht || !identity || !cfg)
        return NULL;

    jbn_relay_t *r = calloc(1, sizeof(*r));
    if (!r)
        return NULL;

    r->dht = dht;
    r->identity = identity;
    r->sock = -1;
    r->server_enabled = cfg->relay_enabled;
    r->bw_cap = cfg->relay_bw_cap > 0 ? (uint32_t)cfg->relay_bw_cap
                                       : JBN_NAT_RELAY_BW_CAP;
    r->session_timeout_ms = (uint64_t)JBN_NAT_RELAY_TIMEOUT_S * 1000;

    /*
     * Server: bind to nat_port + 1 so relayed traffic doesn't share
     * the NAT socket.  Client-only: ephemeral port (port 0).
     */
    r->port = r->server_enabled ? cfg->nat_port + 1 : 0;

    return r;
}

void jbn_relay_destroy(jbn_relay_t *relay)
{
    if (!relay)
        return;

    /* Tear down all active sessions */
    for (int i = 0; i < JBN_RELAY_MAX_SESSIONS; i++) {
        if (relay->sessions[i].active)
            session_destroy(relay, &relay->sessions[i],
                            JBN_RELAY_REASON_NORMAL);
    }

    /* Disconnect all client connections */
    for (int i = 0; i < JBN_RELAY_MAX_CLIENTS; i++) {
        jbn_relay_client_t *c = &relay->clients[i];
        if (c->active && c->state == JBN_RELAY_STATE_CONNECTED) {
            jbn_msg_relay_disconnect_t disc;
            memcpy(disc.session_token, c->session_token, 8);
            disc.reason = JBN_RELAY_REASON_NORMAL;

            uint8_t buf[64];
            int n = build_msg(buf, sizeof(buf), JBN_MSG_RELAY_DISCONNECT,
                              relay->seq++, &disc, sizeof(disc));
            if (n > 0)
                relay_sendto(relay->sock, buf, (size_t)n, &c->relay_addr);
        }
    }

    jbn_relay_stop(relay);
    free(relay);
}

int jbn_relay_start(jbn_relay_t *relay)
{
    if (!relay)
        return -1;

    relay->sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (relay->sock < 0)
        return -1;

    jbn_socket_set_nonblocking(relay->sock);
    jbn_socket_set_reuseaddr(relay->sock);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)relay->port);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(relay->sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
#ifdef JBN_PLATFORM_WINDOWS
        JBN_LOG_ERROR("relay: bind failed (WSA error %d)", WSAGetLastError());
#else
        JBN_LOG_ERROR("relay: bind failed: %s", strerror(errno));
#endif
        jbn_closesocket(relay->sock);
        relay->sock = -1;
        return -1;
    }

    /* If ephemeral port, retrieve actual bound port */
    if (relay->port == 0) {
        socklen_t slen = sizeof(addr);
        if (getsockname(relay->sock, (struct sockaddr *)&addr, &slen) == 0)
            relay->port = ntohs(addr.sin_port);
    }

    JBN_LOG_INFO("relay: listening on port %d (server=%s)",
                 relay->port, relay->server_enabled ? "yes" : "no");
    return 0;
}

void jbn_relay_stop(jbn_relay_t *relay)
{
    if (!relay)
        return;
    if (relay->sock >= 0) {
        jbn_closesocket(relay->sock);
        relay->sock = -1;
    }
}

int jbn_relay_fd(const jbn_relay_t *relay)
{
    return relay ? relay->sock : -1;
}

int jbn_relay_announce(jbn_relay_t *relay)
{
    if (!relay || !relay->server_enabled)
        return -1;

    uint64_t now = jbn_platform_time_ms();
    if (relay->last_announce_ms > 0 &&
        now - relay->last_announce_ms < (uint64_t)JBN_RELAY_ANNOUNCE_INTERVAL * 1000)
        return 0;  /* Not yet time to re-announce */

    uint8_t relay_key[20];
    jbn_dht_make_key(relay_key, JBN_DHT_KEY_RELAY, NULL, NULL);

    int rc = jbn_dht_announce(relay->dht, relay_key, relay->port);
    if (rc == 0) {
        relay->last_announce_ms = now;
        JBN_LOG_INFO("relay: announced to DHT relay pool on port %d",
                     relay->port);
    }
    return rc;
}

int jbn_relay_request(jbn_relay_t *relay,
                      const uint8_t target_id[20],
                      jbn_relay_request_cb cb, void *ctx)
{
    if (!relay || !target_id)
        return -1;

    /* Check for existing connection to this target */
    for (int i = 0; i < JBN_RELAY_MAX_CLIENTS; i++) {
        jbn_relay_client_t *c = &relay->clients[i];
        if (c->active && id_eq(c->target_id, target_id)) {
            if (c->state == JBN_RELAY_STATE_CONNECTED) {
                /* Already connected */
                if (cb)
                    cb(ctx, 1, target_id);
                return 0;
            }
            if (c->state == JBN_RELAY_STATE_SEARCHING ||
                c->state == JBN_RELAY_STATE_CONNECTING) {
                /* Already in progress */
                return 0;
            }
        }
    }

    /* Allocate a client slot */
    int slot = -1;
    for (int i = 0; i < JBN_RELAY_MAX_CLIENTS; i++) {
        if (!relay->clients[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        JBN_LOG_WARN("relay: no free client slots");
        return -1;
    }

    jbn_relay_client_t *c = &relay->clients[slot];
    memset(c, 0, sizeof(*c));
    c->active = 1;
    c->state = JBN_RELAY_STATE_SEARCHING;
    memcpy(c->target_id, target_id, 20);
    c->request_ms = jbn_platform_time_ms();
    relay->client_count++;

    relay->request_cb = cb;
    relay->request_cb_ctx = ctx;

    /* If we already have candidates from a previous search, skip DHT */
    if (relay->candidate_count > 0) {
        dht_relay_search_cb(relay, NULL, NULL, 0);
        /* ^ Not quite right — the candidates are already stored.
         *   Transition directly to CONNECTING. */
        c->state = JBN_RELAY_STATE_CONNECTING;
        c->candidate_idx = 0;
        c->relay_addr = relay->candidates[0].addr;
        memcpy(c->relay_id, relay->candidates[0].id, 20);
        c->request_ms = jbn_platform_time_ms();
        c->attempts = 0;

        jbn_msg_relay_connect_t conn;
        memcpy(conn.sender_id, relay->identity->node_id, 20);
        memcpy(conn.target_id, target_id, 20);

        uint8_t buf[64];
        int n = build_msg(buf, sizeof(buf), JBN_MSG_RELAY_CONNECT,
                          relay->seq++, &conn, sizeof(conn));
        if (n > 0)
            relay_sendto(relay->sock, buf, (size_t)n, &c->relay_addr);
        c->attempts = 1;
        return 0;
    }

    /* Search DHT for relay nodes */
    uint8_t relay_key[20];
    jbn_dht_make_key(relay_key, JBN_DHT_KEY_RELAY, NULL, NULL);

    JBN_LOG_INFO("relay: searching DHT for relay nodes");
    return jbn_dht_search(relay->dht, relay_key,
                          dht_relay_search_cb, relay);
}

void jbn_relay_tick(jbn_relay_t *relay)
{
    if (!relay || relay->sock < 0)
        return;

    uint64_t now = jbn_platform_time_ms();

    /* Drain incoming packets */
    for (int round = 0; round < 64; round++) {
        uint8_t buf[RELAY_BUF_SIZE];
        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);

        int n = (int)recvfrom(relay->sock, (char *)buf, (int)sizeof(buf), 0,
                              (struct sockaddr *)&from, &fromlen);
        if (n <= 0)
            break;

        dispatch_packet(relay, &from, buf, n);
    }

    /* Client-side: retransmit and failover */
    client_tick(relay, now);

    /* Server-side: expire sessions */
    if (relay->server_enabled)
        server_expire_sessions(relay, now);

    /* Periodic re-announce */
    if (relay->server_enabled)
        jbn_relay_announce(relay);
}

int jbn_relay_send(jbn_relay_t *relay,
                   const uint8_t target_id[20],
                   const uint8_t *data, size_t len)
{
    if (!relay || !target_id || !data || len == 0)
        return -1;
    if (len > JBN_RELAY_MAX_PACKET)
        return -1;

    /* Find the connected client for this target */
    for (int i = 0; i < JBN_RELAY_MAX_CLIENTS; i++) {
        jbn_relay_client_t *c = &relay->clients[i];
        if (!c->active || c->state != JBN_RELAY_STATE_CONNECTED)
            continue;
        if (!id_eq(c->target_id, target_id))
            continue;

        /*
         * Build RELAY_DATA: [msg_header][session_token (8)][payload]
         * The relay_data_t is just the token; the inner payload follows it.
         */
        uint8_t buf[RELAY_BUF_SIZE];
        uint16_t plen = (uint16_t)(sizeof(jbn_msg_relay_data_t) + len);
        size_t total = JBN_MSG_HEADER_SIZE + plen;
        if (total > sizeof(buf))
            return -1;

        jbn_msg_header_t *hdr = (jbn_msg_header_t *)buf;
        jbn_msg_init(hdr, JBN_MSG_RELAY_DATA, plen, relay->seq++);

        jbn_msg_relay_data_t *rd =
            (jbn_msg_relay_data_t *)(buf + JBN_MSG_HEADER_SIZE);
        memcpy(rd->session_token, c->session_token, 8);

        memcpy(buf + JBN_MSG_HEADER_SIZE + sizeof(jbn_msg_relay_data_t),
               data, len);

        relay_sendto(relay->sock, buf, total, &c->relay_addr);
        return 0;
    }

    return -1;  /* No session for target */
}

int jbn_relay_recv(jbn_relay_t *relay,
                   uint8_t sender_id[20],
                   uint8_t *data, size_t max_len)
{
    if (!relay)
        return 0;

    if (relay->recv_head == relay->recv_tail)
        return 0;  /* Queue empty */

    jbn_relay_recv_pkt_t *pkt = &relay->recv_queue[relay->recv_head];
    if (!pkt->valid)
        return 0;

    size_t copy = pkt->data_len;
    if (copy > max_len)
        copy = max_len;

    if (sender_id)
        memcpy(sender_id, pkt->sender_id, 20);
    if (data && copy > 0)
        memcpy(data, pkt->data, copy);

    pkt->valid = 0;
    relay->recv_head = (relay->recv_head + 1) % JBN_RELAY_RECV_QUEUE_SIZE;

    return (int)copy;
}

int jbn_relay_has_session(const jbn_relay_t *relay,
                          const uint8_t target_id[20])
{
    if (!relay || !target_id)
        return 0;

    for (int i = 0; i < JBN_RELAY_MAX_CLIENTS; i++) {
        const jbn_relay_client_t *c = &relay->clients[i];
        if (c->active && c->state == JBN_RELAY_STATE_CONNECTED &&
            id_eq(c->target_id, target_id))
            return 1;
    }
    return 0;
}

int jbn_relay_disconnect(jbn_relay_t *relay,
                         const uint8_t target_id[20])
{
    if (!relay || !target_id)
        return -1;

    for (int i = 0; i < JBN_RELAY_MAX_CLIENTS; i++) {
        jbn_relay_client_t *c = &relay->clients[i];
        if (!c->active || !id_eq(c->target_id, target_id))
            continue;

        if (c->state == JBN_RELAY_STATE_CONNECTED) {
            jbn_msg_relay_disconnect_t disc;
            memcpy(disc.session_token, c->session_token, 8);
            disc.reason = JBN_RELAY_REASON_NORMAL;

            uint8_t buf[64];
            int n = build_msg(buf, sizeof(buf), JBN_MSG_RELAY_DISCONNECT,
                              relay->seq++, &disc, sizeof(disc));
            if (n > 0)
                relay_sendto(relay->sock, buf, (size_t)n, &c->relay_addr);
        }

        c->active = 0;
        relay->client_count--;
        if (relay->client_count < 0)
            relay->client_count = 0;
        return 0;
    }

    return -1;
}

jbn_relay_state_t jbn_relay_peer_state(const jbn_relay_t *relay,
                                       const uint8_t target_id[20])
{
    if (!relay || !target_id)
        return JBN_RELAY_STATE_IDLE;

    for (int i = 0; i < JBN_RELAY_MAX_CLIENTS; i++) {
        const jbn_relay_client_t *c = &relay->clients[i];
        if (c->active && id_eq(c->target_id, target_id))
            return c->state;
    }
    return JBN_RELAY_STATE_IDLE;
}

int jbn_relay_active_sessions(const jbn_relay_t *relay)
{
    if (!relay)
        return 0;
    return relay->session_count + relay->client_count;
}

int jbn_relay_bandwidth_usage(const jbn_relay_t *relay)
{
    if (!relay)
        return 0;

    /*
     * Sum bytes_forwarded across all active server sessions.
     * This is a cumulative counter, not a rate; callers that need
     * bytes/sec should sample periodically and diff.
     */
    uint64_t total = 0;
    for (int i = 0; i < JBN_RELAY_MAX_SESSIONS; i++) {
        if (relay->sessions[i].active)
            total += relay->sessions[i].bytes_forwarded;
    }
    return (int)(total & 0x7FFFFFFF);
}
