/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* HarmonyOS XEngine Kit Vulkan spatial upscaling (XEG_spatial_upscale, preferred) and AI spatial upscaling
   (XEG_neural_upscale / XEG_neural_upscale2, GPU + NPU collaboration). Loaded dynamically from libxengine.so on
   HarmonyOS so builds need no API 26 SDK headers and unsupported devices fall back cleanly. The library handle stays
   loaded for the whole process: it is never unloaded. */
#ifndef SNX_COMMON_GPU_VK_XENGINE_OHOS_H
#define SNX_COMMON_GPU_VK_XENGINE_OHOS_H
#include <stdint.h>
#include <volk.h>

typedef struct SnxXegUpscaler SnxXegUpscaler;

/* Probes phys once for HarmonyOS XEngine upscaling support: libxengine.so loaded, XEG_spatial_upscale (preferred) or
   XEG_neural_upscale / XEG_neural_upscale2 advertised, and its three API symbols present. Caches the result globally
   and returns 1 when supported, 0 otherwise (always 0 off HarmonyOS). */
int snx_xeg_device_probe(VkPhysicalDevice phys);

/* Returns the cached device probe result (1 if supported, 0 if unsupported or not yet probed). */
int snx_xeg_device_supported(void);

/* Returns 1 when the cached backend is XEG_spatial_upscale, 0 otherwise (neural, unsupported or off HarmonyOS). */
int snx_xeg_device_is_spatial(void);

/* Creates a per-SnxFx XEngine upscaler context; returns NULL if unsupported or libxengine.so cannot be loaded. */
SnxXegUpscaler* snx_xeg_create(VkPhysicalDevice phys, VkDevice dev, void (*log)(const char*));

/* Destroys the XEngine context (destroying any XEG_SpatialUpscale or XEG_NeuralUpscale handle). The libxengine.so
   handle is process-wide and is never unloaded. Caller must ensure no command buffer using the handle is still in
   flight on dev. */
void snx_xeg_destroy(SnxXegUpscaler* xeg);

/* Ensures an upscale handle exists for (in_w, in_h) -> (out_w, out_h) and out_format, then records the spatial or
   neural upscale into the primary command buffer cb (outside any render pass). Rebuilds the handle after
   vkDeviceWaitIdle(dev) when dimensions, format or (spatial) sharpness change. On any error, logs a message, marks the
   context failed and returns 0 so the caller can fall back cleanly. */
int snx_xeg_render(SnxXegUpscaler* xeg, VkCommandBuffer cb, VkImageView input_view, VkImageView output_view,
                   uint32_t in_w, uint32_t in_h, uint32_t out_w, uint32_t out_h, VkFormat out_format, float sharpness);

#endif
