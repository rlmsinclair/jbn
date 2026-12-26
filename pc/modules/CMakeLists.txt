# PC game modules — shared libraries loaded by the PC hook at runtime.
#
# Each subdirectory builds a module .so / .dll that the hook discovers
# by scanning its modules/ directory. Modules use the same dispatch table
# as PS5 modules (modules/common/module_api.h) so game-specific logic is
# portable across platforms.

# Glob for subdirectories that contain a CMakeLists.txt
file(GLOB MODULE_DIRS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} *)

foreach(MOD_DIR ${MODULE_DIRS})
    if(IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${MOD_DIR}"
       AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${MOD_DIR}/CMakeLists.txt")
        message(STATUS "JBN PC: adding module '${MOD_DIR}'")
        add_subdirectory(${MOD_DIR})
    endif()
endforeach()
