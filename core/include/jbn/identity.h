#ifndef JBN_IDENTITY_H
#define JBN_IDENTITY_H

#include <stdint.h>
#include <stddef.h>

#define JBN_PUBKEY_SIZE  32
#define JBN_PRIVKEY_SIZE 64
#define JBN_SIG_SIZE     64
#define JBN_NODE_ID_SIZE 20

typedef struct jbn_identity {
    uint8_t pubkey[JBN_PUBKEY_SIZE];
    uint8_t privkey[JBN_PRIVKEY_SIZE];
    uint8_t node_id[JBN_NODE_ID_SIZE]; /* SHA-1(pubkey), used as DHT node ID */
} jbn_identity_t;

int jbn_identity_generate(jbn_identity_t *id);
int jbn_identity_load(jbn_identity_t *id, const char *path);
int jbn_identity_save(const jbn_identity_t *id, const char *path);
int jbn_identity_load_or_create(jbn_identity_t *id, const char *path);

int jbn_identity_sign(const jbn_identity_t *id,
                      const uint8_t *data, size_t len,
                      uint8_t sig[JBN_SIG_SIZE]);

int jbn_identity_verify(const uint8_t pubkey[JBN_PUBKEY_SIZE],
                        const uint8_t *data, size_t len,
                        const uint8_t sig[JBN_SIG_SIZE]);

void jbn_identity_fingerprint(const uint8_t pubkey[JBN_PUBKEY_SIZE],
                              char *out, size_t out_len);

#endif
