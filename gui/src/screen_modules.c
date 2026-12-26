#include "jbn_gui/gui.h"
#include "jbn_gui/screens.h"
#include "jbn_gui/render.h"
#include "jbn_gui/theme.h"

#include <stdio.h>

#define CARD_X       (UI_X - UI_CARD_PAD)
#define CARD_W       (UI_W - 2 * CARD_X)

int modules_max(jbn_app_t *app)
{
    return app->module_count > 0 ? app->module_count : 0;
}

void render_modules(jbn_app_t *app)
{
    int y = UI_Y, sel = app->cursor[JBN_SCREEN_MODULES];
    char buf[256];

    r_title(app, "Module Manager", &y);

    if (app->module_count == 0) {
        /* Empty-state card */
        int ch = UI_CARD_PAD * 2 + (UI_LH + 4) + 4 * (UI_LH - 4);
        r_card(app, CARD_X, y, CARD_W, ch);
        y += UI_CARD_PAD;

        r_card_section(app, "No Modules Installed", &y);

        r_text(app, "Modules provide game-specific networking support.",
               UI_X + 20, y, app->font_small,
               UI_TEXT_SECONDARY_R, UI_TEXT_SECONDARY_G, UI_TEXT_SECONDARY_B);
        y += UI_LH - 4;

        r_text(app, "They are distributed via the DHT network.",
               UI_X + 20, y, app->font_small,
               UI_TEXT_SECONDARY_R, UI_TEXT_SECONDARY_G, UI_TEXT_SECONDARY_B);
        y += UI_LH - 4;

        y += UI_GAP;

        snprintf(buf, sizeof(buf),
                 "Press %s to search the network for modules.", BTN_REFRESH);
        r_text(app, buf, UI_X + 20, y, app->font_small,
               UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
        y += UI_LH - 4;
    } else {
        /* Module list card */
        /* header row + modules + padding */
        int ch = UI_CARD_PAD * 2 + (UI_LH + 4)   /* card section */
                 + UI_LH                            /* column header row */
                 + app->module_count * UI_LH;       /* module rows */
        r_card(app, CARD_X, y, CARD_W, ch);
        y += UI_CARD_PAD;

        r_card_section(app, "Installed Modules", &y);

        /* Column labels */
        r_text(app, "Title ID", UI_X + 30, y, app->font_small,
               UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
        r_text(app, "Version", UI_X + 300, y, app->font_small,
               UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
        r_text(app, "Status", UI_X + 500, y, app->font_small,
               UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
        y += UI_LH;

        /* Divider under header */
        r_divider(app, &y);

        for (int i = 0; i < app->module_count; i++) {
            r_item(app, app->modules[i].title_id, i, sel, &y);

            int ry = y - UI_LH;

            /* Version in secondary text */
            r_text(app, app->modules[i].version, UI_X + 310, ry,
                   app->font_small,
                   UI_TEXT_SECONDARY_R, UI_TEXT_SECONDARY_G,
                   UI_TEXT_SECONDARY_B);

            /* Status badge */
            if (app->modules[i].update_avail) {
                snprintf(buf, sizeof(buf), "Update: %s",
                         app->modules[i].update_ver);
                r_badge(app, buf, UI_X + 510, ry + 2,
                        UI_WARN_R / 2, UI_WARN_G / 2, UI_WARN_B / 2);
            } else {
                r_badge(app, "Current", UI_X + 510, ry + 2,
                        UI_OK_R / 3, UI_OK_G / 3, UI_OK_B / 3);
            }
        }
        y += UI_CARD_PAD;
    }

    render_nav(app, BTN_CONFIRM " Install Update  " BTN_BACK " Home  "
               BTN_REFRESH " Check Updates  " BTN_SECONDARY " Remove  "
               BTN_TABS " Tabs");
}
