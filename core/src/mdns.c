#include "jbn/mdns.h"
#include "jbn/config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef JBN_PLATFORM_WINDOWS
#include <winsock2.h>
#include <ws2tcpip.h>
#define MDNS_CAST (const char *)
#else
#include <errno.h>
#define MDNS_CAST
#endif

/* ------------------------------------------------------------------ */
/* DNS constants                                                       */
/* ------------------------------------------------------------------ */

#define DNS_TYPE_A      1
#define DNS_TYPE_PTR   12
#define DNS_TYPE_TXT   16
#define DNS_TYPE_SRV   33

#define DNS_CLASS_IN    1
#define DNS_CLASS_FLUSH 0x8001   /* IN with cache-flush bit set */

#define DNS_FLAG_QR    0x8000
#define DNS_FLAG_AA    0x0400

#define MDNS_MAX_PKT   1500
#define MDNS_TTL_PTR   4500
#define MDNS_TTL_HOST  120

/* ------------------------------------------------------------------ */
/* DNS wire-format helpers                                             */
/* ------------------------------------------------------------------ */

static void put16(uint8_t *buf, uint16_t v)
{
    buf[0] = (uint8_t)(v >> 8);
    buf[1] = (uint8_t)(v);
}

static void put32(uint8_t *buf, uint32_t v)
{
    buf[0] = (uint8_t)(v >> 24);
    buf[1] = (uint8_t)(v >> 16);
    buf[2] = (uint8_t)(v >> 8);
    buf[3] = (uint8_t)(v);
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

/*
 * Encode a dotted DNS name into wire format (length-prefixed labels + 0).
 * Returns bytes written, or -1 on error.
 */
static int dns_encode_name(uint8_t *buf, size_t cap, const char *name)
{
    size_t pos = 0;
    const char *p = name;

    while (*p) {
        const char *dot = strchr(p, '.');
        size_t llen = dot ? (size_t)(dot - p) : strlen(p);

        if (llen == 0 || llen > 63)
            return -1;
        if (pos + 1 + llen >= cap)
            return -1;

        buf[pos++] = (uint8_t)llen;
        memcpy(buf + pos, p, llen);
        pos += llen;

        p += llen;
        if (*p == '.')
            p++;
    }

    if (pos >= cap)
        return -1;
    buf[pos++] = 0;
    return (int)pos;
}

/*
 * Decode a DNS name from wire format, handling compression pointers.
 * Returns bytes consumed from *offset* (not following pointers), or -1.
 */
static int dns_decode_name(const uint8_t *pkt, size_t pkt_len, size_t offset,
                           char *out, size_t out_len)
{
    size_t pos = offset;
    size_t opos = 0;
    int consumed = -1;
    int jumps = 0;

    while (pos < pkt_len) {
        if (jumps > 15)
            return -1;

        uint8_t len = pkt[pos];

        if (len == 0) {
            if (consumed < 0)
                consumed = (int)(pos - offset + 1);
            break;
        }

        if ((len & 0xC0) == 0xC0) {
            if (pos + 1 >= pkt_len)
                return -1;
            if (consumed < 0)
                consumed = (int)(pos - offset + 2);
            pos = (size_t)((len & 0x3F) << 8) | pkt[pos + 1];
            jumps++;
            continue;
        }

        if (pos + 1 + len > pkt_len)
            return -1;

        if (opos > 0 && opos < out_len - 1)
            out[opos++] = '.';

        for (uint8_t i = 0; i < len && opos < out_len - 1; i++)
            out[opos++] = (char)pkt[pos + 1 + i];

        pos += 1 + len;
    }

    if (opos < out_len)
        out[opos] = '\0';
    return consumed;
}

/* ------------------------------------------------------------------ */
/* Local-IP detection (connect-trick, no data sent)                    */
/* ------------------------------------------------------------------ */

static uint32_t get_local_ip(void)
{
    jbn_socket_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == JBN_INVALID_SOCKET)
        return INADDR_ANY;

    struct sockaddr_in target;
    memset(&target, 0, sizeof(target));
    target.sin_family = AF_INET;
    target.sin_port   = htons(53);
    inet_pton(AF_INET, "192.0.2.1", &target.sin_addr);  /* TEST-NET, routed but never reaches */

    if (connect(s, (struct sockaddr *)&target, sizeof(target)) < 0) {
        jbn_closesocket(s);
        return INADDR_ANY;
    }

    struct sockaddr_in local;
    memset(&local, 0, sizeof(local));
    socklen_t len = sizeof(local);
    getsockname(s, (struct sockaddr *)&local, &len);
    jbn_closesocket(s);
    return local.sin_addr.s_addr;
}

/* ------------------------------------------------------------------ */
/* mDNS context                                                        */
/* ------------------------------------------------------------------ */

struct jbn_mdns {
    jbn_socket_t       sock;
    int                dht_port;
    uint8_t            node_id[JBN_NODE_ID_SIZE];
    char               instance[17];        /* first 16 hex chars of node_id */
    struct sockaddr_in mcast_addr;

    /* Browse state */
    jbn_mdns_browse_cb browse_cb;
    void              *browse_ctx;

    /* De-duplicate: remember recently seen node_ids */
    uint8_t            seen[JBN_MDNS_MAX_PEERS][JBN_NODE_ID_SIZE];
    int                seen_count;
};

/* ------------------------------------------------------------------ */
/* Socket setup                                                        */
/* ------------------------------------------------------------------ */

static jbn_socket_t mdns_open_socket(void)
{
    jbn_socket_t sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == JBN_INVALID_SOCKET)
        return JBN_INVALID_SOCKET;

    jbn_socket_set_reuseaddr(sock);

#if defined(SO_REUSEPORT) && !defined(JBN_PLATFORM_WINDOWS)
    {
        int one = 1;
        setsockopt(sock, SOL_SOCKET, SO_REUSEPORT,
                   MDNS_CAST &one, sizeof(one));
    }
#endif

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family      = AF_INET;
    bind_addr.sin_port        = htons(JBN_MDNS_PORT);
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(sock, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) < 0) {
        JBN_LOG_WARN("mDNS: bind to port %d failed", JBN_MDNS_PORT);
        jbn_closesocket(sock);
        return JBN_INVALID_SOCKET;
    }

    /* Join multicast group on all interfaces */
    struct ip_mreq mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.imr_multiaddr.s_addr = inet_addr(JBN_MDNS_MCAST_ADDR);
    mreq.imr_interface.s_addr = htonl(INADDR_ANY);

    if (setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP,
                   MDNS_CAST &mreq, sizeof(mreq)) < 0) {
        JBN_LOG_WARN("mDNS: failed to join multicast group");
        jbn_closesocket(sock);
        return JBN_INVALID_SOCKET;
    }

    /* mDNS mandates TTL 255 (used as a hop-count verification) */
    {
        unsigned char ttl = 255;
        setsockopt(sock, IPPROTO_IP, IP_MULTICAST_TTL,
                   MDNS_CAST &ttl, sizeof(ttl));
    }

    /* Enable loopback so single-host testing works */
    {
        unsigned char loop = 1;
        setsockopt(sock, IPPROTO_IP, IP_MULTICAST_LOOP,
                   MDNS_CAST &loop, sizeof(loop));
    }

    jbn_socket_set_nonblocking(sock);
    return sock;
}

/* ------------------------------------------------------------------ */
/* Packet builders                                                     */
/* ------------------------------------------------------------------ */

/*
 * Build an mDNS announcement (unsolicited response).
 *
 * Layout:
 *   Header          (12 B)
 *   PTR answer      _jbn._udp.local -> <instance>._jbn._udp.local
 *   SRV additional  <instance>._jbn._udp.local -> <instance>.local : port
 *   TXT additional  <instance>._jbn._udp.local -> id=<hex>, port=<n>
 *   A   additional  <instance>.local -> <local IP>
 */
static int build_announce(const jbn_mdns_t *m, uint8_t *buf, size_t cap)
{
    if (cap < 12)
        return -1;

    /* Pre-compute name strings */
    char svc_name[]  = "_jbn._udp.local";
    char inst_full[80];
    char hostname[40];

    snprintf(inst_full, sizeof(inst_full), "%s._jbn._udp.local", m->instance);
    snprintf(hostname,  sizeof(hostname),  "%s.local",           m->instance);

    size_t pos = 0;

    /* --- Header --- */
    memset(buf, 0, 12);
    put16(buf + 2,  DNS_FLAG_QR | DNS_FLAG_AA); /* response, authoritative */
    put16(buf + 6,  1);  /* ANCOUNT = 1 (PTR) */
    put16(buf + 10, 3);  /* ARCOUNT = 3 (SRV + TXT + A) */
    pos = 12;

    /* --- PTR answer: svc_name -> inst_full --- */
    int n;

    n = dns_encode_name(buf + pos, cap - pos, svc_name);
    if (n < 0) return -1;
    pos += (size_t)n;

    if (pos + 10 > cap) return -1;
    put16(buf + pos, DNS_TYPE_PTR);  pos += 2;
    put16(buf + pos, DNS_CLASS_IN);  pos += 2;   /* PTR: no cache-flush */
    put32(buf + pos, MDNS_TTL_PTR);  pos += 4;

    size_t rdlen_off = pos;
    pos += 2;   /* RDLENGTH placeholder */

    n = dns_encode_name(buf + pos, cap - pos, inst_full);
    if (n < 0) return -1;
    put16(buf + rdlen_off, (uint16_t)n);
    pos += (size_t)n;

    /* --- SRV additional: inst_full -> hostname:dht_port --- */
    n = dns_encode_name(buf + pos, cap - pos, inst_full);
    if (n < 0) return -1;
    pos += (size_t)n;

    if (pos + 10 > cap) return -1;
    put16(buf + pos, DNS_TYPE_SRV);    pos += 2;
    put16(buf + pos, DNS_CLASS_FLUSH); pos += 2;
    put32(buf + pos, MDNS_TTL_HOST);   pos += 4;

    rdlen_off = pos;
    pos += 2;

    if (pos + 6 > cap) return -1;
    put16(buf + pos, 0);                        pos += 2;  /* priority */
    put16(buf + pos, 0);                        pos += 2;  /* weight */
    put16(buf + pos, (uint16_t)m->dht_port);    pos += 2;  /* port */

    n = dns_encode_name(buf + pos, cap - pos, hostname);
    if (n < 0) return -1;
    put16(buf + rdlen_off, (uint16_t)(6 + n));
    pos += (size_t)n;

    /* --- TXT additional: inst_full -> "id=<hex>" "port=<n>" --- */
    n = dns_encode_name(buf + pos, cap - pos, inst_full);
    if (n < 0) return -1;
    pos += (size_t)n;

    if (pos + 10 > cap) return -1;
    put16(buf + pos, DNS_TYPE_TXT);    pos += 2;
    put16(buf + pos, DNS_CLASS_FLUSH); pos += 2;
    put32(buf + pos, MDNS_TTL_PTR);    pos += 4;

    rdlen_off = pos;
    pos += 2;

    /* TXT strings: each preceded by its length byte */
    char id_str[48];
    {
        char hex[41];
        for (int i = 0; i < JBN_NODE_ID_SIZE; i++)
            snprintf(hex + i * 2, 3, "%02x", m->node_id[i]);
        snprintf(id_str, sizeof(id_str), "id=%s", hex);
    }

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "port=%d", m->dht_port);

    size_t id_len   = strlen(id_str);
    size_t port_len = strlen(port_str);

    if (pos + 2 + id_len + port_len > cap) return -1;

    buf[pos++] = (uint8_t)id_len;
    memcpy(buf + pos, id_str, id_len);
    pos += id_len;

    buf[pos++] = (uint8_t)port_len;
    memcpy(buf + pos, port_str, port_len);
    pos += port_len;

    put16(buf + rdlen_off, (uint16_t)(2 + id_len + port_len));

    /* --- A additional: hostname -> local IP --- */
    uint32_t local_ip = get_local_ip();

    n = dns_encode_name(buf + pos, cap - pos, hostname);
    if (n < 0) return -1;
    pos += (size_t)n;

    if (pos + 14 > cap) return -1;
    put16(buf + pos, DNS_TYPE_A);      pos += 2;
    put16(buf + pos, DNS_CLASS_FLUSH); pos += 2;
    put32(buf + pos, MDNS_TTL_HOST);   pos += 4;
    put16(buf + pos, 4);               pos += 2;   /* RDLENGTH */
    memcpy(buf + pos, &local_ip, 4);   pos += 4;

    return (int)pos;
}

/*
 * Build a browse query for _jbn._udp.local PTR records.
 */
static int build_query(uint8_t *buf, size_t cap)
{
    if (cap < 12)
        return -1;

    size_t pos = 0;

    memset(buf, 0, 12);
    put16(buf + 4, 1);   /* QDCOUNT = 1 */
    pos = 12;

    int n = dns_encode_name(buf + pos, cap - pos, "_jbn._udp.local");
    if (n < 0) return -1;
    pos += (size_t)n;

    if (pos + 4 > cap) return -1;
    put16(buf + pos, DNS_TYPE_PTR); pos += 2;
    put16(buf + pos, DNS_CLASS_IN); pos += 2;

    return (int)pos;
}

/* ------------------------------------------------------------------ */
/* Packet parsing                                                      */
/* ------------------------------------------------------------------ */

static void process_packet(jbn_mdns_t *m, const uint8_t *pkt, size_t pkt_len,
                           const struct sockaddr_in *from)
{
    if (pkt_len < 12)
        return;

    uint16_t flags   = get16(pkt + 2);
    uint16_t qdcount = get16(pkt + 4);
    uint16_t ancount = get16(pkt + 6);
    uint16_t nscount = get16(pkt + 8);
    uint16_t arcount = get16(pkt + 10);

    int is_response = (flags & DNS_FLAG_QR) != 0;
    size_t pos = 12;

    /* --- Walk questions (and check for queries targeting our service) --- */
    int query_for_us = 0;
    for (uint16_t i = 0; i < qdcount && pos < pkt_len; i++) {
        char qname[256] = {0};
        int n = dns_decode_name(pkt, pkt_len, pos, qname, sizeof(qname));
        if (n < 0) return;
        pos += (size_t)n;

        if (pos + 4 > pkt_len) return;
        uint16_t qtype = get16(pkt + pos); pos += 2;
        pos += 2; /* qclass */

        if (!is_response && qtype == DNS_TYPE_PTR &&
            strstr(qname, "_jbn._udp") != NULL) {
            query_for_us = 1;
        }
    }

    /* Reply to queries about our service */
    if (query_for_us) {
        jbn_mdns_announce(m);
        return;
    }

    /* --- Walk resource records looking for TXT with peer info --- */
    int total_rr = (int)ancount + (int)nscount + (int)arcount;

    uint8_t  found_id[JBN_NODE_ID_SIZE];
    int      found_port = 0;
    int      found_mask = 0;  /* bit 0 = id, bit 1 = port */

    for (int i = 0; i < total_rr && pos < pkt_len; i++) {
        char rname[256] = {0};
        int n = dns_decode_name(pkt, pkt_len, pos, rname, sizeof(rname));
        if (n < 0) return;
        pos += (size_t)n;

        if (pos + 10 > pkt_len) return;
        uint16_t rtype  = get16(pkt + pos); pos += 2;
        pos += 2;  /* rclass */
        pos += 4;  /* ttl */
        uint16_t rdlen  = get16(pkt + pos); pos += 2;

        if (pos + rdlen > pkt_len) return;

        if (rtype == DNS_TYPE_TXT && strstr(rname, "_jbn._udp") != NULL) {
            /* Parse TXT RDATA: sequence of <len><string> */
            size_t tp = pos;
            size_t tend = pos + rdlen;

            while (tp < tend) {
                uint8_t slen = pkt[tp++];
                if (tp + slen > tend) break;

                char kv[256];
                size_t clen = slen < sizeof(kv) - 1 ? slen : sizeof(kv) - 1;
                memcpy(kv, pkt + tp, clen);
                kv[clen] = '\0';
                tp += slen;

                if (strncmp(kv, "id=", 3) == 0 && strlen(kv + 3) == 40) {
                    const char *hex = kv + 3;
                    int valid = 1;
                    for (int j = 0; j < JBN_NODE_ID_SIZE; j++) {
                        unsigned int b;
                        if (sscanf(hex + j * 2, "%2x", &b) != 1) {
                            valid = 0;
                            break;
                        }
                        found_id[j] = (uint8_t)b;
                    }
                    if (valid)
                        found_mask |= 1;
                } else if (strncmp(kv, "port=", 5) == 0) {
                    found_port = atoi(kv + 5);
                    if (found_port > 0 && found_port <= 65535)
                        found_mask |= 2;
                }
            }
        }

        pos += rdlen;
    }

    if (found_mask != 3)
        return;

    /* Ignore our own announcements */
    if (memcmp(found_id, m->node_id, JBN_NODE_ID_SIZE) == 0)
        return;

    /* De-duplicate against recently seen peers */
    for (int i = 0; i < m->seen_count; i++) {
        if (memcmp(m->seen[i], found_id, JBN_NODE_ID_SIZE) == 0)
            return;
    }

    if (m->seen_count < JBN_MDNS_MAX_PEERS) {
        memcpy(m->seen[m->seen_count], found_id, JBN_NODE_ID_SIZE);
        m->seen_count++;
    } else {
        /* Evict oldest entry (simple ring) */
        memmove(m->seen, m->seen + 1,
                (JBN_MDNS_MAX_PEERS - 1) * JBN_NODE_ID_SIZE);
        memcpy(m->seen[JBN_MDNS_MAX_PEERS - 1], found_id, JBN_NODE_ID_SIZE);
    }

    /* Build peer descriptor with source IP + discovered DHT port */
    jbn_mdns_peer_t peer;
    memcpy(peer.node_id, found_id, JBN_NODE_ID_SIZE);
    peer.dht_port = (uint16_t)found_port;
    peer.addr     = *from;
    peer.addr.sin_port = htons((uint16_t)found_port);

    if (m->browse_cb)
        m->browse_cb(m->browse_ctx, &peer);
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

jbn_mdns_t *jbn_mdns_create(int dht_port, const uint8_t node_id[JBN_NODE_ID_SIZE])
{
    jbn_mdns_t *m = calloc(1, sizeof(*m));
    if (!m)
        return NULL;

    m->dht_port = dht_port;
    memcpy(m->node_id, node_id, JBN_NODE_ID_SIZE);

    /* Instance name: first 16 hex chars of node_id (8 bytes) */
    for (int i = 0; i < 8; i++)
        snprintf(m->instance + i * 2, 3, "%02x", node_id[i]);

    m->sock = mdns_open_socket();
    if (m->sock == JBN_INVALID_SOCKET) {
        JBN_LOG_WARN("mDNS: could not open socket (non-fatal)");
        /* Keep the context alive so callers don't need NULL checks everywhere.
         * announce/browse/tick will silently no-op. */
    }

    memset(&m->mcast_addr, 0, sizeof(m->mcast_addr));
    m->mcast_addr.sin_family      = AF_INET;
    m->mcast_addr.sin_port        = htons(JBN_MDNS_PORT);
    m->mcast_addr.sin_addr.s_addr = inet_addr(JBN_MDNS_MCAST_ADDR);

    return m;
}

void jbn_mdns_destroy(jbn_mdns_t *m)
{
    if (!m)
        return;

    if (m->sock != JBN_INVALID_SOCKET) {
        /* Leave multicast group (best-effort) */
        struct ip_mreq mreq;
        memset(&mreq, 0, sizeof(mreq));
        mreq.imr_multiaddr.s_addr = inet_addr(JBN_MDNS_MCAST_ADDR);
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        setsockopt(m->sock, IPPROTO_IP, IP_DROP_MEMBERSHIP,
                   MDNS_CAST &mreq, sizeof(mreq));

        jbn_closesocket(m->sock);
    }

    free(m);
}

int jbn_mdns_announce(jbn_mdns_t *m)
{
    if (!m || m->sock == JBN_INVALID_SOCKET)
        return -1;

    uint8_t pkt[MDNS_MAX_PKT];
    int len = build_announce(m, pkt, sizeof(pkt));
    if (len < 0)
        return -1;

    int rc = (int)sendto(m->sock, (const char *)pkt, (size_t)len, 0,
                         (struct sockaddr *)&m->mcast_addr,
                         sizeof(m->mcast_addr));
    if (rc < 0) {
        JBN_LOG_WARN("mDNS: announce sendto failed");
        return -1;
    }

    JBN_LOG_DEBUG("mDNS: announced service (port %d)", m->dht_port);
    return 0;
}

int jbn_mdns_browse(jbn_mdns_t *m, jbn_mdns_browse_cb cb, void *ctx)
{
    if (!m)
        return -1;

    m->browse_cb  = cb;
    m->browse_ctx = ctx;

    if (m->sock == JBN_INVALID_SOCKET)
        return -1;

    uint8_t pkt[MDNS_MAX_PKT];
    int len = build_query(pkt, sizeof(pkt));
    if (len < 0)
        return -1;

    int rc = (int)sendto(m->sock, (const char *)pkt, (size_t)len, 0,
                         (struct sockaddr *)&m->mcast_addr,
                         sizeof(m->mcast_addr));
    if (rc < 0) {
        JBN_LOG_WARN("mDNS: browse query sendto failed");
        return -1;
    }

    JBN_LOG_DEBUG("mDNS: sent browse query");
    return 0;
}

int jbn_mdns_tick(jbn_mdns_t *m)
{
    if (!m || m->sock == JBN_INVALID_SOCKET)
        return 0;

    int processed = 0;
    uint8_t buf[MDNS_MAX_PKT];

    /* Drain all queued packets (non-blocking socket) */
    for (;;) {
        struct sockaddr_in from;
        memset(&from, 0, sizeof(from));
        socklen_t fromlen = sizeof(from);

        int rc = (int)recvfrom(m->sock, (char *)buf, sizeof(buf), 0,
                               (struct sockaddr *)&from, &fromlen);
        if (rc <= 0)
            break;

        process_packet(m, buf, (size_t)rc, &from);
        processed++;
    }

    return processed;
}

int jbn_mdns_get_fd(const jbn_mdns_t *m)
{
    if (!m || m->sock == JBN_INVALID_SOCKET)
        return -1;
    return (int)m->sock;
}
