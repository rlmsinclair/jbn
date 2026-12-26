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
    src/voice.c
    src/crypto.c
)

target_include_directories(jbn-core PUBLIC include)

# Platform-specific definitions
if(CMAKE_SYSTEM_NAME STREQUAL "Prospero" OR PS5_BUILD)
    target_compile_definitions(jbn-core PUBLIC __PS5__=1)
endif()

# Optional DTLS encryption (requires mbedtls TLS + x509 modules)
option(JBN_ENABLE_DTLS "Enable DTLS encryption for peer-to-peer traffic" ON)
if(JBN_ENABLE_DTLS)
    target_compile_definitions(jbn-core PUBLIC JBN_HAS_DTLS=1)
endif()

# Core dependencies (available via pacbrew on PS5, system packages on host)
target_link_libraries(jbn-core PUBLIC
    dht
    enet
    mbedtls
    mbedx509
    mbedcrypto
    jansson
)

# Optional Opus codec for voice chat
find_library(OPUS_LIB opus)
if(OPUS_LIB)
    target_compile_definitions(jbn-core PUBLIC JBN_HAS_OPUS=1)
    target_link_libraries(jbn-core PUBLIC ${OPUS_LIB})
    message(STATUS "Opus found: voice chat will use Opus compression")
else()
    message(STATUS "Opus not found: voice chat will use PCM16 only")
endif()

# Windows needs winsock
if(WIN32)
    target_link_libraries(jbn-core PUBLIC ws2_32)
endif()
