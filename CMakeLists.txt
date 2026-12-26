cmake_minimum_required(VERSION 3.20)
project(jbn C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Detect target platform
if(CMAKE_SYSTEM_NAME STREQUAL "Prospero" OR PS5_BUILD)
    set(JBN_TARGET_PS5 ON)
    message(STATUS "JBN: targeting PS5 (Prospero)")
else()
    set(JBN_TARGET_HOST ON)
    message(STATUS "JBN: targeting host (${CMAKE_SYSTEM_NAME})")
endif()

# Build options
option(JBN_BUILD_DAEMON  "Build jbn-daemon"  ON)
option(JBN_BUILD_APP     "Build jbn-app"     ON)

# Hook and modules are PS5-only (they inject into game processes)
if(JBN_TARGET_PS5)
    option(JBN_BUILD_HOOK    "Build jbn-hook (PS5 only)"    ON)
    option(JBN_BUILD_MODULES "Build game modules (PS5 only)" ON)
else()
    set(JBN_BUILD_HOOK OFF)
    set(JBN_BUILD_MODULES OFF)
endif()

# PC crossplay components (hook proxy, companion app, PC modules)
if(JBN_TARGET_HOST)
    option(JBN_BUILD_PC "Build PC crossplay components" ON)
endif()

# System dependency paths (must be before add_subdirectory so all targets inherit)
if(JBN_TARGET_PS5 AND DEFINED PS5_PAYLOAD_SDK)
    include_directories(${PS5_PAYLOAD_SDK}/target/user/homebrew/include)
    link_directories(${PS5_PAYLOAD_SDK}/target/user/homebrew/lib)
elseif(APPLE AND EXISTS /opt/homebrew)
    if(EXISTS /opt/homebrew/opt/mbedtls@3)
        include_directories(BEFORE /opt/homebrew/opt/mbedtls@3/include)
        link_directories(/opt/homebrew/opt/mbedtls@3/lib)
    endif()
    include_directories(/opt/homebrew/include)
    link_directories(/opt/homebrew/lib)
endif()

# Core library (portable)
add_subdirectory(core)

# Shared SDL2 GUI library
add_subdirectory(gui)

if(JBN_BUILD_DAEMON)
    add_subdirectory(daemon)
endif()

if(JBN_BUILD_HOOK)
    add_subdirectory(hook)
endif()

if(JBN_BUILD_APP)
    add_subdirectory(app)
endif()

if(JBN_BUILD_MODULES)
    add_subdirectory(modules)
endif()

if(JBN_BUILD_PC)
    add_subdirectory(pc)
endif()
