#include "jbn_gui/gui.h"
#include "jbn_gui/render.h"
#include "jbn_gui/theme.h"

void r_text(jbn_app_t *app, const char *s, int x, int y, TTF_Font *f,
            uint8_t cr, uint8_t cg, uint8_t cb)
{
    if (!f || !s || !s[0]) return;
    SDL_Color c = {cr, cg, cb, 255};
    SDL_Surface *sf = TTF_RenderText_Blended(f, s, c);
    if (!sf) return;
    SDL_Texture *tx = SDL_CreateTextureFromSurface(app->renderer, sf);
    if (tx) {
        SDL_Rect d = {x, y, sf->w, sf->h};
        SDL_RenderCopy(app->renderer, tx, NULL, &d);
        SDL_DestroyTexture(tx);
    }
    SDL_FreeSurface(sf);
}

void r_rect(jbn_app_t *app, int x, int y, int w, int h,
            uint8_t cr, uint8_t cg, uint8_t cb)
{
    SDL_SetRenderDrawColor(app->renderer, cr, cg, cb, 255);
    SDL_Rect rc = {x, y, w, h};
    SDL_RenderFillRect(app->renderer, &rc);
}

void r_title(jbn_app_t *app, const char *s, int *y)
{
    r_text(app, s, UI_X, *y, app->font,
           UI_TEXT_PRIMARY_R, UI_TEXT_PRIMARY_G, UI_TEXT_PRIMARY_B);
    *y += UI_LH + 10;
}

void r_section(jbn_app_t *app, const char *s, int *y)
{
    /* Left accent bar */
    SDL_SetRenderDrawColor(app->renderer,
                           UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B, 255);
    SDL_Rect bar = {UI_X, *y + 2, 3, UI_LH - 8};
    SDL_RenderFillRect(app->renderer, &bar);
    r_text(app, s, UI_X + 14, *y, app->font,
           UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);
    *y += UI_LH + 4;
}

void r_info(jbn_app_t *app, const char *s, int *y)
{
    r_text(app, s, UI_X + 20, *y, app->font_small,
           UI_TEXT_SECONDARY_R, UI_TEXT_SECONDARY_G, UI_TEXT_SECONDARY_B);
    *y += UI_LH - 4;
}

void r_info_c(jbn_app_t *app, const char *s, int *y,
              uint8_t cr, uint8_t cg, uint8_t cb)
{
    r_text(app, s, UI_X + 20, *y, app->font_small, cr, cg, cb);
    *y += UI_LH - 4;
}

void r_item(jbn_app_t *app, const char *s, int idx, int sel, int *y)
{
    int active = (idx == sel);
    if (active) {
        /* Selection highlight with left accent */
        r_rect(app, UI_X - 10, *y - 4, UI_W - 2 * (UI_X - 10), UI_LH + 2,
               UI_SEL_R, UI_SEL_G, UI_SEL_B);
        SDL_SetRenderDrawColor(app->renderer,
                               UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B, 255);
        SDL_Rect accent = {UI_X - 10, *y - 4, 3, UI_LH + 2};
        SDL_RenderFillRect(app->renderer, &accent);
    }
    r_text(app, s, UI_X + 20, *y, app->font_small,
           active ? UI_TEXT_PRIMARY_R : UI_TEXT_SECONDARY_R,
           active ? UI_TEXT_PRIMARY_G : UI_TEXT_SECONDARY_G,
           active ? UI_TEXT_PRIMARY_B : UI_TEXT_SECONDARY_B);
    *y += UI_LH;
}

void r_gap(int *y) { *y += UI_GAP; }

void r_card(jbn_app_t *app, int x, int y, int w, int h)
{
    /* Main card body */
    SDL_SetRenderDrawColor(app->renderer, UI_CARD_R, UI_CARD_G, UI_CARD_B, 255);
    SDL_Rect body = {x, y, w, h};
    SDL_RenderFillRect(app->renderer, &body);
    /* Top edge highlight (subtle 3D effect) */
    SDL_SetRenderDrawColor(app->renderer,
                           UI_CARD_R + 12, UI_CARD_G + 12, UI_CARD_B + 12, 255);
    SDL_RenderDrawLine(app->renderer, x, y, x + w - 1, y);
}

void r_card_section(jbn_app_t *app, const char *s, int *y)
{
    /* Left accent bar */
    SDL_SetRenderDrawColor(app->renderer,
                           UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B, 255);
    SDL_Rect bar = {UI_X, *y + 2, 3, UI_LH - 8};
    SDL_RenderFillRect(app->renderer, &bar);
    r_text(app, s, UI_X + 14, *y, app->font,
           UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);
    *y += UI_LH + 4;
}

void r_divider(jbn_app_t *app, int *y)
{
    *y += 4;
    SDL_SetRenderDrawColor(app->renderer,
                           UI_DIVIDER_R, UI_DIVIDER_G, UI_DIVIDER_B, 255);
    SDL_RenderDrawLine(app->renderer, UI_X, *y, UI_W - UI_X, *y);
    *y += UI_GAP;
}

void r_badge(jbn_app_t *app, const char *text, int x, int y,
             uint8_t bg_r, uint8_t bg_g, uint8_t bg_b)
{
    int tw = 0, th = 0;
    TTF_SizeText(app->font_small, text, &tw, &th);
    int pad = 10;
    SDL_SetRenderDrawColor(app->renderer, bg_r, bg_g, bg_b, 255);
    SDL_Rect bg = {x - pad, y - 2, tw + pad * 2, th + 4};
    SDL_RenderFillRect(app->renderer, &bg);
    r_text(app, text, x, y, app->font_small, 255, 255, 255);
}

void r_status_dot(jbn_app_t *app, int x, int y, int on)
{
    uint8_t cr = on ? UI_OK_R : 60;
    uint8_t cg = on ? UI_OK_G : 60;
    uint8_t cb = on ? UI_OK_B : 60;
    SDL_SetRenderDrawColor(app->renderer, cr, cg, cb, 255);
    SDL_Rect dot = {x, y + 6, 8, 8};
    SDL_RenderFillRect(app->renderer, &dot);
}

void r_progress_bar(jbn_app_t *app, int x, int y, int w, int h,
                    float progress, uint8_t cr, uint8_t cg, uint8_t cb)
{
    /* Background track */
    SDL_SetRenderDrawColor(app->renderer,
                           UI_DIVIDER_R, UI_DIVIDER_G, UI_DIVIDER_B, 255);
    SDL_Rect track = {x, y, w, h};
    SDL_RenderFillRect(app->renderer, &track);
    /* Fill */
    if (progress > 0.0f) {
        int fw = (int)(w * (progress > 1.0f ? 1.0f : progress));
        SDL_SetRenderDrawColor(app->renderer, cr, cg, cb, 255);
        SDL_Rect fill = {x, y, fw, h};
        SDL_RenderFillRect(app->renderer, &fill);
    }
}

void r_key_value(jbn_app_t *app, const char *key, const char *val,
                 int *y, uint8_t vr, uint8_t vg, uint8_t vb)
{
    r_text(app, key, UI_X + 20, *y, app->font_small,
           UI_TEXT_SECONDARY_R, UI_TEXT_SECONDARY_G, UI_TEXT_SECONDARY_B);
    r_text(app, val, UI_X + 280, *y, app->font_small, vr, vg, vb);
    *y += UI_LH - 4;
}

void render_tabs(jbn_app_t *app)
{
    /* Full-width tab bar background */
    r_rect(app, 0, 0, UI_W, UI_TAB_H,
           UI_TAB_INACT_R, UI_TAB_INACT_G, UI_TAB_INACT_B);

    int tw = UI_W / JBN_SCREEN_COUNT;
    for (int i = 0; i < JBN_SCREEN_COUNT; i++) {
        int act = (i == (int)app->screen);
        int tx = i * tw;

        if (act) {
            /* Active tab: slightly lighter background */
            r_rect(app, tx, 0, tw - 1, UI_TAB_H,
                   UI_TAB_ACT_R, UI_TAB_ACT_G, UI_TAB_ACT_B);
            /* Bottom accent indicator */
            SDL_SetRenderDrawColor(app->renderer,
                                   UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B, 255);
            SDL_Rect indicator = {tx + 10, UI_TAB_H - UI_TAB_INDICATOR_H,
                                  tw - 21, UI_TAB_INDICATOR_H};
            SDL_RenderFillRect(app->renderer, &indicator);
        }

        /* Tab text centered */
        int textw = 0, texth = 0;
        TTF_SizeText(app->font_small, screen_names[i], &textw, &texth);
        int textx = tx + (tw - textw) / 2;
        int texty = (UI_TAB_H - texth) / 2;
        r_text(app, screen_names[i], textx, texty, app->font_small,
               act ? UI_ACCENT_R : UI_TEXT_MUTED_R,
               act ? UI_ACCENT_G : UI_TEXT_MUTED_G,
               act ? UI_ACCENT_B : UI_TEXT_MUTED_B);
    }

    /* Connection status indicator in top-right of tab bar */
    r_status_dot(app, UI_W - 30, UI_TAB_H / 2 - 4, app->daemon_up);
}

void render_nav(jbn_app_t *app, const char *hints)
{
    /* Divider line above nav */
    SDL_SetRenderDrawColor(app->renderer,
                           UI_DIVIDER_R, UI_DIVIDER_G, UI_DIVIDER_B, 255);
    SDL_RenderDrawLine(app->renderer, 0, UI_NAV_Y - 8, UI_W, UI_NAV_Y - 8);
    /* Nav background */
    r_rect(app, 0, UI_NAV_Y - 7, UI_W, UI_H - UI_NAV_Y + 7, 18, 18, 26);
    r_text(app, hints, UI_X, UI_NAV_Y + 6, app->font_small,
           UI_TEXT_MUTED_R, UI_TEXT_MUTED_G, UI_TEXT_MUTED_B);
}
