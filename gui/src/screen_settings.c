#include "jbn_gui/gui.h"
#include "jbn_gui/screens.h"
#include "jbn_gui/render.h"
#include "jbn_gui/ipc_client.h"
#include "jbn_gui/theme.h"

#include <stdio.h>
#include <string.h>

#define SETTINGS_COUNT 8

int settings_max(void) { return SETTINGS_COUNT; }

static const char *log_level_names[] = {"DEBUG", "INFO", "WARN", "ERROR"};

void render_settings(jbn_app_t *app)
{
    int y = UI_Y, sel = app->cursor[JBN_SCREEN_SETTINGS];
    char buf[256];

    r_title(app, "Settings", &y);

    r_section(app, "Network", &y);

    snprintf(buf, sizeof(buf), "DHT Port: %d", app->config.dht_port);
    r_item(app, buf, 0, sel, &y);

    snprintf(buf, sizeof(buf), "P2P Port: %d", app->config.p2p_port);
    r_item(app, buf, 1, sel, &y);

    snprintf(buf, sizeof(buf), "NAT Port: %d", app->config.nat_port);
    r_item(app, buf, 2, sel, &y);

    r_gap(&y);
    r_section(app, "Options", &y);

    snprintf(buf, sizeof(buf), "Relay Opt-in: %s",
             app->config.relay_enabled ? "ON" : "OFF");
    r_item(app, buf, 3, sel, &y);
    if (sel == 3)
        r_text(app, BTN_CONFIRM " to toggle", UI_X + 500, y - UI_LH, app->font_small,
               UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);

    snprintf(buf, sizeof(buf), "Auto-inject: %s",
             app->config.auto_inject ? "ON" : "OFF");
    r_item(app, buf, 4, sel, &y);
    if (sel == 4)
        r_text(app, BTN_CONFIRM " to toggle", UI_X + 500, y - UI_LH, app->font_small,
               UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);

    int lvl = (int)app->file_config.log_level;
    if (lvl < 0 || lvl > 3) lvl = 1;
    snprintf(buf, sizeof(buf), "Log Level: %s", log_level_names[lvl]);
    r_item(app, buf, 5, sel, &y);
    if (sel == 5)
        r_text(app, BTN_CONFIRM " to cycle", UI_X + 500, y - UI_LH, app->font_small,
               UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);

    r_gap(&y);
    r_section(app, "Voice", &y);

    snprintf(buf, sizeof(buf), "Voice PTT: %s", app->voice_enabled ? "ON" : "OFF");
    r_item(app, buf, 6, sel, &y);
    if (sel == 6)
        r_text(app, BTN_CONFIRM " to toggle", UI_X + 500, y - UI_LH, app->font_small,
               UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);

    r_gap(&y);
    r_section(app, "Bootstrap Nodes", &y);

    if (app->config.bootstrap_nodes[0]) {
        snprintf(buf, sizeof(buf), "%.80s%s",
                 app->config.bootstrap_nodes,
                 strlen(app->config.bootstrap_nodes) > 80 ? "..." : "");
        r_item(app, buf, 7, sel, &y);
    } else {
        r_item(app, "(none configured)", 7, sel, &y);
    }
    if (sel == 7)
        r_text(app, "[edit config file to change]", UI_X + 20, y,
               app->font_small, 150, 150, 150);

    r_gap(&y);
    r_text(app, "Changes take full effect on daemon restart.",
           UI_X, y, app->font_small, 150, 150, 150);

    render_nav(app, BTN_CONFIRM " Toggle/Cycle  " BTN_BACK " Home  "
               BTN_TABS " Tabs");
}

void handle_settings_action(jbn_app_t *app)
{
    int sel = app->cursor[JBN_SCREEN_SETTINGS];

    switch (sel) {
    case 3:
        app->config.relay_enabled = !app->config.relay_enabled;
        app->file_config.relay_enabled = app->config.relay_enabled;
        gui_save_config(app);
        break;
    case 4:
        app->config.auto_inject = !app->config.auto_inject;
        app->file_config.auto_update = app->config.auto_inject;
        gui_save_config(app);
        break;
    case 5:
        app->file_config.log_level =
            (jbn_config_log_level_t)((app->file_config.log_level + 1) % 4);
        gui_save_config(app);
        break;
    case 6: {
        app->voice_enabled = !app->voice_enabled;
        char vextra[48];
        snprintf(vextra, sizeof(vextra), "\"enabled\":%s", app->voice_enabled ? "true" : "false");
        json_t *r = gui_ipc_request(app, "voice", vextra);
        if (r) json_decref(r);
        break;
    }
    default:
        break;
    }
}
