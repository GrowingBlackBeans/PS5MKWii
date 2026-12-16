# CMake toolchain: the PS5 compiler, headers and libraries (the payload SDK's prospero.cmake), presented to
# WiiCompiled's build as x86_64 Linux. Upstream's CMake accepts only Windows, macOS and Linux, and of those the
# PS5 is nearest to Linux; our source patches (ps5/patches/wiicompiled) make the same choice in code. Used only to
# configure: CMake describes every target and its flags (file API), and we compile and link ourselves.
#   cmake -DCMAKE_TOOLCHAIN_FILE=/src/ps5/cmake/ps5-as-linux.cmake -DPS5_SDK_TOOLCHAIN=<sdk>/toolchain/prospero.cmake
if(NOT PS5_SDK_TOOLCHAIN AND DEFINED ENV{PS5_SDK_TOOLCHAIN})
    set(PS5_SDK_TOOLCHAIN "$ENV{PS5_SDK_TOOLCHAIN}")
endif()
if(NOT PS5_SDK_TOOLCHAIN)
    message(FATAL_ERROR "set PS5_SDK_TOOLCHAIN to the payload SDK's toolchain/prospero.cmake")
endif()
# Compiler probes (try_compile) re-read this file in their own projects; pass the path on.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES PS5_SDK_TOOLCHAIN)
include("${PS5_SDK_TOOLCHAIN}")
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
# Compiler probes compile only: the console's link happens in scripts/build_full.sh's recipe, not in CMake.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_VERBOSE_MAKEFILE OFF CACHE BOOL "" FORCE)
