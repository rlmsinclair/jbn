cmake_minimum_required(VERSION 3.20)
project(jbn-pc C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------
# Core library target is provided by parent CMakeLists.txt (add_subdirectory(core)
# already ran before we get here). We just link against jbn-core.

include(FindPkgConfig)

# jansson -- JSON parsing (IPC messages, module configs)
pkg_check_modules(JANSSON QUIET jansson)
if(NOT JANSSON_FOUND)
    find_package(jansson CONFIG QUIET)
endif()

# enet -- reliable UDP transport
pkg_check_modules(ENET QUIET libenet)
if(NOT ENET_FOUND)
    find_package(enet CONFIG QUIET)
endif()

# mbedtls -- Ed25519 identity, crypto
pkg_check_modules(MBEDTLS QUIET mbedtls)
if(NOT MBEDTLS_FOUND)
    find_package(MbedTLS CONFIG QUIET)
endif()

# dht -- Kademlia DHT (jech/dht)
pkg_check_modules(DHT QUIET dht)
if(NOT DHT_FOUND)
    find_package(dht CONFIG QUIET)
endif()

# ---------------------------------------------------------------------------
# PC Hook -- Steam API proxy DLL / LD_PRELOAD interposer
# ---------------------------------------------------------------------------
add_subdirectory(hook)

# ---------------------------------------------------------------------------
# PC Companion App -- terminal-based (no SDL dependency)
# ---------------------------------------------------------------------------
add_subdirectory(app)

# ---------------------------------------------------------------------------
# PC Game Modules
# ---------------------------------------------------------------------------
add_subdirectory(modules)
