/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Synthetic game/NRO objects only: no console firmware, keys or game data. Compile without sanitizers, as generated
   native objects are; the harness and actual loader are sanitized. */
#include "nx/loader/module_abi.h"
#include "common/cpu/recompiler/variants.h"

#ifdef SNX_PACK_FIXTURE_ARM
static SnxModInfo g_arm_info = {.name = "main", .base = 0x1000, .size = 0x1000};
static SnxArmModule g_arm_module = {.abi = SNX_ARM_MODULE_ABI, .nmods = 1, .mods = &g_arm_info,
                                  .title = "native ARM pack fixture"};
SNX_EXPORT const SnxArmModule* snx_module_arm(void);
SNX_EXPORT const SnxArmModule* snx_module_arm(void) { return &g_arm_module; }
#else
#define snx_module original_fixture_module
#include "nro_module_fixture.c"
#undef snx_module
#ifndef SNX_PACK_FIXTURE_ABI
#define SNX_PACK_FIXTURE_ABI SNX_ABI
#endif
SNX_EXPORT const SnxModule* snx_module(void);
SNX_EXPORT const SnxModule* snx_module(void) {
    g_fixture.abi = SNX_PACK_FIXTURE_ABI;
    return original_fixture_module();
}
static SnxRoutes g_routes = {.version = SNX_ROUTES_VERSION};
static SnxVariants g_variants = {.version = SNX_VARIANTS_VERSION};
static const SnxNroSlot g_nro_slot = {.base = 0x1000, .size = 0x1000};
static const SnxNros g_nros = {.version = SNX_NROS_VERSION, .count = 1, .lo = 0x1000, .hi = 0x2000,
                             .slots = &g_nro_slot};
SNX_EXPORT const SnxRoutes* snx_routes(void);
SNX_EXPORT const SnxVariants* snx_variants(void);
SNX_EXPORT const SnxNros* snx_nros(void);
SNX_EXPORT const SnxRoutes* snx_routes(void) { return &g_routes; }
SNX_EXPORT const SnxVariants* snx_variants(void) { return &g_variants; }
SNX_EXPORT const SnxNros* snx_nros(void) { return &g_nros; }
#endif
