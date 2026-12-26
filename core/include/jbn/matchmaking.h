#ifndef JBN_MATCHMAKING_H
#define JBN_MATCHMAKING_H

#include <stdint.h>
#include <stddef.h>

#include "jbn/dht_node.h"
#include "jbn/transport.h"

#define JBN_ROOM_ID_SIZE     20
#define JBN_TITLE_ID_SIZE    16  /* e.g. "CUSA03171\0" */
#define JBN_ROOM_PASSWORD_MAX 32

typedef enum jbn_room_state {
    JBN_ROOM_IDLE,
    JBN_ROOM_SEARCHING,
    JBN_ROOM_HOSTING,
    JBN_ROOM_JOINED,
} jbn_room_state_t;

typedef struct jbn_room_member {
    uint8_t  node_id[20];
    uint32_t peer_id;
    uint32_t rtt_ms;
    float    host_score;
    int      is_host;
} jbn_room_member_t;

typedef struct jbn_room {
    uint8_t            room_id[JBN_ROOM_ID_SIZE];
    char               title_id[JBN_TITLE_ID_SIZE];
    jbn_room_state_t   state;
    int                is_host;
    uint8_t            cur_players;
    uint8_t            max_players;
    uint16_t           flags;
    uint16_t           region;
    uint16_t           mode;
    char               password[JBN_ROOM_PASSWORD_MAX];
    jbn_room_member_t  members[JBN_MAX_ROOM_MEMBERS];
    int                member_count;
} jbn_room_t;

typedef struct jbn_room_search_result {
    uint8_t            room_id[JBN_ROOM_ID_SIZE];
    struct sockaddr_in host_addr;
    uint8_t            cur_players;
    uint8_t            max_players;
    uint16_t           flags;
    uint16_t           region;
    uint16_t           mode;
} jbn_room_search_result_t;

typedef struct jbn_matchmaking jbn_matchmaking_t;

jbn_matchmaking_t *jbn_mm_create(jbn_dht_node_t *dht, jbn_transport_t *transport);
void               jbn_mm_destroy(jbn_matchmaking_t *mm);

/* Room lifecycle */
int  jbn_mm_create_room(jbn_matchmaking_t *mm, const char *title_id,
                        uint8_t max_players, uint16_t flags,
                        const char *password, jbn_room_t **out);

int  jbn_mm_search_rooms(jbn_matchmaking_t *mm, const char *title_id,
                         jbn_room_search_result_t *results, int max_results,
                         int timeout_ms);

int  jbn_mm_join_room(jbn_matchmaking_t *mm, const uint8_t room_id[JBN_ROOM_ID_SIZE],
                      const struct sockaddr_in *host_addr);

int  jbn_mm_leave_room(jbn_matchmaking_t *mm);

/* Get current room (NULL if not in a room) */
const jbn_room_t *jbn_mm_current_room(const jbn_matchmaking_t *mm);

/* Host migration */
int  jbn_mm_check_host_health(jbn_matchmaking_t *mm);
int  jbn_mm_propose_migration(jbn_matchmaking_t *mm, uint32_t new_host_peer_id);
int  jbn_mm_accept_migration(jbn_matchmaking_t *mm);

/* Player count estimation */
int  jbn_mm_estimate_players(jbn_matchmaking_t *mm, const char *title_id);

/* Active games summary */
typedef struct jbn_game_stats {
    char title_id[JBN_TITLE_ID_SIZE];
    int  player_count;
    int  room_count;
} jbn_game_stats_t;

int  jbn_mm_active_games(jbn_matchmaking_t *mm, jbn_game_stats_t *out,
                         int max_games);

/* Kick a peer from the current room (host only) */
int  jbn_mm_kick_peer(jbn_matchmaking_t *mm, const uint8_t node_id[20]);

/* Send room message (forwarded to ENet) */
int  jbn_mm_send_message(jbn_matchmaking_t *mm, uint8_t channel,
                         const uint8_t *data, size_t len, int reliable);

/* Process events (call from event loop) */
int  jbn_mm_process(jbn_matchmaking_t *mm);

#endif
