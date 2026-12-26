#include "jbn/matchmaking.h"
#include "jbn/config.h"
#include "jbn/platform.h"
#include "jbn/protocol.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

struct jbn_matchmaking {
    jbn_dht_node_t  *dht;
    jbn_transport_t *transport;
    jbn_room_t       current_room;
    int              in_room;

    /* Search accumulator */
    struct {
        jbn_room_search_result_t *results;
        int                       count;
        int                       max;
        int                       done;
    } search;

    /* Host health tracking (used by non-host peers) */
    uint64_t last_heartbeat_recv;
    int      missed_heartbeats;
    int      suspect_sent;

    /* Heartbeat send timer (used by host) */
    uint64_t last_heartbeat_sent;

    /* Migration voting state */
    struct {
        int      active;
        uint8_t  candidate_node_id[20];
        uint32_t candidate_peer_id;
        float    candidate_score;
        int      votes_for;
        int      votes_against;
        int      total_voters;
    } migration;

    /* Message sequence counter */
    uint32_t msg_seq;
};

jbn_matchmaking_t *jbn_mm_create(jbn_dht_node_t *dht, jbn_transport_t *transport)
{
    jbn_matchmaking_t *mm = calloc(1, sizeof(*mm));
    if (!mm)
        return NULL;

    mm->dht = dht;
    mm->transport = transport;
    return mm;
}

void jbn_mm_destroy(jbn_matchmaking_t *mm)
{
    if (!mm)
        return;
    free(mm);
}

/* --- Internal helpers --- */

static void mm_send_control(jbn_matchmaking_t *mm, jbn_peer_t *peer,
                            jbn_msg_type_t type, const void *payload,
                            uint16_t payload_len)
{
    uint8_t buf[JBN_MSG_HEADER_SIZE + 256];
    jbn_msg_header_t *hdr = (jbn_msg_header_t *)buf;

    jbn_msg_init(hdr, type, payload_len, mm->msg_seq++);
    if (payload && payload_len > 0)
        memcpy(buf + JBN_MSG_HEADER_SIZE, payload, payload_len);

    if (peer) {
        jbn_transport_send(mm->transport, peer, JBN_ENET_CHANNEL_CONTROL,
                           buf, JBN_MSG_HEADER_SIZE + payload_len, 1);
    } else {
        jbn_transport_broadcast(mm->transport, JBN_ENET_CHANNEL_CONTROL,
                                buf, JBN_MSG_HEADER_SIZE + payload_len, 1);
    }
}

/* Forward declaration — called when migration vote reaches majority */
static void mm_finalize_migration(jbn_matchmaking_t *mm);

static void generate_room_id(uint8_t room_id[JBN_ROOM_ID_SIZE])
{
    jbn_platform_random(room_id, JBN_ROOM_ID_SIZE);
}

int jbn_mm_create_room(jbn_matchmaking_t *mm, const char *title_id,
                       uint8_t max_players, uint16_t flags,
                       const char *password, jbn_room_t **out)
{
    if (mm->in_room)
        return -1;

    jbn_room_t *room = &mm->current_room;
    memset(room, 0, sizeof(*room));

    generate_room_id(room->room_id);
    snprintf(room->title_id, JBN_TITLE_ID_SIZE, "%s", title_id);
    room->state = JBN_ROOM_HOSTING;
    room->is_host = 1;
    room->cur_players = 1;
    room->max_players = max_players;
    room->flags = flags;

    if (password)
        snprintf(room->password, JBN_ROOM_PASSWORD_MAX, "%s", password);

    /* Announce to DHT */
    uint8_t rooms_key[20];
    jbn_dht_make_key(rooms_key, JBN_DHT_KEY_ROOMS, title_id, NULL);
    jbn_dht_announce(mm->dht, rooms_key, JBN_P2P_PORT);

    uint8_t active_key[20];
    jbn_dht_make_key(active_key, JBN_DHT_KEY_ACTIVE, title_id, NULL);
    jbn_dht_announce(mm->dht, active_key, JBN_P2P_PORT);

    mm->in_room = 1;
    if (out)
        *out = room;

    return 0;
}

static void search_callback(void *ctx, const uint8_t *info_hash,
                             const jbn_dht_peer_t *peers, int num_peers)
{
    jbn_matchmaking_t *mm = ctx;

    for (int i = 0; i < num_peers && mm->search.count < mm->search.max; i++) {
        jbn_room_search_result_t *r = &mm->search.results[mm->search.count];

        /* Extract room metadata from peer ID encoding */
        const jbn_room_meta_t *meta = (const jbn_room_meta_t *)peers[i].id;
        memcpy(r->room_id, meta->room_id_prefix, 8);
        memset(r->room_id + 8, 0, 12);

        const struct sockaddr_in *sin = (const struct sockaddr_in *)&peers[i].addr;
        r->host_addr = *sin;
        r->cur_players = meta->cur_players;
        r->max_players = meta->max_players;
        r->flags = meta->flags;
        r->region = meta->region;
        r->mode = meta->mode;

        mm->search.count++;
    }
}

int jbn_mm_search_rooms(jbn_matchmaking_t *mm, const char *title_id,
                        jbn_room_search_result_t *results, int max_results,
                        int timeout_ms)
{
    uint8_t key[20];
    jbn_dht_make_key(key, JBN_DHT_KEY_ROOMS, title_id, NULL);

    mm->search.results = results;
    mm->search.count = 0;
    mm->search.max = max_results;
    mm->search.done = 0;

    jbn_dht_search(mm->dht, key, search_callback, mm);

    /* The actual results come asynchronously via DHT callbacks.
     * The caller should poll jbn_mm_process() and check search.count. */
    return 0;
}

int jbn_mm_join_room(jbn_matchmaking_t *mm, const uint8_t room_id[JBN_ROOM_ID_SIZE],
                     const struct sockaddr_in *host_addr)
{
    if (mm->in_room)
        return -1;

    jbn_room_t *room = &mm->current_room;
    memset(room, 0, sizeof(*room));

    memcpy(room->room_id, room_id, JBN_ROOM_ID_SIZE);
    room->state = JBN_ROOM_JOINED;
    room->is_host = 0;

    /* Initiate ENet connection to host */
    jbn_transport_connect(mm->transport, host_addr, NULL);

    mm->in_room = 1;
    return 0;
}

int jbn_mm_leave_room(jbn_matchmaking_t *mm)
{
    if (!mm->in_room)
        return -1;

    /* Disconnect all peers */
    jbn_peer_t *peers[JBN_MAX_ROOM_MEMBERS];
    int count = jbn_transport_get_peers(mm->transport, peers, JBN_MAX_ROOM_MEMBERS);
    for (int i = 0; i < count; i++)
        jbn_transport_disconnect(mm->transport, peers[i]);

    memset(&mm->current_room, 0, sizeof(mm->current_room));
    mm->in_room = 0;
    return 0;
}

const jbn_room_t *jbn_mm_current_room(const jbn_matchmaking_t *mm)
{
    return mm->in_room ? &mm->current_room : NULL;
}

int jbn_mm_check_host_health(jbn_matchmaking_t *mm)
{
    if (!mm->in_room || mm->current_room.is_host)
        return 0;

    /* Don't re-enter while a migration vote is already running */
    if (mm->migration.active)
        return 0;

    uint64_t now = jbn_platform_time_ms();

    /* First call: seed the timestamp so elapsed starts at zero */
    if (mm->last_heartbeat_recv == 0) {
        mm->last_heartbeat_recv = now;
        return 0;
    }

    uint64_t elapsed = now - mm->last_heartbeat_recv;
    int missed = (int)(elapsed / JBN_HOST_HEARTBEAT_MS);

    if (missed <= mm->missed_heartbeats)
        return 0;  /* No new misses since last check */

    mm->missed_heartbeats = missed;

    if (missed < JBN_HOST_MISS_THRESHOLD)
        return 0;

    /* 3+ consecutive heartbeats missed — broadcast HOST_SUSPECT */
    if (!mm->suspect_sent) {
        JBN_LOG_WARN("Host missed %d heartbeats, broadcasting suspect", missed);

        jbn_msg_host_suspect_t suspect;
        memset(&suspect, 0, sizeof(suspect));
        suspect.missed_beats = (uint8_t)(missed > 255 ? 255 : missed);

        mm_send_control(mm, NULL, JBN_MSG_HOST_SUSPECT,
                        &suspect, sizeof(suspect));
        mm->suspect_sent = 1;
    }

    /* Select the best migration candidate: connected peer with lowest RTT */
    jbn_peer_t *peers[JBN_MAX_ROOM_MEMBERS];
    int count = jbn_transport_get_peers(mm->transport,
                                        peers, JBN_MAX_ROOM_MEMBERS);

    uint32_t best_rtt = UINT32_MAX;
    uint32_t best_peer_id = 0;

    for (int i = 0; i < count; i++) {
        if (peers[i]->state != JBN_PEER_CONNECTED)
            continue;
        uint32_t rtt = peers[i]->rtt_ms > 0 ? peers[i]->rtt_ms : 1;
        if (rtt < best_rtt) {
            best_rtt = rtt;
            best_peer_id = peers[i]->id;
        }
    }

    /* If no reachable peers remain, nominate self (peer_id 0) */
    if (best_peer_id == 0)
        return jbn_mm_propose_migration(mm, 0);

    return jbn_mm_propose_migration(mm, best_peer_id);
}

int jbn_mm_propose_migration(jbn_matchmaking_t *mm, uint32_t new_host_peer_id)
{
    if (!mm->in_room)
        return -1;
    if (mm->migration.active)
        return -1;

    jbn_peer_t *peers[JBN_MAX_ROOM_MEMBERS];
    int peer_count = jbn_transport_get_peers(mm->transport,
                                             peers, JBN_MAX_ROOM_MEMBERS);

    /* Resolve candidate and compute quality score = 1 / avg_rtt */
    jbn_peer_t *candidate = NULL;
    float candidate_score;

    if (new_host_peer_id == 0) {
        /*
         * Self-nomination (no reachable peers, or we have the best score).
         * Use a high default score since local RTT is effectively zero.
         */
        candidate_score = 1.0f;
    } else {
        candidate = jbn_transport_peer_by_id(mm->transport, new_host_peer_id);
        if (!candidate)
            return -1;
        uint32_t rtt = candidate->rtt_ms > 0 ? candidate->rtt_ms : 1;
        candidate_score = 1.0f / (float)rtt;
    }

    /* Initialise vote tracking */
    mm->migration.active = 1;
    mm->migration.candidate_peer_id = new_host_peer_id;
    mm->migration.candidate_score = candidate_score;
    mm->migration.votes_for = 1;        /* Proposer auto-votes yes */
    mm->migration.votes_against = 0;
    mm->migration.total_voters = peer_count > 0 ? peer_count : 1;

    if (candidate)
        memcpy(mm->migration.candidate_node_id, candidate->node_id, 20);
    else
        memset(mm->migration.candidate_node_id, 0, 20);

    /* Build and broadcast MIGRATE_PROPOSE */
    jbn_msg_migrate_propose_t prop;
    memset(&prop, 0, sizeof(prop));
    if (candidate)
        memcpy(prop.candidate_node_id, candidate->node_id, 20);
    prop.candidate_score = candidate_score;
    prop.current_score   = 0.0f;  /* Host presumed dead */

    mm_send_control(mm, NULL, JBN_MSG_MIGRATE_PROPOSE,
                    &prop, sizeof(prop));

    JBN_LOG_INFO("Proposed host migration (candidate peer_id=%u, score=%.4f)",
                 new_host_peer_id, candidate_score);

    /* If we already hold majority (e.g. single-peer room), finalise now */
    if (mm->migration.votes_for > mm->migration.total_voters / 2)
        mm_finalize_migration(mm);

    return 0;
}

int jbn_mm_accept_migration(jbn_matchmaking_t *mm)
{
    if (!mm->in_room)
        return -1;

    jbn_room_t *room = &mm->current_room;

    /* Claim the host role */
    room->is_host = 1;
    room->state   = JBN_ROOM_HOSTING;

    /* Use the migration score if we were the voted candidate, else default */
    float score = mm->migration.active ? mm->migration.candidate_score : 1.0f;

    /* Broadcast HOST_CLAIM so every peer recognises us */
    jbn_msg_host_claim_t claim;
    memset(&claim, 0, sizeof(claim));
    memcpy(claim.new_host_node_id, mm->migration.candidate_node_id, 20);
    claim.host_score = score;

    mm_send_control(mm, NULL, JBN_MSG_HOST_CLAIM, &claim, sizeof(claim));

    /* Reset all heartbeat / migration state */
    mm->last_heartbeat_sent = jbn_platform_time_ms();
    mm->last_heartbeat_recv = 0;
    mm->missed_heartbeats   = 0;
    mm->suspect_sent        = 0;
    memset(&mm->migration, 0, sizeof(mm->migration));

    /* Re-announce the room on the DHT so new joiners can find us */
    uint8_t rooms_key[20];
    jbn_dht_make_key(rooms_key, JBN_DHT_KEY_ROOMS, room->title_id, NULL);
    jbn_dht_announce(mm->dht, rooms_key, JBN_P2P_PORT);

    uint8_t active_key[20];
    jbn_dht_make_key(active_key, JBN_DHT_KEY_ACTIVE, room->title_id, NULL);
    jbn_dht_announce(mm->dht, active_key, JBN_P2P_PORT);

    JBN_LOG_INFO("Accepted host role (score=%.4f), re-announced to DHT", score);

    return 0;
}

static void active_count_cb(void *ctx, const uint8_t *info_hash,
                             const jbn_dht_peer_t *peers, int num_peers)
{
    int *count = ctx;
    *count += num_peers;
}

int jbn_mm_estimate_players(jbn_matchmaking_t *mm, const char *title_id)
{
    uint8_t key[20];
    jbn_dht_make_key(key, JBN_DHT_KEY_ACTIVE, title_id, NULL);

    int count = 0;
    jbn_dht_search(mm->dht, key, active_count_cb, &count);

    /* Async — returns 0 immediately, actual count accumulates via callbacks */
    return count;
}

int jbn_mm_send_message(jbn_matchmaking_t *mm, uint8_t channel,
                        const uint8_t *data, size_t len, int reliable)
{
    if (!mm->in_room)
        return -1;

    return jbn_transport_broadcast(mm->transport, channel, data, len, reliable);
}

/* --- Migration vote finalisation --- */

static void mm_finalize_migration(jbn_matchmaking_t *mm)
{
    JBN_LOG_INFO("Migration vote passed (%d/%d in favour)",
                 mm->migration.votes_for, mm->migration.total_voters);

    if (mm->migration.candidate_peer_id == 0) {
        /* We nominated ourselves — accept the host role directly */
        jbn_mm_accept_migration(mm);
    } else {
        /*
         * A remote peer won the vote.  Every peer (including the
         * candidate) independently tallies votes and the candidate
         * calls accept_migration on its own side once it reaches
         * majority.  Reset our local migration state and wait for
         * the HOST_CLAIM broadcast from the new host.
         */
        mm->suspect_sent      = 0;
        mm->missed_heartbeats = 0;
        mm->last_heartbeat_recv = jbn_platform_time_ms();
        memset(&mm->migration, 0, sizeof(mm->migration));
    }
}

/* --- Control-channel message handler (called from jbn_mm_process) --- */

static void mm_handle_control(jbn_matchmaking_t *mm, jbn_peer_t *peer,
                              const jbn_msg_header_t *hdr,
                              const void *payload)
{
    (void)peer;

    switch ((jbn_msg_type_t)hdr->type) {

    case JBN_MSG_HEARTBEAT:
        if (hdr->payload_len >= sizeof(jbn_msg_heartbeat_t)) {
            mm->last_heartbeat_recv = jbn_platform_time_ms();
            mm->missed_heartbeats   = 0;
            mm->suspect_sent        = 0;
        }
        break;

    case JBN_MSG_MIGRATE_VOTE:
        if (hdr->payload_len >= sizeof(jbn_msg_migrate_vote_t) &&
            mm->migration.active) {
            const jbn_msg_migrate_vote_t *vote = payload;

            if (vote->approve)
                mm->migration.votes_for++;
            else
                mm->migration.votes_against++;

            /* Check for majority in either direction */
            int half = mm->migration.total_voters / 2;
            if (mm->migration.votes_for > half) {
                mm_finalize_migration(mm);
            } else if (mm->migration.votes_against > half) {
                JBN_LOG_INFO("Migration vote rejected (%d/%d against)",
                             mm->migration.votes_against,
                             mm->migration.total_voters);
                memset(&mm->migration, 0, sizeof(mm->migration));
                mm->suspect_sent = 0;
            }
        }
        break;

    case JBN_MSG_HOST_CLAIM:
        if (hdr->payload_len >= sizeof(jbn_msg_host_claim_t)) {
            /* Another peer has claimed host — accept it */
            mm->current_room.is_host  = 0;
            mm->current_room.state    = JBN_ROOM_JOINED;
            mm->last_heartbeat_recv   = jbn_platform_time_ms();
            mm->missed_heartbeats     = 0;
            mm->suspect_sent          = 0;
            memset(&mm->migration, 0, sizeof(mm->migration));
        }
        break;

    default:
        break;
    }
}

int jbn_mm_process(jbn_matchmaking_t *mm)
{
    if (!mm->in_room)
        return 0;

    /* Service transport events */
    jbn_transport_event_t events[16];
    int count = jbn_transport_service(mm->transport, 0, events, 16);

    for (int i = 0; i < count; i++) {
        switch (events[i].type) {
        case JBN_TRANSPORT_CONNECT:
            if (mm->current_room.cur_players < mm->current_room.max_players)
                mm->current_room.cur_players++;
            break;

        case JBN_TRANSPORT_DISCONNECT:
            if (mm->current_room.cur_players > 0)
                mm->current_room.cur_players--;
            break;

        case JBN_TRANSPORT_RECEIVE:
            /* Dispatch control-channel messages for host-migration logic */
            if (events[i].channel == JBN_ENET_CHANNEL_CONTROL &&
                events[i].data_len >= JBN_MSG_HEADER_SIZE) {
                const jbn_msg_header_t *hdr =
                    (const jbn_msg_header_t *)events[i].data;
                if (jbn_msg_validate(hdr, events[i].data_len) == 0) {
                    mm_handle_control(mm, events[i].peer, hdr,
                                      events[i].data + JBN_MSG_HEADER_SIZE);
                }
            }
            /* Other channels forwarded to game via IPC by the daemon */
            break;
        }
    }

    return count;
}

int jbn_mm_active_games(jbn_matchmaking_t *mm, jbn_game_stats_t *out,
                        int max_games)
{
    if (!mm || !out || max_games <= 0) return 0;

    int count = 0;
    if (mm->in_room && count < max_games) {
        snprintf(out[count].title_id, sizeof(out[count].title_id),
                 "%s", mm->current_room.title_id);
        out[count].player_count = mm->current_room.cur_players;
        out[count].room_count = 1;
        count++;
    }
    return count;
}

int jbn_mm_kick_peer(jbn_matchmaking_t *mm, const uint8_t node_id[20])
{
    if (!mm || !mm->in_room || !mm->current_room.is_host)
        return -1;

    for (int i = 0; i < mm->current_room.member_count; i++) {
        if (memcmp(mm->current_room.members[i].node_id, node_id, 20) == 0) {
            jbn_transport_disconnect_peer(mm->transport,
                                          mm->current_room.members[i].peer_id);
            memmove(&mm->current_room.members[i],
                    &mm->current_room.members[i + 1],
                    sizeof(jbn_room_member_t) *
                        (mm->current_room.member_count - i - 1));
            mm->current_room.member_count--;
            mm->current_room.cur_players--;
            return 0;
        }
    }
    return -1;
}
