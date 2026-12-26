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
    int cx = UI_X;
    int cw = UI_W - 2 * UI_X;
    int cy, ch;
    int kv  = UI_LH - 4;           /* r_key_value / r_info line height  */
    int sh  = UI_LH + 4;           /* r_card_section header height      */

    /* ---- Title row with version badge ---- */
    int title_y = y;
    r_title(app, "JBN", &y);
    snprintf(buf, sizeof(buf), "v%s", JBN_VERSION_STRING);
    r_badge(app, buf, UI_W - UI_X - 60, title_y + 4,
            UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);
    r_gap(&y);

    /* ---- Network Status Card ---- */
    {
        int rows = 1;                               /* daemon line always */
        if (app->daemon_up) {
            rows++;                                  /* dht nodes         */
            rows++;                                  /* nat type          */
            if (app->public_ip[0]) rows++;           /* public address    */
            rows++;                                  /* peers             */
            if (app->uptime_s > 0) rows++;           /* uptime            */
        }
        cy = y;
        ch = UI_CARD_PAD + sh + rows * kv + UI_CARD_PAD;
        r_card(app, cx, cy, cw, ch);

        y = cy + UI_CARD_PAD;
        r_card_section(app, "Network Status", &y);

        /* Daemon status — dot in left card margin, key-value for text */
        r_status_dot(app, cx + 8, y, app->daemon_up);
        if (app->daemon_up) {
            r_key_value(app, "Daemon", "connected", &y,
                        UI_OK_R, UI_OK_G, UI_OK_B);

            snprintf(buf, sizeof(buf), "%d", app->dht_nodes);
            r_key_value(app, "DHT Nodes", buf, &y,
                        UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G,
                        UI_TEXT_PRIMARY_B);

            r_key_value(app, "NAT Type", app->nat_type, &y,
                        UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G,
                        UI_TEXT_PRIMARY_B);

            if (app->public_ip[0]) {
                snprintf(buf, sizeof(buf), "%s:%d",
                         app->public_ip, app->public_port);
                r_key_value(app, "Public", buf, &y,
                            UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G,
                            UI_TEXT_PRIMARY_B);
            }

            snprintf(buf, sizeof(buf), "%d", app->peer_count);
            r_key_value(app, "Peers", buf, &y,
                        UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G,
                        UI_TEXT_PRIMARY_B);

            if (app->uptime_s > 0) {
                snprintf(buf, sizeof(buf), "%dh %dm",
                         app->uptime_s / 3600,
                         (app->uptime_s % 3600) / 60);
                r_key_value(app, "Uptime", buf, &y,
                            UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G,
                            UI_TEXT_PRIMARY_B);
            }
        } else {
            r_key_value(app, "Daemon", "offline", &y,
                        UI_ERR_R, UI_ERR_G, UI_ERR_B);
        }

        y = cy + ch + UI_GAP;
    }

    /* ---- Active Session Card (only when in a room) ---- */
    if (app->in_room) {
        cy = y;
        ch = UI_CARD_PAD + sh + 3 * kv + UI_CARD_PAD;
        r_card(app, cx, cy, cw, ch);

        y = cy + UI_CARD_PAD;
        r_card_section(app, "Active Session", &y);

        r_key_value(app, "Game", app->room_game, &y,
                    UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G,
                    UI_TEXT_PRIMARY_B);

        snprintf(buf, sizeof(buf), "%.12s...", app->room_id);
        r_key_value(app, "Room", buf, &y,
                    UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G,
                    UI_TEXT_PRIMARY_B);

        /* Players line — key text then badges for count and role */
        r_text(app, "Players", UI_X + 20, y, app->font_small,
               UI_TEXT_SECONDARY_R, UI_TEXT_SECONDARY_G,
               UI_TEXT_SECONDARY_B);
        snprintf(buf, sizeof(buf), "%d/%d",
                 app->room_players, app->room_max);
        r_badge(app, buf, UI_X + 280, y,
                UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);
        if (app->is_host) {
            r_badge(app, "Hosting", UI_X + 400, y,
                    UI_OK_R, UI_OK_G, UI_OK_B);
        } else {
            r_badge(app, "Joined", UI_X + 400, y,
                    UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);
        }
        y += kv;

        y = cy + ch + UI_GAP;
    }

    /* ---- Quick Actions Card ---- */
    {
        int items = 0;
        if (app->in_room) items++;
        if (app->in_room && app->is_host && app->peer_count > 0) items++;
        items += 3;                     /* Browse, Modules, Diagnostics */

        cy = y;
        ch = UI_CARD_PAD + sh + items * UI_LH + UI_CARD_PAD;
        r_card(app, cx, cy, cw, ch);

        y = cy + UI_CARD_PAD;
        r_card_section(app, "Quick Actions", &y);

        int idx = 0;
        if (app->in_room) {
            r_item(app, "Leave Room", idx, sel, &y);
            idx++;
        }
        if (app->in_room && app->is_host && app->peer_count > 0) {
            snprintf(buf, sizeof(buf), "Kick Peer (%.8s...)",
                     app->peers[0].id_hex);
            r_item(app, buf, idx, sel, &y);
            idx++;
        }
        r_item(app, "Browse Games", idx, sel, &y);   idx++;
        r_item(app, "Manage Modules", idx, sel, &y); idx++;
        r_item(app, "Run Diagnostics", idx, sel, &y);
    }

    render_nav(app, BTN_CONFIRM " Select  " BTN_BACK " Quit  "
               BTN_REFRESH " Refresh  " BTN_TABS " Tabs");
}
