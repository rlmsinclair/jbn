#ifndef JBN_GUI_RENDER_H
#define JBN_GUI_RENDER_H

#include <stdint.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>

struct jbn_app;

void r_text(struct jbn_app *app, const char *s, int x, int y, TTF_Font *f,
            uint8_t r, uint8_t g, uint8_t b);
void r_rect(struct jbn_app *app, int x, int y, int w, int h,
            uint8_t r, uint8_t g, uint8_t b);
void r_title(struct jbn_app *app, const char *s, int *y);
void r_section(struct jbn_app *app, const char *s, int *y);
void r_info(struct jbn_app *app, const char *s, int *y);
void r_info_c(struct jbn_app *app, const char *s, int *y,
              uint8_t r, uint8_t g, uint8_t b);
void r_item(struct jbn_app *app, const char *s, int idx, int sel, int *y);
void r_gap(int *y);

void r_card(struct jbn_app *app, int x, int y, int w, int h);
void r_card_section(struct jbn_app *app, const char *title, int *y);
void r_divider(struct jbn_app *app, int *y);
void r_badge(struct jbn_app *app, const char *text, int x, int y,
             uint8_t bg_r, uint8_t bg_g, uint8_t bg_b);
void r_status_dot(struct jbn_app *app, int x, int y, int on);
void r_progress_bar(struct jbn_app *app, int x, int y, int w, int h,
                    float progress, uint8_t r, uint8_t g, uint8_t b);
void r_key_value(struct jbn_app *app, const char *key, const char *val,
                 int *y, uint8_t vr, uint8_t vg, uint8_t vb);

void render_tabs(struct jbn_app *app);
void render_nav(struct jbn_app *app, const char *hints);

#endif
