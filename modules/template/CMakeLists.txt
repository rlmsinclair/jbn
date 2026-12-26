add_library(jbn-mod-template SHARED
    template.c
    ../common/module_helpers.c
)

target_include_directories(jbn-mod-template PRIVATE
    ../common
)

set_target_properties(jbn-mod-template PROPERTIES
    OUTPUT_NAME "jbn-mod-CUSAXXXXX"
    SUFFIX ".sprx"
    PREFIX ""
)
