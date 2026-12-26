#ifndef JBN_MODULE_DIST_H
#define JBN_MODULE_DIST_H

/*
 * DHT-based module distribution.
 *
 * Peers announce game modules to DHT key SHA1("jbn:v1:module:<title_id>:<version>").
 * Other peers search for modules, download them directly via ENet reliable
 * channel, then verify integrity (SHA-256 hash + Ed25519 signature) before
 * installing to the local modules directory.
 *
 * Module metadata is a JSON blob with:
 *   title_id, version, size, sha256_hash, author_pubkey, signature
 *
 * Modules are small (20-100 KB), so the entire transfer happens as a
 * sequence of reliable ENet packets on the control channel:
 *   1. Requester sends JBN_MSG_MODULE_REQUEST(title_id, version)
 *   2. Seeder replies with JBN_MSG_MODULE_META (JSON metadata)
 *   3. Seeder sends JBN_MSG_MODULE_CHUNK packets (offset + data)
 *   4. Seeder sends JBN_MSG_MODULE_COMPLETE
 *   5. Requester verifies hash + signature, installs if valid
 *
 * Only modules signed by a trusted key are accepted.
 */

#include <stdint.h>
#include <stddef.h>

#include "jbn/config.h"
#include "jbn/dht_node.h"
#include "jbn/identity.h"
#include "jbn/transport.h"
#include "jbn/protocol.h"

/* --- Limits --- */

#define JBN_MODULE_DIST_MAX_TRUSTED_KEYS 16
#define JBN_MODULE_DIST_MAX_SEARCHES      4
#define JBN_MODULE_DIST_MAX_DOWNLOADS     4
#define JBN_MODULE_DIST_MAX_UPLOADS       8
#define JBN_MODULE_DIST_MAX_ANNOUNCED     8
#define JBN_MODULE_DIST_CHUNK_SIZE     4096  /* Bytes per MODULE_CHUNK */
#define JBN_MODULE_DIST_MAX_FILE_SIZE  (512 * 1024)  /* 512 KB hard cap */
#define JBN_MODULE_DIST_REANNOUNCE_S    900  /* 15 minutes */
#define JBN_MODULE_DIST_DOWNLOAD_TIMEOUT_MS 30000

/* --- Result types --- */

typedef struct jbn_module_meta {
    char    title_id[16];
    char    version[16];
    uint32_t size;
    uint8_t sha256_hash[32];
    uint8_t author_pubkey[JBN_PUBKEY_SIZE];
    uint8_t signature[JBN_SIG_SIZE];
} jbn_module_meta_t;

typedef struct jbn_module_search_result {
    jbn_dht_peer_t peer;
    char           title_id[16];
} jbn_module_search_result_t;

/* --- Callbacks --- */

typedef void (*jbn_module_dist_search_cb)(void *ctx,
                                          const jbn_module_search_result_t *results,
                                          int num_results);

typedef void (*jbn_module_dist_download_cb)(void *ctx,
                                            int success,
                                            const char *title_id,
                                            const char *install_path);

/* --- Upload tracking (seeding to a requester) --- */

typedef struct jbn_module_upload {
    int      active;
    uint32_t peer_id;         /* ENet peer we are sending to */
    int      announced_idx;   /* Index into announced[] for the module data */
    uint32_t offset;          /* Bytes sent so far */
    uint64_t start_ms;
} jbn_module_upload_t;

/* --- Download tracking (receiving from a seeder) --- */

typedef struct jbn_module_download {
    int      active;
    uint32_t peer_id;         /* ENet peer we are receiving from */
    char     title_id[16];
    char     version[16];

    /* Metadata (populated from MODULE_META response) */
    int      have_meta;
    jbn_module_meta_t meta;

    /* Accumulation buffer */
    uint8_t *data;
    size_t   data_len;
    size_t   data_cap;

    /* Callback */
    jbn_module_dist_download_cb cb;
    void    *cb_ctx;

    uint64_t start_ms;
} jbn_module_download_t;

/* --- Announced module (local module we serve) --- */

typedef struct jbn_module_announced {
    int      active;
    char     title_id[16];
    char     version[16];
    char     path[256];
    uint8_t  sha256[32];
    uint8_t  author_pubkey[JBN_PUBKEY_SIZE];
    uint8_t  signature[JBN_SIG_SIZE];
    uint8_t *file_data;       /* Cached file content (loaded on announce) */
    size_t   file_size;
} jbn_module_announced_t;

/* --- Search state --- */

typedef struct jbn_module_search {
    int      active;
    uint8_t  info_hash[20];
    char     title_id[16];
    jbn_module_dist_search_cb cb;
    void    *ctx;
} jbn_module_search_t;

/* --- Main context --- */

typedef struct jbn_module_dist {
    jbn_dht_node_t       *dht;
    jbn_transport_t      *transport;
    const jbn_identity_t *identity;

    /* Trusted author keys */
    uint8_t trusted_keys[JBN_MODULE_DIST_MAX_TRUSTED_KEYS][JBN_PUBKEY_SIZE];
    int     trusted_key_count;

    /* Active searches */
    jbn_module_search_t searches[JBN_MODULE_DIST_MAX_SEARCHES];

    /* Active downloads (we are the requester) */
    jbn_module_download_t downloads[JBN_MODULE_DIST_MAX_DOWNLOADS];

    /* Active uploads (we are the seeder) */
    jbn_module_upload_t uploads[JBN_MODULE_DIST_MAX_UPLOADS];

    /* Locally announced modules */
    jbn_module_announced_t announced[JBN_MODULE_DIST_MAX_ANNOUNCED];
    int announced_count;

    /* Timing */
    uint64_t last_announce_ms;
    uint32_t seq;
} jbn_module_dist_t;

/* --- API --- */

/*
 * Create a module distribution context.
 *   dht       - DHT node for announcing / searching modules
 *   transport - ENet transport for data transfer
 *   identity  - this node's identity (for signing announcements)
 */
jbn_module_dist_t *jbn_module_dist_create(jbn_dht_node_t *dht,
                                          jbn_transport_t *transport,
                                          const jbn_identity_t *identity);
void               jbn_module_dist_destroy(jbn_module_dist_t *md);

/*
 * Announce a local module to the DHT.
 *   title_id  - Game title ID (e.g. "CUSA03171")
 *   version   - Module version (e.g. "1.0.0")
 *   path      - Local filesystem path to the module file
 *
 * The file is hashed (SHA-256) and signed with our identity.
 * Returns 0 on success.
 */
int jbn_module_dist_announce(jbn_module_dist_t *md,
                             const char *title_id, const char *version,
                             const char *path);

/*
 * Search the DHT for peers that have a module for this title.
 * Callback fires with an array of results when peers are found.
 * Returns 0 to indicate the search was started.
 */
int jbn_module_dist_search(jbn_module_dist_t *md,
                           const char *title_id,
                           jbn_module_dist_search_cb cb, void *ctx);

/*
 * Download a module from a connected ENet peer.
 * The peer must be reachable via jbn_transport.
 * Callback fires when download completes (or fails).
 *   peer      - Connected ENet peer to download from
 *   title_id  - Game title ID
 *   version   - Module version to request
 *   cb        - Completion callback
 */
int jbn_module_dist_download(jbn_module_dist_t *md,
                             jbn_peer_t *peer,
                             const char *title_id, const char *version,
                             jbn_module_dist_download_cb cb, void *ctx);

/*
 * Verify a downloaded module file.
 *   path          - Path to the module file on disk
 *   expected_hash - Expected SHA-256 hash (32 bytes)
 *   author_pubkey - Author's Ed25519 public key (32 bytes)
 *   signature     - Ed25519 signature over the SHA-256 hash (64 bytes)
 *
 * Returns 0 if the file hash matches AND the signature is valid
 * AND the author_pubkey is in the trusted keys list.
 */
int jbn_module_dist_verify(jbn_module_dist_t *md,
                           const char *path,
                           const uint8_t expected_hash[32],
                           const uint8_t author_pubkey[JBN_PUBKEY_SIZE],
                           const uint8_t signature[JBN_SIG_SIZE]);

/*
 * Process ongoing transfers: send pending upload chunks,
 * check download timeouts, re-announce to DHT.
 * Must be called periodically from the event loop.
 */
void jbn_module_dist_tick(jbn_module_dist_t *md);

/*
 * Handle an incoming ENet message on the control channel.
 * Called by the daemon's event loop when a MODULE_* message arrives.
 * Returns 1 if the message was handled, 0 if not a module_dist message.
 */
int jbn_module_dist_handle_message(jbn_module_dist_t *md,
                                   jbn_peer_t *peer,
                                   const uint8_t *data, size_t len);

/*
 * Add an Ed25519 public key to the trusted authors list.
 * Only modules signed by a trusted key will be installed.
 * Returns 0 on success, -1 if the list is full.
 */
int jbn_module_dist_add_trusted_key(jbn_module_dist_t *md,
                                    const uint8_t pubkey[JBN_PUBKEY_SIZE]);

/*
 * Remove a trusted key. Returns 0 if found and removed.
 */
int jbn_module_dist_remove_trusted_key(jbn_module_dist_t *md,
                                       const uint8_t pubkey[JBN_PUBKEY_SIZE]);

/*
 * Check if a pubkey is in the trusted list.
 */
int jbn_module_dist_is_trusted(const jbn_module_dist_t *md,
                               const uint8_t pubkey[JBN_PUBKEY_SIZE]);

/*
 * Get the platform-appropriate module file extension.
 */
const char *jbn_module_dist_extension(void);

#endif
