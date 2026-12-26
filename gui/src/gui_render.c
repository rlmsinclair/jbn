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
    r_text(app, s, UI_X, *y, app->font, 255, 255, 255);
    *y += UI_LH + 8;
}

void r_section(jbn_app_t *app, const char *s, int *y)
{
    r_text(app, s, UI_X, *y, app->font, UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);
    *y += UI_LH + 2;
}

void r_info(jbn_app_t *app, const char *s, int *y)
{
    r_text(app, s, UI_X + 20, *y, app->font_small, 200, 200, 200);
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
        r_rect(app, UI_X - 10, *y - 2, UI_W - 2 * (UI_X - 10), UI_LH,
               UI_SEL_R, UI_SEL_G, UI_SEL_B);
        r_text(app, ">", UI_X - 2, *y, app->font_small,
               UI_ACCENT_R, UI_ACCENT_G, UI_ACCENT_B);
    }
    r_text(app, s, UI_X + 20, *y, app->font_small,
           active ? 255 : 180, active ? 255 : 180, active ? 255 : 180);
    *y += UI_LH;
}

void r_gap(int *y) { *y += UI_GAP; }

void render_tabs(jbn_app_t *app)
{
    int tw = UI_W / JBN_SCREEN_COUNT;
    for (int i = 0; i < JBN_SCREEN_COUNT; i++) {
        int act = (i == (int)app->screen);
        r_rect(app, i * tw, UI_TAB_Y, tw - 2, UI_TAB_H,
               act ? UI_TAB_ACT_R : UI_TAB_INACT_R,
               act ? UI_TAB_ACT_G : UI_TAB_INACT_G,
               act ? UI_TAB_ACT_B : UI_TAB_INACT_B);
        int tx = i * tw + tw / 2 - 30;
        r_text(app, screen_names[i], tx, UI_TAB_Y + 12, app->font_small,
               act ? UI_ACCENT_R : 150, act ? UI_ACCENT_G : 150,
               act ? UI_ACCENT_B : 150);
    }
}

void render_nav(jbn_app_t *app, const char *hints)
{
    r_rect(app, 0, UI_NAV_Y - 5, UI_W, 55, UI_TAB_INACT_R, UI_TAB_INACT_G, 60);
    r_text(app, hints, UI_X, UI_NAV_Y + 2, app->font_small, 128, 128, 128);
}
