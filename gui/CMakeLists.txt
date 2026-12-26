set(GUI_SOURCES
    src/gui_main.c
    src/gui_render.c
    src/gui_input.c
    src/gui_ipc.c
    src/gui_font.c
    src/screen_home.c
    src/screen_browser.c
    src/screen_modules.c
    src/screen_diagnostics.c
    src/screen_settings.c
)

if(PS5_BUILD)
    list(APPEND GUI_SOURCES src/ps5_sdl_compat.c)
endif()

add_library(jbn-gui STATIC ${GUI_SOURCES})

target_include_directories(jbn-gui PUBLIC include)
target_link_libraries(jbn-gui PUBLIC jbn-core)

# SDL2
if(PS5_BUILD AND DEFINED PS5_PAYLOAD_SDK)
    set(_SDL2_INC ${PS5_PAYLOAD_SDK}/target/user/homebrew/include)
    set(_SDL2_LIB ${PS5_PAYLOAD_SDK}/target/user/homebrew/lib)

    find_library(SDL2_LIB SDL2 HINTS ${_SDL2_LIB})
    find_library(SDL2_TTF_LIB SDL2_ttf HINTS ${_SDL2_LIB})

    find_library(FREETYPE_LIB freetype HINTS ${_SDL2_LIB})
    find_library(SCEPAD_LIB ScePad HINTS ${PS5_PAYLOAD_SDK}/target/lib)
    find_library(SCEVIDEO_LIB SceVideoOut HINTS ${PS5_PAYLOAD_SDK}/target/lib)
    find_library(SCEUSER_LIB SceUserService HINTS ${PS5_PAYLOAD_SDK}/target/lib)

    if(SDL2_LIB AND SDL2_TTF_LIB)
        target_include_directories(jbn-gui PUBLIC ${_SDL2_INC}/SDL2 ${_SDL2_INC})
        # Link order matters: SDL2_ttf depends on freetype;
        # SDL2 depends on ScePad, SceVideoOut, SceUserService
        target_link_libraries(jbn-gui PUBLIC
            ${SDL2_TTF_LIB}
            ${FREETYPE_LIB}
            ${SDL2_LIB}
        )
        if(SCEPAD_LIB)
            target_link_libraries(jbn-gui PUBLIC ${SCEPAD_LIB})
        endif()
        if(SCEVIDEO_LIB)
            target_link_libraries(jbn-gui PUBLIC ${SCEVIDEO_LIB})
        endif()
        if(SCEUSER_LIB)
            target_link_libraries(jbn-gui PUBLIC ${SCEUSER_LIB})
        endif()
    else()
        message(WARNING "SDL2/SDL2_ttf not found in PS5 SDK homebrew prefix")
    endif()
else()
    # Desktop: use pkg-config or cmake find modules
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(SDL2 IMPORTED_TARGET sdl2)
        pkg_check_modules(SDL2_TTF IMPORTED_TARGET SDL2_ttf)
    endif()

    if(SDL2_FOUND AND SDL2_TTF_FOUND)
        target_link_libraries(jbn-gui PUBLIC PkgConfig::SDL2 PkgConfig::SDL2_TTF)
    else()
        # Fallback: try homebrew paths
        if(APPLE AND EXISTS /opt/homebrew)
            target_include_directories(jbn-gui PUBLIC
                /opt/homebrew/include/SDL2
                /opt/homebrew/include
            )
            find_library(SDL2_LIB SDL2 HINTS /opt/homebrew/lib)
            find_library(SDL2_TTF_LIB SDL2_ttf HINTS /opt/homebrew/lib)
            if(SDL2_LIB AND SDL2_TTF_LIB)
                target_link_libraries(jbn-gui PUBLIC ${SDL2_LIB} ${SDL2_TTF_LIB})
            else()
                message(FATAL_ERROR "SDL2 and SDL2_ttf are required. Install via: brew install sdl2 sdl2_ttf")
            endif()
        else()
            message(FATAL_ERROR "SDL2 and SDL2_ttf are required.")
        endif()
    endif()
endif()

target_compile_definitions(jbn-gui PUBLIC JBN_HAS_SDL=1)
