#include "jbn/config.h"
#include "jbn/platform.h"

#include <stdio.h>
#include <string.h>
#include <jansson.h>

void jbn_config_defaults(jbn_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->dht_port = JBN_DHT_PORT;
    cfg->p2p_port = JBN_P2P_PORT;
    cfg->nat_port = JBN_NAT_PORT;
    cfg->relay_enabled = 0;
    cfg->relay_bw_cap = JBN_NAT_RELAY_BW_CAP;
    cfg->auto_inject = 1;
    cfg->bootstrap_nodes[0] = '\0';
}

int jbn_config_load(jbn_config_t *cfg, const char *path)
{
    jbn_config_defaults(cfg);

    json_error_t err;
    json_t *root = json_load_file(path, 0, &err);
    if (!root)
        return -1;

    json_t *val;

    val = json_object_get(root, "dht_port");
    if (json_is_integer(val))
        cfg->dht_port = (int)json_integer_value(val);

    val = json_object_get(root, "p2p_port");
    if (json_is_integer(val))
        cfg->p2p_port = (int)json_integer_value(val);

    val = json_object_get(root, "nat_port");
    if (json_is_integer(val))
        cfg->nat_port = (int)json_integer_value(val);

    val = json_object_get(root, "relay_enabled");
    if (json_is_boolean(val))
        cfg->relay_enabled = json_is_true(val);

    val = json_object_get(root, "relay_bw_cap");
    if (json_is_integer(val))
        cfg->relay_bw_cap = (int)json_integer_value(val);

    val = json_object_get(root, "auto_inject");
    if (json_is_boolean(val))
        cfg->auto_inject = json_is_true(val);

    val = json_object_get(root, "bootstrap_nodes");
    if (json_is_string(val)) {
        const char *s = json_string_value(val);
        snprintf(cfg->bootstrap_nodes, sizeof(cfg->bootstrap_nodes), "%s", s);
    }

    json_decref(root);
    return 0;
}

int jbn_config_save(const jbn_config_t *cfg, const char *path)
{
    json_t *root = json_object();
    if (!root)
        return -1;

    json_object_set_new(root, "dht_port", json_integer(cfg->dht_port));
    json_object_set_new(root, "p2p_port", json_integer(cfg->p2p_port));
    json_object_set_new(root, "nat_port", json_integer(cfg->nat_port));
    json_object_set_new(root, "relay_enabled", json_boolean(cfg->relay_enabled));
    json_object_set_new(root, "relay_bw_cap", json_integer(cfg->relay_bw_cap));
    json_object_set_new(root, "auto_inject", json_boolean(cfg->auto_inject));
    json_object_set_new(root, "bootstrap_nodes", json_string(cfg->bootstrap_nodes));

    int rc = json_dump_file(root, path, JSON_INDENT(2));
    json_decref(root);
    return rc;
}

void jbn_config_path(char *out, size_t out_len, const char *name)
{
    const char *dir = jbn_platform_data_dir();
    snprintf(out, out_len, "%s%s%s", dir, JBN_PATH_SEP, name);
}
