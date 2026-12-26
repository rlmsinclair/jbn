#include "jbn/abuse.h"
#include "jbn/platform.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifdef JBN_PLATFORM_WINDOWS
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

/* ------------------------------------------------------------------ */
/* Internal helpers                                                    */
/* ------------------------------------------------------------------ */

/*
 * FNV-1a hash of a 32-bit value, reduced to table_size.
 * Used for open-addressed hash table indexing.
 */
static uint32_t hash_ip(uint32_t ip, int table_size)
{
    uint32_t h = 2166136261u;
    h ^= (ip & 0xFF);         h *= 16777619u;
    h ^= ((ip >> 8) & 0xFF);  h *= 16777619u;
    h ^= ((ip >> 16) & 0xFF); h *= 16777619u;
    h ^= ((ip >> 24) & 0xFF); h *= 16777619u;
    return h % (uint32_t)table_size;
}

/* ------------------------------------------------------------------ */
/* Rate-limit bucket lookup / insert (open-addressed, linear probing) */
/* ------------------------------------------------------------------ */

static jbn_rate_bucket_t *bucket_find(jbn_rate_bucket_t *table, int size,
                                      uint32_t ip)
{
    uint32_t idx = hash_ip(ip, size);
    for (int i = 0; i < size; i++) {
        uint32_t pos = (idx + (uint32_t)i) % (uint32_t)size;
        if (table[pos].ip == ip)
            return &table[pos];
        if (table[pos].ip == 0)
            return NULL;  /* Empty slot means not present */
    }
    return NULL;
}

static jbn_rate_bucket_t *bucket_find_or_insert(jbn_rate_bucket_t *table,
                                                int size, uint32_t ip,
                                                double max_tokens,
                                                uint64_t now_ms)
{
    uint32_t idx = hash_ip(ip, size);
    jbn_rate_bucket_t *first_empty = NULL;

    for (int i = 0; i < size; i++) {
        uint32_t pos = (idx + (uint32_t)i) % (uint32_t)size;
        if (table[pos].ip == ip)
            return &table[pos];
        if (table[pos].ip == 0) {
            if (!first_empty)
                first_empty = &table[pos];
            break;  /* Not present; will insert at first_empty */
        }
    }

    if (!first_empty) {
        /*
         * Table full — evict the oldest idle entry in the probe chain.
         * This is a simple fallback; the tick function reclaims idle
         * entries periodically to keep occupancy low.
         */
        uint64_t oldest_time = UINT64_MAX;
        jbn_rate_bucket_t *oldest = NULL;
        for (int i = 0; i < size; i++) {
            if (table[i].ip != 0 && table[i].last_used < oldest_time) {
                oldest_time = table[i].last_used;
                oldest = &table[i];
            }
        }
        if (oldest)
            first_empty = oldest;
        else
            return NULL;  /* Should not happen */
    }

    first_empty->ip = ip;
    first_empty->tokens = max_tokens;
    first_empty->last_refill = now_ms;
    first_empty->last_used = now_ms;
    return first_empty;
}

/*
 * Refill a token bucket based on elapsed time.
 */
static void bucket_refill(jbn_rate_bucket_t *b, double max_tokens,
                          double refill_rate, uint64_t now_ms)
{
    if (now_ms <= b->last_refill)
        return;

    double elapsed_sec = (double)(now_ms - b->last_refill) / 1000.0;
    b->tokens += elapsed_sec * refill_rate;
    if (b->tokens > max_tokens)
        b->tokens = max_tokens;
    b->last_refill = now_ms;
}

/* ------------------------------------------------------------------ */
/* Blacklist lookup (open-addressed hash set, linear probing)         */
/* ------------------------------------------------------------------ */

static jbn_blacklist_entry_t *bl_find(const jbn_abuse_t *a, uint32_t ip)
{
    uint32_t idx = hash_ip(ip, JBN_ABUSE_BLACKLIST_SIZE);
    for (int i = 0; i < JBN_ABUSE_BLACKLIST_SIZE; i++) {
        uint32_t pos = (idx + (uint32_t)i) % JBN_ABUSE_BLACKLIST_SIZE;
        if (a->blacklist[pos].ip == ip)
            return (jbn_blacklist_entry_t *)&a->blacklist[pos];
        if (a->blacklist[pos].ip == 0)
            return NULL;
    }
    return NULL;
}

static jbn_blacklist_entry_t *bl_insert(jbn_abuse_t *a, uint32_t ip)
{
    uint32_t idx = hash_ip(ip, JBN_ABUSE_BLACKLIST_SIZE);
    for (int i = 0; i < JBN_ABUSE_BLACKLIST_SIZE; i++) {
        uint32_t pos = (idx + (uint32_t)i) % JBN_ABUSE_BLACKLIST_SIZE;
        if (a->blacklist[pos].ip == ip)
            return &a->blacklist[pos];  /* Already present */
        if (a->blacklist[pos].ip == 0) {
            a->blacklist[pos].ip = ip;
            a->blacklist_count++;
            return &a->blacklist[pos];
        }
    }
    return NULL;  /* Full */
}

/*
 * Remove an entry from the open-addressed table.
 * Uses backward-shift deletion to maintain probe chains.
 */
static int bl_remove(jbn_abuse_t *a, uint32_t ip)
{
    uint32_t idx = hash_ip(ip, JBN_ABUSE_BLACKLIST_SIZE);
    int found = -1;

    for (int i = 0; i < JBN_ABUSE_BLACKLIST_SIZE; i++) {
        uint32_t pos = (idx + (uint32_t)i) % JBN_ABUSE_BLACKLIST_SIZE;
        if (a->blacklist[pos].ip == ip) {
            found = (int)pos;
            break;
        }
        if (a->blacklist[pos].ip == 0)
            return -1;
    }

    if (found < 0)
        return -1;

    /* Backward-shift deletion */
    a->blacklist[found].ip = 0;
    a->blacklist[found].expiry_ms = 0;
    a->blacklist[found].violations = 0;
    a->blacklist_count--;

    uint32_t empty = (uint32_t)found;
    for (int i = 1; i < JBN_ABUSE_BLACKLIST_SIZE; i++) {
        uint32_t pos = (empty + (uint32_t)i) % JBN_ABUSE_BLACKLIST_SIZE;
        if (a->blacklist[pos].ip == 0)
            break;

        uint32_t ideal = hash_ip(a->blacklist[pos].ip, JBN_ABUSE_BLACKLIST_SIZE);

        /*
         * Check if moving this entry to the empty slot keeps it reachable.
         * With linear probing, an entry at pos whose ideal slot is `ideal`
         * can fill the empty slot if the empty slot lies on the probe path
         * from ideal to pos (wrapping around the table).
         */
        int should_move;
        if (empty <= pos)
            should_move = (ideal <= empty || ideal > pos);
        else
            should_move = (ideal <= empty && ideal > pos);

        if (should_move) {
            a->blacklist[empty] = a->blacklist[pos];
            a->blacklist[pos].ip = 0;
            a->blacklist[pos].expiry_ms = 0;
            a->blacklist[pos].violations = 0;
            empty = pos;
        }
    }

    return 0;
}

/* ------------------------------------------------------------------ */
/* Violation tracking                                                  */
/* ------------------------------------------------------------------ */

/*
 * Find or create a blacklist entry to track violations, even before
 * the IP is actually banned.  An entry with ip != 0 but expiry == 0
 * and violations < threshold is just a tracker, not a ban.
 */
static jbn_blacklist_entry_t *violation_entry(jbn_abuse_t *a, uint32_t ip)
{
    jbn_blacklist_entry_t *e = bl_find(a, ip);
    if (e)
        return e;
    return bl_insert(a, ip);
}

/* ------------------------------------------------------------------ */
/* Room join tracker helpers                                           */
/* ------------------------------------------------------------------ */

static jbn_room_join_tracker_t *join_tracker_find(jbn_abuse_t *a,
                                                  const uint8_t room_id[20])
{
    for (int i = 0; i < JBN_ABUSE_ROOM_JOIN_TABLE_SIZE; i++) {
        if (a->join_trackers[i].active &&
            memcmp(a->join_trackers[i].room_id, room_id, 20) == 0)
            return &a->join_trackers[i];
    }
    return NULL;
}

static jbn_room_join_tracker_t *join_tracker_alloc(jbn_abuse_t *a,
                                                   const uint8_t room_id[20])
{
    for (int i = 0; i < JBN_ABUSE_ROOM_JOIN_TABLE_SIZE; i++) {
        if (!a->join_trackers[i].active) {
            jbn_room_join_tracker_t *t = &a->join_trackers[i];
            memset(t, 0, sizeof(*t));
            memcpy(t->room_id, room_id, 20);
            t->active = 1;
            return t;
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

jbn_abuse_t *jbn_abuse_create(void)
{
    jbn_abuse_t *a = calloc(1, sizeof(*a));
    if (!a)
        return NULL;

    /* Set default rate-limit parameters */
    a->rate_params[JBN_ABUSE_ACTION_CONNECT].max_tokens  = JBN_ABUSE_CONNECT_MAX;
    a->rate_params[JBN_ABUSE_ACTION_CONNECT].refill_rate = JBN_ABUSE_CONNECT_REFILL;

    a->rate_params[JBN_ABUSE_ACTION_DHT_QUERY].max_tokens  = JBN_ABUSE_DHT_QUERY_MAX;
    a->rate_params[JBN_ABUSE_ACTION_DHT_QUERY].refill_rate = JBN_ABUSE_DHT_QUERY_REFILL;

    a->rate_params[JBN_ABUSE_ACTION_MESSAGE].max_tokens  = JBN_ABUSE_MESSAGE_MAX;
    a->rate_params[JBN_ABUSE_ACTION_MESSAGE].refill_rate = JBN_ABUSE_MESSAGE_REFILL;

    return a;
}

void jbn_abuse_destroy(jbn_abuse_t *a)
{
    if (!a)
        return;
    free(a);
}

int jbn_abuse_check_rate(jbn_abuse_t *a, uint32_t ip_net,
                         jbn_abuse_action_t action)
{
    if (!a || ip_net == 0)
        return 1;  /* Null context or zero IP: allow */
    if ((int)action < 0 || (int)action >= JBN_ABUSE_ACTION_COUNT)
        return 1;

    /* Blacklisted IPs are always denied */
    if (jbn_abuse_is_blacklisted(a, ip_net))
        return 0;

    uint64_t now = jbn_platform_time_ms();
    const jbn_rate_params_t *params = &a->rate_params[action];
    jbn_rate_bucket_t *table = a->rate_tables[action];

    jbn_rate_bucket_t *b = bucket_find_or_insert(table,
                                                  JBN_ABUSE_RATE_TABLE_SIZE,
                                                  ip_net,
                                                  params->max_tokens,
                                                  now);
    if (!b)
        return 1;  /* Table full, fail open */

    bucket_refill(b, params->max_tokens, params->refill_rate, now);
    b->last_used = now;

    if (b->tokens >= 1.0) {
        b->tokens -= 1.0;
        return 1;  /* Allowed */
    }

    /* Rate-limited: record a violation */
    jbn_abuse_record_violation(a, ip_net);
    return 0;
}

void jbn_abuse_record_violation(jbn_abuse_t *a, uint32_t ip_net)
{
    if (!a || ip_net == 0)
        return;

    jbn_blacklist_entry_t *e = violation_entry(a, ip_net);
    if (!e)
        return;

    e->violations++;

    if (e->violations >= JBN_ABUSE_VIOLATIONS_TO_BAN && e->expiry_ms == 0) {
        /*
         * Only auto-ban if not already permanently banned.
         * If already permanently banned, leave it alone.
         * If the entry is a fresh tracker (no ban), apply the timed ban.
         */
        uint64_t now = jbn_platform_time_ms();
        e->expiry_ms = now + JBN_ABUSE_AUTO_BAN_DURATION_MS;

        char ip_str[16];
        jbn_abuse_ip_str(ip_net, ip_str, sizeof(ip_str));
        JBN_LOG_WARN("abuse: auto-banned %s for %d violations (1 hour)",
                     ip_str, e->violations);
    }
}

int jbn_abuse_is_blacklisted(const jbn_abuse_t *a, uint32_t ip_net)
{
    if (!a || ip_net == 0)
        return 0;

    const jbn_blacklist_entry_t *e = bl_find(a, ip_net);
    if (!e)
        return 0;

    /* Entry exists.  Check whether it represents an actual ban. */
    if (e->expiry_ms == 0) {
        /*
         * expiry == 0 can mean either "permanent ban" or "just a violation
         * tracker that hasn't yet reached the ban threshold".
         * It's a ban if violations >= threshold (auto-banned, then we set
         * expiry), OR if it was manually added.  Since manual adds set
         * expiry_ms = 0 for permanent, we need a way to distinguish.
         *
         * Convention: violations == -1 marks a manual permanent ban.
         * Otherwise, an entry with expiry == 0 and violations < threshold
         * is just a tracker.
         */
        if (e->violations == -1)
            return 1;  /* Manual permanent ban */
        if (e->violations >= JBN_ABUSE_VIOLATIONS_TO_BAN)
            return 1;  /* Should have expiry set, but check defensively */
        return 0;      /* Just a violation tracker */
    }

    /* Timed ban: check if still active */
    uint64_t now = jbn_platform_time_ms();
    return (now < e->expiry_ms) ? 1 : 0;
}

int jbn_abuse_blacklist_add(jbn_abuse_t *a, uint32_t ip_net,
                            uint64_t duration_ms)
{
    if (!a || ip_net == 0)
        return -1;

    jbn_blacklist_entry_t *e = bl_insert(a, ip_net);
    if (!e)
        return -1;

    if (duration_ms == 0) {
        e->expiry_ms = 0;
        e->violations = -1;  /* Sentinel for manual permanent ban */
    } else {
        uint64_t now = jbn_platform_time_ms();
        e->expiry_ms = now + duration_ms;
    }

    char ip_str[16];
    jbn_abuse_ip_str(ip_net, ip_str, sizeof(ip_str));
    JBN_LOG_INFO("abuse: blacklisted %s (duration=%s)",
                 ip_str, duration_ms == 0 ? "permanent" : "timed");
    return 0;
}

int jbn_abuse_blacklist_remove(jbn_abuse_t *a, uint32_t ip_net)
{
    if (!a || ip_net == 0)
        return -1;

    int rc = bl_remove(a, ip_net);
    if (rc == 0) {
        char ip_str[16];
        jbn_abuse_ip_str(ip_net, ip_str, sizeof(ip_str));
        JBN_LOG_INFO("abuse: removed %s from blacklist", ip_str);
    }
    return rc;
}

int jbn_abuse_load_blacklist(jbn_abuse_t *a, const char *path)
{
    if (!a || !path)
        return -1;

    FILE *f = fopen(path, "r");
    if (!f)
        return -1;

    int loaded = 0;
    char line[256];
    while (fgets(line, (int)sizeof(line), f)) {
        /* Strip trailing newline */
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';

        /* Skip empty lines and comments */
        if (len == 0 || line[0] == '#')
            continue;

        uint32_t ip = jbn_abuse_ip_parse(line);
        if (ip == 0)
            continue;

        if (jbn_abuse_blacklist_add(a, ip, 0) == 0)
            loaded++;
    }

    fclose(f);
    JBN_LOG_INFO("abuse: loaded %d IPs from blacklist file", loaded);
    return loaded;
}

int jbn_abuse_save_blacklist(const jbn_abuse_t *a, const char *path)
{
    if (!a || !path)
        return -1;

    FILE *f = fopen(path, "w");
    if (!f)
        return -1;

    fprintf(f, "# IP blacklist (one address per line)\n");

    for (int i = 0; i < JBN_ABUSE_BLACKLIST_SIZE; i++) {
        const jbn_blacklist_entry_t *e = &a->blacklist[i];
        if (e->ip == 0)
            continue;

        /* Only save permanent bans (manual or violation-escalated) */
        if (e->expiry_ms != 0)
            continue;

        /* Skip pure violation trackers that aren't actual bans */
        if (e->violations != -1 && e->violations < JBN_ABUSE_VIOLATIONS_TO_BAN)
            continue;

        char ip_str[16];
        jbn_abuse_ip_str(e->ip, ip_str, sizeof(ip_str));
        fprintf(f, "%s\n", ip_str);
    }

    fclose(f);
    return 0;
}

void jbn_abuse_tick(jbn_abuse_t *a)
{
    if (!a)
        return;

    uint64_t now = jbn_platform_time_ms();

    /* --- Expire timed bans --- */
    for (int i = 0; i < JBN_ABUSE_BLACKLIST_SIZE; i++) {
        jbn_blacklist_entry_t *e = &a->blacklist[i];
        if (e->ip == 0)
            continue;
        if (e->expiry_ms == 0)
            continue;  /* Permanent or tracker */
        if (now >= e->expiry_ms) {
            char ip_str[16];
            jbn_abuse_ip_str(e->ip, ip_str, sizeof(ip_str));
            JBN_LOG_INFO("abuse: auto-ban expired for %s", ip_str);
            uint32_t ip = e->ip;
            bl_remove(a, ip);
        }
    }

    /* --- Reclaim idle rate-limit buckets --- */
    for (int act = 0; act < JBN_ABUSE_ACTION_COUNT; act++) {
        jbn_rate_bucket_t *table = a->rate_tables[act];
        for (int i = 0; i < JBN_ABUSE_RATE_TABLE_SIZE; i++) {
            if (table[i].ip == 0)
                continue;
            if (now - table[i].last_used >= JBN_ABUSE_BUCKET_IDLE_MS) {
                table[i].ip = 0;
                table[i].tokens = 0;
                table[i].last_refill = 0;
                table[i].last_used = 0;
            }
        }
    }

    /* --- Expire inactive room join trackers --- */
    for (int i = 0; i < JBN_ABUSE_ROOM_JOIN_TABLE_SIZE; i++) {
        jbn_room_join_tracker_t *t = &a->join_trackers[i];
        if (!t->active)
            continue;
        /* If all timestamps are old, deactivate */
        int has_recent = 0;
        for (int j = 0; j < t->count; j++) {
            if (now - t->timestamps[j] < JBN_ABUSE_ROOM_JOIN_WINDOW_MS * 2) {
                has_recent = 1;
                break;
            }
        }
        if (!has_recent) {
            t->active = 0;
            t->count = 0;
            t->head = 0;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Room protections                                                    */
/* ------------------------------------------------------------------ */

int jbn_abuse_check_room_join(jbn_abuse_t *a, const uint8_t room_id[20])
{
    if (!a || !room_id)
        return 1;

    uint64_t now = jbn_platform_time_ms();

    jbn_room_join_tracker_t *t = join_tracker_find(a, room_id);
    if (!t) {
        t = join_tracker_alloc(a, room_id);
        if (!t)
            return 1;  /* Can't track, fail open */
    }

    /* Count joins within the window */
    int recent = 0;
    for (int i = 0; i < t->count; i++) {
        if (now - t->timestamps[i] < JBN_ABUSE_ROOM_JOIN_WINDOW_MS)
            recent++;
    }

    if (recent >= JBN_ABUSE_ROOM_JOIN_MAX)
        return 0;  /* Too many recent joins */

    /* Record this join */
    if (t->count < JBN_ABUSE_ROOM_JOIN_MAX) {
        t->timestamps[t->count] = now;
        t->count++;
    } else {
        /* Overwrite oldest (ring) */
        t->timestamps[t->head] = now;
        t->head = (t->head + 1) % JBN_ABUSE_ROOM_JOIN_MAX;
    }

    return 1;
}

int jbn_abuse_room_deny_add(jbn_abuse_t *a,
                            const uint8_t room_id[20],
                            const uint8_t node_id[20])
{
    if (!a || !room_id || !node_id)
        return -1;

    /* Check for duplicate */
    for (int i = 0; i < JBN_ABUSE_ROOM_DENY_SIZE; i++) {
        if (a->room_deny[i].active &&
            memcmp(a->room_deny[i].room_id, room_id, 20) == 0 &&
            memcmp(a->room_deny[i].node_id, node_id, 20) == 0)
            return 0;  /* Already denied */
    }

    /* Find empty slot */
    for (int i = 0; i < JBN_ABUSE_ROOM_DENY_SIZE; i++) {
        if (!a->room_deny[i].active) {
            memcpy(a->room_deny[i].room_id, room_id, 20);
            memcpy(a->room_deny[i].node_id, node_id, 20);
            a->room_deny[i].active = 1;
            a->room_deny_count++;
            return 0;
        }
    }

    return -1;  /* Full */
}

int jbn_abuse_room_deny_remove(jbn_abuse_t *a,
                               const uint8_t room_id[20],
                               const uint8_t node_id[20])
{
    if (!a || !room_id || !node_id)
        return -1;

    for (int i = 0; i < JBN_ABUSE_ROOM_DENY_SIZE; i++) {
        if (a->room_deny[i].active &&
            memcmp(a->room_deny[i].room_id, room_id, 20) == 0 &&
            memcmp(a->room_deny[i].node_id, node_id, 20) == 0) {
            a->room_deny[i].active = 0;
            a->room_deny_count--;
            return 0;
        }
    }

    return -1;
}

int jbn_abuse_room_is_denied(const jbn_abuse_t *a,
                             const uint8_t room_id[20],
                             const uint8_t node_id[20])
{
    if (!a || !room_id || !node_id)
        return 0;

    for (int i = 0; i < JBN_ABUSE_ROOM_DENY_SIZE; i++) {
        if (a->room_deny[i].active &&
            memcmp(a->room_deny[i].room_id, room_id, 20) == 0 &&
            memcmp(a->room_deny[i].node_id, node_id, 20) == 0)
            return 1;
    }

    return 0;
}

void jbn_abuse_room_deny_clear(jbn_abuse_t *a, const uint8_t room_id[20])
{
    if (!a || !room_id)
        return;

    for (int i = 0; i < JBN_ABUSE_ROOM_DENY_SIZE; i++) {
        if (a->room_deny[i].active &&
            memcmp(a->room_deny[i].room_id, room_id, 20) == 0) {
            a->room_deny[i].active = 0;
            a->room_deny_count--;
        }
    }
}

/* ------------------------------------------------------------------ */
/* IP string helpers                                                   */
/* ------------------------------------------------------------------ */

uint32_t jbn_abuse_ip_parse(const char *str)
{
    if (!str)
        return 0;

    struct in_addr addr;
    if (inet_pton(AF_INET, str, &addr) != 1)
        return 0;

    return addr.s_addr;  /* Already network byte order */
}

void jbn_abuse_ip_str(uint32_t ip_net, char *out, size_t out_len)
{
    if (!out || out_len == 0)
        return;

    struct in_addr addr;
    addr.s_addr = ip_net;

    const char *result = inet_ntop(AF_INET, &addr, out, (socklen_t)out_len);
    if (!result)
        out[0] = '\0';
}
