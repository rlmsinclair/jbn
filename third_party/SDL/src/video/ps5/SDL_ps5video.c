/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2023 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/
#include "../../SDL_internal.h"

#if SDL_VIDEO_DRIVER_PS5

#include "SDL_video.h"
#include "SDL_mouse.h"
#include "../SDL_sysvideo.h"
#include "../SDL_pixels_c.h"
#include "../../events/SDL_events_c.h"

#include "SDL_ps5video.h"
#include "SDL_hints.h"

#define PS5VID_DRIVER_NAME "ps5"
#define PS5_DISPLAY_WIDTH  1920
#define PS5_DISPLAY_HEIGHT 1080

/* ------------------------------------------------------------------ */
/* Bootstrap probe and device creation                                 */
/* ------------------------------------------------------------------ */

static int PS5_Available(void)
{
#ifdef __PROSPERO__
    return 1;
#else
    const char *envr = SDL_GetHint(SDL_HINT_VIDEODRIVER);
    if (envr && SDL_strcmp(envr, PS5VID_DRIVER_NAME) == 0) {
        return 1;
    }
    return 0;
#endif
}

static void PS5_DeleteDevice(SDL_VideoDevice *device)
{
    if (device) {
        SDL_free(device->driverdata);
        SDL_free(device);
    }
}

static SDL_VideoDevice *PS5_CreateDevice(void)
{
    SDL_VideoDevice *device;
    SDL_PS5_VideoData *data;

    if (!PS5_Available()) {
        return NULL;
    }

    device = (SDL_VideoDevice *)SDL_calloc(1, sizeof(SDL_VideoDevice));
    if (device == NULL) {
        SDL_OutOfMemory();
        return NULL;
    }

    data = (SDL_PS5_VideoData *)SDL_calloc(1, sizeof(SDL_PS5_VideoData));
    if (data == NULL) {
        SDL_OutOfMemory();
        SDL_free(device);
        return NULL;
    }
    device->driverdata = data;

    /* Core functions */
    device->VideoInit = PS5_VideoInit;
    device->VideoQuit = PS5_VideoQuit;
    device->SetDisplayMode = PS5_SetDisplayMode;
    device->CreateSDLWindow = PS5_CreateWindow;
    device->DestroyWindow = PS5_DestroyWindow;
    device->PumpEvents = PS5_PumpEvents;

    /* OpenGL ES via EGL */
#if SDL_VIDEO_OPENGL_EGL
    device->GL_LoadLibrary = PS5_GLES_LoadLibrary;
    device->GL_GetProcAddress = PS5_GLES_GetProcAddress;
    device->GL_UnloadLibrary = PS5_GLES_UnloadLibrary;
    device->GL_CreateContext = PS5_GLES_CreateContext;
    device->GL_MakeCurrent = PS5_GLES_MakeCurrent;
    device->GL_SetSwapInterval = PS5_GLES_SetSwapInterval;
    device->GL_GetSwapInterval = PS5_GLES_GetSwapInterval;
    device->GL_SwapWindow = PS5_GLES_SwapWindow;
    device->GL_DeleteContext = PS5_GLES_DeleteContext;
#endif

    device->free = PS5_DeleteDevice;

    return device;
}

VideoBootStrap PS5_bootstrap = {
    PS5VID_DRIVER_NAME, "PS5 Video Driver",
    PS5_CreateDevice
};

/* ------------------------------------------------------------------ */
/* Video init / quit                                                   */
/* ------------------------------------------------------------------ */

int PS5_VideoInit(_THIS)
{
    SDL_VideoDisplay display;
    SDL_DisplayMode mode;
    SDL_PS5_VideoData *data = (SDL_PS5_VideoData *)_this->driverdata;

    /* Set up the native window that EGL will use */
    data->native_window.id = 0;
    data->native_window.width = PS5_DISPLAY_WIDTH;
    data->native_window.height = PS5_DISPLAY_HEIGHT;

    /* Single fullscreen display mode */
    SDL_zero(mode);
    mode.format = SDL_PIXELFORMAT_ABGR8888;
    mode.w = PS5_DISPLAY_WIDTH;
    mode.h = PS5_DISPLAY_HEIGHT;
    mode.refresh_rate = 60;
    mode.driverdata = NULL;

    SDL_zero(display);
    display.desktop_mode = mode;
    display.current_mode = mode;
    display.driverdata = NULL;
    SDL_AddVideoDisplay(&display, SDL_FALSE);

    return 0;
}

int PS5_SetDisplayMode(_THIS, SDL_VideoDisplay *display, SDL_DisplayMode *mode)
{
    return 0;
}

void PS5_VideoQuit(_THIS)
{
#if SDL_VIDEO_OPENGL_EGL
    SDL_EGL_UnloadLibrary(_this);
#endif
}

/* ------------------------------------------------------------------ */
/* Window management                                                   */
/* ------------------------------------------------------------------ */

int PS5_CreateWindow(_THIS, SDL_Window *window)
{
    SDL_PS5_VideoData *viddata = (SDL_PS5_VideoData *)_this->driverdata;
    SDL_PS5_WindowData *wdata;

    wdata = (SDL_PS5_WindowData *)SDL_calloc(1, sizeof(SDL_PS5_WindowData));
    if (wdata == NULL) {
        return SDL_OutOfMemory();
    }
    window->driverdata = wdata;

    /* Force fullscreen at native resolution */
    window->w = PS5_DISPLAY_WIDTH;
    window->h = PS5_DISPLAY_HEIGHT;
    window->flags |= SDL_WINDOW_FULLSCREEN;

    /* Create EGL surface for this window */
#if SDL_VIDEO_OPENGL_EGL
    if (window->flags & SDL_WINDOW_OPENGL) {
        wdata->egl_surface = SDL_EGL_CreateSurface(
            _this, (NativeWindowType)&viddata->native_window);
        if (wdata->egl_surface == EGL_NO_SURFACE) {
            SDL_free(wdata);
            window->driverdata = NULL;
            return SDL_SetError("PS5: Could not create EGL window surface");
        }
    }
#endif

    /* Give this window input focus */
    SDL_SetKeyboardFocus(window);

    return 0;
}

void PS5_DestroyWindow(_THIS, SDL_Window *window)
{
    SDL_PS5_WindowData *wdata = (SDL_PS5_WindowData *)window->driverdata;
    if (wdata) {
#if SDL_VIDEO_OPENGL_EGL
        SDL_EGL_DestroySurface(_this, wdata->egl_surface);
#endif
        SDL_free(wdata);
        window->driverdata = NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Event pump (no-op for now; joystick handled separately)             */
/* ------------------------------------------------------------------ */

void PS5_PumpEvents(_THIS)
{
    /* Nothing to do -- input is polled through the joystick subsystem */
}

/* ------------------------------------------------------------------ */
/* OpenGL ES / EGL functions                                           */
/* ------------------------------------------------------------------ */

#if SDL_VIDEO_OPENGL_EGL

int PS5_GLES_LoadLibrary(_THIS, const char *path)
{
    /* Load the EGL library. On PS5 the GLES implementation lives in
       libSceGLSlimVSH.so which provides both EGL and GLES2 entry points. */
    if (path == NULL) {
        path = "libSceGLSlimVSH.so";
    }
    return SDL_EGL_LoadLibrary(_this, path, (NativeDisplayType)0, 0);
}

void *PS5_GLES_GetProcAddress(_THIS, const char *proc)
{
    return SDL_EGL_GetProcAddress(_this, proc);
}

void PS5_GLES_UnloadLibrary(_THIS)
{
    SDL_EGL_UnloadLibrary(_this);
}

SDL_GLContext PS5_GLES_CreateContext(_THIS, SDL_Window *window)
{
    SDL_PS5_WindowData *wdata = (SDL_PS5_WindowData *)window->driverdata;
    return SDL_EGL_CreateContext(_this, wdata->egl_surface);
}

int PS5_GLES_MakeCurrent(_THIS, SDL_Window *window, SDL_GLContext context)
{
    if (window && context) {
        SDL_PS5_WindowData *wdata = (SDL_PS5_WindowData *)window->driverdata;
        return SDL_EGL_MakeCurrent(_this, wdata->egl_surface, context);
    }
    return SDL_EGL_MakeCurrent(_this, EGL_NO_SURFACE, NULL);
}

int PS5_GLES_SetSwapInterval(_THIS, int interval)
{
    return SDL_EGL_SetSwapInterval(_this, interval);
}

int PS5_GLES_GetSwapInterval(_THIS)
{
    return SDL_EGL_GetSwapInterval(_this);
}

int PS5_GLES_SwapWindow(_THIS, SDL_Window *window)
{
    SDL_PS5_WindowData *wdata = (SDL_PS5_WindowData *)window->driverdata;
    return SDL_EGL_SwapBuffers(_this, wdata->egl_surface);
}

void PS5_GLES_DeleteContext(_THIS, SDL_GLContext context)
{
    SDL_EGL_DeleteContext(_this, context);
}

#endif /* SDL_VIDEO_OPENGL_EGL */

#endif /* SDL_VIDEO_DRIVER_PS5 */

/* vi: set ts=4 sw=4 expandtab: */
