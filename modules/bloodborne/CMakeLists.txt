add_library(jbn-mod-bloodborne SHARED
    bloodborne.c
    ../common/module_helpers.c
)

target_include_directories(jbn-mod-bloodborne PRIVATE
    ../common
)

set_target_properties(jbn-mod-bloodborne PROPERTIES
    OUTPUT_NAME "jbn-mod-CUSA03171"
    SUFFIX ".sprx"
    PREFIX ""
)
