# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
# HarmonyOS is an OHOS SDK target, never an Android binary renamed as a HAP.
include_guard(GLOBAL)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "OHOS")
    return()
endif()
set(OHOS TRUE)
if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    message(FATAL_ERROR "ScarletNX HarmonyOS currently requires OHOS_ARCH=arm64-v8a")
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# ArkTS imports libSDL3.so. A versioned SONAME can load a second copy, splitting
# the NAPI and SDL window state. SDL's official HarmonyOS template requires this.
set(CMAKE_PLATFORM_NO_VERSIONED_SONAME 1)
# The HAP loader resolves its packaged libraries. Never embed a build machine's
# absolute dependency paths in the installable library.
set(CMAKE_SKIP_RPATH ON)
set(SNX_BUILD_NX ON CACHE BOOL "Build the Switch runtime")
set(SNX_BUILD_GUI ON CACHE BOOL "Build the SDL3 launcher")
foreach(system GNUABI 3DS VITA AGB NDS ANDROID)
    set(SNX_BUILD_${system} OFF CACHE BOOL "Not included in the HarmonyOS Switch app")
endforeach()
set(SNX_DEPLOY OFF CACHE BOOL "A HAP does not deploy executable copies beside games")
set(SNX_JEMALLOC OFF CACHE BOOL "Keep the application process allocator")
set(SNX_BUILD_TESTING OFF CACHE BOOL "Host tests are built separately")
set(SNX_OPT_FLAGS "-O2 -g0" CACHE STRING "Mobile release optimization flags")
set(CPMUTIL_FORCE_BUNDLED ON CACHE BOOL "Use pinned cross-compiled dependencies")
message(STATUS "ScarletNX HarmonyOS: ARM64 AOT/JIT, SDL3 shared frontend")
