add_executable(jbn-app
    src/main.c
)

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(JANSSON IMPORTED_TARGET jansson)
endif()
if(NOT JANSSON_FOUND)
    find_library(JANSSON_LIB jansson)
    find_path(JANSSON_INC jansson.h)
endif()

target_link_libraries(jbn-app PRIVATE
    jbn-core
)

if(TARGET PkgConfig::JANSSON)
    target_link_libraries(jbn-app PRIVATE PkgConfig::JANSSON)
elseif(JANSSON_LIB)
    target_link_libraries(jbn-app PRIVATE ${JANSSON_LIB})
    if(JANSSON_INC)
        target_include_directories(jbn-app PRIVATE ${JANSSON_INC})
    endif()
endif()

# SDL2 is optional — build with -DJBN_HAS_SDL=ON when targeting PS5
option(JBN_HAS_SDL "Build with SDL2 UI support" OFF)

if(JBN_HAS_SDL)
    find_package(SDL2 REQUIRED)
    find_package(SDL2_ttf REQUIRED)
    find_package(SDL2_image REQUIRED)

    target_compile_definitions(jbn-app PRIVATE JBN_HAS_SDL)
    target_link_libraries(jbn-app PRIVATE
        SDL2::SDL2
        SDL2_ttf::SDL2_ttf
        SDL2_image::SDL2_image
    )
endif()

set_target_properties(jbn-app PROPERTIES
    OUTPUT_NAME "jbn-app"
    SUFFIX ".elf"
)
