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

/* Row heights for card sizing */
#define KV_ROW_H      (UI_LH - 4)   /* 36 — matches r_key_value advance */
#define SECTION_H      (UI_LH + 4)   /* 44 — matches r_card_section advance */
#define TOGGLE_ROW_H   (UI_LH + 20)  /* 60 — item + hint slot */
#define ITEM_ROW_H     UI_LH         /* 40 — matches r_item advance */
#define CARD_BOT_PAD   8

/* Draw a selection highlight + accent bar on a read-only key-value row. */
static void kv_select(jbn_app_t *app, int idx, int sel,
                      int cx, int cw, int y)
{
    if (idx != sel) return;
    r_rect(app, cx + 4, y - 2, cw - 8, KV_ROW_H,
           UI_SEL_R, UI_SEL_G, UI_SEL_B);
    SDL_SetRenderDrawColor(app->renderer,
                           UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B, 255);
    SDL_Rect bar = {cx + 4, y - 2, 3, KV_ROW_H};
    SDL_RenderFillRect(app->renderer, &bar);
}

/* Draw an ON/OFF badge at a fixed column, vertically aligned with the item. */
static void toggle_badge(jbn_app_t *app, int on, int item_y)
{
    r_badge(app, on ? "ON" : "OFF",
            UI_X + 460, item_y,
            on ? UI_OK_R  : 60,
            on ? UI_OK_G  : 60,
            on ? UI_OK_B  : 60);
}

void render_settings(jbn_app_t *app)
{
    int y   = UI_Y;
    int sel = app->cursor[JBN_SCREEN_SETTINGS];
    char buf[256];

    int cx = UI_X - UI_CARD_PAD;        /* card left edge  */
    int cw = UI_W - 2 * cx;             /* card width      */

    r_title(app, "Settings", &y);

    /* ==============================================================
     * Card 1 — Network (read-only port display)
     * ============================================================== */
    {
        int ch = UI_CARD_PAD + SECTION_H + 3 * KV_ROW_H + UI_CARD_PAD;
        r_card(app, cx, y, cw, ch);
        y += UI_CARD_PAD;
        r_card_section(app, "Network", &y);

        kv_select(app, 0, sel, cx, cw, y);
        snprintf(buf, sizeof(buf), "%d", app->config.dht_port);
        r_key_value(app, "DHT Port", buf, &y,
                    UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G, UI_TEXT_PRIMARY_B);

        kv_select(app, 1, sel, cx, cw, y);
        snprintf(buf, sizeof(buf), "%d", app->config.p2p_port);
        r_key_value(app, "P2P Port", buf, &y,
                    UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G, UI_TEXT_PRIMARY_B);

        kv_select(app, 2, sel, cx, cw, y);
        snprintf(buf, sizeof(buf), "%d", app->config.nat_port);
        r_key_value(app, "NAT Port", buf, &y,
                    UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G, UI_TEXT_PRIMARY_B);

        y += UI_CARD_PAD;
    }
    y += UI_GAP;

    /* ==============================================================
     * Card 2 — Options (toggleable items with badges)
     * ============================================================== */
    {
        int ch = UI_CARD_PAD + SECTION_H + 3 * TOGGLE_ROW_H + CARD_BOT_PAD;
        r_card(app, cx, y, cw, ch);
        y += UI_CARD_PAD;
        r_card_section(app, "Options", &y);

        /* Relay */
        r_item(app, "Relay Opt-in", 3, sel, &y);
        toggle_badge(app, app->config.relay_enabled, y - UI_LH);
        if (sel == 3)
            r_text(app, BTN_CONFIRM " to toggle", UI_X + 24, y,
                   app->font_small,
                   UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
        y += 20;

        /* Auto-inject */
        r_item(app, "Auto-inject", 4, sel, &y);
        toggle_badge(app, app->config.auto_inject, y - UI_LH);
        if (sel == 4)
            r_text(app, BTN_CONFIRM " to toggle", UI_X + 24, y,
                   app->font_small,
                   UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
        y += 20;

        /* Log Level */
        {
            int lvl = (int)app->file_config.log_level;
            if (lvl < 0 || lvl > 3) lvl = 1;
            r_item(app, "Log Level", 5, sel, &y);
            r_badge(app, log_level_names[lvl], UI_X + 460, y - UI_LH,
                    UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);
            if (sel == 5)
                r_text(app, BTN_CONFIRM " to cycle", UI_X + 24, y,
                       app->font_small,
                       UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
            y += 20;
        }

        y += CARD_BOT_PAD;
    }
    y += UI_GAP;

    /* ==============================================================
     * Card 3 — Voice
     * ============================================================== */
    {
        int ch = UI_CARD_PAD + SECTION_H + TOGGLE_ROW_H + CARD_BOT_PAD;
        r_card(app, cx, y, cw, ch);
        y += UI_CARD_PAD;
        r_card_section(app, "Voice", &y);

        r_item(app, "Push-to-Talk", 6, sel, &y);
        toggle_badge(app, app->voice_enabled, y - UI_LH);
        if (sel == 6)
            r_text(app, BTN_CONFIRM " to toggle", UI_X + 24, y,
                   app->font_small,
                   UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
        y += 20;
        y += CARD_BOT_PAD;
    }
    y += UI_GAP;

    /* ==============================================================
     * Card 4 — Bootstrap Nodes
     * ============================================================== */
    {
        int ch = UI_CARD_PAD + SECTION_H + ITEM_ROW_H + 24 + CARD_BOT_PAD;
        r_card(app, cx, y, cw, ch);
        y += UI_CARD_PAD;
        r_card_section(app, "Bootstrap Nodes", &y);

        if (app->config.bootstrap_nodes[0]) {
            snprintf(buf, sizeof(buf), "%.80s%s",
                     app->config.bootstrap_nodes,
                     strlen(app->config.bootstrap_nodes) > 80 ? "..." : "");
            r_item(app, buf, 7, sel, &y);
        } else {
            r_item(app, "(none configured)", 7, sel, &y);
        }
        if (sel == 7)
            r_text(app, "Edit config file to change", UI_X + 24, y,
                   app->font_small,
                   UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
        y += 24;
        y += CARD_BOT_PAD;
    }
    y += UI_GAP;

    /* Footer */
    r_text(app, "Changes take full effect on daemon restart.",
           UI_X, y, app->font_small,
           UI_TEXT_SECONDARY_R, UI_TEXT_SECONDARY_G, UI_TEXT_SECONDARY_B);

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
