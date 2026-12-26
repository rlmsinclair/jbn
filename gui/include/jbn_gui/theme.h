#ifndef JBN_GUI_THEME_H
#define JBN_GUI_THEME_H

#define UI_W           1920
#define UI_H           1080
#define UI_TAB_Y       0
#define UI_TAB_H       52
#define UI_X           80
#define UI_Y           76
#define UI_LH          40
#define UI_GAP         16
#define UI_NAV_Y       1024
#define UI_VISIBLE     ((UI_NAV_Y - 10 - UI_Y) / UI_LH)

#define UI_BG_R        15
#define UI_BG_G        15
#define UI_BG_B        22

#define UI_TAB_ACT_R   30
#define UI_TAB_ACT_G   32
#define UI_TAB_ACT_B   48
#define UI_TAB_INACT_R 20
#define UI_TAB_INACT_G 20
#define UI_TAB_INACT_B 30

#define UI_SEL_R       25
#define UI_SEL_G       50
#define UI_SEL_B       90

#define UI_ACCENT_R    70
#define UI_ACCENT_G    160
#define UI_ACCENT_B    255

#define UI_OK_R        50
#define UI_OK_G        215
#define UI_OK_B        100

#define UI_ERR_R       255
#define UI_ERR_G       70
#define UI_ERR_B       70

#define UI_WARN_R      255
#define UI_WARN_G      180
#define UI_WARN_B      50

#define UI_CARD_R      22
#define UI_CARD_G      24
#define UI_CARD_B      35
#define UI_CARD_PAD    20
#define UI_CARD_RAD    8

#define UI_DIVIDER_R   40
#define UI_DIVIDER_G   42
#define UI_DIVIDER_B   55

#define UI_TEXT_PRIMARY_R   230
#define UI_TEXT_PRIMARY_G   232
#define UI_TEXT_PRIMARY_B   240
#define UI_TEXT_SECONDARY_R 130
#define UI_TEXT_SECONDARY_G 135
#define UI_TEXT_SECONDARY_B 150
#define UI_TEXT_MUTED_R     80
#define UI_TEXT_MUTED_G     85
#define UI_TEXT_MUTED_B     95

#define UI_TAB_INDICATOR_H 3

/* Platform-specific button labels */
#include "jbn/platform.h"

#ifdef JBN_PLATFORM_PS5
#define BTN_CONFIRM    "[X]"
#define BTN_BACK       "[O]"
#define BTN_REFRESH    "[Triangle]"
#define BTN_SECONDARY  "[Square]"
#define BTN_TABS       "[L1/R1]"
#define BTN_SCROLL     "[D-pad]"
#else
#define BTN_CONFIRM    "[Enter]"
#define BTN_BACK       "[Esc]"
#define BTN_REFRESH    "[R]"
#define BTN_SECONDARY  "[Space]"
#define BTN_TABS       "[Left/Right]"
#define BTN_SCROLL     "[Arrows]"
#endif

#endif
