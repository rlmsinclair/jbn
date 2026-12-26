#include "jbn/identity.h"
#include "jbn/platform.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>

#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/sha1.h>
#include <mbedtls/sha512.h>

/*
 * Embedded Ed25519 implementation, derived from TweetNaCl (public domain / CC0).
 *
 * On PS5 pacbrew, mbedtls provides SHA-512 but not Ed25519 natively.
 * We implement the Ed25519 curve arithmetic here and use mbedtls only
 * for SHA-512 (required by the Ed25519 spec) and SHA-1 (for node_id).
 *
 * If pacbrew ever adds libsodium, this can be replaced with
 * crypto_sign_ed25519_keypair / _detached / _verify_detached.
 */

/* ------------------------------------------------------------------ */
/* GF(2^255 - 19) field arithmetic                                    */
/* ------------------------------------------------------------------ */

typedef int64_t gf[16];

static const gf gf0 = {0};
static const gf gf1 = {1};
static const gf D = {
    0x78a3, 0x1359, 0x4dca, 0x75eb,
    0xd8ab, 0x4141, 0x0a4d, 0x0070,
    0xe898, 0x7779, 0x4079, 0x8cc7,
    0xfe73, 0x2b6f, 0x6cee, 0x5203
};
static const gf D2 = {
    0xf159, 0x26b2, 0x9b94, 0xebd6,
    0xb156, 0x8283, 0x149a, 0x00e0,
    0xd130, 0xeef3, 0x80f2, 0x198e,
    0xfce7, 0x56df, 0xd9dc, 0x2406
};
static const gf X = {
    0xd51a, 0x8f25, 0x2d60, 0xc956,
    0xa7b2, 0x9525, 0xc760, 0x692c,
    0xdc5c, 0xfdd6, 0xe231, 0xc0a4,
    0x53fe, 0xcd6e, 0x36d3, 0x2169
};
static const gf Y = {
    0x6658, 0x6666, 0x6666, 0x6666,
    0x6666, 0x6666, 0x6666, 0x6666,
    0x6666, 0x6666, 0x6666, 0x6666,
    0x6666, 0x6666, 0x6666, 0x6666
};
static const gf I_CONST = {
    0xa0b0, 0x4a0e, 0x1b27, 0xc4ee,
    0xe478, 0xad2f, 0x1806, 0x2f43,
    0xd7a7, 0x3dfb, 0x0099, 0x2b4d,
    0xdf0b, 0x4fc1, 0x2480, 0x2b83
};

static void set25519(gf r, const gf a)
{
    int i;
    for (i = 0; i < 16; i++) r[i] = a[i];
}

static void car25519(gf o)
{
    int64_t c;
    int i;
    for (i = 0; i < 16; i++) {
        o[i] += (1LL << 16);
        c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c << 16;
    }
}

static void sel25519(gf p, gf q, int b)
{
    int64_t t, c = ~(b - 1);
    int i;
    for (i = 0; i < 16; i++) {
        t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void pack25519(uint8_t *o, const gf n)
{
    int i, j;
    int64_t b;
    gf m, t;
    set25519(t, n);
    car25519(t);
    car25519(t);
    car25519(t);
    for (j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        b = (m[15] >> 16) & 1;
        m[14] &= 0xffff;
        sel25519(t, m, (int)(1 - b));
    }
    for (i = 0; i < 16; i++) {
        o[2 * i] = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

static int neq25519(const gf a, const gf b)
{
    uint8_t c[32], d[32];
    pack25519(c, a);
    pack25519(d, b);
    return memcmp(c, d, 32);
}

static uint8_t par25519(const gf a)
{
    uint8_t d[32];
    pack25519(d, a);
    return d[0] & 1;
}

static void unpack25519(gf o, const uint8_t *n)
{
    int i;
    for (i = 0; i < 16; i++)
        o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

static void A(gf o, const gf a, const gf b)
{
    int i;
    for (i = 0; i < 16; i++) o[i] = a[i] + b[i];
}

static void Z(gf o, const gf a, const gf b)
{
    int i;
    for (i = 0; i < 16; i++) o[i] = a[i] - b[i];
}

static void M(gf o, const gf a, const gf b)
{
    int64_t t[31];
    int i, j;
    for (i = 0; i < 31; i++) t[i] = 0;
    for (i = 0; i < 16; i++)
        for (j = 0; j < 16; j++)
            t[i + j] += a[i] * b[j];
    for (i = 0; i < 15; i++)
        t[i] += 38 * t[i + 16];
    for (i = 0; i < 16; i++) o[i] = t[i];
    car25519(o);
    car25519(o);
}

static void S(gf o, const gf a)
{
    M(o, a, a);
}

static void inv25519(gf o, const gf a)
{
    gf c;
    int i;
    set25519(c, a);
    for (i = 253; i >= 0; i--) {
        S(c, c);
        if (i != 2 && i != 4)
            M(c, c, a);
    }
    set25519(o, c);
}

static void pow2523(gf o, const gf i)
{
    gf c;
    int a;
    set25519(c, i);
    for (a = 250; a >= 0; a--) {
        S(c, c);
        if (a != 1)
            M(c, c, i);
    }
    set25519(o, c);
}

/* ------------------------------------------------------------------ */
/* SHA-512 helper (wraps mbedtls)                                     */
/* ------------------------------------------------------------------ */

static void crypto_hash(uint8_t out[64], const uint8_t *m, size_t n)
{
    mbedtls_sha512(m, n, out, 0);
}

static void crypto_hash_init(mbedtls_sha512_context *ctx)
{
    mbedtls_sha512_init(ctx);
    mbedtls_sha512_starts(ctx, 0);
}

static void crypto_hash_update(mbedtls_sha512_context *ctx,
                               const uint8_t *data, size_t len)
{
    mbedtls_sha512_update(ctx, data, len);
}

static void crypto_hash_final(mbedtls_sha512_context *ctx, uint8_t out[64])
{
    mbedtls_sha512_finish(ctx, out);
    mbedtls_sha512_free(ctx);
}

/* ------------------------------------------------------------------ */
/* Ed25519 group operations (extended coordinates)                    */
/* ------------------------------------------------------------------ */

/* Point in extended coordinates: (X, Y, Z, T) where x=X/Z, y=Y/Z, xy=T/Z */
typedef gf gf4[4];

static void cswap(gf4 p, gf4 q, uint8_t b)
{
    int i;
    for (i = 0; i < 4; i++)
        sel25519(p[i], q[i], b);
}

static void pack(uint8_t *r, gf4 p)
{
    gf tx, ty, zi;
    inv25519(zi, p[2]);
    M(tx, p[0], zi);
    M(ty, p[1], zi);
    pack25519(r, ty);
    r[31] ^= par25519(tx) << 7;
}

static int unpackneg(gf4 r, const uint8_t p[32])
{
    gf t, chk, num, den, den2, den4, den6;
    set25519(r[2], gf1);
    unpack25519(r[1], p);
    S(num, r[1]);
    M(den, num, D);
    Z(num, num, r[2]);
    A(den, r[2], den);

    S(den2, den);
    S(den4, den2);
    M(den6, den4, den2);
    M(t, den6, num);
    M(t, t, den);

    pow2523(t, t);
    M(t, t, num);
    M(t, t, den);
    M(t, t, den);
    M(r[0], t, den);

    S(chk, r[0]);
    M(chk, chk, den);
    if (neq25519(chk, num))
        M(r[0], r[0], I_CONST);

    S(chk, r[0]);
    M(chk, chk, den);
    if (neq25519(chk, num))
        return -1;

    if (par25519(r[0]) == (p[31] >> 7))
        Z(r[0], gf0, r[0]);

    M(r[3], r[0], r[1]);
    return 0;
}

static void add(gf4 p, gf4 q)
{
    gf a, b, c, d, e, f, g, h, t;

    Z(a, p[1], p[0]);
    Z(t, q[1], q[0]);
    M(a, a, t);
    A(b, p[0], p[1]);
    A(t, q[0], q[1]);
    M(b, b, t);
    M(c, p[3], q[3]);
    M(c, c, D2);
    M(d, p[2], q[2]);
    A(d, d, d);
    Z(e, b, a);
    Z(f, d, c);
    A(g, d, c);
    A(h, b, a);

    M(p[0], e, f);
    M(p[1], h, g);
    M(p[2], g, f);
    M(p[3], e, h);
}

static void scalarmult(gf4 p, gf4 q, const uint8_t *s)
{
    int i;
    set25519(p[0], gf0);
    set25519(p[1], gf1);
    set25519(p[2], gf1);
    set25519(p[3], gf0);
    for (i = 255; i >= 0; --i) {
        uint8_t b = (s[i / 8] >> (i & 7)) & 1;
        cswap(p, q, b);
        add(q, p);
        add(p, p);
        cswap(p, q, b);
    }
}

static void scalarbase(gf4 p, const uint8_t *s)
{
    gf4 q;
    set25519(q[0], X);
    set25519(q[1], Y);
    set25519(q[2], gf1);
    M(q[3], X, Y);
    scalarmult(p, q, s);
}

/* ------------------------------------------------------------------ */
/* Modular reduction mod L (Ed25519 group order)                      */
/* ------------------------------------------------------------------ */

static const uint64_t L[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
    0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0,    0,    0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    0,    0,    0,    0x10
};

static void modL(uint8_t *r, int64_t x[64])
{
    int64_t carry;
    int i, j;

    for (i = 63; i >= 32; --i) {
        carry = 0;
        for (j = i - 32; j < i - 12; j++) {
            x[j] += carry - 16 * x[i] * (int64_t)L[j - (i - 32)];
            carry = (x[j] + 128) >> 8;
            x[j] -= carry << 8;
        }
        x[j] += carry;
        x[i] = 0;
    }
    carry = 0;
    for (j = 0; j < 32; j++) {
        x[j] += carry - (x[31] >> 4) * (int64_t)L[j];
        carry = x[j] >> 8;
        x[j] &= 255;
    }
    for (j = 0; j < 32; j++)
        x[j] -= carry * (int64_t)L[j];
    for (i = 0; i < 32; i++) {
        x[i + 1] += x[i] >> 8;
        r[i] = (uint8_t)(x[i] & 255);
    }
}

static void reduce(uint8_t *r)
{
    int64_t x[64];
    int i;
    for (i = 0; i < 64; i++) x[i] = (uint64_t)r[i];
    for (i = 0; i < 64; i++) r[i] = 0;
    modL(r, x);
}

/* ------------------------------------------------------------------ */
/* Ed25519 keypair, sign, verify                                      */
/* ------------------------------------------------------------------ */

static int ed25519_create_keypair(uint8_t pk[32], uint8_t sk[64])
{
    uint8_t d[64];
    gf4 p;

    /* Generate 32 random bytes for the seed */
    if (jbn_platform_random(sk, 32) != 0)
        return -1;

    crypto_hash(d, sk, 32);
    d[0] &= 248;
    d[31] &= 127;
    d[31] |= 64;

    scalarbase(p, d);
    pack(pk, p);

    /* sk = seed || pk (standard Ed25519 format) */
    memcpy(sk + 32, pk, 32);
    return 0;
}

static int ed25519_sign(uint8_t sig[64], const uint8_t *msg, size_t msg_len,
                        const uint8_t sk[64])
{
    uint8_t d[64], r_hash[64];
    int64_t x[64];
    gf4 p;
    mbedtls_sha512_context ctx;
    int i, j;

    crypto_hash(d, sk, 32);
    d[0] &= 248;
    d[31] &= 127;
    d[31] |= 64;

    /* r = SHA-512(d[32..63] || msg) */
    crypto_hash_init(&ctx);
    crypto_hash_update(&ctx, d + 32, 32);
    crypto_hash_update(&ctx, msg, msg_len);
    crypto_hash_final(&ctx, r_hash);
    reduce(r_hash);

    /* R = r * B */
    scalarbase(p, r_hash);
    pack(sig, p);

    /* Copy pubkey into sig[32..63] temporarily for hashing */
    memcpy(sig + 32, sk + 32, 32);

    /* h = SHA-512(R || pk || msg) */
    crypto_hash_init(&ctx);
    crypto_hash_update(&ctx, sig, 64);
    crypto_hash_update(&ctx, msg, msg_len);
    crypto_hash_final(&ctx, d);  /* reuse d for the hash output */
    reduce(d);

    /* S = (r + h * a) mod L */
    for (i = 0; i < 64; i++) x[i] = 0;
    for (i = 0; i < 32; i++) x[i] = (uint64_t)r_hash[i];

    /* Recompute a from seed for S calculation */
    {
        uint8_t a_bytes[64];
        crypto_hash(a_bytes, sk, 32);
        a_bytes[0] &= 248;
        a_bytes[31] &= 127;
        a_bytes[31] |= 64;

        for (i = 0; i < 32; i++)
            for (j = 0; j < 32; j++)
                x[i + j] += (int64_t)d[i] * (uint64_t)a_bytes[j];
    }

    modL(sig + 32, x);
    return 0;
}

static int ed25519_verify(const uint8_t sig[64], const uint8_t *msg,
                          size_t msg_len, const uint8_t pk[32])
{
    uint8_t t[32], h[64];
    gf4 p, q;
    mbedtls_sha512_context ctx;

    if (unpackneg(q, pk) != 0)
        return -1;

    /* h = SHA-512(R || pk || msg) */
    crypto_hash_init(&ctx);
    crypto_hash_update(&ctx, sig, 32);
    crypto_hash_update(&ctx, pk, 32);
    crypto_hash_update(&ctx, msg, msg_len);
    crypto_hash_final(&ctx, h);
    reduce(h);

    /* Check: [S]B == R + [h]A   =>   [S]B - [h]A == R */
    scalarmult(p, q, h);     /* p = -[h]A (since q is negated A) */
    scalarbase(q, sig + 32); /* q = [S]B */
    add(p, q);               /* p = [S]B - [h]A */
    pack(t, p);

    if (memcmp(sig, t, 32) != 0)
        return -1;

    return 0;
}

/* ------------------------------------------------------------------ */
/* JBN identity API                                                   */
/* ------------------------------------------------------------------ */

int jbn_identity_generate(jbn_identity_t *id)
{
    memset(id, 0, sizeof(*id));

    if (ed25519_create_keypair(id->pubkey, id->privkey) != 0)
        return -1;

    /* node_id = SHA-1(pubkey) — matches DHT node ID format */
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

    /* Recompute node_id from pubkey (single source of truth) */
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

/* ------------------------------------------------------------------ */
/* Base32 fingerprint                                                 */
/* ------------------------------------------------------------------ */

static const char b32_alphabet[] = "abcdefghijklmnopqrstuvwxyz234567";

void jbn_identity_fingerprint(const uint8_t pubkey[JBN_PUBKEY_SIZE],
                              char *out, size_t out_len)
{
    /*
     * Base32-encode first 10 bytes of the node_id (SHA-1 of pubkey)
     * for a 16-character human-readable fingerprint.
     * We hash here so the fingerprint matches the DHT node ID.
     */
    uint8_t node_id[JBN_NODE_ID_SIZE];
    int bits = 0;
    uint32_t acc = 0;
    size_t pos = 0;
    int i;

    mbedtls_sha1(pubkey, JBN_PUBKEY_SIZE, node_id);

    for (i = 0; i < 10 && pos + 1 < out_len; i++) {
        acc = (acc << 8) | node_id[i];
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
