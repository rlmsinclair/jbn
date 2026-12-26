add_executable(jbn-daemon
    src/main.c
    src/session_mgr.c
)

target_include_directories(jbn-daemon PRIVATE src)
target_link_libraries(jbn-daemon PRIVATE jbn-core)

set_target_properties(jbn-daemon PROPERTIES
    OUTPUT_NAME "jbn-daemon"
    SUFFIX ".elf"
)
