add_executable(jbn-pc
    main.c
)

target_link_libraries(jbn-pc PRIVATE jbn-gui jbn-core)

if(WIN32)
    target_link_libraries(jbn-pc PRIVATE ws2_32)
endif()

set_target_properties(jbn-pc PROPERTIES
    OUTPUT_NAME "jbn-pc"
)
