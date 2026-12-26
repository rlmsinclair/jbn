#ifndef JBN_ABUSE_H
#define JBN_ABUSE_H

/*
 * Anti-abuse protections.
 *
 * Provides rate limiting (token bucket), IP blacklisting, and room-level
 * protections (host kick, deny lists, join-rate capping).
 *
 * Designed to run inside the daemon event loop.  Call jbn_abuse_tick()
 * periodically to expire stale entries and unban timed-out IPs.
 */

#include <stdint.h>
#include <stddef.h>

/* --- Limits --- */

#define JBN_ABUSE_RATE_TABLE_SIZE      512  /* Max tracked IPs per action type */
#define JBN_ABUSE_BLACKLIST_SIZE       256  /* Max blacklisted IPs             */
#define JBN_ABUSE_ROOM_DENY_SIZE       128  /* Max room-level deny entries     */
#define JBN_ABUSE_ROOM_JOIN_TABLE_SIZE 64   /* Max rooms tracked for join rate */

/* Rate-limit defaults */
#define JBN_ABUSE_CONNECT_MAX          10      /* tokens (connections)   */
#define JBN_ABUSE_CONNECT_REFILL       0.1667  /* tokens/sec (10/min)   */
#define JBN_ABUSE_DHT_QUERY_MAX        100     /* tokens (queries)      */
#define JBN_ABUSE_DHT_QUERY_REFILL     1.6667  /* tokens/sec (100/min)  */
#define JBN_ABUSE_MESSAGE_MAX          60      /* tokens (messages)     */
#define JBN_ABUSE_MESSAGE_REFILL       60.0    /* tokens/sec (60/sec)   */

/* Violation thresholds */
#define JBN_ABUSE_VIOLATIONS_TO_BAN    10         /* rate limit hits before auto-ban  */
#define JBN_ABUSE_AUTO_BAN_DURATION_MS 3600000ULL /* 1 hour in milliseconds           */

/* Room join-rate cap */
#define JBN_ABUSE_ROOM_JOIN_MAX        5       /* max joins per window       */
#define JBN_ABUSE_ROOM_JOIN_WINDOW_MS  10000   /* 10-second sliding window   */

/* Expiry: rate buckets idle for 5 minutes are reclaimed */
#define JBN_ABUSE_BUCKET_IDLE_MS       300000

/* --- Types --- */

typedef enum jbn_abuse_action {
    JBN_ABUSE_ACTION_CONNECT = 0,   /* Per-IP connection attempts   */
    JBN_ABUSE_ACTION_DHT_QUERY,     /* Per-IP DHT queries           */
    JBN_ABUSE_ACTION_MESSAGE,       /* Per-peer messages            */
    JBN_ABUSE_ACTION_COUNT
} jbn_abuse_action_t;

/* Token bucket for one IP + action pair */
typedef struct jbn_rate_bucket {
    uint32_t ip;           /* IPv4 in network byte order, 0 = empty slot */
    double   tokens;       /* Current token count                        */
    uint64_t last_refill;  /* Monotonic ms of last refill                */
    uint64_t last_used;    /* Monotonic ms of last check                 */
} jbn_rate_bucket_t;

/* Blacklist entry */
typedef struct jbn_blacklist_entry {
    uint32_t ip;           /* IPv4 in network byte order, 0 = empty slot */
    uint64_t expiry_ms;    /* Monotonic ms when ban expires; 0 = permanent */
    int      violations;   /* Cumulative violation count                 */
} jbn_blacklist_entry_t;

/* Room deny list entry */
typedef struct jbn_room_deny_entry {
    uint8_t  room_id[20];
    uint8_t  node_id[20];
    int      active;
} jbn_room_deny_entry_t;

/* Room join-rate tracker */
typedef struct jbn_room_join_tracker {
    uint8_t  room_id[20];
    uint64_t timestamps[JBN_ABUSE_ROOM_JOIN_MAX]; /* Ring of recent join times */
    int      head;
    int      count;
    int      active;
} jbn_room_join_tracker_t;

/* Rate-limit parameters for one action type */
typedef struct jbn_rate_params {
    double max_tokens;     /* Bucket capacity            */
    double refill_rate;    /* Tokens added per second     */
} jbn_rate_params_t;

/* Main abuse context */
typedef struct jbn_abuse {
    /* Rate limiting: one table per action type */
    jbn_rate_bucket_t  rate_tables[JBN_ABUSE_ACTION_COUNT][JBN_ABUSE_RATE_TABLE_SIZE];

    /* Per-action-type parameters */
    jbn_rate_params_t  rate_params[JBN_ABUSE_ACTION_COUNT];

    /* IP blacklist (open-addressed hash set) */
    jbn_blacklist_entry_t blacklist[JBN_ABUSE_BLACKLIST_SIZE];
    int                   blacklist_count;

    /* Room deny list */
    jbn_room_deny_entry_t room_deny[JBN_ABUSE_ROOM_DENY_SIZE];
    int                   room_deny_count;

    /* Room join-rate trackers */
    jbn_room_join_tracker_t join_trackers[JBN_ABUSE_ROOM_JOIN_TABLE_SIZE];
} jbn_abuse_t;

/* --- API --- */

/*
 * Create an abuse context.  Returns NULL on allocation failure.
 * All rate tables and the blacklist start empty.
 */
jbn_abuse_t *jbn_abuse_create(void);

/*
 * Destroy an abuse context and free all memory.
 */
void jbn_abuse_destroy(jbn_abuse_t *a);

/*
 * Check whether an action from ip is allowed.
 *   ip_net   - IPv4 address in network byte order
 *   action   - which rate limiter to consult
 *
 * Returns 1 if allowed (token consumed), 0 if rate-limited.
 * Automatically records a violation when rate-limited.
 */
int jbn_abuse_check_rate(jbn_abuse_t *a, uint32_t ip_net,
                         jbn_abuse_action_t action);

/*
 * Manually record a violation for ip (increment counter).
 * When violations reach JBN_ABUSE_VIOLATIONS_TO_BAN the IP is
 * automatically blacklisted for JBN_ABUSE_AUTO_BAN_DURATION_MS.
 */
void jbn_abuse_record_violation(jbn_abuse_t *a, uint32_t ip_net);

/*
 * Check whether an IP is currently blacklisted.
 * Returns 1 if blacklisted, 0 otherwise.
 */
int jbn_abuse_is_blacklisted(const jbn_abuse_t *a, uint32_t ip_net);

/*
 * Manually add an IP to the blacklist.
 *   duration_ms - ban duration in milliseconds, 0 = permanent.
 * Returns 0 on success, -1 if the blacklist is full.
 */
int jbn_abuse_blacklist_add(jbn_abuse_t *a, uint32_t ip_net,
                            uint64_t duration_ms);

/*
 * Remove an IP from the blacklist.
 * Returns 0 on success, -1 if not found.
 */
int jbn_abuse_blacklist_remove(jbn_abuse_t *a, uint32_t ip_net);

/*
 * Load the blacklist from a file (one dotted-quad IP per line).
 * Lines beginning with '#' are comments.
 * All loaded entries are permanent (no expiry).
 * Returns number of IPs loaded, or -1 on file error.
 */
int jbn_abuse_load_blacklist(jbn_abuse_t *a, const char *path);

/*
 * Save the current blacklist to a file (one IP per line).
 * Only permanent entries are saved; timed bans are omitted.
 * Returns 0 on success, -1 on file error.
 */
int jbn_abuse_save_blacklist(const jbn_abuse_t *a, const char *path);

/*
 * Periodic maintenance.  Call from the event loop (once per second is fine).
 *   - Expires auto-bans whose duration has elapsed.
 *   - Reclaims idle rate-limit buckets.
 */
void jbn_abuse_tick(jbn_abuse_t *a);

/* --- Room protections --- */

/*
 * Check whether a room join is allowed (join-rate cap).
 * Returns 1 if allowed, 0 if the room is being join-spammed.
 */
int jbn_abuse_check_room_join(jbn_abuse_t *a,
                              const uint8_t room_id[20]);

/*
 * Host kick: add a node to a room-level deny list.
 * The caller is responsible for actually disconnecting the peer.
 * Returns 0 on success, -1 if the deny list is full.
 */
int jbn_abuse_room_deny_add(jbn_abuse_t *a,
                            const uint8_t room_id[20],
                            const uint8_t node_id[20]);

/*
 * Remove a node from a room-level deny list.
 * Returns 0 on success, -1 if not found.
 */
int jbn_abuse_room_deny_remove(jbn_abuse_t *a,
                               const uint8_t room_id[20],
                               const uint8_t node_id[20]);

/*
 * Check whether a node is denied from joining a specific room.
 * Returns 1 if denied, 0 if allowed.
 */
int jbn_abuse_room_is_denied(const jbn_abuse_t *a,
                             const uint8_t room_id[20],
                             const uint8_t node_id[20]);

/*
 * Clear all deny entries for a room (e.g. when the room is destroyed).
 */
void jbn_abuse_room_deny_clear(jbn_abuse_t *a,
                               const uint8_t room_id[20]);

/* --- Helpers --- */

/*
 * Convert a dotted-quad string to network-order uint32_t.
 * Returns 0 on parse failure (note: 0.0.0.0 is not a useful address here).
 */
uint32_t jbn_abuse_ip_parse(const char *str);

/*
 * Convert network-order uint32_t to dotted-quad string.
 * Writes at most out_len bytes (including NUL).
 */
void jbn_abuse_ip_str(uint32_t ip_net, char *out, size_t out_len);

#endif
