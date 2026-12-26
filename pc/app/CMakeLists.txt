add_executable(jbn-pc
    main.c
)

target_include_directories(jbn-pc PRIVATE
    ${CMAKE_SOURCE_DIR}/core/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../common
)

target_link_libraries(jbn-pc PRIVATE jbn-core)

# Platform-specific link dependencies
if(WIN32)
    target_compile_definitions(jbn-pc PRIVATE JBN_PLATFORM_WINDOWS=1)
    target_link_libraries(jbn-pc PRIVATE ws2_32)
elseif(APPLE)
    target_compile_definitions(jbn-pc PRIVATE JBN_PLATFORM_MACOS=1)
else()
    target_compile_definitions(jbn-pc PRIVATE JBN_PLATFORM_LINUX=1)
endif()

set_target_properties(jbn-pc PROPERTIES
    OUTPUT_NAME "jbn-pc"
)
