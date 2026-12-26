add_library(jbn-core STATIC
    src/platform.c
    src/config.c
    src/config_file.c
    src/identity.c
    src/dht_node.c
    src/nat.c
    src/transport.c
    src/ipc.c
    src/matchmaking.c
    src/relay.c
    src/module_dist.c
    src/abuse.c
    src/mdns.c
)

target_include_directories(jbn-core PUBLIC include)

# Platform-specific definitions
if(CMAKE_SYSTEM_NAME STREQUAL "Prospero" OR PS5_BUILD)
    target_compile_definitions(jbn-core PUBLIC __PS5__=1)
endif()

# Core dependencies (available via pacbrew on PS5, system packages on host)
target_link_libraries(jbn-core PUBLIC
    dht
    enet
    mbedtls
    mbedcrypto
    jansson
)

# Windows needs winsock
if(WIN32)
    target_link_libraries(jbn-core PUBLIC ws2_32)
endif()
