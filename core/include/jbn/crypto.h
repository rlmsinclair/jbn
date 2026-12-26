#ifndef JBN_CRYPTO_H
#define JBN_CRYPTO_H

/*
 * Optional DTLS encryption for peer-to-peer ENet traffic.
 *
 * When JBN_HAS_DTLS is defined (mbedtls TLS module available),
 * this module provides:
 *   - DTLS 1.2 handshake after ENet connection is established
 *   - Self-signed ECDSA certificates for key exchange
 *   - Ed25519 identity proofs exchanged over the encrypted channel
 *   - Per-peer encrypt/decrypt for all subsequent traffic
 *
 * When JBN_HAS_DTLS is not defined, all functions are passthrough
 * no-ops so the rest of the codebase compiles without changes.
 *
 * Integration point (sits between transport and application):
 *   transport_send -> crypto_encrypt -> enet_send
 *   enet_receive   -> crypto_decrypt -> transport event
 *
 * Handshake and data buffers use a 2-byte big-endian length prefix
 * per DTLS datagram so that multiple records can be batched into a
 * single ENet packet while preserving datagram boundaries.
 */

#include <stdint.h>
#include <stddef.h>

#include "jbn/identity.h"

/* Callers should allocate output buffers of at least this size. */
#define JBN_CRYPTO_MAX_FRAME 16384

#ifdef JBN_HAS_DTLS

/* ------------------------------------------------------------------ */
/* Full DTLS implementation                                           */
/* ------------------------------------------------------------------ */

typedef struct jbn_crypto jbn_crypto_t;

/*
 * Create a crypto context bound to a JBN identity.
 * Generates an ephemeral ECDSA key and self-signed certificate,
 * and initialises DTLS client/server configs.
 * Returns NULL on failure.
 */
jbn_crypto_t *jbn_crypto_create(const jbn_identity_t *identity);
void          jbn_crypto_destroy(jbn_crypto_t *c);

/*
 * Begin DTLS handshake as the initiator (client role).
 * Writes the initial ClientHello to out/out_len.
 * The caller must send the contents to the peer via ENet.
 * Returns 0 on success, -1 on error.
 */
int jbn_crypto_handshake_start(jbn_crypto_t *c, uint32_t peer_id,
                               uint8_t *out, size_t *out_len);

/*
 * Feed incoming handshake (or identity-proof) data from a peer.
 * May produce response data in out/out_len that the caller must
 * send back.
 *
 * If the peer has no existing crypto state, one is created in
 * server role (the peer initiated the handshake).
 *
 * Returns:
 *   1  handshake and identity verification complete
 *   0  still in progress (send out if out_len > 0, wait for more)
 *  -1  error (handshake failed or identity rejected)
 */
int jbn_crypto_handshake_process(jbn_crypto_t *c, uint32_t peer_id,
                                 const uint8_t *data, size_t len,
                                 uint8_t *out, size_t *out_len);

/*
 * Returns 1 if the DTLS session with the peer is fully
 * established and identity-verified, 0 otherwise.
 */
int jbn_crypto_is_ready(jbn_crypto_t *c, uint32_t peer_id);

/*
 * Encrypt plaintext into a DTLS ApplicationData record.
 * *out_len is set to the number of bytes written.
 * Returns 0 on success, -1 on error.
 */
int jbn_crypto_encrypt(jbn_crypto_t *c, uint32_t peer_id,
                       const uint8_t *plaintext, size_t len,
                       uint8_t *out, size_t *out_len);

/*
 * Decrypt a DTLS ApplicationData record back to plaintext.
 * *out_len is set to the number of bytes written.
 * Returns 0 on success, -1 on error.
 */
int jbn_crypto_decrypt(jbn_crypto_t *c, uint32_t peer_id,
                       const uint8_t *ciphertext, size_t len,
                       uint8_t *out, size_t *out_len);

/*
 * Retrieve the verified Ed25519 public key of a peer.
 * Only valid after jbn_crypto_is_ready() returns 1.
 * Returns 0 on success, -1 if identity not yet verified.
 */
int jbn_crypto_get_peer_identity(jbn_crypto_t *c, uint32_t peer_id,
                                 uint8_t pubkey[JBN_PUBKEY_SIZE]);

/*
 * Tear down crypto state for a peer (call on disconnect).
 */
void jbn_crypto_remove_peer(jbn_crypto_t *c, uint32_t peer_id);

#else /* !JBN_HAS_DTLS */

/* ------------------------------------------------------------------ */
/* No-op passthrough stubs (zero overhead on the hot path)            */
/* ------------------------------------------------------------------ */

#include <string.h>

typedef struct jbn_crypto { char _unused; } jbn_crypto_t;

static inline jbn_crypto_t *jbn_crypto_create(const jbn_identity_t *identity)
{
    (void)identity;
    static jbn_crypto_t stub;
    return &stub;
}

static inline void jbn_crypto_destroy(jbn_crypto_t *c)
{
    (void)c;
}

static inline int jbn_crypto_handshake_start(jbn_crypto_t *c,
                                             uint32_t peer_id,
                                             uint8_t *out,
                                             size_t *out_len)
{
    (void)c; (void)peer_id; (void)out;
    *out_len = 0;
    return 1; /* Immediately "complete" */
}

static inline int jbn_crypto_handshake_process(jbn_crypto_t *c,
                                               uint32_t peer_id,
                                               const uint8_t *data,
                                               size_t len,
                                               uint8_t *out,
                                               size_t *out_len)
{
    (void)c; (void)peer_id; (void)data; (void)len; (void)out;
    *out_len = 0;
    return 1; /* Immediately "complete" */
}

static inline int jbn_crypto_is_ready(jbn_crypto_t *c, uint32_t peer_id)
{
    (void)c; (void)peer_id;
    return 1; /* Always ready when DTLS is disabled */
}

static inline int jbn_crypto_encrypt(jbn_crypto_t *c, uint32_t peer_id,
                                     const uint8_t *plaintext, size_t len,
                                     uint8_t *out, size_t *out_len)
{
    (void)c; (void)peer_id;
    memcpy(out, plaintext, len);
    *out_len = len;
    return 0;
}

static inline int jbn_crypto_decrypt(jbn_crypto_t *c, uint32_t peer_id,
                                     const uint8_t *ciphertext, size_t len,
                                     uint8_t *out, size_t *out_len)
{
    (void)c; (void)peer_id;
    memcpy(out, ciphertext, len);
    *out_len = len;
    return 0;
}

static inline int jbn_crypto_get_peer_identity(jbn_crypto_t *c,
                                               uint32_t peer_id,
                                               uint8_t pubkey[JBN_PUBKEY_SIZE])
{
    (void)c; (void)peer_id; (void)pubkey;
    return -1; /* Not available without DTLS */
}

static inline void jbn_crypto_remove_peer(jbn_crypto_t *c, uint32_t peer_id)
{
    (void)c; (void)peer_id;
}

#endif /* JBN_HAS_DTLS */

#endif /* JBN_CRYPTO_H */
