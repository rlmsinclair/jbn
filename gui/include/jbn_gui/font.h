#ifndef JBN_GUI_FONT_H
#define JBN_GUI_FONT_H

#include <SDL2/SDL_ttf.h>

int  gui_font_init(TTF_Font **font, TTF_Font **font_small);
void gui_font_cleanup(TTF_Font *font, TTF_Font *font_small);

#endif
