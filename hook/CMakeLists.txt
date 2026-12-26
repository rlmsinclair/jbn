add_library(jbn-hook SHARED
    src/module_start.c
    src/detour.c
    src/np_matching2.c
    src/np_cppwebapi.c
    src/sfo_parser.c
)

target_include_directories(jbn-hook PRIVATE
    src
    ${CMAKE_SOURCE_DIR}/core/include
)

target_link_libraries(jbn-hook PRIVATE
    jbn-core
    jansson
)

set_target_properties(jbn-hook PROPERTIES
    OUTPUT_NAME "jbn-hook"
    SUFFIX ".sprx"
    PREFIX ""
)
