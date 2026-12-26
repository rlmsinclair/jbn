#include "jbn/nat.h"
#include "jbn/config.h"
#include "jbn/platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef JBN_PLATFORM_HAS_POSIX
#include <unistd.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#endif

struct jbn_nat_engine {
    jbn_dht_node_t  *dht;
    int              sock;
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
    engine->info.type = JBN_NAT_UNKNOWN;

    return engine;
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
    setsockopt(engine->sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(engine->port),
        .sin_addr.s_addr = INADDR_ANY,
    };

    if (bind(engine->sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(engine->sock);
        engine->sock = -1;
        return -1;
    }

    return 0;
}

void jbn_nat_stop(jbn_nat_engine_t *engine)
{
    if (engine->sock >= 0) {
        close(engine->sock);
        engine->sock = -1;
    }
}

int jbn_nat_fd(const jbn_nat_engine_t *engine)
{
    return engine->sock;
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
    }

    sendto(engine->sock, &rsp, sizeof(rsp), 0, from, fromlen);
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
        /* All responses show same IP:port — Full Cone or no NAT */
        /* TODO: secondary test to distinguish Full Cone vs Port Restricted */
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
        sendto(engine->sock, &ack, sizeof(ack), 0,
               (struct sockaddr *)from, sizeof(*from));

        if (engine->punches[i].cb) {
            engine->punches[i].cb(engine->punches[i].ctx, 1,
                                  from);
        }
        return;
    }
}

int jbn_nat_process(jbn_nat_engine_t *engine)
{
    uint8_t buf[256];
    struct sockaddr_storage from;
    socklen_t fromlen = sizeof(from);

    int n = recvfrom(engine->sock, buf, sizeof(buf), MSG_DONTWAIT,
                     (struct sockaddr *)&from, &fromlen);
    if (n <= 0)
        return 0;

    if (n >= (int)sizeof(uint64_t)) {
        uint64_t magic;
        memcpy(&magic, buf, sizeof(magic));

        if (magic == JBN_REFLECT_MAGIC) {
            if (n >= (int)sizeof(jbn_reflect_req_t)) {
                /* Could be a request or response — distinguish by size */
                if (n == sizeof(jbn_reflect_req_t)) {
                    jbn_nat_handle_reflect(engine, (struct sockaddr *)&from,
                                           fromlen, (jbn_reflect_req_t *)buf);
                } else if (n >= (int)sizeof(jbn_reflect_rsp_t)) {
                    handle_reflect_response(engine, (jbn_reflect_rsp_t *)buf);
                }
            }
        } else if (magic == JBN_PUNCH_MAGIC && n >= (int)sizeof(jbn_punch_pkt_t)) {
            handle_punch_packet(engine, (struct sockaddr_in *)&from,
                               (jbn_punch_pkt_t *)buf);
        } else if (magic == JBN_PUNCH_ACK_MAGIC && n >= (int)sizeof(jbn_punch_pkt_t)) {
            /* ACK for our punch — same handling */
            handle_punch_packet(engine, (struct sockaddr_in *)&from,
                               (jbn_punch_pkt_t *)buf);
        }
    }

    return 1;
}

int jbn_nat_discover(jbn_nat_engine_t *engine)
{
    engine->reflects_sent = 0;
    engine->reflects_received = 0;
    memset(engine->reflects, 0, sizeof(engine->reflects));

    struct sockaddr_in peers[JBN_NAT_REFLECT_COUNT];
    int count = jbn_dht_get_reflect_peers(engine->dht, peers, JBN_NAT_REFLECT_COUNT);

    if (count <= 0) {
        JBN_LOG_WARN("NAT discovery: no DHT peers available for reflection");
        return -1;
    }

    JBN_LOG_INFO("NAT discovery: sending reflect requests to %d peers", count);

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

        sendto(engine->sock, &req, sizeof(req), 0,
               (struct sockaddr *)&target, sizeof(target));
        engine->reflects_sent++;
    }

    return count;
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
    engine->punches[slot].start_ms = now_ms();

    /* Send first punch packet immediately */
    jbn_punch_pkt_t pkt = { .magic = JBN_PUNCH_MAGIC };
    memcpy(pkt.room_id, room_id, 20);
    /* sender_id would come from identity — set by caller or filled here */

    sendto(engine->sock, &pkt, sizeof(pkt), 0,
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

                sendto(engine->sock, &pkt, sizeof(pkt), 0,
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
