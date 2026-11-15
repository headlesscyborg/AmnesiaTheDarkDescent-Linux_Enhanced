# Modified 2026 for the unofficial Linux fork - see README.md
cmake_minimum_required (VERSION 2.8.11)
project(Lux)

set(EXECUTABLE_OUTPUT_PATH ${CMAKE_CURRENT_BINARY_DIR})

OPTION(USERDIR_RESOURCES "Allow using local userdirectory resources" ON)

set(MACOSX_BUNDLE_COPYRIGHT "Copyright © 2010-2013 Frictional Games")

OPTION(IS_APPLE_64 "Apple build in 64 bits" OFF)

if(APPLE)
    if(NOT IS_APPLE_64)
        set(CMAKE_OSX_ARCHITECTURES "i386")
    endif()
endif()

# silence some annoying warnings
add_definitions(
    -Wno-switch
    -Wno-reorder
    -Wno-unused-variable
    -Wno-unused-function
)

# allow old C++ constructs to compile on modern compilers
add_definitions(
    -fpermissive
)

# harden 2008-era code against modern -O3 assumptions:
#  -fno-strict-aliasing: code uses type-punning that is UB under strict aliasing
#  -fwrapv: signed integer overflow wraps instead of being UB
add_definitions(
    -fno-strict-aliasing
    -fwrapv
)

# bundled static libs are not built with -fPIC, disable PIE when linking
if(UNIX AND NOT APPLE)
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -no-pie")
endif()

add_subdirectory(../../HPL2/core core2)

if(USERDIR_RESOURCES)
    add_definitions(
        -DUSERDIR_RESOURCES
    )
endif()

set(VERSION "1.3.1")

add_subdirectory(game game)

if(APPLE)
    add_subdirectory(launcher-macosx launcher)
else()
    add_subdirectory(launcher launcher)
endif()

add_custom_target(GameRelease
    DEPENDS Amnesia Launcher
)
