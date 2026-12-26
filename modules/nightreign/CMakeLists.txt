add_library(jbn-mod-nightreign SHARED
    nightreign.c
    ../common/module_helpers.c
)

target_include_directories(jbn-mod-nightreign PRIVATE
    ../common
)

set_target_properties(jbn-mod-nightreign PROPERTIES
    OUTPUT_NAME "jbn-mod-PPSA25380"
    SUFFIX ".sprx"
    PREFIX ""
)
