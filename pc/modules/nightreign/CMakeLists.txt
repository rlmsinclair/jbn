cmake_minimum_required(VERSION 3.20)
project(jbn-mod-nightreign-pc C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_library(jbn-mod-nightreign-pc SHARED
    nightreign_pc.c
)

target_include_directories(jbn-mod-nightreign-pc PRIVATE
    ../../common
)

# Output: jbn-mod-nightreign.dll (Windows) / jbn-mod-nightreign.so (Linux/macOS)
set_target_properties(jbn-mod-nightreign-pc PROPERTIES
    OUTPUT_NAME "jbn-mod-nightreign"
    PREFIX ""
)

# On Windows, export DllMain; on POSIX, constructor/destructor are automatic.
if(WIN32)
    target_compile_definitions(jbn-mod-nightreign-pc PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
