#include "jbn_gui/gui.h"
#include "jbn_gui/screens.h"
#include "jbn_gui/render.h"
#include "jbn_gui/ipc_client.h"
#include "jbn_gui/theme.h"

#include <stdio.h>

void render_diagnostics(jbn_app_t *app)
{
    int scroll = app->cursor[JBN_SCREEN_DIAGNOSTICS];
    int y = UI_Y - scroll * UI_LH;
    int lines = 0;
    char buf[256];

    SDL_Rect clip = {0, UI_Y, UI_W, UI_NAV_Y - 10 - UI_Y};
    SDL_RenderSetClipRect(app->renderer, &clip);

    r_text(app, "Diagnostics", UI_X, y, app->font, 255, 255, 255);
    y += UI_LH + 8;
    lines += 2;

    r_section(app, "NAT Test Results", &y); lines++;
    snprintf(buf, sizeof(buf), "Type: %s", app->nat_type);
    r_info(app, buf, &y); lines++;
    if (app->public_ip[0]) {
        snprintf(buf, sizeof(buf), "Public IP: %s", app->public_ip);
        r_info(app, buf, &y); lines++;
        snprintf(buf, sizeof(buf), "Public Port: %d", app->public_port);
        r_info(app, buf, &y); lines++;
    } else {
        r_info(app, "Public address: not yet determined", &y); lines++;
    }
    r_gap(&y); lines++;

    r_section(app, "DHT Health", &y); lines++;
    snprintf(buf, sizeof(buf), "Good Nodes: %d", app->dht_nodes);
    r_info(app, buf, &y); lines++;
    if (app->daemon_up) {
        r_info_c(app, "DHT: operational", &y, UI_OK_R, UI_OK_G, UI_OK_B);
    } else {
        r_info_c(app, "DHT: daemon offline", &y, UI_ERR_R, UI_ERR_G, UI_ERR_B);
    }
    lines++;
    r_gap(&y); lines++;

    r_section(app, "Connection Test", &y); lines++;
    snprintf(buf, sizeof(buf), "Connected Peers: %d", app->peer_count);
    r_info(app, buf, &y); lines++;

    if (app->peer_count > 0 && app->peers[0].id_hex[0]) {
        int show = app->peer_count < 3 ? app->peer_count : 3;
        for (int i = 0; i < show; i++) {
            if (app->peers[i].rtt_ms > 0)
                snprintf(buf, sizeof(buf), "Peer %.8s...  RTT: %d ms",
                         app->peers[i].id_hex, app->peers[i].rtt_ms);
            else
                snprintf(buf, sizeof(buf), "Peer %.8s...  RTT: --",
                         app->peers[i].id_hex);
            r_info(app, buf, &y); lines++;
        }
        if (app->peer_count > 3) {
            snprintf(buf, sizeof(buf), "... and %d more peers",
                     app->peer_count - 3);
            r_info_c(app, buf, &y, 150, 150, 150); lines++;
        }
    } else if (app->peer_count > 0) {
        r_info(app, "Detailed peer info not available", &y); lines++;
    } else {
        r_info(app, "No peers connected", &y); lines++;
    }
    r_gap(&y); lines++;

    r_section(app, "Relay Status", &y); lines++;
    snprintf(buf, sizeof(buf), "Relay Opt-in: %s",
             app->relay_enabled ? "ON" : "OFF");
    r_info_c(app, buf, &y,
             app->relay_enabled ? UI_OK_R : 200,
             app->relay_enabled ? UI_OK_G : 200,
             app->relay_enabled ? UI_OK_B : 200);
    lines++;
    snprintf(buf, sizeof(buf), "Active Sessions: %d", app->relay_sessions);
    r_info(app, buf, &y); lines++;
    if (app->relay_bw > 0) {
        snprintf(buf, sizeof(buf), "Bandwidth: %d B/s", app->relay_bw);
    } else {
        snprintf(buf, sizeof(buf), "Bandwidth: idle");
    }
    r_info(app, buf, &y); lines++;
    r_gap(&y); lines++;

    if (app->daemon_up) {
        r_section(app, "Daemon Diagnostics", &y); lines++;
        json_t *diag = gui_ipc_request(app, "diag", NULL);
        if (diag) {
            json_t *tp = json_object_get(diag, "transport_peers");
            if (json_is_integer(tp)) {
                snprintf(buf, sizeof(buf), "Transport Peers: %d", (int)json_integer_value(tp));
                r_info(app, buf, &y); lines++;
            }
            json_t *rs = json_object_get(diag, "relay_sessions");
            if (json_is_integer(rs)) {
                snprintf(buf, sizeof(buf), "Relay Sessions: %d", (int)json_integer_value(rs));
                r_info(app, buf, &y); lines++;
            }
            json_t *rb = json_object_get(diag, "relay_bw");
            if (json_is_integer(rb)) {
                snprintf(buf, sizeof(buf), "Relay Bandwidth: %d B/s", (int)json_integer_value(rb));
                r_info(app, buf, &y); lines++;
            }
            json_decref(diag);
        }
        r_gap(&y); lines++;
    }

    r_section(app, "Recent Logs", &y); lines++;
    if (app->log_count == 0) {
        r_info(app, "No log entries found", &y); lines++;
    } else {
        for (int i = 0; i < app->log_count; i++) {
            r_text(app, app->log_lines[i], UI_X + 20, y, app->font_small,
                   150, 150, 150);
            y += UI_LH - 4;
            lines++;
        }
    }

    SDL_RenderSetClipRect(app->renderer, NULL);

    app->diag_total_lines = lines;

    render_nav(app, BTN_SCROLL " Scroll  " BTN_BACK " Home  "
               BTN_REFRESH " Refresh  " BTN_TABS " Tabs");
}
