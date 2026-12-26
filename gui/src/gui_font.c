#include "jbn_gui/font.h"
#include "../assets/default_font.h"

#include <SDL2/SDL.h>
#include <stdio.h>

int gui_font_init(TTF_Font **font, TTF_Font **font_small)
{
    SDL_RWops *rw;

    rw = SDL_RWFromConstMem(default_font_data, default_font_size);
    if (!rw) {
        fprintf(stderr, "[jbn-gui] Failed to create font RWops\n");
        return -1;
    }
    *font = TTF_OpenFontRW(rw, 1, 24);
    if (!*font) {
        fprintf(stderr, "[jbn-gui] Failed to open font: %s\n", TTF_GetError());
        return -1;
    }

    rw = SDL_RWFromConstMem(default_font_data, default_font_size);
    if (!rw) {
        TTF_CloseFont(*font);
        *font = NULL;
        return -1;
    }
    *font_small = TTF_OpenFontRW(rw, 1, 18);
    if (!*font_small) {
        TTF_CloseFont(*font);
        *font = NULL;
        return -1;
    }

    return 0;
}

void gui_font_cleanup(TTF_Font *font, TTF_Font *font_small)
{
    if (font_small) TTF_CloseFont(font_small);
    if (font)       TTF_CloseFont(font);
}
