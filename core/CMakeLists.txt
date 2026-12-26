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

# --- jech/dht (vendored in third_party/) ---
add_library(dht STATIC ${CMAKE_SOURCE_DIR}/third_party/dht/dht.c)
target_include_directories(dht PUBLIC ${CMAKE_SOURCE_DIR}/third_party)
if(NOT PS5_BUILD)
    target_compile_definitions(dht PRIVATE HAVE_MEMMEM=1)
endif()
if(APPLE AND NOT PS5_BUILD)
    target_compile_definitions(dht PRIVATE __APPLE__=1)
elseif(WIN32)
    target_link_libraries(dht PUBLIC ws2_32)
endif()

if(PS5_BUILD AND DEFINED PS5_PAYLOAD_SDK)
    set(_HB_LIB ${PS5_PAYLOAD_SDK}/target/user/homebrew/lib)
    set(_MB3_LIB ${_HB_LIB})
else()
    set(_HB_LIB /opt/homebrew/lib)
    set(_MB3_LIB /opt/homebrew/opt/mbedtls@3/lib)
endif()

find_library(JANSSON_LIB jansson HINTS ${_HB_LIB})
find_library(ENET_LIB enet HINTS ${_HB_LIB})
find_library(MBEDTLS_LIB mbedtls HINTS ${_MB3_LIB} ${_HB_LIB})
find_library(MBEDX509_LIB mbedx509 HINTS ${_MB3_LIB} ${_HB_LIB})
find_library(MBEDCRYPTO_LIB mbedcrypto HINTS ${_MB3_LIB} ${_HB_LIB})

# Core dependencies
target_link_libraries(jbn-core PUBLIC
    dht
    ${ENET_LIB}
    ${MBEDTLS_LIB}
    ${MBEDX509_LIB}
    ${MBEDCRYPTO_LIB}
    ${JANSSON_LIB}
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
