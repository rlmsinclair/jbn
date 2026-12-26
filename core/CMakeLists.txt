add_library(jbn-core STATIC
    src/config.c
    src/identity.c
    src/dht_node.c
    src/nat.c
    src/transport.c
    src/ipc.c
    src/matchmaking.c
)

target_include_directories(jbn-core PUBLIC include)

target_link_libraries(jbn-core PUBLIC
    dht
    enet
    mbedtls
    mbedcrypto
    jansson
)
