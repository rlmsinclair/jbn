#ifndef JBN_PROTOCOL_H
#define JBN_PROTOCOL_H

#include <stdint.h>

/*
 * JBN wire protocol definitions.
 *
 * All multi-byte fields are little-endian.
 * Used on ENet control channel (channel 0) and direct UDP for NAT.
 */

#define JBN_PROTO_VERSION 1

/* Message types on ENet control channel */
typedef enum jbn_msg_type {
    /* Session management */
    JBN_MSG_JOIN_REQUEST    = 0x01,
    JBN_MSG_JOIN_ACCEPT     = 0x02,
    JBN_MSG_JOIN_REJECT     = 0x03,
    JBN_MSG_LEAVE           = 0x04,
    JBN_MSG_KICK            = 0x05,

    /* Host management */
    JBN_MSG_HEARTBEAT       = 0x10,
    JBN_MSG_HOST_SUSPECT    = 0x11,
    JBN_MSG_HOST_CLAIM      = 0x12,
    JBN_MSG_MIGRATE_PROPOSE = 0x13,
    JBN_MSG_MIGRATE_VOTE    = 0x14,

    /* Peer info exchange */
    JBN_MSG_PEER_INFO       = 0x20,
    JBN_MSG_RTT_PING        = 0x21,
    JBN_MSG_RTT_PONG        = 0x22,

    /* Game data forwarding (from NpMatching2 SendRoomMessage) */
    JBN_MSG_GAME_DATA       = 0x30,
    JBN_MSG_GAME_DATA_UNRELIABLE = 0x31,

    /* Room state sync */
    JBN_MSG_ROOM_STATE      = 0x40,
    JBN_MSG_MEMBER_LIST     = 0x41,
    JBN_MSG_ROOM_ATTR_UPDATE = 0x42,

    /* Relay (for symmetric NAT / fallback) */
    JBN_MSG_RELAY_CONNECT    = 0x50,
    JBN_MSG_RELAY_ACCEPT     = 0x51,
    JBN_MSG_RELAY_DATA       = 0x52,
    JBN_MSG_RELAY_DISCONNECT = 0x53,

    /* Module distribution (DHT-based module download) */
    JBN_MSG_MODULE_REQUEST   = 0x60,  /* Request module from peer */
    JBN_MSG_MODULE_META      = 0x61,  /* Module metadata response (JSON) */
    JBN_MSG_MODULE_CHUNK     = 0x62,  /* Module data chunk */
    JBN_MSG_MODULE_COMPLETE  = 0x63,  /* Transfer complete acknowledgment */

    /* Voice chat (ENet channel 3, unreliable) */
    JBN_MSG_VOICE_DATA       = 0x70,  /* Encoded audio frame */
    JBN_MSG_VOICE_STATE      = 0x71,  /* PTT start/stop notification */
} jbn_msg_type_t;

/* Common header for all control messages */
typedef struct jbn_msg_header {
    uint8_t  version;     /* JBN_PROTO_VERSION */
    uint8_t  type;        /* jbn_msg_type_t */
    uint16_t payload_len; /* Length of payload after this header */
    uint32_t seq;         /* Sequence number */
} __attribute__((packed)) jbn_msg_header_t;

#define JBN_MSG_HEADER_SIZE sizeof(jbn_msg_header_t)

/* --- Message payloads --- */

typedef struct jbn_msg_join_request {
    uint8_t  node_id[20];
    uint8_t  room_id[20];
    char     password[32];
} __attribute__((packed)) jbn_msg_join_request_t;

typedef struct jbn_msg_join_accept {
    uint16_t member_id;
    uint8_t  host_node_id[20];
    uint8_t  cur_players;
    uint8_t  max_players;
} __attribute__((packed)) jbn_msg_join_accept_t;

typedef struct jbn_msg_join_reject {
    uint8_t  reason;  /* 0=full, 1=password, 2=banned, 3=closed */
} __attribute__((packed)) jbn_msg_join_reject_t;

typedef struct jbn_msg_heartbeat {
    uint64_t timestamp_ms;
    uint8_t  player_count;
} __attribute__((packed)) jbn_msg_heartbeat_t;

typedef struct jbn_msg_host_suspect {
    uint8_t  reporter_node_id[20];
    uint8_t  missed_beats;
} __attribute__((packed)) jbn_msg_host_suspect_t;

typedef struct jbn_msg_host_claim {
    uint8_t  new_host_node_id[20];
    float    host_score;
} __attribute__((packed)) jbn_msg_host_claim_t;

typedef struct jbn_msg_migrate_propose {
    uint8_t  candidate_node_id[20];
    float    candidate_score;
    float    current_score;
} __attribute__((packed)) jbn_msg_migrate_propose_t;

typedef struct jbn_msg_migrate_vote {
    uint8_t  voter_node_id[20];
    uint8_t  approve;  /* 1=yes, 0=no */
} __attribute__((packed)) jbn_msg_migrate_vote_t;

typedef struct jbn_msg_peer_info {
    uint8_t  node_id[20];
    uint32_t rtt_ms;
    uint8_t  nat_type;
    uint16_t p2p_port;
    uint32_t public_ip;
} __attribute__((packed)) jbn_msg_peer_info_t;

typedef struct jbn_msg_rtt_ping {
    uint64_t send_time_ms;
} __attribute__((packed)) jbn_msg_rtt_ping_t;

typedef struct jbn_msg_rtt_pong {
    uint64_t send_time_ms;  /* Echoed from ping */
} __attribute__((packed)) jbn_msg_rtt_pong_t;

typedef struct jbn_msg_member_list_entry {
    uint8_t  node_id[20];
    uint16_t member_id;
    uint8_t  is_host;
    uint32_t rtt_ms;
} __attribute__((packed)) jbn_msg_member_list_entry_t;

/* --- Relay payloads (symmetric NAT fallback) --- */

typedef struct jbn_msg_relay_connect {
    uint8_t  sender_id[20];     /* Connecting peer's node_id */
    uint8_t  target_id[20];     /* Desired peer's node_id */
} __attribute__((packed)) jbn_msg_relay_connect_t;

typedef struct jbn_msg_relay_accept {
    uint8_t  session_token[8];  /* Relay-assigned session identifier */
    uint8_t  peer_id[20];       /* The other peer in the session */
} __attribute__((packed)) jbn_msg_relay_accept_t;

typedef struct jbn_msg_relay_data {
    uint8_t  session_token[8];  /* Session identifier */
    /* Followed by payload: header.payload_len - 8 bytes */
} __attribute__((packed)) jbn_msg_relay_data_t;

typedef struct jbn_msg_relay_disconnect {
    uint8_t  session_token[8];  /* Session identifier */
    uint8_t  reason;            /* 0=normal, 1=timeout, 2=bw_exceeded, 3=error */
} __attribute__((packed)) jbn_msg_relay_disconnect_t;

/* --- Module distribution payloads --- */

typedef struct jbn_msg_module_request {
    char     title_id[16];
    char     version[16];
} __attribute__((packed)) jbn_msg_module_request_t;

typedef struct jbn_msg_module_chunk {
    uint32_t offset;      /* Byte offset into the module file */
    uint16_t chunk_len;   /* Length of this chunk's data (follows struct) */
    /* Followed by chunk_len bytes of module data */
} __attribute__((packed)) jbn_msg_module_chunk_t;

typedef struct jbn_msg_module_complete {
    char     title_id[16];
    uint32_t total_size;  /* Total file size for verification */
} __attribute__((packed)) jbn_msg_module_complete_t;

/* --- Voice chat payloads (channel 3, unreliable) --- */

typedef struct jbn_msg_voice_data {
    uint8_t  codec;       /* jbn_voice_codec_t: 0=PCM16, 1=Opus */
    uint16_t sequence;    /* Per-sender sequence for reorder/loss detection */
    /* Followed by encoded audio data: header.payload_len - 3 bytes */
} __attribute__((packed)) jbn_msg_voice_data_t;

typedef struct jbn_msg_voice_state {
    uint8_t  talking;     /* 1=PTT start (talking), 0=PTT stop (silent) */
} __attribute__((packed)) jbn_msg_voice_state_t;

/* Helper functions */
static inline void jbn_msg_init(jbn_msg_header_t *hdr, jbn_msg_type_t type,
                                uint16_t payload_len, uint32_t seq)
{
    hdr->version = JBN_PROTO_VERSION;
    hdr->type = (uint8_t)type;
    hdr->payload_len = payload_len;
    hdr->seq = seq;
}

static inline int jbn_msg_validate(const jbn_msg_header_t *hdr, size_t total_len)
{
    if (total_len < JBN_MSG_HEADER_SIZE)
        return -1;
    if (hdr->version != JBN_PROTO_VERSION)
        return -1;
    if (total_len < JBN_MSG_HEADER_SIZE + hdr->payload_len)
        return -1;
    return 0;
}

#endif
