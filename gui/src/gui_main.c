#include "jbn_gui/gui.h"
#include "jbn_gui/screens.h"
#include "jbn_gui/render.h"
#include "jbn_gui/input.h"
#include "jbn_gui/ipc_client.h"
#include "jbn_gui/font.h"
#include "jbn_gui/theme.h"

#include <stdio.h>
#include <string.h>

const char *screen_names[JBN_SCREEN_COUNT] = {
    "Home", "Browser", "Modules", "Diagnostics", "Settings"
};

static void app_render(jbn_app_t *app)
{
    SDL_SetRenderDrawColor(app->renderer, UI_BG_R, UI_BG_G, UI_BG_B, 255);
    SDL_RenderClear(app->renderer);

    render_tabs(app);

    switch (app->screen) {
    case JBN_SCREEN_HOME:        render_home(app);        break;
    case JBN_SCREEN_BROWSER:     render_browser(app);     break;
    case JBN_SCREEN_MODULES:     render_modules(app);     break;
    case JBN_SCREEN_DIAGNOSTICS: render_diagnostics(app); break;
    case JBN_SCREEN_SETTINGS:    render_settings(app);    break;
    default: break;
    }

    SDL_RenderPresent(app->renderer);
}

int gui_main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    jbn_app_t app;
    memset(&app, 0, sizeof(app));
    app.running = 1;
    app.seq     = 0;
    snprintf(app.nat_type, sizeof(app.nat_type), "unknown");

    fprintf(stderr, "[jbn-gui] Starting v%s\n", JBN_VERSION_STRING);

    gui_load_config(&app);
    gui_scan_modules(&app);

    if (gui_connect_daemon(&app) == 0) {
        fprintf(stderr, "[jbn-gui] Connected to daemon\n");
        gui_fetch_status(&app);
        gui_fetch_nat_info(&app);
        gui_fetch_peers(&app);
    } else {
        fprintf(stderr, "[jbn-gui] Daemon not running\n");
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) < 0) {
        fprintf(stderr, "[jbn-gui] SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    if (TTF_Init() < 0) {
        fprintf(stderr, "[jbn-gui] TTF_Init failed: %s\n", TTF_GetError());
        SDL_Quit();
        return 1;
    }

    uint32_t wflags = SDL_WINDOW_SHOWN;
#ifdef JBN_PLATFORM_PS5
    wflags |= SDL_WINDOW_FULLSCREEN;
#else
    wflags |= SDL_WINDOW_RESIZABLE;
#endif

    app.window = SDL_CreateWindow("JBN - Jailbreak Network",
                                  SDL_WINDOWPOS_CENTERED,
                                  SDL_WINDOWPOS_CENTERED,
                                  UI_W, UI_H, wflags);
    if (!app.window) {
        fprintf(stderr, "[jbn-gui] Window failed: %s\n", SDL_GetError());
        TTF_Quit(); SDL_Quit();
        return 1;
    }

    app.renderer = SDL_CreateRenderer(app.window, -1,
                                      SDL_RENDERER_ACCELERATED |
                                      SDL_RENDERER_PRESENTVSYNC);
    if (!app.renderer) {
        SDL_DestroyWindow(app.window);
        TTF_Quit(); SDL_Quit();
        return 1;
    }

    SDL_RenderSetLogicalSize(app.renderer, UI_W, UI_H);

    if (gui_font_init(&app.font, &app.font_small) != 0) {
        fprintf(stderr, "[jbn-gui] Font init failed\n");
        SDL_DestroyRenderer(app.renderer);
        SDL_DestroyWindow(app.window);
        TTF_Quit(); SDL_Quit();
        return 1;
    }

    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (SDL_IsGameController(i)) {
            app.controller = SDL_GameControllerOpen(i);
            if (app.controller) {
                fprintf(stderr, "[jbn-gui] Controller: %s\n",
                        SDL_GameControllerName(app.controller));
                break;
            }
        }
    }

    while (app.running) {
        gui_handle_input(&app);
        app_render(&app);

        if (++app.refresh_ctr >= APP_REFRESH_FRAMES) {
            app.refresh_ctr = 0;
            if (app.daemon_up)
                gui_refresh_data(&app);
        }

        if (!app.daemon_up) {
            if (++app.reconnect_ctr >= APP_RECONNECT_FRAMES) {
                app.reconnect_ctr = 0;
                if (gui_connect_daemon(&app) == 0) {
                    fprintf(stderr, "[jbn-gui] Reconnected to daemon\n");
                    gui_refresh_data(&app);
                }
            }
        }
    }

    if (app.controller) SDL_GameControllerClose(app.controller);
    gui_font_cleanup(app.font, app.font_small);
    SDL_DestroyRenderer(app.renderer);
    SDL_DestroyWindow(app.window);
    TTF_Quit();
    SDL_Quit();

    if (app.ipc)
        jbn_ipc_client_destroy(app.ipc);

    return 0;
}
