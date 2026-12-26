# JBN PC Steam Hook -- DLL proxy of steam_api64.dll
#
# Builds as:
#   Windows:  steam_api64.dll   (drop-in replacement)
#   Linux:    steam_api64.so    (for native Linux/Proton games)
#
# Usage:
#   cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
#   cmake --build build
#
# Then rename the game's real steam_api64.dll to steam_api64_v.dll
# and place the built DLL in its place.

cmake_minimum_required(VERSION 3.15)
project(jbn-pc-hook C)

set(CMAKE_C_STANDARD 11)

# Sources
set(HOOK_SOURCES
    steam_hook.c
    steam_proxy.c
)

# Build as a shared library (DLL on Windows, .so on Linux)
add_library(jbn-steam-hook SHARED ${HOOK_SOURCES})

target_include_directories(jbn-steam-hook PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/core/include
    # Allow building from pc/hook/ directly or from project root
    ${CMAKE_CURRENT_SOURCE_DIR}/../../core/include
)

# Link against jbn-core and jansson
# When building from the project root CMake, jbn-core is a CMake target.
# When building standalone, find the library.
if(TARGET jbn-core)
    target_link_libraries(jbn-steam-hook PRIVATE jbn-core)
else()
    # Standalone build -- expect libjbn.a in core/
    find_library(JBN_CORE_LIB
        NAMES jbn jbn-core
        PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../../core
              ${CMAKE_CURRENT_SOURCE_DIR}/../../core/build
        NO_DEFAULT_PATH
    )
    if(JBN_CORE_LIB)
        target_link_libraries(jbn-steam-hook PRIVATE ${JBN_CORE_LIB})
    else()
        message(WARNING "jbn-core library not found -- link will require manual configuration")
    endif()
endif()

# jansson for JSON parsing
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(JANSSON QUIET jansson)
endif()

if(JANSSON_FOUND)
    target_include_directories(jbn-steam-hook PRIVATE ${JANSSON_INCLUDE_DIRS})
    target_link_libraries(jbn-steam-hook PRIVATE ${JANSSON_LIBRARIES})
else()
    # Fallback: assume jansson is available system-wide
    target_link_libraries(jbn-steam-hook PRIVATE jansson)
endif()

# Platform-specific configuration
if(WIN32)
    # Output as steam_api64.dll
    set_target_properties(jbn-steam-hook PROPERTIES
        OUTPUT_NAME "steam_api64"
        PREFIX ""
        SUFFIX ".dll"
    )

    # Link Winsock2 for networking
    target_link_libraries(jbn-steam-hook PRIVATE ws2_32)

    # Windows-specific: generate .def file for explicit exports
    # (Alternatively rely on JBN_EXPORT __declspec(dllexport) in code)

    # Suppress CRT security warnings
    target_compile_definitions(jbn-steam-hook PRIVATE
        _CRT_SECURE_NO_WARNINGS
    )
else()
    # Linux / macOS -- output as steam_api64.so
    set_target_properties(jbn-steam-hook PROPERTIES
        OUTPUT_NAME "steam_api64"
        PREFIX ""
        SUFFIX ".so"
    )

    # Export all JBN_EXPORT symbols
    set_target_properties(jbn-steam-hook PROPERTIES
        C_VISIBILITY_PRESET hidden
    )

    # Link pthreads and dl
    target_link_libraries(jbn-steam-hook PRIVATE dl pthread)
endif()

# Disable RPATH embedding (the DLL lives next to the game executable)
set_target_properties(jbn-steam-hook PROPERTIES
    INSTALL_RPATH ""
    BUILD_WITH_INSTALL_RPATH TRUE
)
