add_executable(jbn-app
    src/main.c
)

target_link_libraries(jbn-app PRIVATE jbn-gui jbn-daemon-lib jbn-core)

if(CMAKE_SYSTEM_NAME STREQUAL "Prospero" OR PS5_BUILD)
    target_compile_definitions(jbn-app PRIVATE JBN_FULLSCREEN=1)
endif()

set_target_properties(jbn-app PROPERTIES
    OUTPUT_NAME "jbn-app"
    SUFFIX ".elf"
)
