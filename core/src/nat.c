#include "jbn/nat.h"
#include "jbn/config.h"
#include "jbn/platform.h"

#include <stdio.h>
#include <dht/dht.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef JBN_PLATFORM_HAS_POSIX
#include <unistd.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#endif

#ifdef JBN_PLATFORM_WINDOWS
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

struct jbn_nat_engine {
    jbn_dht_node_t  *dht;
    int              sock;
    int              sock6;      /* IPv6 NAT socket, -1 when disabled */
    int              ipv6;       /* Non-zero if IPv6 is enabled */
    int              port;
    jbn_nat_info_t   info;

    /* Pending reflect responses */
    struct {
        uint64_t           nonce;
        struct sockaddr_in observed;
        int                received;
    } reflects[JBN_NAT_REFLECT_COUNT];
    int reflects_sent;
    int reflects_received;

    /* IPv6 reflection: discover our public IPv6 address.
     * IPv6 rarely uses NAT but we still want to know our global address. */
    struct {
        uint64_t            nonce;
        struct sockaddr_in6 observed;
        int                 received;
    } reflects6[JBN_NAT_REFLECT_COUNT];
    int reflects6_sent;
    int reflects6_received;

    /* Pending punch operations */
    struct {
        uint8_t            room_id[20];
        struct sockaddr_in peer_addr;
        jbn_nat_punch_cb   cb;
        void              *ctx;
        int                active;
        int                attempts;
        uint64_t           start_ms;
    } punches[8];
    int punch_count;
};

static uint64_t random_nonce(void)
{
    uint64_t nonce = 0;
    jbn_platform_random((uint8_t *)&nonce, sizeof(nonce));
    return nonce;
}

jbn_nat_engine_t *jbn_nat_create(jbn_dht_node_t *dht, int nat_port)
{
    jbn_nat_engine_t *engine = calloc(1, sizeof(*engine));
    if (!engine)
        return NULL;

    engine->dht = dht;
    engine->port = nat_port;
    engine->sock = -1;
    engine->sock6 = -1;
    engine->ipv6 = 0;
    engine->info.type = JBN_NAT_UNKNOWN;

    return engine;
}

void jbn_nat_set_ipv6(jbn_nat_engine_t *engine, int enabled)
{
    engine->ipv6 = enabled;
}

void jbn_nat_destroy(jbn_nat_engine_t *engine)
{
    if (!engine)
        return;
    jbn_nat_stop(engine);
    free(engine);
}

int jbn_nat_start(jbn_nat_engine_t *engine)
{
    engine->sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (engine->sock < 0)
        return -1;

    int opt = 1;
    setsockopt(engine->sock, SOL_SOCKET, SO_REUSEADDR,
               (const char *)&opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(engine->port);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(engine->sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        jbn_closesocket(engine->sock);
        engine->sock = -1;
        return -1;
    }

    /* Set non-blocking so recvfrom with flags=0 does not block on Windows
     * (MSG_DONTWAIT is not available there). */
    jbn_socket_set_nonblocking(engine->sock);

    /* Create IPv6 NAT socket when dual-stack is enabled */
    if (engine->ipv6) {
        engine->sock6 = socket(AF_INET6, SOCK_DGRAM, 0);
        if (engine->sock6 >= 0) {
            int v6only = 1;
            setsockopt(engine->sock6, IPPROTO_IPV6, IPV6_V6ONLY,
                       (const char *)&v6only, sizeof(v6only));
            setsockopt(engine->sock6, SOL_SOCKET, SO_REUSEADDR,
                       (const char *)&opt, sizeof(opt));

            struct sockaddr_in6 addr6;
            memset(&addr6, 0, sizeof(addr6));
            addr6.sin6_family = AF_INET6;
            addr6.sin6_port = htons(engine->port);
            addr6.sin6_addr = in6addr_any;

            if (bind(engine->sock6, (struct sockaddr *)&addr6, sizeof(addr6)) < 0) {
                JBN_LOG_WARN("NAT: failed to bind IPv6 socket on port %d",
                             engine->port);
                jbn_closesocket(engine->sock6);
                engine->sock6 = -1;
            } else {
                jbn_socket_set_nonblocking(engine->sock6);
                JBN_LOG_INFO("NAT: IPv6 socket bound on port %d", engine->port);
            }
        } else {
            JBN_LOG_WARN("NAT: failed to create IPv6 socket");
        }
    }

    return 0;
}

void jbn_nat_stop(jbn_nat_engine_t *engine)
{
    if (engine->sock >= 0) {
        jbn_closesocket(engine->sock);
        engine->sock = -1;
    }
    if (engine->sock6 >= 0) {
        jbn_closesocket(engine->sock6);
        engine->sock6 = -1;
    }
}

int jbn_nat_fd(const jbn_nat_engine_t *engine)
{
    return engine->sock;
}

int jbn_nat_fd6(const jbn_nat_engine_t *engine)
{
    return engine->sock6;
}

int jbn_nat_handle_reflect(jbn_nat_engine_t *engine,
                           const struct sockaddr *from, socklen_t fromlen,
                           const jbn_reflect_req_t *req)
{
    if (req->magic != JBN_REFLECT_MAGIC)
        return -1;

    jbn_reflect_rsp_t rsp = {
        .magic = JBN_REFLECT_MAGIC,
        .nonce = req->nonce,
    };

    if (from->sa_family == AF_INET) {
        memcpy(&rsp.observed_addr, from, sizeof(struct sockaddr_in));
        sendto(engine->sock, (const char *)&rsp, (int)sizeof(rsp), 0,
               from, fromlen);
    } else if (from->sa_family == AF_INET6 && engine->sock6 >= 0) {
        /* For IPv6 reflections we still embed an IPv4-shaped observed_addr
         * in the standard response.  The IPv6 address is carried by the
         * sockaddr itself; the requester knows its own family. */
        memset(&rsp.observed_addr, 0, sizeof(rsp.observed_addr));
        sendto(engine->sock6, (const char *)&rsp, (int)sizeof(rsp), 0,
               from, fromlen);
    }

    return 0;
}

static void handle_reflect_response(jbn_nat_engine_t *engine,
                                    const jbn_reflect_rsp_t *rsp)
{
    for (int i = 0; i < engine->reflects_sent; i++) {
        if (engine->reflects[i].nonce == rsp->nonce && !engine->reflects[i].received) {
            engine->reflects[i].observed = rsp->observed_addr;
            engine->reflects[i].received = 1;
            engine->reflects_received++;
            break;
        }
    }

    if (engine->reflects_received < JBN_NAT_REFLECT_COUNT)
        return;

    /* Classify NAT type from collected responses */
    struct sockaddr_in *first = &engine->reflects[0].observed;
    int same_ip = 1;
    int same_port = 1;

    for (int i = 1; i < engine->reflects_received; i++) {
        struct sockaddr_in *cur = &engine->reflects[i].observed;
        if (cur->sin_addr.s_addr != first->sin_addr.s_addr)
            same_ip = 0;
        if (cur->sin_port != first->sin_port)
            same_port = 0;
    }

    if (same_ip && same_port) {
        /* All responses show same IP:port — consistent mapping.
         * Full Cone: any external host can send to the mapped port.
         * Port Restricted: only hosts we've sent to can reply.
         * Since JBN always initiates outbound (DHT, punch), port-restricted
         * behaves identically to full cone for our purposes. Classify as
         * full cone — hole punching works without prediction either way. */
        engine->info.type = JBN_NAT_FULL_CONE;
    } else if (same_ip && !same_port) {
        engine->info.type = JBN_NAT_SYMMETRIC;
    } else {
        engine->info.type = JBN_NAT_RESTRICTED;
    }

    engine->info.public_addr = *first;
    engine->info.last_check = (uint64_t)time(NULL);
}

static void handle_punch_packet(jbn_nat_engine_t *engine,
                                const struct sockaddr_in *from,
                                const jbn_punch_pkt_t *pkt)
{
    for (int i = 0; i < engine->punch_count; i++) {
        if (!engine->punches[i].active)
            continue;
        if (memcmp(engine->punches[i].room_id, pkt->room_id, 20) != 0)
            continue;

        /* Hole punch succeeded */
        engine->punches[i].active = 0;

        /* Send ACK */
        jbn_punch_pkt_t ack = {
            .magic = JBN_PUNCH_ACK_MAGIC,
        };
        memcpy(ack.room_id, pkt->room_id, 20);
        sendto(engine->sock, (const char *)&ack, (int)sizeof(ack), 0,
               (struct sockaddr *)from, sizeof(*from));

        if (engine->punches[i].cb) {
            engine->punches[i].cb(engine->punches[i].ctx, 1,
                                  from);
        }
        return;
    }
}

/*
 * Handle an IPv6 reflect response.  IPv6 hosts rarely sit behind NAT,
 * so we just record the observed address to know our public IPv6.
 */
static void handle_reflect6_response(jbn_nat_engine_t *engine,
                                     const struct sockaddr_in6 *from)
{
    if (engine->reflects6_received >= engine->reflects6_sent)
        return;

    /* Record the first IPv6 address we see back from a reflector.
     * Since IPv6 almost never has NAT, one response is sufficient. */
    for (int i = 0; i < engine->reflects6_sent; i++) {
        if (!engine->reflects6[i].received) {
            engine->reflects6[i].observed = *from;
            engine->reflects6[i].received = 1;
            engine->reflects6_received++;

            /* Store as our public IPv6 address immediately */
            engine->info.public_addr6 = *from;
            engine->info.has_ipv6 = 1;
            JBN_LOG_INFO("NAT: discovered public IPv6 address");
            break;
        }
    }
}

static void nat_process_packet(jbn_nat_engine_t *engine,
                               uint8_t *buf, int n,
                               struct sockaddr_storage *from,
                               socklen_t fromlen, int is_v6)
{
    if (n < (int)sizeof(uint64_t))
        return;

    uint64_t magic;
    memcpy(&magic, buf, sizeof(magic));

    if (magic == JBN_REFLECT_MAGIC) {
        if (n >= (int)sizeof(jbn_reflect_req_t)) {
            if (n == sizeof(jbn_reflect_req_t)) {
                jbn_nat_handle_reflect(engine, (struct sockaddr *)from,
                                       fromlen, (jbn_reflect_req_t *)buf);
            } else if (n >= (int)sizeof(jbn_reflect_rsp_t)) {
                if (is_v6) {
                    handle_reflect6_response(engine,
                                             (struct sockaddr_in6 *)from);
                } else {
                    handle_reflect_response(engine, (jbn_reflect_rsp_t *)buf);
                }
            }
        }
    } else if (magic == JBN_PUNCH_MAGIC && n >= (int)sizeof(jbn_punch_pkt_t)) {
        /* IPv6 peers connect directly — no hole-punching needed.
         * Only handle punch packets on IPv4. */
        if (!is_v6) {
            handle_punch_packet(engine, (struct sockaddr_in *)from,
                               (jbn_punch_pkt_t *)buf);
        }
    } else if (magic == JBN_PUNCH_ACK_MAGIC && n >= (int)sizeof(jbn_punch_pkt_t)) {
        if (!is_v6) {
            handle_punch_packet(engine, (struct sockaddr_in *)from,
                               (jbn_punch_pkt_t *)buf);
        }
    }
}

int jbn_nat_process(jbn_nat_engine_t *engine)
{
    int processed = 0;

    /* Process IPv4 socket */
    {
        uint8_t buf[256];
        struct sockaddr_storage from;
        socklen_t fromlen = sizeof(from);

        int n = recvfrom(engine->sock, (char *)buf, (int)sizeof(buf), 0,
                         (struct sockaddr *)&from, &fromlen);
        if (n > 0) {
            nat_process_packet(engine, buf, n, &from, fromlen, 0);
            processed++;
        }
    }

    /* Process IPv6 socket */
    if (engine->sock6 >= 0) {
        uint8_t buf[256];
        struct sockaddr_storage from;
        socklen_t fromlen = sizeof(from);

        int n = recvfrom(engine->sock6, (char *)buf, (int)sizeof(buf), 0,
                         (struct sockaddr *)&from, &fromlen);
        if (n > 0) {
            nat_process_packet(engine, buf, n, &from, fromlen, 1);
            processed++;
        }
    }

    return processed > 0 ? 1 : 0;
}

int jbn_nat_discover(jbn_nat_engine_t *engine)
{
    int total = 0;

    /* IPv4 reflection */
    engine->reflects_sent = 0;
    engine->reflects_received = 0;
    memset(engine->reflects, 0, sizeof(engine->reflects));

    struct sockaddr_in peers[JBN_NAT_REFLECT_COUNT];
    int count = jbn_dht_get_reflect_peers(engine->dht, peers, JBN_NAT_REFLECT_COUNT);

    if (count <= 0) {
        JBN_LOG_WARN("NAT discovery: no DHT peers available for reflection");
    } else {
        JBN_LOG_INFO("NAT discovery: sending reflect requests to %d IPv4 peers", count);

        for (int i = 0; i < count; i++) {
            /* Send reflect request to NAT port of this peer.
             * Peer's DHT port is known; NAT port = DHT port + 2 (convention). */
            struct sockaddr_in target = peers[i];
            target.sin_port = htons(ntohs(peers[i].sin_port) + 2);

            uint64_t nonce = random_nonce();
            engine->reflects[i].nonce = nonce;
            engine->reflects[i].received = 0;

            jbn_reflect_req_t req = {
                .magic = JBN_REFLECT_MAGIC,
                .nonce = nonce,
            };

            sendto(engine->sock, (const char *)&req, (int)sizeof(req), 0,
                   (struct sockaddr *)&target, sizeof(target));
            engine->reflects_sent++;
        }
        total += count;
    }

    /*
     * IPv6 reflection.
     * IPv6 rarely has NAT, but we still want to discover our public IPv6
     * address so we can advertise it to peers for direct connection.
     * We use IPv6 DHT nodes as reflectors — they send back our source
     * address, confirming our global IPv6.
     */
    if (engine->ipv6 && engine->sock6 >= 0) {
        engine->reflects6_sent = 0;
        engine->reflects6_received = 0;
        memset(engine->reflects6, 0, sizeof(engine->reflects6));

        /* Get IPv6 nodes from the DHT routing table */
        struct sockaddr_in6 peers6[JBN_NAT_REFLECT_COUNT];
        int num6 = JBN_NAT_REFLECT_COUNT;
        dht_get_nodes(NULL, NULL, peers6, &num6);

        if (num6 > 0) {
            int to_send = num6 < JBN_NAT_REFLECT_COUNT ? num6 : JBN_NAT_REFLECT_COUNT;
            JBN_LOG_INFO("NAT discovery: sending reflect requests to %d IPv6 peers",
                         to_send);

            for (int i = 0; i < to_send; i++) {
                struct sockaddr_in6 target = peers6[i];
                target.sin6_port = htons(ntohs(peers6[i].sin6_port) + 2);

                uint64_t nonce = random_nonce();
                engine->reflects6[i].nonce = nonce;
                engine->reflects6[i].received = 0;

                jbn_reflect_req_t req = {
                    .magic = JBN_REFLECT_MAGIC,
                    .nonce = nonce,
                };

                sendto(engine->sock6, (const char *)&req, (int)sizeof(req), 0,
                       (struct sockaddr *)&target, sizeof(target));
                engine->reflects6_sent++;
            }
            total += to_send;
        }
    }

    return total > 0 ? total : -1;
}

int jbn_nat_punch(jbn_nat_engine_t *engine,
                  const struct sockaddr_in *peer_addr,
                  const uint8_t room_id[20],
                  jbn_nat_punch_cb cb, void *ctx)
{
    int slot = -1;
    for (int i = 0; i < engine->punch_count; i++) {
        if (!engine->punches[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (engine->punch_count >= 8)
            return -1;
        slot = engine->punch_count++;
    }

    engine->punches[slot].active = 1;
    engine->punches[slot].peer_addr = *peer_addr;
    memcpy(engine->punches[slot].room_id, room_id, 20);
    engine->punches[slot].cb = cb;
    engine->punches[slot].ctx = ctx;
    engine->punches[slot].attempts = 0;
    engine->punches[slot].start_ms = jbn_platform_time_ms();

    /* Send first punch packet immediately */
    jbn_punch_pkt_t pkt = { .magic = JBN_PUNCH_MAGIC };
    memcpy(pkt.room_id, room_id, 20);
    /* sender_id would come from identity — set by caller or filled here */

    sendto(engine->sock, (const char *)&pkt, (int)sizeof(pkt), 0,
           (struct sockaddr *)peer_addr, sizeof(*peer_addr));
    engine->punches[slot].attempts = 1;

    return 0;
}

const jbn_nat_info_t *jbn_nat_info(const jbn_nat_engine_t *engine)
{
    return &engine->info;
}

void jbn_nat_tick(jbn_nat_engine_t *engine)
{
    uint64_t now = jbn_platform_time_ms();

    for (int i = 0; i < engine->punch_count; i++) {
        if (!engine->punches[i].active)
            continue;

        uint64_t elapsed = now - engine->punches[i].start_ms;

        /* Timeout */
        if (elapsed >= JBN_NAT_PUNCH_TIMEOUT_MS) {
            engine->punches[i].active = 0;
            JBN_LOG_WARN("NAT punch timed out after %d attempts",
                         engine->punches[i].attempts);
            if (engine->punches[i].cb)
                engine->punches[i].cb(engine->punches[i].ctx, 0, NULL);
            continue;
        }

        /* Retransmit at JBN_NAT_PUNCH_INTERVAL_MS intervals */
        if (engine->punches[i].attempts < JBN_NAT_PUNCH_ATTEMPTS) {
            uint64_t next_send = engine->punches[i].start_ms +
                                 (uint64_t)engine->punches[i].attempts * JBN_NAT_PUNCH_INTERVAL_MS;
            if (now >= next_send) {
                jbn_punch_pkt_t pkt = { .magic = JBN_PUNCH_MAGIC };
                memcpy(pkt.room_id, engine->punches[i].room_id, 20);

                sendto(engine->sock, (const char *)&pkt, (int)sizeof(pkt), 0,
                       (struct sockaddr *)&engine->punches[i].peer_addr,
                       sizeof(engine->punches[i].peer_addr));
                engine->punches[i].attempts++;
            }
        }
    }
}

const char *jbn_nat_type_str(jbn_nat_type_t type)
{
    switch (type) {
    case JBN_NAT_UNKNOWN:         return "unknown";
    case JBN_NAT_NONE:            return "none";
    case JBN_NAT_FULL_CONE:       return "full_cone";
    case JBN_NAT_RESTRICTED:      return "restricted";
    case JBN_NAT_PORT_RESTRICTED: return "port_restricted";
    case JBN_NAT_SYMMETRIC:       return "symmetric";
    }
    return "unknown";
}
