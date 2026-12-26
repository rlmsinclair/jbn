add_library(jbn-mod-it-takes-two SHARED
    it_takes_two.c
    ../common/module_helpers.c
)

target_include_directories(jbn-mod-it-takes-two PRIVATE
    ../common
)

set_target_properties(jbn-mod-it-takes-two PROPERTIES
    OUTPUT_NAME "jbn-mod-PPSA02342"
    SUFFIX ".sprx"
    PREFIX ""
)
