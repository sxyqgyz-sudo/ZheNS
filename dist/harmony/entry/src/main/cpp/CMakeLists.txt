# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
# Adapted from SDL's openharmony-project; see LICENSE-SDL.txt and UPSTREAM.md.
cmake_minimum_required(VERSION 3.28)
project(ScarletNXHarmony LANGUAGES C CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "OHOS")
    message(FATAL_ERROR "Use HarmonyOS SDK's native/build/cmake/ohos.toolchain.cmake or DevEco Studio")
endif()
if(NOT OHOS_ARCH STREQUAL "arm64-v8a")
    message(FATAL_ERROR "This HAP targets ARM64 phones/tablets; set OHOS_ARCH=arm64-v8a")
endif()

# Versioned sonames could load two SDL instances and split process-wide state.
set(CMAKE_PLATFORM_NO_VERSIONED_SONAME 1 CACHE BOOL "Use one SDL image" FORCE)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(SNX_BUILD_NX ON CACHE BOOL "Build the Switch runtime" FORCE)
set(SNX_BUILD_GUI ON CACHE BOOL "Build the existing SDL launcher" FORCE)
foreach(feature GNUABI 3DS VITA AGB NDS ANDROID)
    set(SNX_BUILD_${feature} OFF CACHE BOOL "Switch-only HarmonyOS build" FORCE)
endforeach()
set(SNX_DEPLOY OFF CACHE BOOL "Do not assemble desktop packages" FORCE)
set(SNX_JEMALLOC OFF CACHE BOOL "Use the platform allocator" FORCE)
set(SNX_BUILD_TESTING OFF CACHE BOOL "Do not run host tests in an OHOS cross-build" FORCE)

get_filename_component(SCARLETNX_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../../.." ABSOLUTE)
add_subdirectory("${SCARLETNX_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/scarletnx")

# The root project builds scarletnx as libmain.so on OHOS and links the shared
# SDL3 backend. Hvigor collects these CMake shared-library outputs.
if(NOT TARGET scarletnx)
    message(FATAL_ERROR "The root project did not create the scarletnx native target")
endif()
