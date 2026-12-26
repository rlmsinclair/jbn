# PS5 platform support for SDL2
# Include this from the main CMakeLists.txt when building for PS5.
#
# Usage:
#   cmake -DPS5_BUILD=ON -DCMAKE_TOOLCHAIN_FILE=<ps5-toolchain> ...
#   or set __PROSPERO__ in your toolchain and this file is included automatically.

if(NOT PS5_BUILD)
    return()
endif()

message(STATUS "SDL2: Enabling PS5 platform backends")

# --- Video driver -----------------------------------------------------------
set(SDL_VIDEO_DRIVER_PS5 1)
set(SDL_VIDEO_OPENGL_EGL 1)
set(SDL_VIDEO_OPENGL_ES2 1)

set(PS5_VIDEO_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/video/ps5/SDL_ps5video.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/video/ps5/SDL_ps5video.h
)

# --- Joystick driver ---------------------------------------------------------
set(SDL_JOYSTICK_PS5 1)

set(PS5_JOYSTICK_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/joystick/ps5/SDL_ps5joystick.c
)

# --- Collect all PS5 sources for the caller ----------------------------------
set(PS5_SOURCES ${PS5_VIDEO_SOURCES} ${PS5_JOYSTICK_SOURCES})
