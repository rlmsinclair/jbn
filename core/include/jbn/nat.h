#ifndef JBN_NAT_H
#define JBN_NAT_H

#include <stdint.h>
#include <netinet/in.h>

#include "jbn/dht_node.h"

typedef enum jbn_nat_type {
    JBN_NAT_UNKNOWN = 0,
    JBN_NAT_NONE,              /* No NAT / public IP */
    JBN_NAT_FULL_CONE,
    JBN_NAT_RESTRICTED,
    JBN_NAT_PORT_RESTRICTED,
    JBN_NAT_SYMMETRIC,
} jbn_nat_type_t;

typedef struct jbn_nat_info {
    jbn_nat_type_t       type;
    struct sockaddr_in   public_addr;
    struct sockaddr_in6  public_addr6;    /* Discovered IPv6 address (if enabled) */
    int                  has_ipv6;        /* Non-zero if public_addr6 is valid */
    uint64_t             last_check;
} jbn_nat_info_t;

/* Protocol magic bytes */
#define JBN_REFLECT_MAGIC   0x4A424E5200000001ULL  /* "JBNR\0\0\0\1" */
#define JBN_PUNCH_MAGIC     0x4A424E5000000001ULL  /* "JBNP\0\0\0\1" */
#define JBN_PUNCH_ACK_MAGIC 0x4A424E4100000001ULL  /* "JBNA\0\0\0\1" */
#define JBN_RELAY_MAGIC     0x4A424E4C00000001ULL  /* "JBNL\0\0\0\1" */

typedef struct jbn_reflect_req {
    uint64_t magic;
    uint64_t nonce;
} __attribute__((packed)) jbn_reflect_req_t;

typedef struct jbn_reflect_rsp {
    uint64_t             magic;
    uint64_t             nonce;
    struct sockaddr_in   observed_addr;
} __attribute__((packed)) jbn_reflect_rsp_t;

typedef struct jbn_punch_pkt {
    uint64_t magic;
    uint8_t  room_id[20];
    uint8_t  sender_id[20];
} __attribute__((packed)) jbn_punch_pkt_t;

typedef struct jbn_nat_engine jbn_nat_engine_t;

jbn_nat_engine_t *jbn_nat_create(jbn_dht_node_t *dht, int nat_port);
void              jbn_nat_destroy(jbn_nat_engine_t *engine);

/* Enable IPv6 NAT discovery. Must be called before jbn_nat_start(). */
void jbn_nat_set_ipv6(jbn_nat_engine_t *engine, int enabled);

int  jbn_nat_start(jbn_nat_engine_t *engine);
void jbn_nat_stop(jbn_nat_engine_t *engine);

/* Returns the NAT socket fd for poll/select */
int  jbn_nat_fd(const jbn_nat_engine_t *engine);

/* Returns the IPv6 NAT socket fd, or -1 if IPv6 is disabled */
int  jbn_nat_fd6(const jbn_nat_engine_t *engine);

/* Process incoming NAT packet (call when fd is readable) */
int  jbn_nat_process(jbn_nat_engine_t *engine);

/* Run NAT type discovery using DHT peers as reflectors */
int  jbn_nat_discover(jbn_nat_engine_t *engine);

/* Get current NAT info */
const jbn_nat_info_t *jbn_nat_info(const jbn_nat_engine_t *engine);

/* Initiate hole punching to a remote peer */
typedef void (*jbn_nat_punch_cb)(void *ctx, int success,
                                  const struct sockaddr_in *peer_addr);

int  jbn_nat_punch(jbn_nat_engine_t *engine,
                   const struct sockaddr_in *peer_addr,
                   const uint8_t room_id[20],
                   jbn_nat_punch_cb cb, void *ctx);

/* Handle a reflect request from another peer (called from packet handler) */
int  jbn_nat_handle_reflect(jbn_nat_engine_t *engine,
                            const struct sockaddr *from, socklen_t fromlen,
                            const jbn_reflect_req_t *req);

/* Tick pending punch operations (retransmit, timeout). Call from event loop. */
void jbn_nat_tick(jbn_nat_engine_t *engine);

const char *jbn_nat_type_str(jbn_nat_type_t type);

#endif
