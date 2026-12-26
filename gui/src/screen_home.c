#include "jbn_gui/gui.h"
#include "jbn_gui/screens.h"
#include "jbn_gui/render.h"
#include "jbn_gui/theme.h"

#include <stdio.h>

int home_max(jbn_app_t *app) { return app->in_room && app->is_host && app->peer_count > 0 ? 5 : (app->in_room ? 4 : 3); }

void render_home(jbn_app_t *app)
{
    int y = UI_Y, sel = app->cursor[JBN_SCREEN_HOME];
    char buf[256];

    r_title(app, "JBN - Jailbreak Network", &y);

    r_section(app, "Network Status", &y);
    if (app->daemon_up) {
        snprintf(buf, sizeof(buf), "DHT Nodes: %d", app->dht_nodes);
        r_info(app, buf, &y);
        snprintf(buf, sizeof(buf), "NAT Type: %s", app->nat_type);
        r_info(app, buf, &y);
        if (app->public_ip[0]) {
            snprintf(buf, sizeof(buf), "Public: %s:%d",
                     app->public_ip, app->public_port);
            r_info(app, buf, &y);
        }
        snprintf(buf, sizeof(buf), "Peers: %d", app->peer_count);
        r_info(app, buf, &y);
        if (app->uptime_s > 0) {
            snprintf(buf, sizeof(buf), "Uptime: %dh %dm",
                     app->uptime_s / 3600, (app->uptime_s % 3600) / 60);
            r_info(app, buf, &y);
        }
        r_info_c(app, "Daemon: connected", &y, UI_OK_R, UI_OK_G, UI_OK_B);
    } else {
        r_info_c(app, "Daemon: offline", &y, UI_ERR_R, UI_ERR_G, UI_ERR_B);
    }
    r_gap(&y);

    if (app->in_room) {
        r_section(app, "Active Session", &y);
        snprintf(buf, sizeof(buf), "Game: %s", app->room_game);
        r_info(app, buf, &y);
        snprintf(buf, sizeof(buf), "Room: %.12s...", app->room_id);
        r_info(app, buf, &y);
        snprintf(buf, sizeof(buf), "Players: %d/%d  %s",
                 app->room_players, app->room_max,
                 app->is_host ? "(Hosting)" : "(Joined)");
        r_info(app, buf, &y);
        r_gap(&y);
    }

    r_section(app, "Quick Actions", &y);
    int idx = 0;
    if (app->in_room) {
        r_item(app, "Leave Room", idx, sel, &y);
        idx++;
    }
    if (app->in_room && app->is_host && app->peer_count > 0) {
        snprintf(buf, sizeof(buf), "Kick Peer (%.8s...)", app->peers[0].id_hex);
        r_item(app, buf, idx, sel, &y); idx++;
    }
    r_item(app, "Browse Games", idx, sel, &y);   idx++;
    r_item(app, "Manage Modules", idx, sel, &y); idx++;
    r_item(app, "Run Diagnostics", idx, sel, &y);

    snprintf(buf, sizeof(buf), "v%s", JBN_VERSION_STRING);
    r_text(app, buf, UI_W - 140, UI_H - 40, app->font_small, 80, 80, 80);

    render_nav(app, BTN_CONFIRM " Select  " BTN_BACK " Quit  "
               BTN_REFRESH " Refresh  " BTN_TABS " Tabs");
}
