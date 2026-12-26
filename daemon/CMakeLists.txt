# Daemon logic as a static library (reusable by PS5 combined app)
add_library(jbn-daemon-lib STATIC
    src/main.c
    src/session_mgr.c
)

target_include_directories(jbn-daemon-lib PUBLIC src)
target_link_libraries(jbn-daemon-lib PUBLIC jbn-core)

# Standalone daemon executable
add_executable(jbn-daemon
    src/entry.c
)

target_link_libraries(jbn-daemon PRIVATE jbn-daemon-lib)

set_target_properties(jbn-daemon PROPERTIES
    OUTPUT_NAME "jbn-daemon"
    SUFFIX ".elf"
)
