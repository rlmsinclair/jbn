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

#ifndef SDL_ps5video_h_
#define SDL_ps5video_h_

#include "../../SDL_internal.h"
#include "../SDL_sysvideo.h"

#if SDL_VIDEO_OPENGL_EGL
#include "../SDL_egl_c.h"
#endif

/* SceWindow is defined in the SDK's EGL/eglplatform.h when __PROSPERO__ is set.
   Include it here rather than duplicating the definition. */
#include <EGL/eglplatform.h>

/* Internal driver data attached to SDL_VideoDevice->driverdata */
typedef struct SDL_PS5_VideoData {
    SceWindow native_window;
    int egl_initialized;
} SDL_PS5_VideoData;

/* Internal per-window data attached to SDL_Window->driverdata */
typedef struct SDL_PS5_WindowData {
#if SDL_VIDEO_OPENGL_EGL
    EGLSurface egl_surface;
#endif
} SDL_PS5_WindowData;

/* Video driver functions */
extern int PS5_VideoInit(_THIS);
extern void PS5_VideoQuit(_THIS);
extern int PS5_SetDisplayMode(_THIS, SDL_VideoDisplay *display, SDL_DisplayMode *mode);
extern int PS5_CreateWindow(_THIS, SDL_Window *window);
extern void PS5_DestroyWindow(_THIS, SDL_Window *window);
extern void PS5_PumpEvents(_THIS);

/* OpenGL ES functions via EGL */
#if SDL_VIDEO_OPENGL_EGL
extern int PS5_GLES_LoadLibrary(_THIS, const char *path);
extern void *PS5_GLES_GetProcAddress(_THIS, const char *proc);
extern void PS5_GLES_UnloadLibrary(_THIS);
extern SDL_GLContext PS5_GLES_CreateContext(_THIS, SDL_Window *window);
extern int PS5_GLES_MakeCurrent(_THIS, SDL_Window *window, SDL_GLContext context);
extern int PS5_GLES_SetSwapInterval(_THIS, int interval);
extern int PS5_GLES_GetSwapInterval(_THIS);
extern int PS5_GLES_SwapWindow(_THIS, SDL_Window *window);
extern void PS5_GLES_DeleteContext(_THIS, SDL_GLContext context);
#endif

/* Bootstrap */
extern VideoBootStrap PS5_bootstrap;

#endif /* SDL_ps5video_h_ */

/* vi: set ts=4 sw=4 expandtab: */
