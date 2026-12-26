#include "jbn_gui/gui.h"
#include "jbn_gui/input.h"
#include "jbn_gui/screens.h"
#include "jbn_gui/ipc_client.h"
#include "jbn_gui/theme.h"

#include <string.h>

static void clamp_val(int *val, int lo, int hi)
{
    if (*val < lo) *val = lo;
    if (*val > hi) *val = hi;
}

static int max_items_for_screen(jbn_app_t *app)
{
    switch (app->screen) {
    case JBN_SCREEN_HOME:        return home_max(app);
    case JBN_SCREEN_BROWSER:     return browser_max(app);
    case JBN_SCREEN_MODULES:     return modules_max(app);
    case JBN_SCREEN_DIAGNOSTICS: {
        int max_scroll = app->diag_total_lines - (int)UI_VISIBLE;
        return max_scroll > 0 ? max_scroll : 0;
    }
    case JBN_SCREEN_SETTINGS:    return settings_max();
    default: return 0;
    }
}

static void switch_screen(jbn_app_t *app, int delta)
{
    int s = (int)app->screen + delta;
    if (s < 0) s = JBN_SCREEN_COUNT - 1;
    if (s >= JBN_SCREEN_COUNT) s = 0;
    app->screen = (jbn_app_screen_t)s;
    app->cursor[app->screen] = 0;

    if (app->screen != JBN_SCREEN_BROWSER)
        app->browser_mode = BROWSER_GAMES;

    gui_refresh_data(app);
}

static void handle_up(jbn_app_t *app)
{
    int *c = &app->cursor[app->screen];
    if (*c > 0) (*c)--;
}

static void handle_down(jbn_app_t *app)
{
    int *c = &app->cursor[app->screen];
    int mx = max_items_for_screen(app);
    if (mx > 0 && *c < mx - 1) (*c)++;
}

static void handle_confirm(jbn_app_t *app)
{
    int sel = app->cursor[app->screen];

    switch (app->screen) {
    case JBN_SCREEN_HOME: {
        int idx = 0;
        if (app->in_room) {
            if (sel == idx) { gui_action_leave_room(app); return; }
            idx++;
        }
        if (app->in_room && app->is_host && app->peer_count > 0) {
            if (sel == idx) {
                char extra[64];
                snprintf(extra, sizeof(extra), "\"peer_id\":\"%s\"", app->peers[0].id_hex);
                json_t *r = gui_ipc_request(app, "kick", extra);
                if (r) json_decref(r);
                gui_refresh_data(app);
                return;
            }
            idx++;
        }
        if (sel == idx) {
            app->screen = JBN_SCREEN_BROWSER;
            app->cursor[JBN_SCREEN_BROWSER] = 0;
            app->browser_mode = BROWSER_GAMES;
            gui_refresh_data(app);
            return;
        }
        idx++;
        if (sel == idx) {
            app->screen = JBN_SCREEN_MODULES;
            app->cursor[JBN_SCREEN_MODULES] = 0;
            gui_scan_modules(app);
            return;
        }
        idx++;
        if (sel == idx) {
            app->screen = JBN_SCREEN_DIAGNOSTICS;
            app->cursor[JBN_SCREEN_DIAGNOSTICS] = 0;
            gui_refresh_data(app);
            return;
        }
        break;
    }
    case JBN_SCREEN_BROWSER:
        if (app->browser_mode == BROWSER_GAMES) {
            if (sel >= 0 && sel < app->game_count) {
                app->browser_game_idx = sel;
                app->browser_mode = BROWSER_ROOMS;
                app->cursor[JBN_SCREEN_BROWSER] = 0;
                app->room_count = 0;
                app->rooms_searching = 0;
                gui_fetch_rooms(app, app->games[sel].title_id);
            }
        } else {
            if (sel >= 0 && sel < app->room_count) {
                gui_action_join_room(app, &app->rooms[sel]);
                if (app->in_room) {
                    app->screen = JBN_SCREEN_HOME;
                    app->cursor[JBN_SCREEN_HOME] = 0;
                }
            }
        }
        break;

    case JBN_SCREEN_MODULES:
        if (sel >= 0 && sel < app->module_count &&
            app->modules[sel].update_avail) {
            char extra[128];
            snprintf(extra, sizeof(extra),
                     "\"title_id\":\"%s\",\"version\":\"%s\"",
                     app->modules[sel].title_id,
                     app->modules[sel].update_ver);
            json_t *r = gui_ipc_request(app, "modules_install", extra);
            if (r) json_decref(r);
        }
        break;

    case JBN_SCREEN_SETTINGS:
        handle_settings_action(app);
        break;

    default:
        break;
    }
}

static void handle_back(jbn_app_t *app)
{
    switch (app->screen) {
    case JBN_SCREEN_HOME:
        app->running = 0;
        break;
    case JBN_SCREEN_BROWSER:
        if (app->browser_mode == BROWSER_ROOMS) {
            app->browser_mode = BROWSER_GAMES;
            app->cursor[JBN_SCREEN_BROWSER] = app->browser_game_idx;
        } else {
            app->screen = JBN_SCREEN_HOME;
            app->cursor[JBN_SCREEN_HOME] = 0;
        }
        break;
    default:
        app->screen = JBN_SCREEN_HOME;
        app->cursor[JBN_SCREEN_HOME] = 0;
        break;
    }
}

static void handle_refresh(jbn_app_t *app)
{
    gui_refresh_data(app);

    if (app->screen == JBN_SCREEN_MODULES) {
        for (int i = 0; i < app->module_count; i++) {
            char extra[64];
            snprintf(extra, sizeof(extra), "\"title_id\":\"%s\"",
                     app->modules[i].title_id);
            json_t *r = gui_ipc_request(app, "modules_search", extra);
            if (r) {
                json_t *ver = json_object_get(r, "latest_version");
                if (json_is_string(ver)) {
                    const char *lv = json_string_value(ver);
                    if (strcmp(lv, app->modules[i].version) != 0) {
                        app->modules[i].update_avail = 1;
                        snprintf(app->modules[i].update_ver,
                                 sizeof(app->modules[i].update_ver),
                                 "%s", lv);
                    }
                }
                json_decref(r);
            }
        }
    }
}

static void handle_secondary(jbn_app_t *app)
{
    if (app->screen == JBN_SCREEN_BROWSER &&
        app->browser_mode == BROWSER_ROOMS &&
        app->browser_game_idx >= 0 &&
        app->browser_game_idx < app->game_count) {
        gui_action_create_room(app,
            app->games[app->browser_game_idx].title_id, 4);
        if (app->in_room) {
            app->screen = JBN_SCREEN_HOME;
            app->cursor[JBN_SCREEN_HOME] = 0;
        }
    } else if (app->screen == JBN_SCREEN_MODULES) {
        int sel = app->cursor[JBN_SCREEN_MODULES];
        if (sel >= 0 && sel < app->module_count) {
            char extra[64];
            snprintf(extra, sizeof(extra), "\"title_id\":\"%s\"",
                     app->modules[sel].title_id);
            json_t *r = gui_ipc_request(app, "module_remove", extra);
            if (r) json_decref(r);
            gui_scan_modules(app);
            clamp_val(&app->cursor[JBN_SCREEN_MODULES], 0,
                      app->module_count > 0 ? app->module_count - 1 : 0);
        }
    }
}

static gui_action_t map_controller_button(uint8_t button)
{
    switch (button) {
    case SDL_CONTROLLER_BUTTON_A:              return GUI_ACTION_CONFIRM;
    case SDL_CONTROLLER_BUTTON_B:              return GUI_ACTION_BACK;
    case SDL_CONTROLLER_BUTTON_Y:              return GUI_ACTION_REFRESH;
    case SDL_CONTROLLER_BUTTON_X:              return GUI_ACTION_SECONDARY;
    case SDL_CONTROLLER_BUTTON_DPAD_UP:        return GUI_ACTION_UP;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:      return GUI_ACTION_DOWN;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:   return GUI_ACTION_LEFT;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:  return GUI_ACTION_RIGHT;
    default: return GUI_ACTION_NONE;
    }
}

static gui_action_t map_key(SDL_Keycode sym)
{
    switch (sym) {
    case SDLK_RETURN:    return GUI_ACTION_CONFIRM;
    case SDLK_ESCAPE:
    case SDLK_BACKSPACE: return GUI_ACTION_BACK;
    case SDLK_r:         return GUI_ACTION_REFRESH;
    case SDLK_SPACE:     return GUI_ACTION_SECONDARY;
    case SDLK_UP:        return GUI_ACTION_UP;
    case SDLK_DOWN:      return GUI_ACTION_DOWN;
    case SDLK_LEFT:      return GUI_ACTION_LEFT;
    case SDLK_RIGHT:     return GUI_ACTION_RIGHT;
    case SDLK_q:         return GUI_ACTION_QUIT;
    default: return GUI_ACTION_NONE;
    }
}

static void dispatch_action(jbn_app_t *app, gui_action_t action)
{
    switch (action) {
    case GUI_ACTION_UP:        handle_up(app);           break;
    case GUI_ACTION_DOWN:      handle_down(app);         break;
    case GUI_ACTION_LEFT:      switch_screen(app, -1);   break;
    case GUI_ACTION_RIGHT:     switch_screen(app, 1);    break;
    case GUI_ACTION_CONFIRM:   handle_confirm(app);      break;
    case GUI_ACTION_BACK:      handle_back(app);         break;
    case GUI_ACTION_REFRESH:   handle_refresh(app);      break;
    case GUI_ACTION_SECONDARY: handle_secondary(app);    break;
    case GUI_ACTION_QUIT:      app->running = 0;         break;
    default: break;
    }
}

void gui_handle_input(jbn_app_t *app)
{
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        gui_action_t action = GUI_ACTION_NONE;

        switch (ev.type) {
        case SDL_QUIT:
            app->running = 0;
            return;

        case SDL_CONTROLLERDEVICEADDED:
            if (!app->controller)
                app->controller = SDL_GameControllerOpen(ev.cdevice.which);
            break;

        case SDL_CONTROLLERDEVICEREMOVED:
            if (app->controller) {
                SDL_GameControllerClose(app->controller);
                app->controller = NULL;
            }
            break;

        case SDL_CONTROLLERBUTTONDOWN:
            action = map_controller_button(ev.cbutton.button);
            break;

        case SDL_KEYDOWN:
            action = map_key(ev.key.keysym.sym);
            break;

        case SDL_MOUSEBUTTONDOWN:
            if (ev.button.button == SDL_BUTTON_LEFT) {
                int mx = ev.button.x;
                int my = ev.button.y;
                if (my < UI_TAB_H) {
                    /* Click in tab bar: switch to clicked tab */
                    int tw = UI_W / JBN_SCREEN_COUNT;
                    int tab = mx / tw;
                    if (tab >= 0 && tab < JBN_SCREEN_COUNT &&
                        tab != (int)app->screen) {
                        app->screen = (jbn_app_screen_t)tab;
                        app->cursor[app->screen] = 0;
                        if (app->screen != JBN_SCREEN_BROWSER)
                            app->browser_mode = BROWSER_GAMES;
                        gui_refresh_data(app);
                    }
                }
                /* Clicks elsewhere (list items, nav bar) are ignored for now */
            }
            break;

        case SDL_MOUSEWHEEL:
            if (ev.wheel.y > 0)
                action = GUI_ACTION_UP;
            else if (ev.wheel.y < 0)
                action = GUI_ACTION_DOWN;
            break;
        }

        if (action != GUI_ACTION_NONE)
            dispatch_action(app, action);
    }

    int mx = max_items_for_screen(app);
    if (mx > 0)
        clamp_val(&app->cursor[app->screen], 0, mx - 1);
    else
        app->cursor[app->screen] = 0;
}
