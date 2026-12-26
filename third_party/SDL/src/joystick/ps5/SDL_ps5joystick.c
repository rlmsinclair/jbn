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

#ifdef SDL_JOYSTICK_PS5

#include <stdint.h>
#include <string.h>

#include "SDL_joystick.h"
#include "SDL_events.h"
#include "../SDL_sysjoystick.h"
#include "../SDL_joystick_c.h"

/* ------------------------------------------------------------------ */
/* Minimal ScePad declarations (no SDK header available)               */
/* ------------------------------------------------------------------ */

typedef struct ScePadData {
    uint32_t buttons;
    uint8_t  lx;
    uint8_t  ly;
    uint8_t  rx;
    uint8_t  ry;
    uint8_t  l2;
    uint8_t  r2;
    uint8_t  padding[2];
} ScePadData;

/* ScePad functions - linked at runtime from libScePad.so */
extern int scePadInit(void);
extern int scePadOpen(int userId, int type, int index, void *param);
extern int scePadReadState(int handle, ScePadData *data);
extern int scePadClose(int handle);

/* ------------------------------------------------------------------ */
/* DualSense button bit definitions                                    */
/* ------------------------------------------------------------------ */

#define SCE_PAD_BUTTON_L3        0x00000002
#define SCE_PAD_BUTTON_R3        0x00000004
#define SCE_PAD_BUTTON_OPTIONS   0x00000008
#define SCE_PAD_BUTTON_UP        0x00000010
#define SCE_PAD_BUTTON_RIGHT     0x00000020
#define SCE_PAD_BUTTON_DOWN      0x00000040
#define SCE_PAD_BUTTON_LEFT      0x00000080
#define SCE_PAD_BUTTON_L2        0x00000100
#define SCE_PAD_BUTTON_R2        0x00000200
#define SCE_PAD_BUTTON_L1        0x00000400
#define SCE_PAD_BUTTON_R1        0x00000800
#define SCE_PAD_BUTTON_TRIANGLE  0x00001000
#define SCE_PAD_BUTTON_CIRCLE    0x00002000
#define SCE_PAD_BUTTON_CROSS     0x00004000
#define SCE_PAD_BUTTON_SQUARE    0x00008000
#define SCE_PAD_BUTTON_TOUCHPAD  0x00100000

/* Number of axes and buttons we report */
#define PS5_NUM_AXES    6   /* lx, ly, rx, ry, l2, r2 */
#define PS5_NUM_BUTTONS 16

/* ------------------------------------------------------------------ */
/* Per-joystick hardware data                                          */
/* ------------------------------------------------------------------ */

struct joystick_hwdata {
    int pad_handle;
    ScePadData prev_state;
};

/* Module-level state */
static int s_pad_handle = -1;
static SDL_bool s_pad_initialized = SDL_FALSE;

/* ------------------------------------------------------------------ */
/* Button mapping table: ScePad bit -> SDL button index                */
/* ------------------------------------------------------------------ */

static const struct {
    uint32_t sce_bit;
    int sdl_button;
} s_button_map[] = {
    { SCE_PAD_BUTTON_CROSS,    SDL_CONTROLLER_BUTTON_A },
    { SCE_PAD_BUTTON_CIRCLE,   SDL_CONTROLLER_BUTTON_B },
    { SCE_PAD_BUTTON_SQUARE,   SDL_CONTROLLER_BUTTON_X },
    { SCE_PAD_BUTTON_TRIANGLE, SDL_CONTROLLER_BUTTON_Y },
    { SCE_PAD_BUTTON_L1,       SDL_CONTROLLER_BUTTON_LEFTSHOULDER },
    { SCE_PAD_BUTTON_R1,       SDL_CONTROLLER_BUTTON_RIGHTSHOULDER },
    { SCE_PAD_BUTTON_L3,       SDL_CONTROLLER_BUTTON_LEFTSTICK },
    { SCE_PAD_BUTTON_R3,       SDL_CONTROLLER_BUTTON_RIGHTSTICK },
    { SCE_PAD_BUTTON_OPTIONS,  SDL_CONTROLLER_BUTTON_START },
    { SCE_PAD_BUTTON_TOUCHPAD, SDL_CONTROLLER_BUTTON_GUIDE },
    { SCE_PAD_BUTTON_UP,       SDL_CONTROLLER_BUTTON_DPAD_UP },
    { SCE_PAD_BUTTON_DOWN,     SDL_CONTROLLER_BUTTON_DPAD_DOWN },
    { SCE_PAD_BUTTON_LEFT,     SDL_CONTROLLER_BUTTON_DPAD_LEFT },
    { SCE_PAD_BUTTON_RIGHT,    SDL_CONTROLLER_BUTTON_DPAD_RIGHT },
    { SCE_PAD_BUTTON_L2,       14 },  /* digital L2 */
    { SCE_PAD_BUTTON_R2,       15 },  /* digital R2 */
};
#define NUM_BUTTON_MAPPINGS (sizeof(s_button_map) / sizeof(s_button_map[0]))

/* ------------------------------------------------------------------ */
/* SDL_JoystickDriver implementation                                   */
/* ------------------------------------------------------------------ */

static int PS5_JoystickInit(void)
{
    if (scePadInit() < 0) {
        return SDL_SetError("PS5: scePadInit failed");
    }
    /* userId 0xFF = any user, type 0 = standard, index 0, no extra param */
    s_pad_handle = scePadOpen(0xFF, 0, 0, NULL);
    if (s_pad_handle < 0) {
        return SDL_SetError("PS5: scePadOpen failed");
    }
    s_pad_initialized = SDL_TRUE;
    return 0;
}

static int PS5_JoystickGetCount(void)
{
    return s_pad_initialized ? 1 : 0;
}

static void PS5_JoystickDetect(void)
{
    /* Hot-plug is not supported in the payload environment */
}

static const char *PS5_JoystickGetDeviceName(int device_index)
{
    if (device_index == 0) {
        return "DualSense";
    }
    return NULL;
}

static const char *PS5_JoystickGetDevicePath(int device_index)
{
    return NULL;
}

static int PS5_JoystickGetDevicePlayerIndex(int device_index)
{
    return 0;
}

static void PS5_JoystickSetDevicePlayerIndex(int device_index, int player_index)
{
}

static SDL_JoystickGUID PS5_JoystickGetDeviceGUID(int device_index)
{
    SDL_JoystickGUID guid;
    /* Vendor 054C (Sony), Product 0CE6 (DualSense) */
    const Uint16 bus   = SDL_HARDWARE_BUS_USB;
    const Uint16 vendor  = 0x054C;
    const Uint16 product = 0x0CE6;
    const Uint16 version = 0x0001;
    SDL_zero(guid);
    /* Pack in SDL's GUID format: bus, 0, vendor, 0, product, 0, version, 0 */
    guid.data[0]  = (Uint8)(bus & 0xFF);
    guid.data[1]  = (Uint8)(bus >> 8);
    guid.data[4]  = (Uint8)(vendor & 0xFF);
    guid.data[5]  = (Uint8)(vendor >> 8);
    guid.data[8]  = (Uint8)(product & 0xFF);
    guid.data[9]  = (Uint8)(product >> 8);
    guid.data[12] = (Uint8)(version & 0xFF);
    guid.data[13] = (Uint8)(version >> 8);
    return guid;
}

static SDL_JoystickID PS5_JoystickGetDeviceInstanceID(int device_index)
{
    return (SDL_JoystickID)device_index;
}

static int PS5_JoystickOpen(SDL_Joystick *joystick, int device_index)
{
    struct joystick_hwdata *hwdata;

    if (device_index != 0) {
        return SDL_SetError("PS5: Invalid joystick index");
    }

    hwdata = (struct joystick_hwdata *)SDL_calloc(1, sizeof(*hwdata));
    if (hwdata == NULL) {
        return SDL_OutOfMemory();
    }
    hwdata->pad_handle = s_pad_handle;
    SDL_memset(&hwdata->prev_state, 0, sizeof(hwdata->prev_state));

    joystick->hwdata = hwdata;
    joystick->naxes = PS5_NUM_AXES;
    joystick->nbuttons = PS5_NUM_BUTTONS;
    joystick->nhats = 0;
    joystick->nballs = 0;

    return 0;
}

static int PS5_JoystickRumble(SDL_Joystick *joystick,
                              Uint16 low_frequency_rumble,
                              Uint16 high_frequency_rumble)
{
    return SDL_Unsupported();
}

static int PS5_JoystickRumbleTriggers(SDL_Joystick *joystick,
                                      Uint16 left_rumble,
                                      Uint16 right_rumble)
{
    return SDL_Unsupported();
}

static Uint32 PS5_JoystickGetCapabilities(SDL_Joystick *joystick)
{
    return 0;
}

static int PS5_JoystickSetLED(SDL_Joystick *joystick,
                              Uint8 red, Uint8 green, Uint8 blue)
{
    /* scePadSetLightBar could be called here but is not critical */
    return SDL_Unsupported();
}

static int PS5_JoystickSendEffect(SDL_Joystick *joystick,
                                  const void *data, int size)
{
    return SDL_Unsupported();
}

static int PS5_JoystickSetSensorsEnabled(SDL_Joystick *joystick,
                                         SDL_bool enabled)
{
    return SDL_Unsupported();
}

/* Convert 0-255 stick range to SDL -32768..32767 */
static Sint16 stick_to_axis(uint8_t val)
{
    int centered = (int)val - 128;
    if (centered < 0) {
        return (Sint16)(centered * 256);
    }
    return (Sint16)(centered * 257);
}

/* Convert 0-255 trigger range to SDL -32768..32767 (full pull = 32767) */
static Sint16 trigger_to_axis(uint8_t val)
{
    return (Sint16)((int)val * 257 - 32768);
}

static void PS5_JoystickUpdate(SDL_Joystick *joystick)
{
    struct joystick_hwdata *hwdata = joystick->hwdata;
    ScePadData state;
    size_t i;

    if (hwdata == NULL) {
        return;
    }

    SDL_memset(&state, 0, sizeof(state));
    if (scePadReadState(hwdata->pad_handle, &state) < 0) {
        return;
    }

    /* Axes */
    SDL_PrivateJoystickAxis(joystick, 0, stick_to_axis(state.lx));
    SDL_PrivateJoystickAxis(joystick, 1, stick_to_axis(state.ly));
    SDL_PrivateJoystickAxis(joystick, 2, stick_to_axis(state.rx));
    SDL_PrivateJoystickAxis(joystick, 3, stick_to_axis(state.ry));
    SDL_PrivateJoystickAxis(joystick, 4, trigger_to_axis(state.l2));
    SDL_PrivateJoystickAxis(joystick, 5, trigger_to_axis(state.r2));

    /* Buttons: compare against previous frame, send press/release events */
    for (i = 0; i < NUM_BUTTON_MAPPINGS; i++) {
        uint32_t bit = s_button_map[i].sce_bit;
        int btn = s_button_map[i].sdl_button;
        Uint8 cur  = (state.buttons & bit) ? SDL_PRESSED : SDL_RELEASED;
        Uint8 prev = (hwdata->prev_state.buttons & bit) ? SDL_PRESSED : SDL_RELEASED;
        if (cur != prev) {
            SDL_PrivateJoystickButton(joystick, (Uint8)btn, cur);
        }
    }

    hwdata->prev_state = state;
}

static void PS5_JoystickClose(SDL_Joystick *joystick)
{
    if (joystick->hwdata) {
        SDL_free(joystick->hwdata);
        joystick->hwdata = NULL;
    }
}

static void PS5_JoystickQuit(void)
{
    if (s_pad_initialized && s_pad_handle >= 0) {
        scePadClose(s_pad_handle);
        s_pad_handle = -1;
    }
    s_pad_initialized = SDL_FALSE;
}

static SDL_bool PS5_JoystickGetGamepadMapping(int device_index,
                                              SDL_GamepadMapping *out)
{
    return SDL_FALSE;
}

SDL_JoystickDriver SDL_PS5_JoystickDriver = {
    PS5_JoystickInit,
    PS5_JoystickGetCount,
    PS5_JoystickDetect,
    PS5_JoystickGetDeviceName,
    PS5_JoystickGetDevicePath,
    PS5_JoystickGetDevicePlayerIndex,
    PS5_JoystickSetDevicePlayerIndex,
    PS5_JoystickGetDeviceGUID,
    PS5_JoystickGetDeviceInstanceID,
    PS5_JoystickOpen,
    PS5_JoystickRumble,
    PS5_JoystickRumbleTriggers,
    PS5_JoystickGetCapabilities,
    PS5_JoystickSetLED,
    PS5_JoystickSendEffect,
    PS5_JoystickSetSensorsEnabled,
    PS5_JoystickUpdate,
    PS5_JoystickClose,
    PS5_JoystickQuit,
    PS5_JoystickGetGamepadMapping
};

#endif /* SDL_JOYSTICK_PS5 */

/* vi: set ts=4 sw=4 expandtab: */
