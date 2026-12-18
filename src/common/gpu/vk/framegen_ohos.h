/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* HarmonyOS NPU AI optical-flow frame generation (libframegeneration.so, HMS_FG_*_VK): interpolated frames the
   system presents between the game's own. Loaded with dlopen on HarmonyOS only, so a build needs no API 26 SDK
   headers and a device that lacks the library (or the Vulkan AI feature) runs with no frame generation at all.
   Everything recorded here goes into the frame's command buffer on the recording thread, in order with the rest of
   the frame, so that no Vulkan device wait ever happens while a frame is being recorded. */
#ifndef SNX_COMMON_GPU_VK_FRAMEGEN_OHOS_H
#define SNX_COMMON_GPU_VK_FRAMEGEN_OHOS_H
#include <stdint.h>
#include <volk.h>

typedef struct SnxFgOhos SnxFgOhos;

/* Creates the per-device frame generator, resolving libframegeneration.so's symbols once for the process (the handle
   stays resident: 严禁 dlclose) and evaluating the session's activation policy from the process-wide logical device
   rebuild record. Returns NULL only where the arguments cannot make one; an unavailable or blocked generator still
   returns a handle whose dispatch does nothing, so the caller may keep it and shut it down uniformly. */
SnxFgOhos* snx_fg_ohos_init(VkInstance instance, VkPhysicalDevice phys, VkDevice dev,
                            PFN_vkGetInstanceProcAddr get_instance_proc_addr, const char* gpu_name,
                            void (*log_fn)(const char*));

/* Records the frame generation of one finished swapchain image into cb: copies it into the generator's input image,
   then dispatches HMS_FG_Dispatch_VK. Returns 1 when the image was copied and the dispatch recorded, 0 when nothing
   was recorded (unsupported, bypassed, collecting previous frames, or disabled). The caller must have created the
   swapchain with VK_IMAGE_USAGE_TRANSFER_SRC_BIT and must leave the image in PRESENT_SRC_KHR on entry. */
int snx_fg_ohos_dispatch(SnxFgOhos* fg, VkCommandBuffer cb, VkImage swapchain_image, VkFormat swapchain_format,
                         uint32_t width, uint32_t height, uint32_t target_fps, uint64_t submit_id);

/* Retires the active context and its images without waiting for the GPU: they are destroyed by snx_fg_ohos_collect
   once the submission that last used them is done. Call it at a reset or a swapchain rebuild, never with a
   vkDeviceWaitIdle while a frame is being recorded. */
void snx_fg_ohos_reset(SnxFgOhos* fg);

/* Destroys the retired contexts whose last use is at or before finished_submit. Called with the number of finished
   submissions as the rendering thread observes it. */
void snx_fg_ohos_collect(SnxFgOhos* fg, uint64_t finished_submit);

/* Waits the device idle and destroys every context, active and retired: process or logical device teardown only. */
void snx_fg_ohos_shutdown(SnxFgOhos* fg);

/* The process-wide record of a destroyed logical device: a frame generator that ran on one before must not be
   activated again in this session (鸿蒙插帧库 in a rebuilt device is not safe to re-create, see the policy above). */
void snx_fg_ohos_notify_device_destroyed(void);

#endif
