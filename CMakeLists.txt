cmake_minimum_required(VERSION 3.20)
project(jbn C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(JBN_BUILD_DAEMON "Build jbn-daemon" ON)
option(JBN_BUILD_HOOK "Build jbn-hook" ON)
option(JBN_BUILD_APP "Build jbn-app" ON)
option(JBN_BUILD_MODULES "Build game modules" ON)

add_subdirectory(core)

if(JBN_BUILD_DAEMON)
    add_subdirectory(daemon)
endif()

if(JBN_BUILD_HOOK)
    add_subdirectory(hook)
endif()

if(JBN_BUILD_APP)
    add_subdirectory(app)
endif()

if(JBN_BUILD_MODULES)
    add_subdirectory(modules)
endif()
