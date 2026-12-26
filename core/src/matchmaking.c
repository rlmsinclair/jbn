#include "jbn/matchmaking.h"
#include "jbn/config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

static void generate_room_id(uint8_t room_id[JBN_ROOM_ID_SIZE])
{
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) {
        fread(room_id, 1, JBN_ROOM_ID_SIZE, f);
        fclose(f);
    }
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
    /* TODO: Track heartbeats from host, trigger migration if missed */
    return 0;
}

int jbn_mm_propose_migration(jbn_matchmaking_t *mm, uint32_t new_host_peer_id)
{
    /* TODO: Broadcast migration proposal to all peers, await majority vote */
    (void)new_host_peer_id;
    return 0;
}

int jbn_mm_accept_migration(jbn_matchmaking_t *mm)
{
    /* TODO: Accept host role, announce to room */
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
            /* Forward to game via IPC — handled by daemon's session manager */
            break;
        }
    }

    return count;
}
