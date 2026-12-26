#include "jbn/crypto.h"
#include "jbn/platform.h"
#include "jbn/config.h"

#ifdef JBN_HAS_DTLS

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include <mbedtls/version.h>
#include <mbedtls/ssl.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/pk.h>
#include <mbedtls/ecp.h>
#include <mbedtls/sha256.h>
#include <mbedtls/bignum.h>
#include <mbedtls/timing.h>
#include <mbedtls/error.h>

/*
 * Build-time checks for required mbedtls modules.
 */
#if !defined(MBEDTLS_SSL_PROTO_DTLS)
    #error "JBN DTLS requires MBEDTLS_SSL_PROTO_DTLS"
#endif
#if !defined(MBEDTLS_X509_CRT_WRITE_C)
    #error "JBN DTLS requires MBEDTLS_X509_CRT_WRITE_C"
#endif

/* ------------------------------------------------------------------ */
/* Constants                                                          */
/* ------------------------------------------------------------------ */

#define DTLS_BIO_BUF_SIZE    16384
#define CRYPTO_MAX_PEERS     JBN_MAX_ROOM_MEMBERS

/* Identity proof: Ed25519 pubkey (32) + signature (64) = 96 bytes */
#define PROOF_SIZE           (JBN_PUBKEY_SIZE + JBN_SIG_SIZE)
#define PROOF_LABEL          "jbn-dtls-v1"
#define PROOF_LABEL_LEN      11

/* CSPRNG personalisation string */
#define DRBG_PERS            "jbn-dtls"

/* ------------------------------------------------------------------ */
/* Internal types                                                     */
/* ------------------------------------------------------------------ */

typedef enum {
    CPEER_NONE,
    CPEER_HANDSHAKING,
    CPEER_VERIFYING,
    CPEER_READY,
    CPEER_FAILED,
} cpeer_state_t;

/*
 * Datagram-oriented I/O buffer.
 *
 * Each datagram is stored with a 2-byte big-endian length prefix so
 * that multiple DTLS records can be batched into one ENet packet while
 * preserving record boundaries for the mbedtls recv callback.
 */
typedef struct {
    uint8_t buf[DTLS_BIO_BUF_SIZE];
    size_t  len;      /* Total bytes written (including framing) */
    size_t  offset;   /* Current read position */
} dtls_bio_t;

typedef struct cpeer {
    uint32_t                      peer_id;
    cpeer_state_t                 state;
    int                           is_server;
    mbedtls_ssl_context           ssl;
    mbedtls_timing_delay_context  timer;
    dtls_bio_t                    recv_bio;
    dtls_bio_t                    send_bio;
    uint8_t                       peer_cert_hash[32];
    uint8_t                       peer_pubkey[JBN_PUBKEY_SIZE];
    int                           proof_sent;
    int                           proof_verified;
} cpeer_t;

struct jbn_crypto {
    const jbn_identity_t         *identity;
    mbedtls_entropy_context       entropy;
    mbedtls_ctr_drbg_context      drbg;
    mbedtls_pk_context            own_key;
    mbedtls_x509_crt              own_cert;
    uint8_t                       own_cert_hash[32];
    mbedtls_ssl_config            client_conf;
    mbedtls_ssl_config            server_conf;
    cpeer_t                       peers[CRYPTO_MAX_PEERS];
    int                           peer_count;
};

/* ------------------------------------------------------------------ */
/* BIO callbacks                                                      */
/* ------------------------------------------------------------------ */

/*
 * Send callback: appends a framed datagram to the peer's send buffer.
 * mbedtls calls this once per outgoing DTLS datagram.
 */
static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    cpeer_t *p = (cpeer_t *)ctx;
    dtls_bio_t *bio = &p->send_bio;

    if (bio->len + 2 + len > DTLS_BIO_BUF_SIZE)
        return MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL;

    /* 2-byte big-endian length prefix */
    bio->buf[bio->len]     = (uint8_t)((len >> 8) & 0xFF);
    bio->buf[bio->len + 1] = (uint8_t)(len & 0xFF);
    memcpy(bio->buf + bio->len + 2, buf, len);
    bio->len += 2 + len;

    return (int)len;
}

/*
 * Recv callback: returns the next framed datagram from the recv buffer.
 * Returns MBEDTLS_ERR_SSL_WANT_READ when no data remains.
 */
static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    cpeer_t *p = (cpeer_t *)ctx;
    dtls_bio_t *bio = &p->recv_bio;

    if (bio->offset + 2 > bio->len)
        return MBEDTLS_ERR_SSL_WANT_READ;

    size_t dg_len = ((size_t)bio->buf[bio->offset] << 8)
                  |  (size_t)bio->buf[bio->offset + 1];

    if (bio->offset + 2 + dg_len > bio->len)
        return MBEDTLS_ERR_SSL_WANT_READ;

    bio->offset += 2;

    size_t copy = (len < dg_len) ? len : dg_len;
    memcpy(buf, bio->buf + bio->offset, copy);
    bio->offset += dg_len;

    return (int)copy;
}

/* ------------------------------------------------------------------ */
/* Certificate verification callback                                  */
/* ------------------------------------------------------------------ */

/*
 * Accept any peer certificate (including self-signed). Real
 * authentication happens via Ed25519 identity proofs after the
 * DTLS handshake.
 */
static int ssl_verify_cb(void *data, mbedtls_x509_crt *crt,
                         int depth, uint32_t *flags)
{
    (void)data;
    (void)crt;
    (void)depth;
    *flags = 0;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Self-signed certificate generation                                 */
/* ------------------------------------------------------------------ */

static int generate_self_signed_cert(jbn_crypto_t *c)
{
    int ret;
    mbedtls_x509write_cert crt;
    mbedtls_mpi serial;
    char subject[80];
    unsigned char cert_buf[4096];
    int cert_len;

    /* ---- Generate ECDSA P-256 key pair ---- */

    mbedtls_pk_init(&c->own_key);

    ret = mbedtls_pk_setup(&c->own_key,
                           mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    if (ret != 0) {
        JBN_LOG_ERROR("crypto: pk_setup failed: -0x%04x", (unsigned)-ret);
        return -1;
    }

    ret = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1,
                              mbedtls_pk_ec(c->own_key),
                              mbedtls_ctr_drbg_random, &c->drbg);
    if (ret != 0) {
        JBN_LOG_ERROR("crypto: ecp_gen_key failed: -0x%04x", (unsigned)-ret);
        return -1;
    }

    /* ---- Build self-signed X.509 certificate ---- */

    snprintf(subject, sizeof(subject),
             "CN=jbn-%02x%02x%02x%02x%02x%02x%02x%02x",
             c->identity->pubkey[0], c->identity->pubkey[1],
             c->identity->pubkey[2], c->identity->pubkey[3],
             c->identity->pubkey[4], c->identity->pubkey[5],
             c->identity->pubkey[6], c->identity->pubkey[7]);

    mbedtls_x509write_crt_init(&crt);
    mbedtls_mpi_init(&serial);
    mbedtls_mpi_lset(&serial, 1);

    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt, &c->own_key);
    mbedtls_x509write_crt_set_issuer_key(&crt, &c->own_key);

    ret = mbedtls_x509write_crt_set_subject_name(&crt, subject);
    if (ret != 0) goto cert_fail;

    ret = mbedtls_x509write_crt_set_issuer_name(&crt, subject);
    if (ret != 0) goto cert_fail;

    ret = mbedtls_x509write_crt_set_serial(&crt, &serial);
    if (ret != 0) goto cert_fail;

    ret = mbedtls_x509write_crt_set_validity(&crt,
                                              "20200101000000",
                                              "20991231235959");
    if (ret != 0) goto cert_fail;

    /* Write DER (mbedtls writes to the END of the buffer) */
    cert_len = mbedtls_x509write_crt_der(&crt, cert_buf, sizeof(cert_buf),
                                         mbedtls_ctr_drbg_random, &c->drbg);
    if (cert_len < 0) {
        ret = cert_len;
        goto cert_fail;
    }

    /* Parse back so we have a usable mbedtls_x509_crt */
    mbedtls_x509_crt_init(&c->own_cert);
    ret = mbedtls_x509_crt_parse_der(&c->own_cert,
                                     cert_buf + sizeof(cert_buf) - cert_len,
                                     (size_t)cert_len);
    if (ret != 0) goto cert_fail;

    /* Pre-compute SHA-256 hash used in identity proofs */
    mbedtls_sha256(c->own_cert.raw.p, c->own_cert.raw.len,
                   c->own_cert_hash, 0);

    mbedtls_x509write_crt_free(&crt);
    mbedtls_mpi_free(&serial);
    JBN_LOG_INFO("crypto: self-signed DTLS certificate generated");
    return 0;

cert_fail:
    JBN_LOG_ERROR("crypto: certificate generation failed: -0x%04x",
                  (unsigned)-ret);
    mbedtls_x509write_crt_free(&crt);
    mbedtls_mpi_free(&serial);
    return -1;
}

/* ------------------------------------------------------------------ */
/* SSL config helpers                                                 */
/* ------------------------------------------------------------------ */

static int setup_ssl_config(mbedtls_ssl_config *conf, int endpoint,
                            jbn_crypto_t *c)
{
    int ret;

    mbedtls_ssl_config_init(conf);

    ret = mbedtls_ssl_config_defaults(conf, endpoint,
                                      MBEDTLS_SSL_TRANSPORT_DATAGRAM,
                                      MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) {
        JBN_LOG_ERROR("crypto: ssl_config_defaults failed: -0x%04x",
                      (unsigned)-ret);
        return -1;
    }

    mbedtls_ssl_conf_rng(conf, mbedtls_ctr_drbg_random, &c->drbg);

    /*
     * VERIFY_OPTIONAL requests the peer's certificate but does not
     * reject the connection if verification fails (we accept
     * self-signed). The verify callback clears all error flags.
     */
    mbedtls_ssl_conf_authmode(conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
    mbedtls_ssl_conf_verify(conf, ssl_verify_cb, NULL);

    /*
     * Present our cert/key to the peer and use our own cert as the
     * CA chain.  The CA chain is only needed so that the server's
     * CertificateRequest message contains a distinguished name list,
     * prompting the client to send its certificate.  The verify
     * callback accepts everything regardless.
     */
    mbedtls_ssl_conf_ca_chain(conf, &c->own_cert, NULL);

    ret = mbedtls_ssl_conf_own_cert(conf, &c->own_cert, &c->own_key);
    if (ret != 0) {
        JBN_LOG_ERROR("crypto: ssl_conf_own_cert failed: -0x%04x",
                      (unsigned)-ret);
        return -1;
    }

    /*
     * Disable DTLS cookie exchange.  Peers are already authenticated
     * at the ENet layer (NAT hole-punch succeeded), so the extra
     * round-trip is unnecessary.
     */
    if (endpoint == MBEDTLS_SSL_IS_SERVER)
        mbedtls_ssl_conf_dtls_cookies(conf, NULL, NULL, NULL);

    return 0;
}

/* ------------------------------------------------------------------ */
/* Peer management                                                    */
/* ------------------------------------------------------------------ */

static cpeer_t *find_peer(jbn_crypto_t *c, uint32_t peer_id)
{
    for (int i = 0; i < c->peer_count; i++) {
        if (c->peers[i].peer_id == peer_id)
            return &c->peers[i];
    }
    return NULL;
}

static cpeer_t *alloc_peer(jbn_crypto_t *c, uint32_t peer_id, int is_server)
{
    if (c->peer_count >= CRYPTO_MAX_PEERS) {
        JBN_LOG_ERROR("crypto: peer table full");
        return NULL;
    }

    cpeer_t *p = &c->peers[c->peer_count];
    memset(p, 0, sizeof(*p));
    p->peer_id   = peer_id;
    p->is_server = is_server;
    p->state     = CPEER_HANDSHAKING;

    mbedtls_ssl_init(&p->ssl);

    mbedtls_ssl_config *conf = is_server ? &c->server_conf : &c->client_conf;
    int ret = mbedtls_ssl_setup(&p->ssl, conf);
    if (ret != 0) {
        JBN_LOG_ERROR("crypto: ssl_setup failed: -0x%04x", (unsigned)-ret);
        mbedtls_ssl_free(&p->ssl);
        return NULL;
    }

    mbedtls_ssl_set_bio(&p->ssl, p, bio_send, bio_recv, NULL);
    mbedtls_ssl_set_timer_cb(&p->ssl, &p->timer,
                             mbedtls_timing_set_delay,
                             mbedtls_timing_get_delay);

    c->peer_count++;
    return p;
}

static void free_peer_ssl(cpeer_t *p)
{
    mbedtls_ssl_free(&p->ssl);
}

static void remove_peer_at(jbn_crypto_t *c, int idx)
{
    free_peer_ssl(&c->peers[idx]);
    if (idx < c->peer_count - 1) {
        memmove(&c->peers[idx], &c->peers[idx + 1],
                sizeof(cpeer_t) * (size_t)(c->peer_count - idx - 1));
    }
    c->peer_count--;
}

/* ------------------------------------------------------------------ */
/* Identity proof                                                     */
/* ------------------------------------------------------------------ */

/*
 * The identity proof is 96 bytes sent over the encrypted DTLS channel:
 *
 *   bytes  0..31  Ed25519 public key
 *   bytes 32..95  Ed25519 signature
 *
 * The signature covers:
 *   "jbn-dtls-v1" (11 bytes)  ||
 *   SHA-256(own DTLS cert)    (32 bytes)  ||
 *   SHA-256(peer DTLS cert)   (32 bytes)
 *
 * This binds the Ed25519 identity to the specific DTLS session by
 * including both endpoint certificates in the signed payload.
 */

static int create_identity_proof(jbn_crypto_t *c, cpeer_t *p,
                                 uint8_t proof[PROOF_SIZE])
{
    uint8_t sign_buf[PROOF_LABEL_LEN + 32 + 32];

    memcpy(sign_buf, PROOF_LABEL, PROOF_LABEL_LEN);
    memcpy(sign_buf + PROOF_LABEL_LEN, c->own_cert_hash, 32);
    memcpy(sign_buf + PROOF_LABEL_LEN + 32, p->peer_cert_hash, 32);

    memcpy(proof, c->identity->pubkey, JBN_PUBKEY_SIZE);

    return jbn_identity_sign(c->identity,
                             sign_buf, sizeof(sign_buf),
                             proof + JBN_PUBKEY_SIZE);
}

static int verify_identity_proof(jbn_crypto_t *c, cpeer_t *p,
                                 const uint8_t proof[PROOF_SIZE])
{
    /*
     * The sender signed:
     *   label || sender_cert_hash || receiver_cert_hash
     *
     * From our perspective:
     *   sender_cert_hash = p->peer_cert_hash  (the peer's DTLS cert)
     *   receiver_cert_hash = c->own_cert_hash  (our DTLS cert)
     */
    uint8_t sign_buf[PROOF_LABEL_LEN + 32 + 32];

    memcpy(sign_buf, PROOF_LABEL, PROOF_LABEL_LEN);
    memcpy(sign_buf + PROOF_LABEL_LEN, p->peer_cert_hash, 32);
    memcpy(sign_buf + PROOF_LABEL_LEN + 32, c->own_cert_hash, 32);

    return jbn_identity_verify(proof,  /* pubkey is first 32 bytes */
                               sign_buf, sizeof(sign_buf),
                               proof + JBN_PUBKEY_SIZE);
}

/* ------------------------------------------------------------------ */
/* Handshake helpers                                                  */
/* ------------------------------------------------------------------ */

static void load_recv_bio(cpeer_t *p, const uint8_t *data, size_t len)
{
    size_t copy = (len <= DTLS_BIO_BUF_SIZE) ? len : DTLS_BIO_BUF_SIZE;
    memcpy(p->recv_bio.buf, data, copy);
    p->recv_bio.len    = copy;
    p->recv_bio.offset = 0;
}

static void reset_send_bio(cpeer_t *p)
{
    p->send_bio.len    = 0;
    p->send_bio.offset = 0;
}

static void flush_send_bio(cpeer_t *p, uint8_t *out, size_t *out_len)
{
    size_t avail = p->send_bio.len;
    if (avail > *out_len)
        avail = *out_len;
    if (avail > 0)
        memcpy(out, p->send_bio.buf, avail);
    *out_len = avail;
}

/*
 * After the DTLS handshake completes, grab the peer's certificate
 * hash and attempt to send our identity proof.
 */
static int enter_verifying(jbn_crypto_t *c, cpeer_t *p)
{
    p->state = CPEER_VERIFYING;

    /* Retrieve and hash the peer's DTLS certificate */
    const mbedtls_x509_crt *peer_crt = mbedtls_ssl_get_peer_cert(&p->ssl);
    if (!peer_crt) {
        JBN_LOG_WARN("crypto: peer %u did not send a certificate",
                     p->peer_id);
        p->state = CPEER_FAILED;
        return -1;
    }

    mbedtls_sha256(peer_crt->raw.p, peer_crt->raw.len,
                   p->peer_cert_hash, 0);
    return 0;
}

static void try_send_proof(jbn_crypto_t *c, cpeer_t *p)
{
    if (p->proof_sent)
        return;

    uint8_t proof[PROOF_SIZE];
    if (create_identity_proof(c, p, proof) != 0) {
        JBN_LOG_ERROR("crypto: failed to create identity proof for peer %u",
                      p->peer_id);
        p->state = CPEER_FAILED;
        return;
    }

    int written = mbedtls_ssl_write(&p->ssl, proof, sizeof(proof));
    if (written == (int)sizeof(proof)) {
        p->proof_sent = 1;
    } else if (written != MBEDTLS_ERR_SSL_WANT_WRITE) {
        JBN_LOG_ERROR("crypto: ssl_write proof failed: -0x%04x",
                      (unsigned)-written);
        p->state = CPEER_FAILED;
    }
}

static void try_read_proof(jbn_crypto_t *c, cpeer_t *p)
{
    if (p->proof_verified)
        return;

    uint8_t proof[PROOF_SIZE];
    int rd = mbedtls_ssl_read(&p->ssl, proof, sizeof(proof));

    if (rd == (int)sizeof(proof)) {
        if (verify_identity_proof(c, p, proof) == 0) {
            memcpy(p->peer_pubkey, proof, JBN_PUBKEY_SIZE);
            p->proof_verified = 1;
            if (p->proof_sent) {
                p->state = CPEER_READY;
                JBN_LOG_INFO("crypto: peer %u identity verified", p->peer_id);
            }
        } else {
            JBN_LOG_WARN("crypto: identity verification failed for peer %u",
                         p->peer_id);
            p->state = CPEER_FAILED;
        }
    } else if (rd != MBEDTLS_ERR_SSL_WANT_READ) {
        if (rd < 0) {
            JBN_LOG_ERROR("crypto: ssl_read proof failed: -0x%04x",
                          (unsigned)-rd);
            p->state = CPEER_FAILED;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

jbn_crypto_t *jbn_crypto_create(const jbn_identity_t *identity)
{
    int ret;

    if (!identity)
        return NULL;

    jbn_crypto_t *c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;

    c->identity = identity;

    /* ---- Seed the CSPRNG ---- */

    mbedtls_entropy_init(&c->entropy);
    mbedtls_ctr_drbg_init(&c->drbg);

    ret = mbedtls_ctr_drbg_seed(&c->drbg, mbedtls_entropy_func,
                                &c->entropy,
                                (const unsigned char *)DRBG_PERS,
                                sizeof(DRBG_PERS) - 1);
    if (ret != 0) {
        JBN_LOG_ERROR("crypto: ctr_drbg_seed failed: -0x%04x",
                      (unsigned)-ret);
        goto fail;
    }

    /* ---- Generate ephemeral ECDSA cert ---- */

    if (generate_self_signed_cert(c) != 0)
        goto fail;

    /* ---- Initialise DTLS configs for both roles ---- */

    if (setup_ssl_config(&c->client_conf, MBEDTLS_SSL_IS_CLIENT, c) != 0)
        goto fail;
    if (setup_ssl_config(&c->server_conf, MBEDTLS_SSL_IS_SERVER, c) != 0)
        goto fail;

    JBN_LOG_INFO("crypto: DTLS context initialised");
    return c;

fail:
    jbn_crypto_destroy(c);
    return NULL;
}

void jbn_crypto_destroy(jbn_crypto_t *c)
{
    if (!c)
        return;

    for (int i = 0; i < c->peer_count; i++)
        free_peer_ssl(&c->peers[i]);

    mbedtls_ssl_config_free(&c->client_conf);
    mbedtls_ssl_config_free(&c->server_conf);
    mbedtls_x509_crt_free(&c->own_cert);
    mbedtls_pk_free(&c->own_key);
    mbedtls_ctr_drbg_free(&c->drbg);
    mbedtls_entropy_free(&c->entropy);

    free(c);
}

int jbn_crypto_handshake_start(jbn_crypto_t *c, uint32_t peer_id,
                               uint8_t *out, size_t *out_len)
{
    if (!c || !out || !out_len) return -1;

    if (find_peer(c, peer_id)) {
        JBN_LOG_WARN("crypto: handshake_start: peer %u already exists",
                     peer_id);
        *out_len = 0;
        return -1;
    }

    cpeer_t *p = alloc_peer(c, peer_id, 0 /* client */);
    if (!p) {
        *out_len = 0;
        return -1;
    }

    reset_send_bio(p);

    /* Drive the handshake; this produces the ClientHello. */
    int ret = mbedtls_ssl_handshake(&p->ssl);
    if (ret != 0 && ret != MBEDTLS_ERR_SSL_WANT_READ &&
        ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
        JBN_LOG_ERROR("crypto: initial handshake failed: -0x%04x",
                      (unsigned)-ret);
        p->state = CPEER_FAILED;
        *out_len = 0;
        return -1;
    }

    flush_send_bio(p, out, out_len);
    return 0;
}

int jbn_crypto_handshake_process(jbn_crypto_t *c, uint32_t peer_id,
                                 const uint8_t *data, size_t len,
                                 uint8_t *out, size_t *out_len)
{
    if (!c || !out || !out_len) return -1;

    cpeer_t *p = find_peer(c, peer_id);

    /* First data from an unknown peer: they initiated, we are server. */
    if (!p) {
        p = alloc_peer(c, peer_id, 1 /* server */);
        if (!p) {
            *out_len = 0;
            return -1;
        }
    }

    /* Load incoming data and clear the outgoing buffer */
    if (data && len > 0)
        load_recv_bio(p, data, len);
    reset_send_bio(p);

    /* ---- DTLS handshake phase ---- */

    if (p->state == CPEER_HANDSHAKING) {
        int ret = mbedtls_ssl_handshake(&p->ssl);

        if (ret == 0) {
            /* DTLS handshake finished; begin identity verification. */
            if (enter_verifying(c, p) != 0) {
                flush_send_bio(p, out, out_len);
                return -1;
            }

            /* Immediately send our proof and try to read the peer's. */
            try_send_proof(c, p);
            try_read_proof(c, p);

        } else if (ret != MBEDTLS_ERR_SSL_WANT_READ &&
                   ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            JBN_LOG_ERROR("crypto: handshake with peer %u failed: -0x%04x",
                          peer_id, (unsigned)-ret);
            p->state = CPEER_FAILED;
            flush_send_bio(p, out, out_len);
            return -1;
        }
    }

    /* ---- Identity verification phase ---- */

    if (p->state == CPEER_VERIFYING) {
        try_send_proof(c, p);
        try_read_proof(c, p);
    }

    flush_send_bio(p, out, out_len);

    if (p->state == CPEER_READY)
        return 1;
    if (p->state == CPEER_FAILED)
        return -1;
    return 0;
}

int jbn_crypto_is_ready(jbn_crypto_t *c, uint32_t peer_id)
{
    if (!c) return 0;
    cpeer_t *p = find_peer(c, peer_id);
    return (p && p->state == CPEER_READY) ? 1 : 0;
}

int jbn_crypto_encrypt(jbn_crypto_t *c, uint32_t peer_id,
                       const uint8_t *plaintext, size_t len,
                       uint8_t *out, size_t *out_len)
{
    if (!c || !out || !out_len) return -1;

    cpeer_t *p = find_peer(c, peer_id);
    if (!p || p->state != CPEER_READY) {
        *out_len = 0;
        return -1;
    }

    reset_send_bio(p);

    int written = mbedtls_ssl_write(&p->ssl, plaintext, len);
    if (written < 0) {
        JBN_LOG_ERROR("crypto: encrypt ssl_write failed: -0x%04x",
                      (unsigned)-written);
        *out_len = 0;
        return -1;
    }

    flush_send_bio(p, out, out_len);
    return 0;
}

int jbn_crypto_decrypt(jbn_crypto_t *c, uint32_t peer_id,
                       const uint8_t *ciphertext, size_t len,
                       uint8_t *out, size_t *out_len)
{
    if (!c || !out || !out_len) return -1;

    cpeer_t *p = find_peer(c, peer_id);
    if (!p || p->state != CPEER_READY) {
        *out_len = 0;
        return -1;
    }

    load_recv_bio(p, ciphertext, len);

    int rd = mbedtls_ssl_read(&p->ssl, out, *out_len);
    if (rd < 0) {
        JBN_LOG_ERROR("crypto: decrypt ssl_read failed: -0x%04x",
                      (unsigned)-rd);
        *out_len = 0;
        return -1;
    }

    *out_len = (size_t)rd;
    return 0;
}

int jbn_crypto_get_peer_identity(jbn_crypto_t *c, uint32_t peer_id,
                                 uint8_t pubkey[JBN_PUBKEY_SIZE])
{
    if (!c || !pubkey) return -1;

    cpeer_t *p = find_peer(c, peer_id);
    if (!p || p->state != CPEER_READY)
        return -1;

    memcpy(pubkey, p->peer_pubkey, JBN_PUBKEY_SIZE);
    return 0;
}

void jbn_crypto_remove_peer(jbn_crypto_t *c, uint32_t peer_id)
{
    if (!c) return;

    for (int i = 0; i < c->peer_count; i++) {
        if (c->peers[i].peer_id == peer_id) {
            remove_peer_at(c, i);
            return;
        }
    }
}

#endif /* JBN_HAS_DTLS */
