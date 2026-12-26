#include "jbn_gui/gui.h"
#include "jbn_gui/screens.h"
#include "jbn_gui/render.h"
#include "jbn_gui/theme.h"

#include <stdio.h>

/* Card layout constants */
#define CARD_X       (UI_X - UI_CARD_PAD)
#define CARD_W       (UI_W - 2 * CARD_X)
#define CARD_INNER_X (UI_X)

/* Measure the height a card will occupy given content lines.
   Each key-value or info line is UI_LH-4, section header is UI_LH+4,
   plus top/bottom padding. We pre-compute card heights so we can draw
   the background rect before the content. */

static int card_height(int header, int content_lines, int extra_px)
{
    int h = UI_CARD_PAD * 2;         /* top + bottom padding */
    if (header) h += UI_LH + 4;     /* section header */
    h += content_lines * (UI_LH - 4);
    h += extra_px;
    return h;
}

void render_diagnostics(jbn_app_t *app)
{
    int scroll = app->cursor[JBN_SCREEN_DIAGNOSTICS];
    int y = UI_Y - scroll * UI_LH;
    int lines = 0;
    char buf[256];

    SDL_Rect clip = {0, UI_Y, UI_W, UI_NAV_Y - 10 - UI_Y};
    SDL_RenderSetClipRect(app->renderer, &clip);

    /* Screen title */
    r_text(app, "Diagnostics", UI_X, y, app->font,
           UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G, UI_TEXT_PRIMARY_B);
    y += UI_LH + 10;
    lines += 2;

    /* ---- Card 1: NAT ---- */
    {
        int nat_lines = app->public_ip[0] ? 3 : 2;
        int ch = card_height(1, nat_lines, 0);
        r_card(app, CARD_X, y, CARD_W, ch);
        y += UI_CARD_PAD;

        /* Header with status dot */
        r_card_section(app, "NAT", &y); lines++;
        int nat_ok = (app->nat_type[0] && app->daemon_up);
        r_status_dot(app, UI_X + 60, y - UI_LH - 2, nat_ok);

        r_key_value(app, "Type", app->nat_type[0] ? app->nat_type : "--",
                    &y, UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G, UI_TEXT_PRIMARY_B);
        lines++;

        if (app->public_ip[0]) {
            r_key_value(app, "Public IP", app->public_ip, &y,
                        UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G, UI_TEXT_PRIMARY_B);
            lines++;
            snprintf(buf, sizeof(buf), "%d", app->public_port);
            r_key_value(app, "Public Port", buf, &y,
                        UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G, UI_TEXT_PRIMARY_B);
            lines++;
        } else {
            r_key_value(app, "Public Address", "not yet determined", &y,
                        UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
            lines++;
        }
        y += UI_CARD_PAD;
    }
    y += UI_GAP; lines++;

    /* ---- Card 2: DHT Health ---- */
    {
        int ch = card_height(1, 1, UI_GAP + 8);
        r_card(app, CARD_X, y, CARD_W, ch);
        y += UI_CARD_PAD;

        r_card_section(app, "DHT Health", &y); lines++;
        int dht_ok = (app->daemon_up && app->dht_nodes > 0);
        r_status_dot(app, UI_X + 130, y - UI_LH - 2, dht_ok);

        snprintf(buf, sizeof(buf), "%d", app->dht_nodes);
        r_key_value(app, "Good Nodes", buf, &y,
                    dht_ok ? UI_OK_R : UI_ERR_R,
                    dht_ok ? UI_OK_G : UI_ERR_G,
                    dht_ok ? UI_OK_B : UI_ERR_B);
        lines++;

        /* Progress bar: 0-100 nodes mapped to 0-100% */
        float pct = (float)app->dht_nodes / 100.0f;
        if (pct > 1.0f) pct = 1.0f;
        r_progress_bar(app, UI_X + 20, y, CARD_W - UI_CARD_PAD * 2 - 40, 8,
                       pct, UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);
        y += UI_GAP + 8;

        y += UI_CARD_PAD;
    }
    y += UI_GAP; lines++;

    /* ---- Card 3: Peers ---- */
    {
        int peer_lines = 1; /* connected count */
        int show = 0;
        if (app->peer_count > 0 && app->peers[0].id_hex[0]) {
            show = app->peer_count < 5 ? app->peer_count : 5;
            peer_lines += show;
            if (app->peer_count > 5) peer_lines++;
        } else if (app->peer_count > 0) {
            peer_lines++;
        } else {
            peer_lines++;
        }
        int ch = card_height(1, peer_lines, 0);
        r_card(app, CARD_X, y, CARD_W, ch);
        y += UI_CARD_PAD;

        r_card_section(app, "Peers", &y); lines++;

        snprintf(buf, sizeof(buf), "%d", app->peer_count);
        r_key_value(app, "Connected", buf, &y,
                    app->peer_count > 0 ? UI_OK_R : UI_TEXT_MUTED_R,
                    app->peer_count > 0 ? UI_OK_G : UI_TEXT_MUTED_G,
                    app->peer_count > 0 ? UI_OK_B : UI_TEXT_MUTED_B);
        lines++;

        if (app->peer_count > 0 && app->peers[0].id_hex[0]) {
            for (int i = 0; i < show; i++) {
                char peer_label[64];
                snprintf(peer_label, sizeof(peer_label), "%.8s...",
                         app->peers[i].id_hex);
                if (app->peers[i].rtt_ms > 0)
                    snprintf(buf, sizeof(buf), "%d ms", app->peers[i].rtt_ms);
                else
                    snprintf(buf, sizeof(buf), "--");
                r_key_value(app, peer_label, buf, &y,
                            UI_TEXT_SECONDARY_R, UI_TEXT_SECONDARY_G,
                            UI_TEXT_SECONDARY_B);
                lines++;
            }
            if (app->peer_count > 5) {
                snprintf(buf, sizeof(buf), "... and %d more",
                         app->peer_count - 5);
                r_text(app, buf, UI_X + 20, y, app->font_small,
                       UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
                y += UI_LH - 4;
                lines++;
            }
        } else if (app->peer_count > 0) {
            r_text(app, "Detailed peer info not available", UI_X + 20, y,
                   app->font_small,
                   UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
            y += UI_LH - 4;
            lines++;
        } else {
            r_text(app, "No peers connected", UI_X + 20, y, app->font_small,
                   UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
            y += UI_LH - 4;
            lines++;
        }
        y += UI_CARD_PAD;
    }
    y += UI_GAP; lines++;

    /* ---- Card 4: Relay ---- */
    {
        int ch = card_height(1, 3, 0);
        r_card(app, CARD_X, y, CARD_W, ch);
        y += UI_CARD_PAD;

        r_card_section(app, "Relay", &y); lines++;
        r_status_dot(app, UI_X + 70, y - UI_LH - 2, app->relay_enabled);

        r_key_value(app, "Opt-in", app->relay_enabled ? "ON" : "OFF", &y,
                    app->relay_enabled ? UI_OK_R : UI_TEXT_MUTED_R,
                    app->relay_enabled ? UI_OK_G : UI_TEXT_MUTED_G,
                    app->relay_enabled ? UI_OK_B : UI_TEXT_MUTED_B);
        lines++;

        snprintf(buf, sizeof(buf), "%d", app->relay_sessions);
        r_key_value(app, "Active Sessions", buf, &y,
                    UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G, UI_TEXT_PRIMARY_B);
        lines++;

        if (app->relay_bw > 0)
            snprintf(buf, sizeof(buf), "%d B/s", app->relay_bw);
        else
            snprintf(buf, sizeof(buf), "idle");
        r_key_value(app, "Bandwidth", buf, &y,
                    UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G, UI_TEXT_PRIMARY_B);
        lines++;
        y += UI_CARD_PAD;
    }
    y += UI_GAP; lines++;

    /* ---- Card 5: Daemon ---- */
    if (app->daemon_up) {
        int ch = card_height(1, 3, 0);
        r_card(app, CARD_X, y, CARD_W, ch);
        y += UI_CARD_PAD;

        r_card_section(app, "Daemon", &y); lines++;
        r_status_dot(app, UI_X + 95, y - UI_LH - 2, 1);

        snprintf(buf, sizeof(buf), "%d", app->diag_transport_peers);
        r_key_value(app, "Transport Peers", buf, &y,
                    UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G, UI_TEXT_PRIMARY_B);
        lines++;

        snprintf(buf, sizeof(buf), "%d", app->diag_relay_sessions);
        r_key_value(app, "Relay Sessions", buf, &y,
                    UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G, UI_TEXT_PRIMARY_B);
        lines++;

        if (app->diag_relay_bw > 0)
            snprintf(buf, sizeof(buf), "%d B/s", app->diag_relay_bw);
        else
            snprintf(buf, sizeof(buf), "idle");
        r_key_value(app, "Relay Bandwidth", buf, &y,
                    UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G, UI_TEXT_PRIMARY_B);
        lines++;

        y += UI_CARD_PAD;
        y += UI_GAP; lines++;
    }

    /* ---- Card 6: Logs ---- */
    {
        int log_lines = app->log_count > 0 ? app->log_count : 1;
        int ch = card_height(1, log_lines, 0);
        r_card(app, CARD_X, y, CARD_W, ch);
        y += UI_CARD_PAD;

        r_card_section(app, "Logs", &y); lines++;

        if (app->log_count == 0) {
            r_text(app, "No log entries", UI_X + 20, y, app->font_small,
                   UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
            y += UI_LH - 4;
            lines++;
        } else {
            for (int i = 0; i < app->log_count; i++) {
                r_text(app, app->log_lines[i], UI_X + 20, y, app->font_small,
                       UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
                y += UI_LH - 4;
                lines++;
            }
        }
        y += UI_CARD_PAD;
    }

    SDL_RenderSetClipRect(app->renderer, NULL);

    app->diag_total_lines = lines;

    render_nav(app, BTN_SCROLL " Scroll  " BTN_BACK " Home  "
               BTN_REFRESH " Refresh  " BTN_TABS " Tabs");
}
