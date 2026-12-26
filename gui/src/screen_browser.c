#include "jbn_gui/gui.h"
#include "jbn_gui/screens.h"
#include "jbn_gui/render.h"
#include "jbn_gui/theme.h"

#include <stdio.h>

int browser_max(jbn_app_t *app)
{
    if (app->browser_mode == BROWSER_GAMES)
        return app->game_count > 0 ? app->game_count : 0;
    return app->room_count > 0 ? app->room_count : 0;
}

void render_browser(jbn_app_t *app)
{
    int y = UI_Y, sel = app->cursor[JBN_SCREEN_BROWSER];
    char buf[256];
    int cx = UI_X;
    int cw = UI_W - 2 * UI_X;
    int cy, ch;
    int kv    = UI_LH - 4;         /* r_info line height            */
    int sh    = UI_LH + 4;         /* r_card_section header height  */
    int hdr   = UI_LH;             /* column header row height      */
    int div_h = 4 + UI_GAP;        /* r_divider total y advance     */

    if (app->browser_mode == BROWSER_GAMES) {
        /* ===== Games list view ===== */
        r_title(app, "Game Browser", &y);
        r_gap(&y);

        if (app->game_count == 0) {
            /* Empty state card */
            cy = y;
            ch = UI_CARD_PAD + sh + 2 * kv + UI_CARD_PAD;
            r_card(app, cx, cy, cw, ch);

            y = cy + UI_CARD_PAD;
            r_card_section(app, "No Modules Installed", &y);
            r_info(app, "Install game modules to browse available games.", &y);
            r_info(app, "Go to the Modules tab to manage installations.", &y);
        } else {
            /* Games table card */
            cy = y;
            ch = UI_CARD_PAD + sh + hdr + div_h
               + app->game_count * UI_LH + UI_CARD_PAD;
            r_card(app, cx, cy, cw, ch);

            y = cy + UI_CARD_PAD;
            r_card_section(app, "Installed Games", &y);

            /* Column headers */
            r_text(app, "Title ID", UI_X + 30, y, app->font_small,
                   UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
            r_text(app, "Players", UI_X + 400, y, app->font_small,
                   UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
            y += hdr;

            r_divider(app, &y);

            for (int i = 0; i < app->game_count; i++) {
                r_item(app, app->games[i].title_id, i, sel, &y);
                /* Player count badge on the same row */
                snprintf(buf, sizeof(buf), "%d",
                         app->games[i].player_count);
                r_badge(app, buf, UI_X + 410, y - UI_LH,
                        UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);
            }
        }

        render_nav(app, BTN_CONFIRM " View Rooms  " BTN_BACK " Home  "
                   BTN_REFRESH " Refresh  " BTN_TABS " Tabs");
    } else {
        /* ===== Rooms list view ===== */
        const char *game =
            (app->browser_game_idx >= 0 &&
             app->browser_game_idx < app->game_count)
                ? app->games[app->browser_game_idx].title_id
                : "???";

        snprintf(buf, sizeof(buf), "Rooms - %s", game);
        r_title(app, buf, &y);
        r_gap(&y);

        if (app->rooms_searching) {
            /* Searching state — accent card with progress pulse */
            cy = y;
            ch = UI_CARD_PAD + kv + 20 + UI_CARD_PAD;
            r_card(app, cx, cy, cw, ch);

            y = cy + UI_CARD_PAD;
            r_text(app, "Searching for rooms...", UI_X + UI_CARD_PAD, y,
                   app->font_small,
                   UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);
            y += kv;

            /* Animated progress bar — cycles with refresh counter */
            float pulse = (float)((app->refresh_ctr * 3) % 100) / 100.0f;
            r_progress_bar(app, UI_X + UI_CARD_PAD, y,
                           cw - 2 * UI_CARD_PAD, 4, pulse,
                           UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);
        } else if (app->room_count == 0) {
            /* Empty state card */
            cy = y;
            ch = UI_CARD_PAD + sh + kv + UI_GAP + kv + UI_CARD_PAD;
            r_card(app, cx, cy, cw, ch);

            y = cy + UI_CARD_PAD;
            r_card_section(app, "No Rooms Found", &y);
            r_info(app, "No active rooms for this game.", &y);
            r_gap(&y);
            snprintf(buf, sizeof(buf),
                     "Press %s to create a new room.", BTN_SECONDARY);
            r_info(app, buf, &y);
        } else {
            /* Rooms table card */
            cy = y;
            ch = UI_CARD_PAD + sh + hdr + div_h
               + app->room_count * UI_LH + UI_CARD_PAD;
            r_card(app, cx, cy, cw, ch);

            y = cy + UI_CARD_PAD;
            r_card_section(app, "Available Rooms", &y);

            /* Column headers */
            r_text(app, "Room ID", UI_X + 30, y, app->font_small,
                   UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
            r_text(app, "Players", UI_X + 350, y, app->font_small,
                   UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
            r_text(app, "Host", UI_X + 500, y, app->font_small,
                   UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
            y += hdr;

            r_divider(app, &y);

            for (int i = 0; i < app->room_count; i++) {
                snprintf(buf, sizeof(buf), "%.12s...", app->rooms[i].id_hex);
                r_item(app, buf, i, sel, &y);

                int ry = y - UI_LH;

                /* Player count badge */
                snprintf(buf, sizeof(buf), "%d/%d",
                         app->rooms[i].players,
                         app->rooms[i].max_players);
                r_badge(app, buf, UI_X + 360, ry,
                        UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);

                /* Host ID */
                if (app->rooms[i].host_hex[0]) {
                    snprintf(buf, sizeof(buf), "%.8s...",
                             app->rooms[i].host_hex);
                    r_text(app, buf, UI_X + 510, ry, app->font_small,
                           UI_TEXT_SECONDARY_R, UI_TEXT_SECONDARY_G,
                           UI_TEXT_SECONDARY_B);
                }
            }
        }

        render_nav(app, BTN_CONFIRM " Join  " BTN_BACK " Back  "
                   BTN_REFRESH " Refresh  " BTN_SECONDARY " Create Room");
    }
}
