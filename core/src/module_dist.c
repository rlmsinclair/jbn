#include "jbn/module_dist.h"
#include "jbn/platform.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>

#include <mbedtls/sha256.h>
#include <jansson.h>

/* ------------------------------------------------------------------ */
/* Helpers                                                            */
/* ------------------------------------------------------------------ */

static int id_eq(const uint8_t a[20], const uint8_t b[20])
{
    return memcmp(a, b, 20) == 0;
}

static int pubkey_eq(const uint8_t a[JBN_PUBKEY_SIZE],
                     const uint8_t b[JBN_PUBKEY_SIZE])
{
    return memcmp(a, b, JBN_PUBKEY_SIZE) == 0;
}

/* Hex-encode binary data. out must hold at least len*2+1 bytes. */
static void hex_encode(char *out, const uint8_t *data, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out[i * 2]     = hex[(data[i] >> 4) & 0xf];
        out[i * 2 + 1] = hex[data[i] & 0xf];
    }
    out[len * 2] = '\0';
}

/* Hex-decode string. Returns 0 on success. */
static int hex_decode(uint8_t *out, size_t out_len, const char *hex_str)
{
    size_t slen = strlen(hex_str);
    if (slen != out_len * 2)
        return -1;

    for (size_t i = 0; i < out_len; i++) {
        unsigned int byte;
        char tmp[3] = { hex_str[i * 2], hex_str[i * 2 + 1], '\0' };
        if (sscanf(tmp, "%02x", &byte) != 1)
            return -1;
        out[i] = (uint8_t)byte;
    }
    return 0;
}

/* Compute SHA-256 of a memory buffer. */
static int sha256_buffer(const uint8_t *data, size_t len, uint8_t out[32])
{
    return mbedtls_sha256(data, len, out, 0);
}

/* Compute SHA-256 of a file. Returns 0 on success. */
static int sha256_file(const char *path, uint8_t out[32])
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;

    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);

    uint8_t buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        mbedtls_sha256_update(&ctx, buf, n);

    int err = ferror(f);
    fclose(f);

    if (err) {
        mbedtls_sha256_free(&ctx);
        return -1;
    }

    mbedtls_sha256_finish(&ctx, out);
    mbedtls_sha256_free(&ctx);
    return 0;
}

/* Read an entire file into a malloc'd buffer. Returns NULL on failure. */
static uint8_t *read_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;

    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (sz <= 0 || (size_t)sz > JBN_MODULE_DIST_MAX_FILE_SIZE) {
        fclose(f);
        return NULL;
    }

    uint8_t *data = malloc((size_t)sz);
    if (!data) {
        fclose(f);
        return NULL;
    }

    size_t n = fread(data, 1, (size_t)sz, f);
    fclose(f);

    if (n != (size_t)sz) {
        free(data);
        return NULL;
    }

    *out_len = (size_t)sz;
    return data;
}

/* Build the install path for a module: <data_dir>/modules/<title_id>.<ext> */
static void build_install_path(char *out, size_t out_len, const char *title_id)
{
    char modules_dir[256];
    jbn_config_path(modules_dir, sizeof(modules_dir), JBN_MODULES_NAME);

    const char *ext = jbn_module_dist_extension();
    snprintf(out, out_len, "%s%s%s%s",
             modules_dir, JBN_PATH_SEP, title_id, ext);
}

/* Build a control-channel message: header + payload. Returns total size. */
static int build_ctrl_msg(uint8_t *buf, size_t buf_len,
                          jbn_msg_type_t type, uint32_t seq,
                          const void *payload, uint16_t payload_len)
{
    size_t total = JBN_MSG_HEADER_SIZE + payload_len;
    if (total > buf_len)
        return -1;

    jbn_msg_header_t *hdr = (jbn_msg_header_t *)buf;
    jbn_msg_init(hdr, type, payload_len, seq);

    if (payload_len > 0 && payload)
        memcpy(buf + JBN_MSG_HEADER_SIZE, payload, payload_len);
    return (int)total;
}

/* Send a control-channel message to a peer via transport. */
static int send_ctrl(jbn_module_dist_t *md, jbn_peer_t *peer,
                     jbn_msg_type_t type,
                     const void *payload, uint16_t payload_len)
{
    uint8_t buf[JBN_MSG_HEADER_SIZE + 65535];
    int n = build_ctrl_msg(buf, sizeof(buf), type, md->seq++,
                           payload, payload_len);
    if (n <= 0)
        return -1;

    return jbn_transport_send(md->transport, peer,
                              JBN_ENET_CHANNEL_CONTROL,
                              buf, (size_t)n, 1 /* reliable */);
}

/* ------------------------------------------------------------------ */
/* Metadata JSON encoding/decoding                                    */
/* ------------------------------------------------------------------ */

/*
 * Build a JSON metadata blob for a module.
 * Returns a malloc'd string (caller frees) or NULL on failure.
 */
static char *encode_meta_json(const char *title_id, const char *version,
                              size_t size, const uint8_t sha256[32],
                              const uint8_t author_pubkey[JBN_PUBKEY_SIZE],
                              const uint8_t signature[JBN_SIG_SIZE])
{
    char hash_hex[65];
    char pubkey_hex[65];
    char sig_hex[129];

    hex_encode(hash_hex, sha256, 32);
    hex_encode(pubkey_hex, author_pubkey, JBN_PUBKEY_SIZE);
    hex_encode(sig_hex, signature, JBN_SIG_SIZE);

    json_t *obj = json_object();
    if (!obj)
        return NULL;

    json_object_set_new(obj, "title_id", json_string(title_id));
    json_object_set_new(obj, "version", json_string(version));
    json_object_set_new(obj, "size", json_integer((json_int_t)size));
    json_object_set_new(obj, "sha256_hash", json_string(hash_hex));
    json_object_set_new(obj, "author_pubkey", json_string(pubkey_hex));
    json_object_set_new(obj, "signature", json_string(sig_hex));

    char *result = json_dumps(obj, JSON_COMPACT);
    json_decref(obj);
    return result;
}

/*
 * Parse a JSON metadata blob into a jbn_module_meta_t.
 * Returns 0 on success.
 */
static int decode_meta_json(const char *json_str, size_t json_len,
                            jbn_module_meta_t *meta)
{
    json_error_t err;
    json_t *obj = json_loadb(json_str, json_len, 0, &err);
    if (!obj)
        return -1;

    const char *title_id = json_string_value(json_object_get(obj, "title_id"));
    const char *version  = json_string_value(json_object_get(obj, "version"));
    json_int_t  size     = json_integer_value(json_object_get(obj, "size"));
    const char *hash_hex = json_string_value(json_object_get(obj, "sha256_hash"));
    const char *pk_hex   = json_string_value(json_object_get(obj, "author_pubkey"));
    const char *sig_hex  = json_string_value(json_object_get(obj, "signature"));

    if (!title_id || !version || !hash_hex || !pk_hex || !sig_hex || size <= 0) {
        json_decref(obj);
        return -1;
    }

    memset(meta, 0, sizeof(*meta));
    snprintf(meta->title_id, sizeof(meta->title_id), "%s", title_id);
    snprintf(meta->version, sizeof(meta->version), "%s", version);
    meta->size = (uint32_t)size;

    int rc = 0;
    rc |= hex_decode(meta->sha256_hash, 32, hash_hex);
    rc |= hex_decode(meta->author_pubkey, JBN_PUBKEY_SIZE, pk_hex);
    rc |= hex_decode(meta->signature, JBN_SIG_SIZE, sig_hex);

    json_decref(obj);
    return rc;
}

/* ------------------------------------------------------------------ */
/* DHT search callback                                                */
/* ------------------------------------------------------------------ */

static void dht_module_search_cb(void *ctx,
                                 const uint8_t *info_hash,
                                 const jbn_dht_peer_t *peers,
                                 int num_peers)
{
    jbn_module_dist_t *md = (jbn_module_dist_t *)ctx;

    /* Find the matching search entry */
    jbn_module_search_t *search = NULL;
    for (int i = 0; i < JBN_MODULE_DIST_MAX_SEARCHES; i++) {
        if (md->searches[i].active &&
            id_eq(md->searches[i].info_hash, info_hash)) {
            search = &md->searches[i];
            break;
        }
    }
    if (!search)
        return;

    if (num_peers == 0) {
        JBN_LOG_INFO("module_dist: no peers found for %s", search->title_id);
        if (search->cb)
            search->cb(search->ctx, NULL, 0);
        search->active = 0;
        return;
    }

    /* Build results, skipping ourselves */
    jbn_module_search_result_t results[16];
    int count = 0;
    for (int i = 0; i < num_peers && count < 16; i++) {
        if (id_eq(peers[i].id, md->identity->node_id))
            continue;

        results[count].peer = peers[i];
        snprintf(results[count].title_id,
                 sizeof(results[count].title_id),
                 "%s", search->title_id);
        count++;
    }

    JBN_LOG_INFO("module_dist: found %d peer(s) with module %s",
                 count, search->title_id);

    if (search->cb)
        search->cb(search->ctx, results, count);

    search->active = 0;
}

/* ------------------------------------------------------------------ */
/* Incoming message handlers                                          */
/* ------------------------------------------------------------------ */

/*
 * Handle MODULE_REQUEST from a peer wanting our module.
 * Look up the requested module in our announced list and start upload.
 */
static void handle_module_request(jbn_module_dist_t *md, jbn_peer_t *peer,
                                  const uint8_t *payload, uint16_t plen)
{
    if (plen < sizeof(jbn_msg_module_request_t))
        return;

    const jbn_msg_module_request_t *req =
        (const jbn_msg_module_request_t *)payload;

    /* Find the announced module matching title_id + version */
    int found = -1;
    for (int i = 0; i < JBN_MODULE_DIST_MAX_ANNOUNCED; i++) {
        jbn_module_announced_t *a = &md->announced[i];
        if (!a->active)
            continue;
        if (strncmp(a->title_id, req->title_id, 16) == 0 &&
            strncmp(a->version, req->version, 16) == 0) {
            found = i;
            break;
        }
    }

    if (found < 0) {
        JBN_LOG_WARN("module_dist: peer requested unknown module %.16s v%.16s",
                     req->title_id, req->version);
        return;
    }

    jbn_module_announced_t *ann = &md->announced[found];

    /* Check we have cached data */
    if (!ann->file_data || ann->file_size == 0) {
        JBN_LOG_WARN("module_dist: module data not loaded for %.16s",
                     req->title_id);
        return;
    }

    /* Allocate an upload slot */
    int slot = -1;
    for (int i = 0; i < JBN_MODULE_DIST_MAX_UPLOADS; i++) {
        if (!md->uploads[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        JBN_LOG_WARN("module_dist: no free upload slots");
        return;
    }

    /* Send metadata first */
    char *meta_json = encode_meta_json(
        ann->title_id, ann->version, ann->file_size,
        ann->sha256, ann->author_pubkey, ann->signature);
    if (!meta_json)
        return;

    size_t meta_len = strlen(meta_json);
    if (meta_len > 65535) {
        free(meta_json);
        return;
    }

    send_ctrl(md, peer, JBN_MSG_MODULE_META,
              meta_json, (uint16_t)meta_len);
    free(meta_json);

    /* Start upload */
    jbn_module_upload_t *up = &md->uploads[slot];
    memset(up, 0, sizeof(*up));
    up->active = 1;
    up->peer_id = peer->id;
    up->announced_idx = found;
    up->offset = 0;
    up->start_ms = jbn_platform_time_ms();

    JBN_LOG_INFO("module_dist: starting upload of %s v%s to peer %u (%zu bytes)",
                 ann->title_id, ann->version, peer->id, ann->file_size);
}

/*
 * Handle MODULE_META from a seeder (response to our request).
 * Store the metadata in the matching download entry.
 */
static void handle_module_meta(jbn_module_dist_t *md, jbn_peer_t *peer,
                               const uint8_t *payload, uint16_t plen)
{
    if (plen == 0)
        return;

    /* Find the download for this peer */
    jbn_module_download_t *dl = NULL;
    for (int i = 0; i < JBN_MODULE_DIST_MAX_DOWNLOADS; i++) {
        if (md->downloads[i].active && md->downloads[i].peer_id == peer->id) {
            dl = &md->downloads[i];
            break;
        }
    }
    if (!dl) {
        JBN_LOG_WARN("module_dist: received META from unexpected peer %u",
                     peer->id);
        return;
    }

    if (dl->have_meta) {
        JBN_LOG_WARN("module_dist: duplicate META from peer %u", peer->id);
        return;
    }

    jbn_module_meta_t meta;
    if (decode_meta_json((const char *)payload, plen, &meta) != 0) {
        JBN_LOG_ERROR("module_dist: failed to parse META JSON");
        dl->active = 0;
        if (dl->cb)
            dl->cb(dl->cb_ctx, 0, dl->title_id, NULL);
        return;
    }

    /* Verify title_id and version match what we requested */
    if (strncmp(meta.title_id, dl->title_id, 16) != 0 ||
        strncmp(meta.version, dl->version, 16) != 0) {
        JBN_LOG_ERROR("module_dist: META mismatch (got %s/%s, expected %s/%s)",
                      meta.title_id, meta.version, dl->title_id, dl->version);
        dl->active = 0;
        if (dl->cb)
            dl->cb(dl->cb_ctx, 0, dl->title_id, NULL);
        return;
    }

    /* Verify the author is trusted before proceeding */
    if (!jbn_module_dist_is_trusted(md, meta.author_pubkey)) {
        JBN_LOG_ERROR("module_dist: untrusted author key for %s", meta.title_id);
        dl->active = 0;
        if (dl->cb)
            dl->cb(dl->cb_ctx, 0, dl->title_id, NULL);
        return;
    }

    /* Reject oversized modules */
    if (meta.size > JBN_MODULE_DIST_MAX_FILE_SIZE) {
        JBN_LOG_ERROR("module_dist: module too large (%u bytes)", meta.size);
        dl->active = 0;
        if (dl->cb)
            dl->cb(dl->cb_ctx, 0, dl->title_id, NULL);
        return;
    }

    dl->meta = meta;
    dl->have_meta = 1;

    /* Pre-allocate receive buffer */
    dl->data_cap = meta.size;
    dl->data = calloc(1, dl->data_cap);
    if (!dl->data) {
        JBN_LOG_ERROR("module_dist: failed to allocate %u bytes", meta.size);
        dl->active = 0;
        if (dl->cb)
            dl->cb(dl->cb_ctx, 0, dl->title_id, NULL);
        return;
    }

    JBN_LOG_INFO("module_dist: received META for %s v%s (%u bytes)",
                 meta.title_id, meta.version, meta.size);
}

/*
 * Handle MODULE_CHUNK from a seeder.
 * Accumulate data into the download buffer.
 */
static void handle_module_chunk(jbn_module_dist_t *md, jbn_peer_t *peer,
                                const uint8_t *payload, uint16_t plen)
{
    if (plen < sizeof(jbn_msg_module_chunk_t))
        return;

    const jbn_msg_module_chunk_t *chunk =
        (const jbn_msg_module_chunk_t *)payload;
    const uint8_t *chunk_data = payload + sizeof(jbn_msg_module_chunk_t);
    uint16_t chunk_data_len = plen - (uint16_t)sizeof(jbn_msg_module_chunk_t);

    if (chunk_data_len != chunk->chunk_len || chunk_data_len == 0)
        return;

    /* Find the download for this peer */
    jbn_module_download_t *dl = NULL;
    for (int i = 0; i < JBN_MODULE_DIST_MAX_DOWNLOADS; i++) {
        if (md->downloads[i].active && md->downloads[i].peer_id == peer->id) {
            dl = &md->downloads[i];
            break;
        }
    }
    if (!dl || !dl->have_meta || !dl->data)
        return;

    /* Validate offset + length stays within allocated buffer */
    uint32_t end = chunk->offset + chunk_data_len;
    if (end > dl->data_cap) {
        JBN_LOG_WARN("module_dist: chunk exceeds expected size");
        return;
    }

    memcpy(dl->data + chunk->offset, chunk_data, chunk_data_len);

    /* Track highest written offset */
    if (end > dl->data_len)
        dl->data_len = end;
}

/*
 * Handle MODULE_COMPLETE from a seeder.
 * Verify hash + signature, then install to disk.
 */
static void handle_module_complete(jbn_module_dist_t *md, jbn_peer_t *peer,
                                   const uint8_t *payload, uint16_t plen)
{
    if (plen < sizeof(jbn_msg_module_complete_t))
        return;

    const jbn_msg_module_complete_t *comp =
        (const jbn_msg_module_complete_t *)payload;

    /* Find the download for this peer */
    jbn_module_download_t *dl = NULL;
    for (int i = 0; i < JBN_MODULE_DIST_MAX_DOWNLOADS; i++) {
        if (md->downloads[i].active && md->downloads[i].peer_id == peer->id) {
            dl = &md->downloads[i];
            break;
        }
    }
    if (!dl || !dl->have_meta || !dl->data)
        return;

    /* Verify total size matches */
    if (dl->data_len != comp->total_size || dl->data_len != dl->meta.size) {
        JBN_LOG_ERROR("module_dist: size mismatch (received %zu, expected %u)",
                      dl->data_len, dl->meta.size);
        goto fail;
    }

    /* Verify SHA-256 hash */
    uint8_t actual_hash[32];
    if (sha256_buffer(dl->data, dl->data_len, actual_hash) != 0) {
        JBN_LOG_ERROR("module_dist: SHA-256 computation failed");
        goto fail;
    }

    if (memcmp(actual_hash, dl->meta.sha256_hash, 32) != 0) {
        JBN_LOG_ERROR("module_dist: SHA-256 hash mismatch for %s",
                      dl->title_id);
        goto fail;
    }

    /* Verify Ed25519 signature over the hash */
    if (jbn_identity_verify(dl->meta.author_pubkey,
                            actual_hash, 32,
                            dl->meta.signature) != 0) {
        JBN_LOG_ERROR("module_dist: signature verification failed for %s",
                      dl->title_id);
        goto fail;
    }

    /* Double-check the author is still trusted (belt and suspenders) */
    if (!jbn_module_dist_is_trusted(md, dl->meta.author_pubkey)) {
        JBN_LOG_ERROR("module_dist: author no longer trusted for %s",
                      dl->title_id);
        goto fail;
    }

    /* Ensure the modules directory exists */
    char modules_dir[256];
    jbn_config_path(modules_dir, sizeof(modules_dir), JBN_MODULES_NAME);
    jbn_platform_mkdir(modules_dir);

    /* Write to disk */
    char install_path[512];
    build_install_path(install_path, sizeof(install_path), dl->title_id);

    FILE *f = fopen(install_path, "wb");
    if (!f) {
        JBN_LOG_ERROR("module_dist: cannot write %s: %s",
                      install_path, strerror(errno));
        goto fail;
    }

    size_t written = fwrite(dl->data, 1, dl->data_len, f);
    fclose(f);

    if (written != dl->data_len) {
        JBN_LOG_ERROR("module_dist: short write for %s", install_path);
        goto fail;
    }

    JBN_LOG_INFO("module_dist: installed %s v%s -> %s (%zu bytes)",
                 dl->title_id, dl->meta.version, install_path, dl->data_len);

    /* Success callback */
    if (dl->cb)
        dl->cb(dl->cb_ctx, 1, dl->title_id, install_path);

    free(dl->data);
    dl->data = NULL;
    dl->active = 0;
    return;

fail:
    if (dl->cb)
        dl->cb(dl->cb_ctx, 0, dl->title_id, NULL);
    free(dl->data);
    dl->data = NULL;
    dl->active = 0;
}

/* ------------------------------------------------------------------ */
/* Upload tick: send pending chunks                                   */
/* ------------------------------------------------------------------ */

static void upload_tick(jbn_module_dist_t *md)
{
    for (int i = 0; i < JBN_MODULE_DIST_MAX_UPLOADS; i++) {
        jbn_module_upload_t *up = &md->uploads[i];
        if (!up->active)
            continue;

        jbn_module_announced_t *ann = &md->announced[up->announced_idx];
        if (!ann->active || !ann->file_data) {
            up->active = 0;
            continue;
        }

        jbn_peer_t *peer = jbn_transport_peer_by_id(md->transport, up->peer_id);
        if (!peer || peer->state != JBN_PEER_CONNECTED) {
            JBN_LOG_WARN("module_dist: upload peer %u disconnected", up->peer_id);
            up->active = 0;
            continue;
        }

        /*
         * Send up to 4 chunks per tick to avoid flooding.
         * ENet reliable delivery handles flow control.
         */
        int chunks_sent = 0;
        while (up->offset < ann->file_size && chunks_sent < 4) {
            size_t remaining = ann->file_size - up->offset;
            uint16_t chunk_len = (uint16_t)(remaining > JBN_MODULE_DIST_CHUNK_SIZE
                                            ? JBN_MODULE_DIST_CHUNK_SIZE
                                            : remaining);

            /* Build chunk message: header + chunk_header + data */
            size_t msg_size = sizeof(jbn_msg_module_chunk_t) + chunk_len;
            uint8_t *msg_buf = malloc(msg_size);
            if (!msg_buf)
                break;

            jbn_msg_module_chunk_t *ch = (jbn_msg_module_chunk_t *)msg_buf;
            ch->offset = up->offset;
            ch->chunk_len = chunk_len;
            memcpy(msg_buf + sizeof(jbn_msg_module_chunk_t),
                   ann->file_data + up->offset, chunk_len);

            send_ctrl(md, peer, JBN_MSG_MODULE_CHUNK,
                      msg_buf, (uint16_t)msg_size);
            free(msg_buf);

            up->offset += chunk_len;
            chunks_sent++;
        }

        /* If we finished sending all data, send COMPLETE and close upload */
        if (up->offset >= ann->file_size) {
            jbn_msg_module_complete_t comp;
            memset(&comp, 0, sizeof(comp));
            snprintf(comp.title_id, sizeof(comp.title_id), "%s", ann->title_id);
            comp.total_size = (uint32_t)ann->file_size;

            send_ctrl(md, peer, JBN_MSG_MODULE_COMPLETE,
                      &comp, sizeof(comp));

            uint64_t elapsed = jbn_platform_time_ms() - up->start_ms;
            JBN_LOG_INFO("module_dist: upload of %s complete (%zu bytes in %llu ms)",
                         ann->title_id, ann->file_size,
                         (unsigned long long)elapsed);
            up->active = 0;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Download timeout check                                             */
/* ------------------------------------------------------------------ */

static void download_timeout_tick(jbn_module_dist_t *md)
{
    uint64_t now = jbn_platform_time_ms();

    for (int i = 0; i < JBN_MODULE_DIST_MAX_DOWNLOADS; i++) {
        jbn_module_download_t *dl = &md->downloads[i];
        if (!dl->active)
            continue;

        if (now - dl->start_ms >= JBN_MODULE_DIST_DOWNLOAD_TIMEOUT_MS) {
            JBN_LOG_ERROR("module_dist: download of %s timed out", dl->title_id);
            if (dl->cb)
                dl->cb(dl->cb_ctx, 0, dl->title_id, NULL);
            free(dl->data);
            dl->data = NULL;
            dl->active = 0;
        }
    }
}

/* ------------------------------------------------------------------ */
/* DHT re-announcement                                                */
/* ------------------------------------------------------------------ */

static void reannounce_tick(jbn_module_dist_t *md)
{
    if (md->announced_count == 0)
        return;

    uint64_t now = jbn_platform_time_ms();
    if (md->last_announce_ms > 0 &&
        now - md->last_announce_ms < (uint64_t)JBN_MODULE_DIST_REANNOUNCE_S * 1000)
        return;

    int p2p_port = JBN_P2P_PORT;  /* Use the ENet port for DHT announce */

    for (int i = 0; i < JBN_MODULE_DIST_MAX_ANNOUNCED; i++) {
        jbn_module_announced_t *ann = &md->announced[i];
        if (!ann->active)
            continue;

        uint8_t key[20];
        jbn_dht_make_key(key, JBN_DHT_KEY_MODULE,
                         ann->title_id, ann->version);
        jbn_dht_announce(md->dht, key, p2p_port);
    }

    md->last_announce_ms = now;
    JBN_LOG_DEBUG("module_dist: re-announced %d module(s) to DHT",
                  md->announced_count);
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

jbn_module_dist_t *jbn_module_dist_create(jbn_dht_node_t *dht,
                                          jbn_transport_t *transport,
                                          const jbn_identity_t *identity)
{
    if (!dht || !transport || !identity)
        return NULL;

    jbn_module_dist_t *md = calloc(1, sizeof(*md));
    if (!md)
        return NULL;

    md->dht = dht;
    md->transport = transport;
    md->identity = identity;

    return md;
}

void jbn_module_dist_destroy(jbn_module_dist_t *md)
{
    if (!md)
        return;

    /* Free download buffers */
    for (int i = 0; i < JBN_MODULE_DIST_MAX_DOWNLOADS; i++) {
        free(md->downloads[i].data);
        md->downloads[i].data = NULL;
    }

    /* Free cached file data for announced modules */
    for (int i = 0; i < JBN_MODULE_DIST_MAX_ANNOUNCED; i++) {
        free(md->announced[i].file_data);
        md->announced[i].file_data = NULL;
    }

    free(md);
}

int jbn_module_dist_announce(jbn_module_dist_t *md,
                             const char *title_id, const char *version,
                             const char *path)
{
    if (!md || !title_id || !version || !path)
        return -1;

    /* Find a free announcement slot */
    int slot = -1;
    for (int i = 0; i < JBN_MODULE_DIST_MAX_ANNOUNCED; i++) {
        if (!md->announced[i].active) {
            slot = i;
            break;
        }
        /* Check for existing announcement of same title/version */
        if (strncmp(md->announced[i].title_id, title_id, 16) == 0 &&
            strncmp(md->announced[i].version, version, 16) == 0) {
            /* Update existing */
            slot = i;
            free(md->announced[i].file_data);
            md->announced[i].file_data = NULL;
            md->announced_count--;
            break;
        }
    }
    if (slot < 0) {
        JBN_LOG_ERROR("module_dist: no free announcement slots");
        return -1;
    }

    jbn_module_announced_t *ann = &md->announced[slot];
    memset(ann, 0, sizeof(*ann));

    snprintf(ann->title_id, sizeof(ann->title_id), "%s", title_id);
    snprintf(ann->version, sizeof(ann->version), "%s", version);
    snprintf(ann->path, sizeof(ann->path), "%s", path);

    /* Load and cache the file */
    ann->file_data = read_file(path, &ann->file_size);
    if (!ann->file_data) {
        JBN_LOG_ERROR("module_dist: cannot read %s", path);
        return -1;
    }

    /* Compute SHA-256 */
    if (sha256_buffer(ann->file_data, ann->file_size, ann->sha256) != 0) {
        JBN_LOG_ERROR("module_dist: SHA-256 failed for %s", path);
        free(ann->file_data);
        ann->file_data = NULL;
        return -1;
    }

    /* Sign the hash with our identity */
    memcpy(ann->author_pubkey, md->identity->pubkey, JBN_PUBKEY_SIZE);
    if (jbn_identity_sign(md->identity, ann->sha256, 32, ann->signature) != 0) {
        JBN_LOG_ERROR("module_dist: signing failed for %s", path);
        free(ann->file_data);
        ann->file_data = NULL;
        return -1;
    }

    ann->active = 1;
    md->announced_count++;

    /* Announce to DHT */
    uint8_t key[20];
    jbn_dht_make_key(key, JBN_DHT_KEY_MODULE, title_id, version);

    int p2p_port = JBN_P2P_PORT;
    int rc = jbn_dht_announce(md->dht, key, p2p_port);

    if (rc == 0) {
        md->last_announce_ms = jbn_platform_time_ms();
        JBN_LOG_INFO("module_dist: announced %s v%s (%zu bytes, hash=%.16s...)",
                     title_id, version, ann->file_size, "");

        /* Log the hash for debugging */
        char hash_hex[65];
        hex_encode(hash_hex, ann->sha256, 32);
        JBN_LOG_DEBUG("module_dist: sha256=%s", hash_hex);
    }

    return rc;
}

int jbn_module_dist_search(jbn_module_dist_t *md,
                           const char *title_id,
                           jbn_module_dist_search_cb cb, void *ctx)
{
    if (!md || !title_id)
        return -1;

    /* Find a free search slot */
    int slot = -1;
    for (int i = 0; i < JBN_MODULE_DIST_MAX_SEARCHES; i++) {
        if (!md->searches[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        JBN_LOG_WARN("module_dist: no free search slots");
        return -1;
    }

    jbn_module_search_t *search = &md->searches[slot];
    memset(search, 0, sizeof(*search));
    search->active = 1;
    snprintf(search->title_id, sizeof(search->title_id), "%s", title_id);
    search->cb = cb;
    search->ctx = ctx;

    /*
     * Search without version qualifier: use title_id only.
     * This finds all versions of a module for a given game.
     * The DHT key is SHA1("jbn:v1:module:<title_id>").
     */
    jbn_dht_make_key(search->info_hash, JBN_DHT_KEY_MODULE, title_id, NULL);

    JBN_LOG_INFO("module_dist: searching DHT for %s modules", title_id);
    return jbn_dht_search(md->dht, search->info_hash,
                          dht_module_search_cb, md);
}

int jbn_module_dist_download(jbn_module_dist_t *md,
                             jbn_peer_t *peer,
                             const char *title_id, const char *version,
                             jbn_module_dist_download_cb cb, void *ctx)
{
    if (!md || !peer || !title_id || !version)
        return -1;

    if (peer->state != JBN_PEER_CONNECTED) {
        JBN_LOG_ERROR("module_dist: peer %u not connected", peer->id);
        return -1;
    }

    /* Check for duplicate download */
    for (int i = 0; i < JBN_MODULE_DIST_MAX_DOWNLOADS; i++) {
        if (md->downloads[i].active &&
            strncmp(md->downloads[i].title_id, title_id, 16) == 0 &&
            md->downloads[i].peer_id == peer->id) {
            JBN_LOG_WARN("module_dist: download already in progress for %s",
                         title_id);
            return -1;
        }
    }

    /* Find a free download slot */
    int slot = -1;
    for (int i = 0; i < JBN_MODULE_DIST_MAX_DOWNLOADS; i++) {
        if (!md->downloads[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        JBN_LOG_WARN("module_dist: no free download slots");
        return -1;
    }

    jbn_module_download_t *dl = &md->downloads[slot];
    memset(dl, 0, sizeof(*dl));
    dl->active = 1;
    dl->peer_id = peer->id;
    snprintf(dl->title_id, sizeof(dl->title_id), "%s", title_id);
    snprintf(dl->version, sizeof(dl->version), "%s", version);
    dl->cb = cb;
    dl->cb_ctx = ctx;
    dl->start_ms = jbn_platform_time_ms();

    /* Send MODULE_REQUEST to the peer */
    jbn_msg_module_request_t req;
    memset(&req, 0, sizeof(req));
    snprintf(req.title_id, sizeof(req.title_id), "%s", title_id);
    snprintf(req.version, sizeof(req.version), "%s", version);

    int rc = send_ctrl(md, peer, JBN_MSG_MODULE_REQUEST, &req, sizeof(req));
    if (rc != 0) {
        dl->active = 0;
        return -1;
    }

    JBN_LOG_INFO("module_dist: requesting %s v%s from peer %u",
                 title_id, version, peer->id);
    return 0;
}

int jbn_module_dist_verify(jbn_module_dist_t *md,
                           const char *path,
                           const uint8_t expected_hash[32],
                           const uint8_t author_pubkey[JBN_PUBKEY_SIZE],
                           const uint8_t signature[JBN_SIG_SIZE])
{
    if (!md || !path || !expected_hash || !author_pubkey || !signature)
        return -1;

    /* Check trusted key */
    if (!jbn_module_dist_is_trusted(md, author_pubkey)) {
        JBN_LOG_ERROR("module_dist: author key is not trusted");
        return -1;
    }

    /* Compute file hash */
    uint8_t actual_hash[32];
    if (sha256_file(path, actual_hash) != 0) {
        JBN_LOG_ERROR("module_dist: cannot hash file %s", path);
        return -1;
    }

    /* Compare hashes */
    if (memcmp(actual_hash, expected_hash, 32) != 0) {
        JBN_LOG_ERROR("module_dist: hash mismatch for %s", path);
        return -1;
    }

    /* Verify Ed25519 signature over the SHA-256 hash */
    if (jbn_identity_verify(author_pubkey, actual_hash, 32, signature) != 0) {
        JBN_LOG_ERROR("module_dist: signature verification failed for %s", path);
        return -1;
    }

    return 0;
}

void jbn_module_dist_tick(jbn_module_dist_t *md)
{
    if (!md)
        return;

    upload_tick(md);
    download_timeout_tick(md);
    reannounce_tick(md);
}

int jbn_module_dist_handle_message(jbn_module_dist_t *md,
                                   jbn_peer_t *peer,
                                   const uint8_t *data, size_t len)
{
    if (!md || !peer || !data || len < JBN_MSG_HEADER_SIZE)
        return 0;

    const jbn_msg_header_t *hdr = (const jbn_msg_header_t *)data;
    if (jbn_msg_validate(hdr, len) != 0)
        return 0;

    const uint8_t *payload = data + JBN_MSG_HEADER_SIZE;
    uint16_t plen = hdr->payload_len;

    switch (hdr->type) {
    case JBN_MSG_MODULE_REQUEST:
        handle_module_request(md, peer, payload, plen);
        return 1;
    case JBN_MSG_MODULE_META:
        handle_module_meta(md, peer, payload, plen);
        return 1;
    case JBN_MSG_MODULE_CHUNK:
        handle_module_chunk(md, peer, payload, plen);
        return 1;
    case JBN_MSG_MODULE_COMPLETE:
        handle_module_complete(md, peer, payload, plen);
        return 1;
    default:
        return 0;
    }
}

int jbn_module_dist_add_trusted_key(jbn_module_dist_t *md,
                                    const uint8_t pubkey[JBN_PUBKEY_SIZE])
{
    if (!md || !pubkey)
        return -1;

    /* Check for duplicate */
    for (int i = 0; i < md->trusted_key_count; i++) {
        if (pubkey_eq(md->trusted_keys[i], pubkey))
            return 0;  /* Already present */
    }

    if (md->trusted_key_count >= JBN_MODULE_DIST_MAX_TRUSTED_KEYS) {
        JBN_LOG_ERROR("module_dist: trusted key list full");
        return -1;
    }

    memcpy(md->trusted_keys[md->trusted_key_count], pubkey, JBN_PUBKEY_SIZE);
    md->trusted_key_count++;

    char fp[32];
    jbn_identity_fingerprint(pubkey, fp, sizeof(fp));
    JBN_LOG_INFO("module_dist: added trusted key %s (%d total)",
                 fp, md->trusted_key_count);
    return 0;
}

int jbn_module_dist_remove_trusted_key(jbn_module_dist_t *md,
                                       const uint8_t pubkey[JBN_PUBKEY_SIZE])
{
    if (!md || !pubkey)
        return -1;

    for (int i = 0; i < md->trusted_key_count; i++) {
        if (pubkey_eq(md->trusted_keys[i], pubkey)) {
            /* Shift remaining keys down */
            for (int j = i; j < md->trusted_key_count - 1; j++)
                memcpy(md->trusted_keys[j], md->trusted_keys[j + 1],
                       JBN_PUBKEY_SIZE);
            md->trusted_key_count--;
            return 0;
        }
    }
    return -1;  /* Not found */
}

int jbn_module_dist_is_trusted(const jbn_module_dist_t *md,
                               const uint8_t pubkey[JBN_PUBKEY_SIZE])
{
    if (!md || !pubkey)
        return 0;

    for (int i = 0; i < md->trusted_key_count; i++) {
        if (pubkey_eq(md->trusted_keys[i], pubkey))
            return 1;
    }
    return 0;
}

const char *jbn_module_dist_extension(void)
{
#if defined(JBN_PLATFORM_PS5)
    return ".sprx";
#elif defined(JBN_PLATFORM_WINDOWS)
    return ".dll";
#else
    return ".so";
#endif
}
