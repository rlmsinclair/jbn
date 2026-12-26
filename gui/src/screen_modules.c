#include "jbn_gui/gui.h"
#include "jbn_gui/screens.h"
#include "jbn_gui/render.h"
#include "jbn_gui/theme.h"

#include <stdio.h>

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
        r_section(app, "No Modules Installed", &y);
        r_info(app, "No game modules found in the modules directory.", &y);
        r_info(app, "Modules are distributed via the DHT network.", &y);
        r_gap(&y);
        snprintf(buf, sizeof(buf), "Press %s to search the network for modules.",
                 BTN_REFRESH);
        r_info(app, buf, &y);
    } else {
        r_section(app, "Installed Modules", &y);

        r_text(app, "Title ID", UI_X + 30, y, app->font_small,
               150, 150, 150);
        r_text(app, "Version", UI_X + 300, y, app->font_small,
               150, 150, 150);
        r_text(app, "Status", UI_X + 500, y, app->font_small,
               150, 150, 150);
        y += UI_LH;

        for (int i = 0; i < app->module_count; i++) {
            r_item(app, app->modules[i].title_id, i, sel, &y);

            int ry = y - UI_LH;
            r_text(app, app->modules[i].version, UI_X + 310, ry,
                   app->font_small, 200, 200, 200);

            if (app->modules[i].update_avail) {
                snprintf(buf, sizeof(buf), "Update: %s",
                         app->modules[i].update_ver);
                r_text(app, buf, UI_X + 510, ry, app->font_small,
                       UI_WARN_R, UI_WARN_G, UI_WARN_B);
            } else {
                r_text(app, "Up to date", UI_X + 510, ry, app->font_small,
                       UI_OK_R, UI_OK_G, UI_OK_B);
            }
        }
    }

    render_nav(app, BTN_CONFIRM " Install Update  " BTN_BACK " Home  "
               BTN_REFRESH " Check Updates  " BTN_SECONDARY " Remove  "
               BTN_TABS " Tabs");
}
