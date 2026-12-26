cmake_minimum_required(VERSION 3.20)
project(jbn-mod-it-takes-two-pc C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_library(jbn-mod-it-takes-two-pc SHARED
    it_takes_two_pc.c
)

target_include_directories(jbn-mod-it-takes-two-pc PRIVATE
    ../../common
)

# Output: jbn-mod-it-takes-two.dll (Windows) / jbn-mod-it-takes-two.so (Linux/macOS)
set_target_properties(jbn-mod-it-takes-two-pc PROPERTIES
    OUTPUT_NAME "jbn-mod-it-takes-two"
    PREFIX ""
)

# On Windows, export DllMain; on POSIX, constructor/destructor are automatic.
if(WIN32)
    target_compile_definitions(jbn-mod-it-takes-two-pc PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
