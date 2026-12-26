#include "jbn/transport.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <enet/enet.h>

struct jbn_transport {
    ENetHost   *host;
    int         port;
    int         max_peers;
    jbn_peer_t  peers[JBN_MAX_ROOM_MEMBERS];
    int         peer_count;
    uint32_t    next_peer_id;
};

jbn_transport_t *jbn_transport_create(int port, int max_peers)
{
    jbn_transport_t *t = calloc(1, sizeof(*t));
    if (!t)
        return NULL;

    t->port = port;
    t->max_peers = max_peers > JBN_MAX_ROOM_MEMBERS ? JBN_MAX_ROOM_MEMBERS : max_peers;
    t->next_peer_id = 1;

    return t;
}

void jbn_transport_destroy(jbn_transport_t *t)
{
    if (!t)
        return;
    jbn_transport_stop(t);
    free(t);
}

int jbn_transport_start(jbn_transport_t *t)
{
    if (enet_initialize() != 0)
        return -1;

    ENetAddress addr = {
        .host = ENET_HOST_ANY,
        .port = (enet_uint16)t->port,
    };

    t->host = enet_host_create(&addr, t->max_peers, JBN_ENET_MAX_CHANNELS,
                               0, 0);
    if (!t->host) {
        enet_deinitialize();
        return -1;
    }

    return 0;
}

void jbn_transport_stop(jbn_transport_t *t)
{
    if (t->host) {
        /* Disconnect all peers */
        for (int i = 0; i < t->peer_count; i++) {
            if (t->peers[i].enet_peer) {
                enet_peer_disconnect_now(t->peers[i].enet_peer, 0);
            }
        }
        enet_host_destroy(t->host);
        t->host = NULL;
        enet_deinitialize();
    }
    t->peer_count = 0;
}

static jbn_peer_t *find_peer_by_enet(jbn_transport_t *t, ENetPeer *epeer)
{
    for (int i = 0; i < t->peer_count; i++) {
        if (t->peers[i].enet_peer == epeer)
            return &t->peers[i];
    }
    return NULL;
}

static jbn_peer_t *alloc_peer(jbn_transport_t *t, ENetPeer *epeer)
{
    if (t->peer_count >= t->max_peers)
        return NULL;

    jbn_peer_t *p = &t->peers[t->peer_count++];
    memset(p, 0, sizeof(*p));
    p->id = t->next_peer_id++;
    p->enet_peer = epeer;
    p->state = JBN_PEER_CONNECTING;
    return p;
}

static void remove_peer(jbn_transport_t *t, jbn_peer_t *p)
{
    int idx = (int)(p - t->peers);
    if (idx < 0 || idx >= t->peer_count)
        return;

    if (idx < t->peer_count - 1) {
        memmove(&t->peers[idx], &t->peers[idx + 1],
                sizeof(jbn_peer_t) * (t->peer_count - idx - 1));
    }
    t->peer_count--;
}

int jbn_transport_service(jbn_transport_t *t, int timeout_ms,
                          jbn_transport_event_t *events, int max_events)
{
    if (!t->host)
        return -1;

    int count = 0;
    ENetEvent event;

    while (count < max_events &&
           enet_host_service(t->host, &event, count == 0 ? timeout_ms : 0) > 0) {

        switch (event.type) {
        case ENET_EVENT_TYPE_CONNECT: {
            jbn_peer_t *p = find_peer_by_enet(t, event.peer);
            if (!p)
                p = alloc_peer(t, event.peer);
            if (p) {
                p->state = JBN_PEER_CONNECTED;
                p->rtt_ms = event.peer->roundTripTime;
                events[count].type = JBN_TRANSPORT_CONNECT;
                events[count].peer = p;
                events[count].data = NULL;
                events[count].data_len = 0;
                count++;
            }
            break;
        }
        case ENET_EVENT_TYPE_DISCONNECT: {
            jbn_peer_t *p = find_peer_by_enet(t, event.peer);
            if (p) {
                p->state = JBN_PEER_DISCONNECTED;
                events[count].type = JBN_TRANSPORT_DISCONNECT;
                events[count].peer = p;
                events[count].data = NULL;
                events[count].data_len = 0;
                count++;
                remove_peer(t, p);
            }
            break;
        }
        case ENET_EVENT_TYPE_RECEIVE: {
            jbn_peer_t *p = find_peer_by_enet(t, event.peer);
            if (p) {
                p->bytes_recv += event.packet->dataLength;
                events[count].type = JBN_TRANSPORT_RECEIVE;
                events[count].peer = p;
                events[count].channel = event.channelID;
                events[count].data = event.packet->data;
                events[count].data_len = event.packet->dataLength;
                count++;
            }
            enet_packet_destroy(event.packet);
            break;
        }
        default:
            break;
        }
    }

    return count;
}

jbn_peer_t *jbn_transport_connect(jbn_transport_t *t,
                                  const struct sockaddr_in *addr,
                                  const uint8_t node_id[20])
{
    if (!t->host)
        return NULL;

    ENetAddress eaddr = {
        .host = addr->sin_addr.s_addr,
        .port = ntohs(addr->sin_port),
    };

    ENetPeer *epeer = enet_host_connect(t->host, &eaddr, JBN_ENET_MAX_CHANNELS, 0);
    if (!epeer)
        return NULL;

    jbn_peer_t *p = alloc_peer(t, epeer);
    if (!p) {
        enet_peer_reset(epeer);
        return NULL;
    }

    if (node_id)
        memcpy(p->node_id, node_id, 20);

    return p;
}

void jbn_transport_disconnect(jbn_transport_t *t, jbn_peer_t *peer)
{
    if (peer->enet_peer) {
        enet_peer_disconnect(peer->enet_peer, 0);
        peer->state = JBN_PEER_DISCONNECTING;
    }
}

int jbn_transport_send(jbn_transport_t *t, jbn_peer_t *peer,
                       uint8_t channel, const uint8_t *data, size_t len,
                       int reliable)
{
    if (!peer->enet_peer || peer->state != JBN_PEER_CONNECTED)
        return -1;

    enet_uint32 flags = reliable ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNSEQUENCED;
    if (channel == JBN_ENET_CHANNEL_UNRELIABLE)
        flags = 0;  /* sequenced unreliable */

    ENetPacket *packet = enet_packet_create(data, len, flags);
    if (!packet)
        return -1;

    if (enet_peer_send(peer->enet_peer, channel, packet) < 0) {
        enet_packet_destroy(packet);
        return -1;
    }

    peer->bytes_sent += len;
    return 0;
}

int jbn_transport_broadcast(jbn_transport_t *t,
                            uint8_t channel, const uint8_t *data, size_t len,
                            int reliable)
{
    int sent = 0;
    for (int i = 0; i < t->peer_count; i++) {
        if (t->peers[i].state == JBN_PEER_CONNECTED) {
            if (jbn_transport_send(t, &t->peers[i], channel, data, len, reliable) == 0)
                sent++;
        }
    }
    return sent;
}

jbn_peer_t *jbn_transport_peer_by_id(jbn_transport_t *t, uint32_t id)
{
    for (int i = 0; i < t->peer_count; i++) {
        if (t->peers[i].id == id)
            return &t->peers[i];
    }
    return NULL;
}

int jbn_transport_peer_count(const jbn_transport_t *t)
{
    return t->peer_count;
}

int jbn_transport_get_peers(const jbn_transport_t *t,
                            jbn_peer_t **peers, int max)
{
    int count = t->peer_count < max ? t->peer_count : max;
    for (int i = 0; i < count; i++)
        peers[i] = (jbn_peer_t *)&t->peers[i];
    return count;
}

int jbn_transport_disconnect_peer(jbn_transport_t *t, uint32_t peer_id)
{
    for (int i = 0; i < t->peer_count; i++) {
        if (t->peers[i].id == peer_id) {
            if (t->peers[i].enet_peer)
                enet_peer_disconnect(t->peers[i].enet_peer, 0);
            memmove(&t->peers[i], &t->peers[i + 1],
                    sizeof(jbn_peer_t) * (t->peer_count - i - 1));
            t->peer_count--;
            return 0;
        }
    }
    return -1;
}
