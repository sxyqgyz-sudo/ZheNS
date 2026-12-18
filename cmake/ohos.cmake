# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
# Optional wrapper around the unmodified vendor toolchain. A newer Clang frontend
# may be supplied for ScarletNX's C23 sources, with matching compiler intrinsic
# headers; OS/ABI headers and libraries remain those of the selected Native SDK.
if(NOT SNX_OHOS_SDK_NATIVE AND DEFINED ENV{SNX_OHOS_SDK_NATIVE})
    set(SNX_OHOS_SDK_NATIVE "$ENV{SNX_OHOS_SDK_NATIVE}")
endif()
if(NOT EXISTS "${SNX_OHOS_SDK_NATIVE}/build/cmake/ohos.toolchain.cmake")
    message(FATAL_ERROR "Set SNX_OHOS_SDK_NATIVE to the native/ directory of the HarmonyOS SDK")
endif()
include("${SNX_OHOS_SDK_NATIVE}/build/cmake/ohos.toolchain.cmake")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES SNX_OHOS_SDK_NATIVE SNX_OHOS_C_COMPILER SNX_OHOS_CXX_COMPILER)
if(SNX_OHOS_C_COMPILER)
    set(CMAKE_C_COMPILER "${SNX_OHOS_C_COMPILER}")
endif()
if(SNX_OHOS_CXX_COMPILER)
    set(CMAKE_CXX_COMPILER "${SNX_OHOS_CXX_COMPILER}")
endif()
