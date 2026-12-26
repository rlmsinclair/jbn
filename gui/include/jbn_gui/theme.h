#ifndef JBN_GUI_THEME_H
#define JBN_GUI_THEME_H

#define UI_W           1920
#define UI_H           1080
#define UI_TAB_Y       8
#define UI_TAB_H       44
#define UI_X           60
#define UI_Y           70
#define UI_LH          36
#define UI_GAP         12
#define UI_NAV_Y       1030
#define UI_VISIBLE     ((UI_NAV_Y - 10 - UI_Y) / UI_LH)

#define UI_BG_R        20
#define UI_BG_G        20
#define UI_BG_B        30

#define UI_TAB_ACT_R   60
#define UI_TAB_ACT_G   60
#define UI_TAB_ACT_B   90
#define UI_TAB_INACT_R 40
#define UI_TAB_INACT_G 40
#define UI_TAB_INACT_B 60

#define UI_SEL_R       40
#define UI_SEL_G       40
#define UI_SEL_B       70

#define UI_ACCENT_R    100
#define UI_ACCENT_G    200
#define UI_ACCENT_B    255

#define UI_OK_R        100
#define UI_OK_G        255
#define UI_OK_B        100

#define UI_ERR_R       255
#define UI_ERR_G       100
#define UI_ERR_B       100

#define UI_WARN_R      255
#define UI_WARN_G      200
#define UI_WARN_B      100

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
