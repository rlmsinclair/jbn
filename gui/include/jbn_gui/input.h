#ifndef JBN_GUI_INPUT_H
#define JBN_GUI_INPUT_H

typedef enum gui_action {
    GUI_ACTION_NONE,
    GUI_ACTION_UP,
    GUI_ACTION_DOWN,
    GUI_ACTION_LEFT,
    GUI_ACTION_RIGHT,
    GUI_ACTION_CONFIRM,
    GUI_ACTION_BACK,
    GUI_ACTION_REFRESH,
    GUI_ACTION_SECONDARY,
    GUI_ACTION_QUIT,
} gui_action_t;

struct jbn_app;

void gui_handle_input(struct jbn_app *app);

#endif
