/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_GUI_HARMONY_DIAGNOSTICS_H
#define SNX_GUI_HARMONY_DIAGNOSTICS_H
#include <stdbool.h>
#include <stddef.h>

/* Read-only Vulkan 1.3 (or 1.2 + full 1.3 backport extensions/features) admission check
   100% aligned with src/nx/gpu/vk/device.c. Returns true when at least one physical device
   meets ScarletNX's hard rendering requirements; otherwise writes a user-facing Chinese
   diagnostic into error_out and returns false. Never unloads libvulkan.so. */
bool gui_harmony_probe_vulkan_render_ready(char* error_out, size_t error_size);

#if defined(SNX_GUI_VULKAN) || defined(VK_VERSION_1_0)
#include <vulkan/vulkan.h>
/* Single consumer. A different loader or extension set (or a cancelled launch) releases the instance. */
VkInstance gui_harmony_take_vulkan_instance(PFN_vkGetInstanceProcAddr loader, const char* const* extensions,
                                            uint32_t count);
#endif

#endif
