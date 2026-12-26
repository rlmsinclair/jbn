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

    if (app->browser_mode == BROWSER_GAMES) {
        r_title(app, "Game Browser", &y);

        if (app->game_count == 0) {
            r_section(app, "No Modules Installed", &y);
            r_info(app, "Install game modules to browse available games.", &y);
            r_info(app, "Go to the Modules tab to manage installations.", &y);
        } else {
            r_section(app, "Installed Games", &y);

            r_text(app, "Title ID", UI_X + 30, y, app->font_small,
                   150, 150, 150);
            r_text(app, "Players Online", UI_X + 400, y, app->font_small,
                   150, 150, 150);
            y += UI_LH;

            for (int i = 0; i < app->game_count; i++) {
                r_item(app, app->games[i].title_id, i, sel, &y);
                snprintf(buf, sizeof(buf), "%d",
                         app->games[i].player_count);
                r_text(app, buf, UI_X + 420, y - UI_LH, app->font_small,
                       UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);
            }
        }

        render_nav(app, BTN_CONFIRM " View Rooms  " BTN_BACK " Home  "
                   BTN_REFRESH " Refresh  " BTN_TABS " Tabs");
    } else {
        const char *game =
            (app->browser_game_idx >= 0 &&
             app->browser_game_idx < app->game_count)
                ? app->games[app->browser_game_idx].title_id
                : "???";

        snprintf(buf, sizeof(buf), "Rooms - %s", game);
        r_title(app, buf, &y);

        if (app->rooms_searching) {
            r_info_c(app, "Searching for rooms...", &y,
                     UI_WARN_R, UI_WARN_G, UI_WARN_B);
        } else if (app->room_count == 0) {
            r_section(app, "No Rooms Found", &y);
            r_info(app, "No active rooms for this game.", &y);
            r_gap(&y);
            snprintf(buf, sizeof(buf), "Press %s to create a new room.",
                     BTN_SECONDARY);
            r_info(app, buf, &y);
        } else {
            r_section(app, "Available Rooms", &y);

            r_text(app, "Room ID", UI_X + 30, y, app->font_small,
                   150, 150, 150);
            r_text(app, "Players", UI_X + 350, y, app->font_small,
                   150, 150, 150);
            r_text(app, "Host", UI_X + 500, y, app->font_small,
                   150, 150, 150);
            y += UI_LH;

            for (int i = 0; i < app->room_count; i++) {
                snprintf(buf, sizeof(buf), "%.12s...", app->rooms[i].id_hex);
                r_item(app, buf, i, sel, &y);

                int ry = y - UI_LH;
                snprintf(buf, sizeof(buf), "%d/%d",
                         app->rooms[i].players, app->rooms[i].max_players);
                r_text(app, buf, UI_X + 360, ry, app->font_small,
                       200, 200, 200);

                if (app->rooms[i].host_hex[0]) {
                    snprintf(buf, sizeof(buf), "%.8s...",
                             app->rooms[i].host_hex);
                    r_text(app, buf, UI_X + 510, ry, app->font_small,
                           150, 150, 150);
                }
            }
        }

        render_nav(app, BTN_CONFIRM " Join  " BTN_BACK " Back  "
                   BTN_REFRESH " Refresh  " BTN_SECONDARY " Create Room");
    }
}
