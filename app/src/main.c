#include "jbn/ipc.h"
#include "jbn/config.h"
#include "jbn/platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef JBN_PLATFORM_HAS_POSIX
#include <unistd.h>
#endif

#ifdef JBN_HAS_SDL
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#endif

/*
 * JBN Companion App.
 *
 * Homebrew application installed on PS5 home screen via ShadowMount+.
 * Provides game browser, module manager, diagnostics, and settings.
 * All data comes from jbn-daemon via IPC — this app does no networking.
 */

typedef enum jbn_app_screen {
    JBN_SCREEN_HOME,
    JBN_SCREEN_BROWSER,
    JBN_SCREEN_MODULES,
    JBN_SCREEN_DIAGNOSTICS,
    JBN_SCREEN_SETTINGS,
    JBN_SCREEN_COUNT,
} jbn_app_screen_t;

typedef struct jbn_app {
    jbn_ipc_client_t  *ipc;
    jbn_app_screen_t   current_screen;
    int                running;
    int                selected_item;

    /* Cached status from daemon */
    int    dht_nodes;
    char   nat_type[32];
    char   version[16];

#ifdef JBN_HAS_SDL
    SDL_Window   *window;
    SDL_Renderer *renderer;
    TTF_Font     *font;
    TTF_Font     *font_small;
#endif
} jbn_app_t;

static jbn_app_t app;

static int app_connect_daemon(void)
{
    char ipc_path[512];
    jbn_config_path(ipc_path, sizeof(ipc_path), JBN_IPC_SOCK_NAME);
    app.ipc = jbn_ipc_client_create(ipc_path);
    if (!app.ipc)
        return -1;

    if (jbn_ipc_client_connect(app.ipc) != 0) {
        jbn_ipc_client_destroy(app.ipc);
        app.ipc = NULL;
        return -1;
    }

    return 0;
}

static int app_request_status(void)
{
    if (!app.ipc)
        return -1;

    jbn_ipc_client_send(app.ipc, 1, "{\"cmd\":\"status\",\"seq\":1}");

    /* Poll for response */
    for (int i = 0; i < 50; i++) {
        jbn_ipc_msg_t msg;
        if (jbn_ipc_client_recv(app.ipc, &msg) > 0) {
            /* TODO: Parse JSON response and update cached status */
            jbn_ipc_msg_free(&msg);
            return 0;
        }
#ifdef JBN_PLATFORM_WINDOWS
        Sleep(10);
#else
        usleep(10000);
#endif
    }

    return -1;
}

#ifdef JBN_HAS_SDL

static int app_init_sdl(void)
{
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) < 0) {
        fprintf(stderr, "[jbn-app] SDL_Init failed: %s\n", SDL_GetError());
        return -1;
    }

    if (TTF_Init() < 0) {
        fprintf(stderr, "[jbn-app] TTF_Init failed: %s\n", TTF_GetError());
        SDL_Quit();
        return -1;
    }

    app.window = SDL_CreateWindow("JBN",
                                  SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                  1920, 1080,
                                  SDL_WINDOW_SHOWN);
    if (!app.window) {
        fprintf(stderr, "[jbn-app] Window creation failed: %s\n", SDL_GetError());
        TTF_Quit();
        SDL_Quit();
        return -1;
    }

    app.renderer = SDL_CreateRenderer(app.window, -1,
                                      SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!app.renderer) {
        SDL_DestroyWindow(app.window);
        TTF_Quit();
        SDL_Quit();
        return -1;
    }

    app.font = TTF_OpenFont("/data/jbn/assets/fonts/default.ttf", 28);
    app.font_small = TTF_OpenFont("/data/jbn/assets/fonts/default.ttf", 20);

    return 0;
}

static void app_render_text(const char *text, int x, int y, TTF_Font *font,
                            uint8_t r, uint8_t g, uint8_t b)
{
    if (!font || !text || !text[0])
        return;

    SDL_Color color = {r, g, b, 255};
    SDL_Surface *surface = TTF_RenderText_Blended(font, text, color);
    if (!surface)
        return;

    SDL_Texture *texture = SDL_CreateTextureFromSurface(app.renderer, surface);
    if (texture) {
        SDL_Rect dst = {x, y, surface->w, surface->h};
        SDL_RenderCopy(app.renderer, texture, NULL, &dst);
        SDL_DestroyTexture(texture);
    }
    SDL_FreeSurface(surface);
}

static void app_render_home(void)
{
    app_render_text("JBN - Jailbreak Network", 60, 40, app.font, 255, 255, 255);

    char buf[128];

    snprintf(buf, sizeof(buf), "DHT Nodes: %d", app.dht_nodes);
    app_render_text(buf, 60, 120, app.font_small, 200, 200, 200);

    snprintf(buf, sizeof(buf), "NAT Type: %s", app.nat_type);
    app_render_text(buf, 60, 160, app.font_small, 200, 200, 200);

    snprintf(buf, sizeof(buf), "Version: %s", JBN_VERSION_STRING);
    app_render_text(buf, 60, 200, app.font_small, 150, 150, 150);

    /* Navigation hints */
    app_render_text("[X] Game Browser  [O] Diagnostics  [Triangle] Settings",
                    60, 980, app.font_small, 128, 128, 128);
}

static void app_render_browser(void)
{
    app_render_text("Game Browser", 60, 40, app.font, 255, 255, 255);
    app_render_text("No game modules installed", 60, 120, app.font_small, 150, 150, 150);
    app_render_text("[Circle] Back", 60, 980, app.font_small, 128, 128, 128);
}

static void app_render_diagnostics(void)
{
    app_render_text("Diagnostics", 60, 40, app.font, 255, 255, 255);

    char buf[128];

    snprintf(buf, sizeof(buf), "DHT Nodes: %d", app.dht_nodes);
    app_render_text(buf, 60, 120, app.font_small, 200, 200, 200);

    snprintf(buf, sizeof(buf), "NAT Type: %s", app.nat_type);
    app_render_text(buf, 60, 160, app.font_small, 200, 200, 200);

    app_render_text("Daemon: connected", 60, 200, app.font_small, 100, 255, 100);

    app_render_text("[Circle] Back", 60, 980, app.font_small, 128, 128, 128);
}

static void app_render_settings(void)
{
    app_render_text("Settings", 60, 40, app.font, 255, 255, 255);

    const char *items[] = {
        "DHT Port: 6881",
        "P2P Port: 6882",
        "NAT Port: 6883",
        "Auto-inject: ON",
        "Relay: OFF",
    };

    for (int i = 0; i < 5; i++) {
        uint8_t r = (i == app.selected_item) ? 255 : 180;
        uint8_t g = (i == app.selected_item) ? 255 : 180;
        uint8_t b = (i == app.selected_item) ? 255 : 180;
        app_render_text(items[i], 80, 120 + i * 50, app.font_small, r, g, b);

        if (i == app.selected_item) {
            app_render_text(">", 60, 120 + i * 50, app.font_small, 255, 255, 255);
        }
    }

    app_render_text("[Circle] Back", 60, 980, app.font_small, 128, 128, 128);
}

static void app_render(void)
{
    SDL_SetRenderDrawColor(app.renderer, 20, 20, 30, 255);
    SDL_RenderClear(app.renderer);

    switch (app.current_screen) {
    case JBN_SCREEN_HOME:        app_render_home(); break;
    case JBN_SCREEN_BROWSER:     app_render_browser(); break;
    case JBN_SCREEN_DIAGNOSTICS: app_render_diagnostics(); break;
    case JBN_SCREEN_SETTINGS:    app_render_settings(); break;
    default: break;
    }

    SDL_RenderPresent(app.renderer);
}

static void app_handle_input(void)
{
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_QUIT) {
            app.running = 0;
            return;
        }

        if (event.type == SDL_CONTROLLERBUTTONDOWN) {
            switch (event.cbutton.button) {
            case SDL_CONTROLLER_BUTTON_A: /* Cross */
                if (app.current_screen == JBN_SCREEN_HOME)
                    app.current_screen = JBN_SCREEN_BROWSER;
                break;

            case SDL_CONTROLLER_BUTTON_B: /* Circle */
                if (app.current_screen != JBN_SCREEN_HOME)
                    app.current_screen = JBN_SCREEN_HOME;
                else
                    app.running = 0;
                break;

            case SDL_CONTROLLER_BUTTON_Y: /* Triangle */
                if (app.current_screen == JBN_SCREEN_HOME)
                    app.current_screen = JBN_SCREEN_SETTINGS;
                break;

            case SDL_CONTROLLER_BUTTON_X: /* Square */
                if (app.current_screen == JBN_SCREEN_HOME)
                    app.current_screen = JBN_SCREEN_DIAGNOSTICS;
                break;

            case SDL_CONTROLLER_BUTTON_DPAD_UP:
                if (app.selected_item > 0)
                    app.selected_item--;
                break;

            case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
                app.selected_item++;
                break;
            }
        }
    }
}

static void app_cleanup_sdl(void)
{
    if (app.font_small) TTF_CloseFont(app.font_small);
    if (app.font) TTF_CloseFont(app.font);
    if (app.renderer) SDL_DestroyRenderer(app.renderer);
    if (app.window) SDL_DestroyWindow(app.window);
    TTF_Quit();
    SDL_Quit();
}

#endif /* JBN_HAS_SDL */

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    memset(&app, 0, sizeof(app));
    app.running = 1;
    snprintf(app.nat_type, sizeof(app.nat_type), "unknown");

    fprintf(stderr, "[jbn-app] Starting v%s\n", JBN_VERSION_STRING);

    if (app_connect_daemon() == 0) {
        fprintf(stderr, "[jbn-app] Connected to daemon\n");
        app_request_status();
    } else {
        fprintf(stderr, "[jbn-app] Daemon not running\n");
    }

#ifdef JBN_HAS_SDL
    if (app_init_sdl() != 0) {
        fprintf(stderr, "[jbn-app] SDL init failed, running headless\n");
        goto cleanup;
    }

    while (app.running) {
        app_handle_input();
        app_render();

        /* Periodically refresh status */
        static int frame = 0;
        if (++frame % 300 == 0)
            app_request_status();
    }

    app_cleanup_sdl();
cleanup:
#else
    fprintf(stderr, "[jbn-app] Built without SDL, no UI available\n");
#endif

    if (app.ipc)
        jbn_ipc_client_destroy(app.ipc);

    return 0;
}
