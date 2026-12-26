#include "jbn/dht_node.h"
#include "jbn/config.h"
#include "jbn/platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

#include <fcntl.h>

#include <dht/dht.h>
#include <mbedtls/sha1.h>

/* ------------------------------------------------------------------ */
/* jech/dht required application callbacks                            */
/* ------------------------------------------------------------------ */

int dht_sendto(int sockfd, const void *buf, int len, int flags,
               const struct sockaddr *to, int tolen)
{
    return (int)sendto(sockfd, buf, len, flags, to, tolen);
}

int dht_blacklisted(const struct sockaddr *sa, int salen)
{
    (void)sa; (void)salen;
    return 0;
}

void dht_hash(void *hash_return, int hash_size,
              const void *v1, int len1,
              const void *v2, int len2,
              const void *v3, int len3)
{
    mbedtls_sha1_context ctx;
    uint8_t digest[20];
    mbedtls_sha1_init(&ctx);
    mbedtls_sha1_starts(&ctx);
    if (len1 > 0) mbedtls_sha1_update(&ctx, v1, len1);
    if (len2 > 0) mbedtls_sha1_update(&ctx, v2, len2);
    if (len3 > 0) mbedtls_sha1_update(&ctx, v3, len3);
    mbedtls_sha1_finish(&ctx, digest);
    mbedtls_sha1_free(&ctx);
    int n = hash_size < 20 ? hash_size : 20;
    memcpy(hash_return, digest, n);
    if (hash_size > 20)
        memset((uint8_t *)hash_return + 20, 0, hash_size - 20);
}

int dht_random_bytes(void *buf, size_t size)
{
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return -1;
    ssize_t r = read(fd, buf, size);
    close(fd);
    return r == (ssize_t)size ? 0 : -1;
}

struct jbn_dht_node {
    int                 sock;
    int                 sock6;      /* IPv6 DHT socket, -1 when disabled */
    int                 ipv6;       /* Non-zero if IPv6 dual-stack is enabled */
    int                 port;
    uint8_t             node_id[20];
    int                 running;
    time_t              tosleep;

    /* Pending searches */
    struct {
        uint8_t            info_hash[20];
        jbn_dht_search_cb  cb;
        void              *ctx;
        int                active;
    } searches[16];
    int search_count;
};

/* jech/dht callbacks */
static void dht_callback(void *closure, int event,
                          const unsigned char *info_hash,
                          const void *data, size_t data_len)
{
    jbn_dht_node_t *node = closure;

    if (event == DHT_EVENT_VALUES || event == DHT_EVENT_VALUES6) {
        /* Parse compact peer info.
         * IPv4: 6 bytes each (4 ip + 2 port)
         * IPv6: 18 bytes each (16 ip + 2 port) */
        int peer_size = (event == DHT_EVENT_VALUES6) ? 18 : 6;
        int num_peers = (int)(data_len / peer_size);
        if (num_peers <= 0)
            return;

        jbn_dht_peer_t *peers = calloc(num_peers, sizeof(jbn_dht_peer_t));
        if (!peers)
            return;

        const uint8_t *p = data;
        for (int i = 0; i < num_peers; i++) {
            if (event == DHT_EVENT_VALUES6) {
                struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)&peers[i].addr;
                sin6->sin6_family = AF_INET6;
                memcpy(&sin6->sin6_addr, p, 16);
                memcpy(&sin6->sin6_port, p + 16, 2);
                p += 18;
            } else {
                struct sockaddr_in *sin = (struct sockaddr_in *)&peers[i].addr;
                sin->sin_family = AF_INET;
                memcpy(&sin->sin_addr, p, 4);
                memcpy(&sin->sin_port, p + 4, 2);
                p += 6;
            }
        }

        for (int i = 0; i < node->search_count; i++) {
            if (node->searches[i].active &&
                memcmp(node->searches[i].info_hash, info_hash, 20) == 0) {
                node->searches[i].cb(node->searches[i].ctx,
                                     info_hash, peers, num_peers);
            }
        }

        free(peers);
    } else if (event == DHT_EVENT_SEARCH_DONE) {
        for (int i = 0; i < node->search_count; i++) {
            if (node->searches[i].active &&
                memcmp(node->searches[i].info_hash, info_hash, 20) == 0) {
                node->searches[i].active = 0;
            }
        }
    }
}

jbn_dht_node_t *jbn_dht_create(const jbn_identity_t *id, int port)
{
    jbn_dht_node_t *node = calloc(1, sizeof(*node));
    if (!node)
        return NULL;

    node->port = port;
    node->sock = -1;
    node->sock6 = -1;
    node->ipv6 = 0;
    memcpy(node->node_id, id->node_id, 20);

    return node;
}

void jbn_dht_set_ipv6(jbn_dht_node_t *node, int enabled)
{
    node->ipv6 = enabled;
}

void jbn_dht_destroy(jbn_dht_node_t *node)
{
    if (!node)
        return;
    jbn_dht_stop(node);
    free(node);
}

int jbn_dht_start(jbn_dht_node_t *node)
{
    node->sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (node->sock < 0)
        return -1;

    int opt = 1;
    setsockopt(node->sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(node->port),
        .sin_addr.s_addr = INADDR_ANY,
    };

    if (bind(node->sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(node->sock);
        node->sock = -1;
        return -1;
    }

    /* Create IPv6 socket when dual-stack is enabled */
    int s6 = -1;
    if (node->ipv6) {
        s6 = socket(AF_INET6, SOCK_DGRAM, 0);
        if (s6 >= 0) {
            int v6only = 1;
            setsockopt(s6, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
            setsockopt(s6, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

            struct sockaddr_in6 addr6 = {
                .sin6_family = AF_INET6,
                .sin6_port = htons(node->port),
                .sin6_addr = in6addr_any,
            };

            if (bind(s6, (struct sockaddr *)&addr6, sizeof(addr6)) < 0) {
                JBN_LOG_WARN("DHT: failed to bind IPv6 socket on port %d",
                             node->port);
                close(s6);
                s6 = -1;
            } else {
                node->sock6 = s6;
                JBN_LOG_INFO("DHT: IPv6 socket bound on port %d", node->port);
            }
        } else {
            JBN_LOG_WARN("DHT: failed to create IPv6 socket");
        }
    }

    if (dht_init(node->sock, s6, node->node_id, NULL) < 0) {
        close(node->sock);
        node->sock = -1;
        if (s6 >= 0) {
            close(s6);
            node->sock6 = -1;
        }
        return -1;
    }

    node->running = 1;
    node->tosleep = 0;
    return 0;
}

void jbn_dht_stop(jbn_dht_node_t *node)
{
    if (!node->running)
        return;

    dht_uninit();
    if (node->sock >= 0) {
        close(node->sock);
        node->sock = -1;
    }
    if (node->sock6 >= 0) {
        close(node->sock6);
        node->sock6 = -1;
    }
    node->running = 0;
}

int jbn_dht_periodic(jbn_dht_node_t *node, int fd_ready)
{
    if (!node->running)
        return -1;

    time_t tosleep;
    uint8_t buf[4096];
    struct sockaddr_storage from;
    socklen_t fromlen = sizeof(from);

    if (fd_ready) {
        int rc = recvfrom(node->sock, buf, sizeof(buf), 0,
                          (struct sockaddr *)&from, &fromlen);
        if (rc > 0) {
            dht_periodic(buf, rc, (struct sockaddr *)&from, fromlen,
                        &tosleep, dht_callback, node);
        }
    } else {
        dht_periodic(NULL, 0, NULL, 0, &tosleep, dht_callback, node);
    }

    /* Also drain the IPv6 socket if it is active */
    if (node->sock6 >= 0) {
        fromlen = sizeof(from);
        int rc = recvfrom(node->sock6, buf, sizeof(buf), MSG_DONTWAIT,
                          (struct sockaddr *)&from, &fromlen);
        if (rc > 0) {
            dht_periodic(buf, rc, (struct sockaddr *)&from, fromlen,
                        &tosleep, dht_callback, node);
        }
    }

    node->tosleep = tosleep;
    return (int)tosleep;
}

int jbn_dht_fd(const jbn_dht_node_t *node)
{
    return node->sock;
}

int jbn_dht_fd6(const jbn_dht_node_t *node)
{
    return node->sock6;
}

int jbn_dht_bootstrap(jbn_dht_node_t *node, const char *nodes_path)
{
    int total_pinged = 0;

    /* Try loading persisted nodes */
    FILE *f = fopen(nodes_path, "rb");
    if (f) {
        uint8_t buf[4096];
        int n = fread(buf, 1, sizeof(buf), f);
        fclose(f);

        /* Parse compact node info: 26 bytes each (20 id + 4 ip + 2 port) */
        int count = n / 26;
        const uint8_t *p = buf;
        for (int i = 0; i < count; i++) {
            struct sockaddr_in sin = {
                .sin_family = AF_INET,
            };
            memcpy(&sin.sin_addr, p + 20, 4);
            memcpy(&sin.sin_port, p + 24, 2);
            dht_ping_node((struct sockaddr *)&sin, sizeof(sin));
            p += 26;
        }
        total_pinged += count;
    }

    /* Also load persisted IPv6 nodes if dual-stack is enabled */
    if (node->ipv6) {
        char path6[512];
        snprintf(path6, sizeof(path6), "%s.v6", nodes_path);
        FILE *f6 = fopen(path6, "rb");
        if (f6) {
            uint8_t buf[4096];
            int n = fread(buf, 1, sizeof(buf), f6);
            fclose(f6);

            /* IPv6 compact node info: 38 bytes each (20 id + 16 ip + 2 port) */
            int count6 = n / 38;
            const uint8_t *p = buf;
            for (int i = 0; i < count6; i++) {
                struct sockaddr_in6 sin6 = {
                    .sin6_family = AF_INET6,
                };
                memcpy(&sin6.sin6_addr, p + 20, 16);
                memcpy(&sin6.sin6_port, p + 36, 2);
                dht_ping_node((struct sockaddr *)&sin6, sizeof(sin6));
                p += 38;
            }
            total_pinged += count6;
        }
    }

    if (total_pinged > 0)
        return total_pinged;

    /* Fall through to BitTorrent DHT bootstrap */
    return jbn_dht_bootstrap_bittorrent(node);
}

int jbn_dht_bootstrap_bittorrent(jbn_dht_node_t *node)
{
    static const char *bootstrap_hosts[] = {
        "router.bittorrent.com",
        "dht.transmissionbt.com",
        "router.utorrent.com",
    };

    int pinged = 0;
    for (int i = 0; i < 3; i++) {
        /* Bootstrap on IPv4 */
        struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM };
        struct addrinfo *res = NULL;

        if (getaddrinfo(bootstrap_hosts[i], "6881", &hints, &res) == 0) {
            for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
                dht_ping_node(ai->ai_addr, ai->ai_addrlen);
                pinged++;
            }
            freeaddrinfo(res);
        }

        /* Also bootstrap on IPv6 when dual-stack is enabled */
        if (node->ipv6) {
            struct addrinfo hints6 = { .ai_family = AF_INET6, .ai_socktype = SOCK_DGRAM };
            struct addrinfo *res6 = NULL;

            if (getaddrinfo(bootstrap_hosts[i], "6881", &hints6, &res6) == 0) {
                for (struct addrinfo *ai = res6; ai; ai = ai->ai_next) {
                    dht_ping_node(ai->ai_addr, ai->ai_addrlen);
                    pinged++;
                }
                freeaddrinfo(res6);
            }
        }
    }

    return pinged > 0 ? pinged : -1;
}

int jbn_dht_save_nodes(const jbn_dht_node_t *node, const char *path)
{
    struct sockaddr_in sins[128];
    int num = 128;
    struct sockaddr_in6 sins6[128];
    int num6 = node->ipv6 ? 128 : 0;

    if (dht_get_nodes(sins, &num, sins6, &num6) < 0)
        return -1;

    /* Save IPv4 nodes */
    if (num > 0) {
        FILE *f = fopen(path, "wb");
        if (!f)
            return -1;

        /* Write compact node info: 20 bytes id (zeroed) + 4 ip + 2 port */
        for (int i = 0; i < num; i++) {
            uint8_t entry[26];
            memset(entry, 0, 20);
            memcpy(entry + 20, &sins[i].sin_addr, 4);
            memcpy(entry + 24, &sins[i].sin_port, 2);
            fwrite(entry, 1, 26, f);
        }
        fclose(f);
    }

    /* Save IPv6 nodes to a separate file */
    if (node->ipv6 && num6 > 0) {
        char path6[512];
        snprintf(path6, sizeof(path6), "%s.v6", path);

        FILE *f6 = fopen(path6, "wb");
        if (f6) {
            /* Write compact IPv6 node info: 20 bytes id (zeroed) + 16 ip + 2 port */
            for (int i = 0; i < num6; i++) {
                uint8_t entry[38];
                memset(entry, 0, 20);
                memcpy(entry + 20, &sins6[i].sin6_addr, 16);
                memcpy(entry + 36, &sins6[i].sin6_port, 2);
                fwrite(entry, 1, 38, f6);
            }
            fclose(f6);
        }
    }

    return num + num6;
}

void jbn_dht_make_key(uint8_t out[20], jbn_dht_key_type_t type,
                      const char *arg1, const char *arg2)
{
    char buf[256];

    switch (type) {
    case JBN_DHT_KEY_ACTIVE:
        snprintf(buf, sizeof(buf), "%s:active:%s", JBN_DHT_NAMESPACE, arg1);
        break;
    case JBN_DHT_KEY_ROOMS:
        snprintf(buf, sizeof(buf), "%s:rooms:%s", JBN_DHT_NAMESPACE, arg1);
        break;
    case JBN_DHT_KEY_ROOM:
        snprintf(buf, sizeof(buf), "%s:room:%s:%s", JBN_DHT_NAMESPACE, arg1, arg2);
        break;
    case JBN_DHT_KEY_MODULE:
        snprintf(buf, sizeof(buf), "%s:module:%s:%s", JBN_DHT_NAMESPACE, arg1, arg2);
        break;
    case JBN_DHT_KEY_RELAY:
        snprintf(buf, sizeof(buf), "%s:relay:pool", JBN_DHT_NAMESPACE);
        break;
    case JBN_DHT_KEY_BOOTSTRAP:
        snprintf(buf, sizeof(buf), "%s:bootstrap", JBN_DHT_NAMESPACE);
        break;
    }

    mbedtls_sha1((const unsigned char *)buf, strlen(buf), out);
}

int jbn_dht_announce(jbn_dht_node_t *node, const uint8_t info_hash[20], int port)
{
    if (!node->running)
        return -1;
    int rc = dht_search(info_hash, port, AF_INET, dht_callback, node);
    if (node->ipv6 && node->sock6 >= 0)
        dht_search(info_hash, port, AF_INET6, dht_callback, node);
    return rc;
}

int jbn_dht_search(jbn_dht_node_t *node, const uint8_t info_hash[20],
                   jbn_dht_search_cb cb, void *ctx)
{
    if (!node->running)
        return -1;

    /* Register callback */
    int slot = -1;
    for (int i = 0; i < node->search_count; i++) {
        if (!node->searches[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (node->search_count >= 16)
            return -1;
        slot = node->search_count++;
    }

    memcpy(node->searches[slot].info_hash, info_hash, 20);
    node->searches[slot].cb = cb;
    node->searches[slot].ctx = ctx;
    node->searches[slot].active = 1;

    int rc = dht_search(info_hash, 0, AF_INET, dht_callback, node);
    if (node->ipv6 && node->sock6 >= 0)
        dht_search(info_hash, 0, AF_INET6, dht_callback, node);
    return rc;
}

int jbn_dht_ping_node(jbn_dht_node_t *node,
                      const struct sockaddr *addr, socklen_t addrlen)
{
    if (!node->running)
        return -1;
    dht_ping_node(addr, addrlen);
    return 0;
}

int jbn_dht_good_nodes(const jbn_dht_node_t *node)
{
    struct sockaddr_in sins[256];
    int num = 256;
    struct sockaddr_in6 sins6[1];
    int num6 = 0;
    dht_get_nodes(sins, &num, sins6, &num6);
    return num;
}

int jbn_dht_good_nodes6(const jbn_dht_node_t *node)
{
    if (!node->ipv6 || node->sock6 < 0)
        return 0;
    struct sockaddr_in sins[1];
    int num = 0;
    struct sockaddr_in6 sins6[256];
    int num6 = 256;
    dht_get_nodes(sins, &num, sins6, &num6);
    return num6;
}

int jbn_dht_total_nodes(const jbn_dht_node_t *node)
{
    return jbn_dht_good_nodes(node) + jbn_dht_good_nodes6(node);
}

int jbn_dht_get_reflect_peers(const jbn_dht_node_t *node,
                               struct sockaddr_in *out, int max)
{
    struct sockaddr_in all[128];
    int total = 128;
    struct sockaddr_in6 unused6[1];
    int unused6_n = 0;
    dht_get_nodes(all, &total, unused6, &unused6_n);

    if (total <= 0)
        return 0;

    /* Select peers from different /16 subnets for diverse reflection */
    uint16_t seen_subnets[32];
    int seen_count = 0;
    int picked = 0;

    for (int i = 0; i < total && picked < max; i++) {
        uint16_t subnet = ntohs(*(uint16_t *)&all[i].sin_addr);
        int dup = 0;
        for (int j = 0; j < seen_count; j++) {
            if (seen_subnets[j] == subnet) {
                dup = 1;
                break;
            }
        }
        if (!dup) {
            out[picked++] = all[i];
            if (seen_count < 32)
                seen_subnets[seen_count++] = subnet;
        }
    }

    /* If we couldn't find enough diverse peers, fill with any remaining */
    for (int i = 0; i < total && picked < max; i++) {
        int already = 0;
        for (int j = 0; j < picked; j++) {
            if (all[i].sin_addr.s_addr == out[j].sin_addr.s_addr &&
                all[i].sin_port == out[j].sin_port) {
                already = 1;
                break;
            }
        }
        if (!already)
            out[picked++] = all[i];
    }

    return picked;
}
