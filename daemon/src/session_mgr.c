#include "session_mgr.h"
#include "jbn/platform.h"
#include "jbn/config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct jbn_session_mgr {
    jbn_transport_t   *transport;
    jbn_matchmaking_t *mm;

    /* Host heartbeat tracking */
    uint64_t last_heartbeat_sent;
    uint64_t last_heartbeat_recv;
    int      missed_heartbeats;

    /* Migration voting */
    struct {
        int      active;
        uint8_t  candidate_node_id[20];
        int      votes_for;
        int      votes_against;
        int      total_voters;
    } migration;

    uint32_t msg_seq;
};

jbn_session_mgr_t *jbn_session_create(jbn_transport_t *transport,
                                       jbn_matchmaking_t *mm)
{
    jbn_session_mgr_t *sm = calloc(1, sizeof(*sm));
    if (!sm)
        return NULL;

    sm->transport = transport;
    sm->mm = mm;
    sm->msg_seq = 1;

    return sm;
}

void jbn_session_destroy(jbn_session_mgr_t *sm)
{
    free(sm);
}

static void send_control_msg(jbn_session_mgr_t *sm, jbn_peer_t *peer,
                             jbn_msg_type_t type, const void *payload,
                             uint16_t payload_len)
{
    uint8_t buf[JBN_MSG_HEADER_SIZE + 256];
    jbn_msg_header_t *hdr = (jbn_msg_header_t *)buf;

    jbn_msg_init(hdr, type, payload_len, sm->msg_seq++);
    if (payload && payload_len > 0)
        memcpy(buf + JBN_MSG_HEADER_SIZE, payload, payload_len);

    if (peer) {
        jbn_transport_send(sm->transport, peer, JBN_ENET_CHANNEL_CONTROL,
                          buf, JBN_MSG_HEADER_SIZE + payload_len, 1);
    } else {
        jbn_transport_broadcast(sm->transport, JBN_ENET_CHANNEL_CONTROL,
                               buf, JBN_MSG_HEADER_SIZE + payload_len, 1);
    }
}

static void send_heartbeat(jbn_session_mgr_t *sm)
{
    const jbn_room_t *room = jbn_mm_current_room(sm->mm);
    if (!room || !room->is_host)
        return;

    jbn_msg_heartbeat_t hb = {
        .timestamp_ms = jbn_platform_time_ms(),
        .player_count = room->cur_players,
    };

    send_control_msg(sm, NULL, JBN_MSG_HEARTBEAT, &hb, sizeof(hb));
    sm->last_heartbeat_sent = jbn_platform_time_ms();
}

static void check_host_alive(jbn_session_mgr_t *sm)
{
    const jbn_room_t *room = jbn_mm_current_room(sm->mm);
    if (!room || room->is_host)
        return;

    uint64_t now = jbn_platform_time_ms();

    if (sm->last_heartbeat_recv == 0) {
        sm->last_heartbeat_recv = now;
        return;
    }

    uint64_t elapsed = now - sm->last_heartbeat_recv;
    int missed = (int)(elapsed / JBN_HOST_HEARTBEAT_MS);

    if (missed > sm->missed_heartbeats) {
        sm->missed_heartbeats = missed;

        if (missed >= JBN_HOST_MISS_THRESHOLD) {
            JBN_LOG_WARN("Host missed %d heartbeats, broadcasting suspect",
                         missed);

            jbn_msg_host_suspect_t suspect = {
                .missed_beats = (uint8_t)missed,
            };
            send_control_msg(sm, NULL, JBN_MSG_HOST_SUSPECT,
                           &suspect, sizeof(suspect));
        }
    }
}

static void handle_heartbeat(jbn_session_mgr_t *sm, const jbn_msg_heartbeat_t *hb)
{
    sm->last_heartbeat_recv = jbn_platform_time_ms();
    sm->missed_heartbeats = 0;
    (void)hb;
}

static void handle_rtt_ping(jbn_session_mgr_t *sm, jbn_peer_t *peer,
                            const jbn_msg_rtt_ping_t *ping)
{
    jbn_msg_rtt_pong_t pong = { .send_time_ms = ping->send_time_ms };
    send_control_msg(sm, peer, JBN_MSG_RTT_PONG, &pong, sizeof(pong));
}

static void handle_rtt_pong(jbn_session_mgr_t *sm, jbn_peer_t *peer,
                            const jbn_msg_rtt_pong_t *pong)
{
    (void)sm;
    uint64_t now = jbn_platform_time_ms();
    uint64_t rtt = now - pong->send_time_ms;
    peer->rtt_ms = (uint32_t)rtt;
}

static void handle_host_claim(jbn_session_mgr_t *sm,
                              const jbn_msg_host_claim_t *claim)
{
    JBN_LOG_INFO("New host claimed with score %.2f", claim->host_score);
    sm->last_heartbeat_recv = jbn_platform_time_ms();
    sm->missed_heartbeats = 0;
    sm->migration.active = 0;
}

static void handle_migrate_propose(jbn_session_mgr_t *sm, jbn_peer_t *peer,
                                   const jbn_msg_migrate_propose_t *prop)
{
    /* Auto-approve if candidate has significantly better score */
    int approve = prop->candidate_score > prop->current_score * (1.0f + JBN_HOST_MIGRATION_THRESHOLD);

    jbn_msg_migrate_vote_t vote = { .approve = (uint8_t)approve };
    send_control_msg(sm, peer, JBN_MSG_MIGRATE_VOTE, &vote, sizeof(vote));
}

void jbn_session_tick(jbn_session_mgr_t *sm)
{
    const jbn_room_t *room = jbn_mm_current_room(sm->mm);
    if (!room)
        return;

    uint64_t now = jbn_platform_time_ms();

    /* Send heartbeats if we're host */
    if (room->is_host) {
        if (now - sm->last_heartbeat_sent >= JBN_HOST_HEARTBEAT_MS)
            send_heartbeat(sm);
    } else {
        check_host_alive(sm);
    }

    /* Process transport events */
    jbn_transport_event_t events[16];
    int count = jbn_transport_service(sm->transport, 0, events, 16);

    for (int i = 0; i < count; i++) {
        switch (events[i].type) {
        case JBN_TRANSPORT_CONNECT:
            JBN_LOG_INFO("Peer connected (id=%u, rtt=%ums)",
                         events[i].peer->id, events[i].peer->rtt_ms);

            /* Send RTT ping to measure latency */
            jbn_msg_rtt_ping_t ping = { .send_time_ms = jbn_platform_time_ms() };
            send_control_msg(sm, events[i].peer, JBN_MSG_RTT_PING,
                           &ping, sizeof(ping));
            break;

        case JBN_TRANSPORT_DISCONNECT:
            JBN_LOG_INFO("Peer disconnected (id=%u)", events[i].peer->id);
            break;

        case JBN_TRANSPORT_RECEIVE:
            if (events[i].channel == JBN_ENET_CHANNEL_CONTROL) {
                jbn_session_handle_msg(sm, events[i].peer,
                                      events[i].data, events[i].data_len);
            }
            break;
        }
    }
}

void jbn_session_handle_msg(jbn_session_mgr_t *sm, jbn_peer_t *peer,
                            const uint8_t *data, size_t len)
{
    const jbn_msg_header_t *hdr = (const jbn_msg_header_t *)data;

    if (jbn_msg_validate(hdr, len) != 0)
        return;

    const void *payload = data + JBN_MSG_HEADER_SIZE;

    switch ((jbn_msg_type_t)hdr->type) {
    case JBN_MSG_HEARTBEAT:
        if (hdr->payload_len >= sizeof(jbn_msg_heartbeat_t))
            handle_heartbeat(sm, payload);
        break;

    case JBN_MSG_RTT_PING:
        if (hdr->payload_len >= sizeof(jbn_msg_rtt_ping_t))
            handle_rtt_ping(sm, peer, payload);
        break;

    case JBN_MSG_RTT_PONG:
        if (hdr->payload_len >= sizeof(jbn_msg_rtt_pong_t))
            handle_rtt_pong(sm, peer, payload);
        break;

    case JBN_MSG_HOST_CLAIM:
        if (hdr->payload_len >= sizeof(jbn_msg_host_claim_t))
            handle_host_claim(sm, payload);
        break;

    case JBN_MSG_MIGRATE_PROPOSE:
        if (hdr->payload_len >= sizeof(jbn_msg_migrate_propose_t))
            handle_migrate_propose(sm, peer, payload);
        break;

    case JBN_MSG_HOST_SUSPECT:
        JBN_LOG_WARN("Peer %u reports host suspect", peer->id);
        break;

    default:
        break;
    }
}
