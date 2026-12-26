add_executable(jbn-daemon
    src/main.c
)

target_link_libraries(jbn-daemon PRIVATE jbn-core)

set_target_properties(jbn-daemon PROPERTIES
    OUTPUT_NAME "jbn-daemon"
    SUFFIX ".elf"
)
