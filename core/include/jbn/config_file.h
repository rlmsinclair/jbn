#ifndef JBN_CONFIG_FILE_H
#define JBN_CONFIG_FILE_H

/*
 * INI-style configuration file parser for jbn-daemon.
 *
 * File format (data_dir/jbn.conf):
 *   # comment
 *   [section]
 *   key = value
 *
 * Supports: comments (#), sections [name], key = value pairs,
 * quoted strings ("..."), booleans (true/false), integers.
 * Missing values fall back to compiled-in defaults.
 */

#include <stddef.h>
#include <stdint.h>

#include "jbn/platform.h"

/* --- Log level enum (mirrors platform.h but stored as config) --- */

typedef enum jbn_config_log_level {
    JBN_CFG_LOG_DEBUG = 0,
    JBN_CFG_LOG_INFO,
    JBN_CFG_LOG_WARN,
    JBN_CFG_LOG_ERROR,
} jbn_config_log_level_t;

/* --- Full daemon configuration --- */

typedef struct jbn_config_file {
    /* [network] */
    int  dht_port;            /* Default: 6881 */
    int  enet_port;           /* Default: 6882 */
    int  nat_port;            /* Default: 6883 */
    int  ipv6_enabled;        /* Default: false (0) */

    /* [relay] */
    int  relay_enabled;       /* Default: false (0) */
    int  relay_max_sessions;  /* Default: 32 */
    int  relay_bw_cap_kbps;   /* Default: 128 (Kbps) */

    /* [identity] */
    char key_file[256];       /* Default: "identity.pem" */

    /* [bootstrap] */
    char nodes[2048];         /* Comma-separated addr:port list */

    /* [modules] */
    int  auto_update;         /* Default: true (1) */
    char modules_dir[256];    /* Default: "modules" */

    /* [logging] */
    jbn_config_log_level_t log_level;  /* Default: info */
    char log_file[256];                /* Default: "jbn.log" */
} jbn_config_file_t;

/*
 * Return a config struct populated with compiled-in defaults.
 * Use as a starting point, then override with jbn_config_file_load().
 */
jbn_config_file_t jbn_config_file_defaults(void);

/*
 * Parse an INI config file at |path| and return the resulting config.
 * Missing keys keep their default values.
 *
 * Returns 0 on success, -1 if the file could not be opened (the output
 * config is still populated with defaults in that case).
 */
int jbn_config_file_load(const char *path, jbn_config_file_t *out);

/*
 * Write the config to |path| in INI format.
 * Returns 0 on success, -1 on write error.
 */
int jbn_config_file_save(const char *path, const jbn_config_file_t *cfg);

#endif
