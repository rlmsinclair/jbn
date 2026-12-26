#include "jbn/identity.h"
#include "jbn/platform.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>

#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/sha1.h>

/*
 * Ed25519 via mbedtls. On PS5 pacbrew, mbedtls provides
 * ECDSA but not Ed25519 natively. We use the low-level
 * edwards25519 from TweetNaCl embedded below for signing,
 * and mbedtls for entropy/SHA-1 only.
 *
 * TODO: If pacbrew adds libsodium, switch to crypto_sign_ed25519.
 * For now we embed a minimal Ed25519 implementation.
 */

/* Forward declarations for the embedded Ed25519 (tweetnacl-derived) */
extern int ed25519_create_keypair(uint8_t *pk, uint8_t *sk);
extern int ed25519_sign(uint8_t *sig, const uint8_t *msg, size_t msg_len,
                        const uint8_t *sk);
extern int ed25519_verify(const uint8_t *sig, const uint8_t *msg, size_t msg_len,
                          const uint8_t *pk);

int jbn_identity_generate(jbn_identity_t *id)
{
    memset(id, 0, sizeof(*id));

    if (ed25519_create_keypair(id->pubkey, id->privkey) != 0)
        return -1;

    /* node_id = SHA-1(pubkey) */
    mbedtls_sha1(id->pubkey, JBN_PUBKEY_SIZE, id->node_id);
    return 0;
}

int jbn_identity_load(jbn_identity_t *id, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;

    size_t n = fread(id, 1, sizeof(*id), f);
    fclose(f);

    if (n != sizeof(*id)) {
        memset(id, 0, sizeof(*id));
        return -1;
    }

    /* Recompute node_id from pubkey */
    mbedtls_sha1(id->pubkey, JBN_PUBKEY_SIZE, id->node_id);
    return 0;
}

int jbn_identity_save(const jbn_identity_t *id, const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;

    size_t n = fwrite(id, 1, sizeof(*id), f);
    fclose(f);

    return (n == sizeof(*id)) ? 0 : -1;
}

int jbn_identity_load_or_create(jbn_identity_t *id, const char *path)
{
    if (jbn_identity_load(id, path) == 0)
        return 0;

    if (jbn_identity_generate(id) != 0)
        return -1;

    return jbn_identity_save(id, path);
}

int jbn_identity_sign(const jbn_identity_t *id,
                      const uint8_t *data, size_t len,
                      uint8_t sig[JBN_SIG_SIZE])
{
    return ed25519_sign(sig, data, len, id->privkey);
}

int jbn_identity_verify(const uint8_t pubkey[JBN_PUBKEY_SIZE],
                        const uint8_t *data, size_t len,
                        const uint8_t sig[JBN_SIG_SIZE])
{
    return ed25519_verify(sig, data, len, pubkey);
}

static const char b32_alphabet[] = "abcdefghijklmnopqrstuvwxyz234567";

void jbn_identity_fingerprint(const uint8_t pubkey[JBN_PUBKEY_SIZE],
                              char *out, size_t out_len)
{
    /* Base32-encode first 10 bytes of pubkey for a human-readable fingerprint */
    int bits = 0;
    uint32_t acc = 0;
    size_t pos = 0;
    int i;

    for (i = 0; i < 10 && pos + 1 < out_len; i++) {
        acc = (acc << 8) | pubkey[i];
        bits += 8;
        while (bits >= 5 && pos + 1 < out_len) {
            bits -= 5;
            out[pos++] = b32_alphabet[(acc >> bits) & 0x1F];
        }
    }
    if (bits > 0 && pos + 1 < out_len) {
        out[pos++] = b32_alphabet[(acc << (5 - bits)) & 0x1F];
    }
    out[pos] = '\0';
}
