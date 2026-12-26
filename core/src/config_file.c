#include "jbn/config_file.h"
#include "jbn/config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/*  Helpers                                                           */
/* ------------------------------------------------------------------ */

/* Strip leading whitespace in-place and return the pointer. */
static char *strip_leading(char *s)
{
    while (*s && isspace((unsigned char)*s))
        s++;
    return s;
}

/* Strip trailing whitespace by writing NUL. */
static void strip_trailing(char *s)
{
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1]))
        s[--len] = '\0';
}

/* Strip surrounding quotes from a value, if present. */
static void strip_quotes(char *s)
{
    size_t len = strlen(s);
    if (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
        memmove(s, s + 1, len - 2);
        s[len - 2] = '\0';
    }
}

/* Parse a boolean value: "true"/"1" -> 1, anything else -> 0. */
static int parse_bool(const char *s)
{
    if (strcmp(s, "true") == 0 || strcmp(s, "1") == 0 ||
        strcmp(s, "yes") == 0)
        return 1;
    return 0;
}

/* Parse a log level string to enum. */
static jbn_config_log_level_t parse_log_level(const char *s)
{
    if (strcmp(s, "debug") == 0) return JBN_CFG_LOG_DEBUG;
    if (strcmp(s, "warn") == 0)  return JBN_CFG_LOG_WARN;
    if (strcmp(s, "error") == 0) return JBN_CFG_LOG_ERROR;
    return JBN_CFG_LOG_INFO; /* default / "info" */
}

/* Log level to string. */
static const char *log_level_str(jbn_config_log_level_t lvl)
{
    switch (lvl) {
    case JBN_CFG_LOG_DEBUG: return "debug";
    case JBN_CFG_LOG_INFO:  return "info";
    case JBN_CFG_LOG_WARN:  return "warn";
    case JBN_CFG_LOG_ERROR: return "error";
    }
    return "info";
}

/* ------------------------------------------------------------------ */
/*  Section identifiers                                               */
/* ------------------------------------------------------------------ */

typedef enum ini_section {
    SEC_NONE = 0,
    SEC_NETWORK,
    SEC_RELAY,
    SEC_IDENTITY,
    SEC_BOOTSTRAP,
    SEC_MODULES,
    SEC_LOGGING,
} ini_section_t;

static ini_section_t section_from_name(const char *name)
{
    if (strcmp(name, "network")   == 0) return SEC_NETWORK;
    if (strcmp(name, "relay")     == 0) return SEC_RELAY;
    if (strcmp(name, "identity")  == 0) return SEC_IDENTITY;
    if (strcmp(name, "bootstrap") == 0) return SEC_BOOTSTRAP;
    if (strcmp(name, "modules")   == 0) return SEC_MODULES;
    if (strcmp(name, "logging")   == 0) return SEC_LOGGING;
    return SEC_NONE;
}

/* ------------------------------------------------------------------ */
/*  Apply a parsed key/value to the config                            */
/* ------------------------------------------------------------------ */

static void apply_kv(jbn_config_file_t *cfg, ini_section_t sec,
                     const char *key, const char *val)
{
    switch (sec) {
    case SEC_NETWORK:
        if (strcmp(key, "dht_port") == 0)
            cfg->dht_port = atoi(val);
        else if (strcmp(key, "enet_port") == 0)
            cfg->enet_port = atoi(val);
        else if (strcmp(key, "nat_port") == 0)
            cfg->nat_port = atoi(val);
        else if (strcmp(key, "ipv6_enabled") == 0)
            cfg->ipv6_enabled = parse_bool(val);
        break;

    case SEC_RELAY:
        if (strcmp(key, "relay_enabled") == 0)
            cfg->relay_enabled = parse_bool(val);
        else if (strcmp(key, "relay_max_sessions") == 0)
            cfg->relay_max_sessions = atoi(val);
        else if (strcmp(key, "relay_bw_cap_kbps") == 0)
            cfg->relay_bw_cap_kbps = atoi(val);
        break;

    case SEC_IDENTITY:
        if (strcmp(key, "key_file") == 0)
            snprintf(cfg->key_file, sizeof(cfg->key_file), "%s", val);
        break;

    case SEC_BOOTSTRAP:
        if (strcmp(key, "nodes") == 0)
            snprintf(cfg->nodes, sizeof(cfg->nodes), "%s", val);
        break;

    case SEC_MODULES:
        if (strcmp(key, "auto_update") == 0)
            cfg->auto_update = parse_bool(val);
        else if (strcmp(key, "modules_dir") == 0)
            snprintf(cfg->modules_dir, sizeof(cfg->modules_dir), "%s", val);
        break;

    case SEC_LOGGING:
        if (strcmp(key, "level") == 0)
            cfg->log_level = parse_log_level(val);
        else if (strcmp(key, "file") == 0)
            snprintf(cfg->log_file, sizeof(cfg->log_file), "%s", val);
        break;

    case SEC_NONE:
        break;
    }
}

/* ------------------------------------------------------------------ */
/*  Public API                                                        */
/* ------------------------------------------------------------------ */

jbn_config_file_t jbn_config_file_defaults(void)
{
    jbn_config_file_t cfg;
    memset(&cfg, 0, sizeof(cfg));

    /* [network] */
    cfg.dht_port      = JBN_DHT_PORT;
    cfg.enet_port     = JBN_P2P_PORT;
    cfg.nat_port      = JBN_NAT_PORT;
    cfg.ipv6_enabled  = 0;

    /* [relay] */
    cfg.relay_enabled      = 0;
    cfg.relay_max_sessions = JBN_RELAY_MAX_SESSIONS;
    cfg.relay_bw_cap_kbps  = 128;

    /* [identity] */
    snprintf(cfg.key_file, sizeof(cfg.key_file), "identity.pem");

    /* [bootstrap] */
    cfg.nodes[0] = '\0';

    /* [modules] */
    cfg.auto_update = 1;
    snprintf(cfg.modules_dir, sizeof(cfg.modules_dir), "modules");

    /* [logging] */
    cfg.log_level = JBN_CFG_LOG_INFO;
    snprintf(cfg.log_file, sizeof(cfg.log_file), "jbn.log");

    return cfg;
}

int jbn_config_file_load(const char *path, jbn_config_file_t *out)
{
    *out = jbn_config_file_defaults();

    FILE *fp = fopen(path, "r");
    if (!fp)
        return -1;

    char line[1024];
    ini_section_t current_sec = SEC_NONE;

    while (fgets(line, sizeof(line), fp)) {
        /* Strip trailing newline / whitespace */
        strip_trailing(line);

        char *p = strip_leading(line);

        /* Skip empty lines and comments */
        if (*p == '\0' || *p == '#')
            continue;

        /* Section header: [name] */
        if (*p == '[') {
            char *end = strchr(p, ']');
            if (end) {
                *end = '\0';
                char *name = strip_leading(p + 1);
                strip_trailing(name);
                current_sec = section_from_name(name);
            }
            continue;
        }

        /* Key = value */
        char *eq = strchr(p, '=');
        if (!eq)
            continue;

        *eq = '\0';
        char *key = strip_leading(p);
        strip_trailing(key);

        char *val = strip_leading(eq + 1);
        strip_trailing(val);
        strip_quotes(val);

        if (*key != '\0')
            apply_kv(out, current_sec, key, val);
    }

    fclose(fp);
    return 0;
}

int jbn_config_file_save(const char *path, const jbn_config_file_t *cfg)
{
    FILE *fp = fopen(path, "w");
    if (!fp)
        return -1;

    fprintf(fp, "[network]\n");
    fprintf(fp, "dht_port = %d\n", cfg->dht_port);
    fprintf(fp, "enet_port = %d\n", cfg->enet_port);
    fprintf(fp, "nat_port = %d\n", cfg->nat_port);
    fprintf(fp, "ipv6_enabled = %s\n", cfg->ipv6_enabled ? "true" : "false");
    fprintf(fp, "\n");

    fprintf(fp, "[relay]\n");
    fprintf(fp, "relay_enabled = %s\n", cfg->relay_enabled ? "true" : "false");
    fprintf(fp, "relay_max_sessions = %d\n", cfg->relay_max_sessions);
    fprintf(fp, "relay_bw_cap_kbps = %d\n", cfg->relay_bw_cap_kbps);
    fprintf(fp, "\n");

    fprintf(fp, "[identity]\n");
    fprintf(fp, "key_file = %s\n", cfg->key_file);
    fprintf(fp, "\n");

    fprintf(fp, "[bootstrap]\n");
    if (cfg->nodes[0] != '\0')
        fprintf(fp, "nodes = %s\n", cfg->nodes);
    else
        fprintf(fp, "# nodes = 1.2.3.4:6881,5.6.7.8:6881\n");
    fprintf(fp, "\n");

    fprintf(fp, "[modules]\n");
    fprintf(fp, "auto_update = %s\n", cfg->auto_update ? "true" : "false");
    fprintf(fp, "modules_dir = %s\n", cfg->modules_dir);
    fprintf(fp, "\n");

    fprintf(fp, "[logging]\n");
    fprintf(fp, "level = %s\n", log_level_str(cfg->log_level));
    fprintf(fp, "file = %s\n", cfg->log_file);
    fprintf(fp, "\n");

    fclose(fp);
    return 0;
}
