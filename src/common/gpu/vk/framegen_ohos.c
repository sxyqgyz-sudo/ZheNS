/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* HarmonyOS NPU AI optical-flow frame generation (framegen_ohos.h), loaded from libframegeneration.so at run time.
   The ABI below matches HarmonyOS's graphics_game_sdk frame_generation_base.h and frame_generation_vk.h exactly: every
   structure's field order, size and alignment is the library's, so nothing here may be reordered or padded. */
#include "common/gpu/vk/framegen_ohos.h"

#if defined(__OHOS__)

#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The enumerators of frame_generation_base.h, as the library's own values */
#define FG_PREDICTION_INTERPOLATION  0
#define FG_PREDICTION_EXTRAPOLATION  1
#define FG_ME_BASIC                  0
#define FG_ME_ENHANCED               1
#define FG_PRESENT_BY_SYSTEM         1
#define FG_FEATURE_INTERPOLATION_AI_VULKAN 4
#define FG_FRAMES_IN_FLIGHT          2

/* frame_generation_base.h's error codes */
#define FG_SUCCESS                   0
#define FG_INVALID_PARAMETER         401
#define FG_CONTEXT_NOT_CONFIG        1009500001
#define FG_CONTEXT_NOT_ACTIVE        1009500002
#define FG_COLLECTING_PREVIOUS_FRAMES 1009500003

#define FG_MIN_TARGET_FPS            30u
#define FG_MAX_TARGET_FPS            90u
#define FG_MAX_CONSECUTIVE_FAILURES  3u
#define FG_MAX_RETIRED               8u
#define FG_RESIZE_STABLE_FRAMES      2u

/* ------------------------------------------------------------ the library's ABI */
typedef struct SnxFgContextVk SnxFgContextVk;
typedef struct SnxFgImageVk SnxFgImageVk;

typedef struct SnxFgMat4x4 {
    float data[16];
} SnxFgMat4x4;

typedef struct SnxFgAlgorithmModeInfo {
    int32_t prediction_mode; /* FG_PREDICTION_* */
    int32_t me_mode;         /* FG_ME_* */
} SnxFgAlgorithmModeInfo;

typedef struct SnxFgDimension2D {
    uint32_t width;
    uint32_t height;
} SnxFgDimension2D;

typedef struct SnxFgResolutionInfo {
    SnxFgDimension2D input_color;
    SnxFgDimension2D input_depth_stencil;
    SnxFgDimension2D output_color;
} SnxFgResolutionInfo;

typedef struct SnxFgIntegrationInfo {
    int32_t present_mode; /* FG_PRESENT_* */
    bool texture_cached_by_game;
    bool need_flip_input_color;
    bool need_flip_output_color;
} SnxFgIntegrationInfo;

typedef struct SnxFgContextDescriptionVk {
    VkInstance vk_instance;
    VkPhysicalDevice vk_physical_device;
    VkDevice vk_device;
    uint8_t frames_in_flight;
    PFN_vkGetInstanceProcAddr fn_vulkan_loader;
} SnxFgContextDescriptionVk;

typedef struct SnxFgImageFormatVk {
    VkFormat input_color_format;
    VkFormat input_depth_stencil_format;
    VkFormat output_color_format;
} SnxFgImageFormatVk;

typedef struct SnxFgImageSyncVk {
    VkAccessFlags access_mask;
    VkImageLayout layout;
    VkPipelineStageFlags stages;
} SnxFgImageSyncVk;

typedef struct SnxFgImageInfoVk {
    SnxFgImageVk* image;
    SnxFgImageSyncVk initial_sync;
    SnxFgImageSyncVk final_sync;
} SnxFgImageInfoVk;

typedef struct SnxFgDispatchDescriptionVk {
    SnxFgImageInfoVk input_color_info;
    SnxFgImageInfoVk input_depth_stencil_info;
    SnxFgImageInfoVk output_color_info;
    SnxFgMat4x4 view_proj;
    SnxFgMat4x4 inv_view_proj;
    VkCommandBuffer vk_command_buffer;
    uint8_t frame_idx;
} SnxFgDispatchDescriptionVk;

typedef bool (*SnxFgPfnIsSupported)(int32_t);
typedef SnxFgContextVk* (*SnxFgPfnCreateContext)(const SnxFgContextDescriptionVk*);
typedef int32_t (*SnxFgPfnDestroyContext)(SnxFgContextVk**);
typedef int32_t (*SnxFgPfnSetAlgorithmMode)(SnxFgContextVk*, const SnxFgAlgorithmModeInfo*);
typedef int32_t (*SnxFgPfnSetResolution)(SnxFgContextVk*, const SnxFgResolutionInfo*);
typedef int32_t (*SnxFgPfnSetImageFormat)(SnxFgContextVk*, const SnxFgImageFormatVk*);
typedef int32_t (*SnxFgPfnSetIntegrationMode)(SnxFgContextVk*, const SnxFgIntegrationInfo*);
typedef int32_t (*SnxFgPfnSetUiPredictionEnabled)(SnxFgContextVk*, bool);
typedef int32_t (*SnxFgPfnSetTargetFps)(SnxFgContextVk*, int);
typedef SnxFgImageVk* (*SnxFgPfnCreateImage)(SnxFgContextVk*, VkImage, VkImageView);
typedef int32_t (*SnxFgPfnDestroyImage)(SnxFgContextVk*, SnxFgImageVk*);
typedef int32_t (*SnxFgPfnActivate)(SnxFgContextVk*);
typedef int32_t (*SnxFgPfnDeactivate)(SnxFgContextVk*);
typedef int32_t (*SnxFgPfnIsActive)(SnxFgContextVk*, bool*);
typedef int32_t (*SnxFgPfnDispatch)(SnxFgContextVk*, const SnxFgDispatchDescriptionVk*);

/* ------------------------------------------------------------ the process's library */
/* One dlopen for the process, and no dlclose ever: the vendor library keeps state of its own between devices, and
   unloading it under another one is what crashes. The mutex makes the one attempt, by whichever thread gets here
   first. */
typedef struct {
    int attempted;
    int symbols_ready;
    int ai_vk_supported;
    void* handle;
    void* sym_is_supported;
    void* sym_create_context;
    void* sym_destroy_context;
    void* sym_set_algorithm_mode;
    void* sym_set_resolution;
    void* sym_set_image_format;
    void* sym_set_integration_mode;
    void* sym_set_ui_prediction;
    void* sym_set_target_fps;
    void* sym_create_image;
    void* sym_destroy_image;
    void* sym_activate;
    void* sym_deactivate;
    void* sym_is_active;
    void* sym_dispatch;
} SnxFgLibrary;

static SnxFgLibrary g_fg_lib;
static pthread_mutex_t g_fg_lib_mutex = PTHREAD_MUTEX_INITIALIZER;

/* The logical device rebuilds this process has seen, and whether a frame generator was activated on one before: a
   device made again is not a device the vendor library can be created on a second time (see the policy below). */
static _Atomic uint32_t g_fg_destroyed_devices;
static _Atomic int g_fg_activated_current_device;
static _Atomic int g_fg_activated_prior_device;

/* ------------------------------------------------------------ the generator */
typedef struct {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    SnxFgImageVk* fg_image;
} SnxFgImageResource;

typedef struct {
    SnxFgImageResource input;
    SnxFgImageResource output;
} SnxFgSlot;

typedef struct {
    SnxFgContextVk* context;
    int context_active;
    SnxFgSlot slots[FG_FRAMES_IN_FLIGHT];
    uint64_t retire_after_submit;
} SnxFgRetired;

/* 带分档滞回的满帧自动停补状态机：原生帧率稳定达标满 90 帧（约 1.5~3 s）后进入直通，跳过全屏拷贝与 Dispatch，
   但全程保持 Context Active（Deactivate 再 Activate 会触发库内部模型读取失败）；原生帧率回落（12 帧）或深度掉帧
   （6 帧快退）时无缝恢复 Dispatch。支持 30 / 45 / 60 / 90 FPS 分档阈值。 */
typedef struct {
    int bypassed;               /* 0 active, 1 bypassed */
    uint32_t target_fps;
    uint64_t ema_interval_ns;
    uint32_t high_streak;
    uint32_t low_streak;
} SnxFgBypassGate;

enum {
    FG_DECISION_DISPATCH = 0,
    FG_DECISION_ENTER_BYPASS = 1,
    FG_DECISION_BYPASS = 2,
    FG_DECISION_EXIT_BYPASS = 3
};

#define FG_MAX_VALID_INTERVAL_NS  250000000ull
#define FG_SINGLE_FRAME_JITTER_NS 3000000ull
#define FG_ENTER_STREAK_FRAMES    90u
#define FG_EXIT_STREAK_FRAMES     12u

struct SnxFgOhos {
    int initialized;
    int available;
    int library_checked;
    int blocked;             /* a logical device was rebuilt under this session: never activate */
    int fatal_disabled;      /* unrecoverable: missing library/symbols, unsupported GPU/feature, or bad handles */
    int resolution_rejected; /* current surface resolution/aspect rejected; cleared on snx_fg_ohos_reset or resize */
    int portrait_deferred;   /* activation declined while surface was portrait; cleared on swapchain reset */
    uint32_t rejected_w;
    uint32_t rejected_h;
    uint32_t pending_w;
    uint32_t pending_h;
    uint32_t stable_frames;
    int ctx_active;
    int had_context;
    int32_t last_deactivate_rc;
    int32_t last_destroy_rc;

    char gpu_name[256];
    VkInstance instance;
    VkPhysicalDevice phys;
    VkDevice dev;
    PFN_vkGetInstanceProcAddr get_instance_proc_addr;
    void (*log_fn)(const char*);

    /* the Vulkan calls taken through the instance and the device, not volk's globals: this library may be used
       before or after the frontend's loader is up */
    PFN_vkGetPhysicalDeviceMemoryProperties get_phys_mem_props;
    PFN_vkGetDeviceProcAddr get_device_proc;
    PFN_vkCreateImage create_image;
    PFN_vkGetImageMemoryRequirements get_image_reqs;
    PFN_vkAllocateMemory allocate_memory;
    PFN_vkBindImageMemory bind_image_memory;
    PFN_vkCreateImageView create_image_view;
    PFN_vkDestroyImageView destroy_image_view;
    PFN_vkDestroyImage destroy_image;
    PFN_vkFreeMemory free_memory;
    PFN_vkCmdPipelineBarrier cmd_pipeline_barrier;
    PFN_vkCmdCopyImage cmd_copy_image;
    PFN_vkCmdBlitImage cmd_blit_image;
    PFN_vkDeviceWaitIdle device_wait_idle;

    /* the library's, taken once for the process */
    SnxFgPfnIsSupported fn_is_supported;
    SnxFgPfnCreateContext fn_create_context;
    SnxFgPfnDestroyContext fn_destroy_context;
    SnxFgPfnSetAlgorithmMode fn_set_algorithm_mode;
    SnxFgPfnSetResolution fn_set_resolution;
    SnxFgPfnSetImageFormat fn_set_image_format;
    SnxFgPfnSetIntegrationMode fn_set_integration_mode;
    SnxFgPfnSetUiPredictionEnabled fn_set_ui_prediction;
    SnxFgPfnSetTargetFps fn_set_target_fps;
    SnxFgPfnCreateImage fn_create_fg_image;
    SnxFgPfnDestroyImage fn_destroy_fg_image;
    SnxFgPfnActivate fn_activate;
    SnxFgPfnDeactivate fn_deactivate;
    SnxFgPfnIsActive fn_is_active;
    SnxFgPfnDispatch fn_dispatch;

    SnxFgContextVk* ctx;
    SnxFgSlot slots[FG_FRAMES_IN_FLIGHT];
    SnxFgRetired* retired;
    uint32_t n_retired;
    uint32_t cap_retired;
    uint64_t last_finished_submit;
    uint64_t last_used_submit;
    int has_usage;
    uint32_t width;
    uint32_t height;
    uint32_t target_fps;
    uint8_t frame_idx;

    uint64_t dispatch_ok;
    uint64_t dispatch_collect;
    uint64_t dispatch_fail;
    uint64_t bypass_skipped;
    uint64_t bypass_enters;
    uint64_t bypass_resumes;
    uint64_t last_dispatch_ns;
    SnxFgBypassGate gate;
    uint32_t consecutive_fails;
    int32_t last_dispatch_rc;
    int logged_first_ok;
    int logged_first_collect;
};

/* ------------------------------------------------------------ small helpers */
static void fg_logf(const SnxFgOhos* fg, const char* fmt, ...) {
    char msg[512];
    va_list ap;
    if (!fg || !fg->log_fn) return;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fg->log_fn(msg);
}

static uint64_t fg_mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint32_t fg_clamp_fps(uint32_t fps) {
    if (fps < FG_MIN_TARGET_FPS) return FG_MIN_TARGET_FPS;
    if (fps > FG_MAX_TARGET_FPS) return FG_MAX_TARGET_FPS;
    return fps;
}

/* name holds model, where an upper case letter of name is its lower case one ("Maleoon 935" for "maleoon 935") */
static int fg_name_holds(const char* name, const char* model) {
    const size_t n = strlen(model);
    for (const char* p = name; *p; p++) {
        size_t i = 0;
        while (i < n && p[i]) {
            char a = p[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (a != model[i]) break;
            i++;
        }
        if (i == n) return 1;
    }
    return 0;
}

/* ------------------------------------------------------------ the bypass state machine */
static void fg_gate_reset(SnxFgBypassGate* g, uint32_t target_fps) {
    g->bypassed = 0;
    g->target_fps = target_fps;
    g->ema_interval_ns = 0;
    g->high_streak = 0;
    g->low_streak = 0;
}

static double fg_gate_fps(const SnxFgBypassGate* g) {
    return g->ema_interval_ns ? 1000000000.0 / (double)g->ema_interval_ns : 0.0;
}

static void fg_gate_thresholds_ns(uint32_t target_fps, uint64_t* enter_max_ns, uint64_t* exit_min_ns,
                                  uint64_t* fast_exit_min_ns) {
    /* Tiered hysteresis thresholds (x10 fixed-point FPS to support 28.5 FPS cleanly):
       - 30 FPS target: enter >= 28.5 FPS, exit <= 26.0 FPS, fast exit <= 22.0 FPS
       - 45 FPS target: enter >= 43.0 FPS, exit <= 40.0 FPS, fast exit <= 35.0 FPS
       - 60 FPS target: enter >= 57.0 FPS, exit <= 54.0 FPS, fast exit <= 48.0 FPS
       - 90 FPS target: enter >= 86.0 FPS, exit <= 82.0 FPS, fast exit <= 74.0 FPS */
    uint32_t enter_fps10, exit_fps10, fast_fps10;
    if (target_fps <= 35u) {
        enter_fps10 = 285u;
        exit_fps10 = 260u;
        fast_fps10 = 220u;
    } else if (target_fps <= 50u) {
        enter_fps10 = 430u;
        exit_fps10 = 400u;
        fast_fps10 = 350u;
    } else if (target_fps <= 75u) {
        enter_fps10 = 570u;
        exit_fps10 = 540u;
        fast_fps10 = 480u;
    } else {
        enter_fps10 = 860u;
        exit_fps10 = 820u;
        fast_fps10 = 740u;
    }
    *enter_max_ns = 10000000000ull / (uint64_t)enter_fps10;
    *exit_min_ns = 10000000000ull / (uint64_t)exit_fps10;
    *fast_exit_min_ns = 10000000000ull / (uint64_t)fast_fps10;
}

static int fg_gate_observe(SnxFgBypassGate* g, uint64_t interval_ns, uint32_t target_fps) {
    uint64_t enter_max_ns, exit_min_ns, fast_exit_min_ns;
    if (target_fps < FG_MIN_TARGET_FPS) {
        const int was_bypassed = g->bypassed;
        fg_gate_reset(g, target_fps);
        return was_bypassed ? FG_DECISION_EXIT_BYPASS : FG_DECISION_DISPATCH;
    }
    if (g->target_fps != 0 && g->target_fps != target_fps) {
        const int was_bypassed = g->bypassed;
        fg_gate_reset(g, target_fps);
        return was_bypassed ? FG_DECISION_EXIT_BYPASS : FG_DECISION_DISPATCH;
    }
    g->target_fps = target_fps;
    if (interval_ns == 0 || interval_ns > FG_MAX_VALID_INTERVAL_NS) {
        g->high_streak = 0;
        return g->bypassed ? FG_DECISION_BYPASS : FG_DECISION_DISPATCH;
    }
    if (g->ema_interval_ns == 0)
        g->ema_interval_ns = interval_ns;
    else
        g->ema_interval_ns = (g->ema_interval_ns * 7ull + interval_ns) / 8ull;

    fg_gate_thresholds_ns(target_fps, &enter_max_ns, &exit_min_ns, &fast_exit_min_ns);

    if (!g->bypassed) {
        if (g->ema_interval_ns <= enter_max_ns && interval_ns <= enter_max_ns + FG_SINGLE_FRAME_JITTER_NS) {
            g->high_streak++;
            if (g->high_streak >= FG_ENTER_STREAK_FRAMES) {
                g->bypassed = 1;
                g->high_streak = 0;
                g->low_streak = 0;
                return FG_DECISION_ENTER_BYPASS;
            }
        } else
            g->high_streak = 0;
        return FG_DECISION_DISPATCH;
    }
    if (interval_ns >= fast_exit_min_ns)
        g->low_streak += 2u;
    else if (interval_ns >= exit_min_ns || g->ema_interval_ns >= exit_min_ns)
        g->low_streak += 1u;
    else
        g->low_streak = 0;
    if (g->low_streak >= FG_EXIT_STREAK_FRAMES) {
        g->bypassed = 0;
        g->high_streak = 0;
        g->low_streak = 0;
        return FG_DECISION_EXIT_BYPASS;
    }
    return FG_DECISION_BYPASS;
}

/* ------------------------------------------------------------ symbols */
static int fg_sym(void* lib, const char* name, void* dst, size_t size) {
    void* sym = dlsym(lib, name);
    if (!sym) return 0;
    memcpy(dst, &sym, size);
    return 1;
}

static int fg_load_device_calls(SnxFgOhos* fg) {
    PFN_vkGetDeviceProcAddr gdpa;
    fg->get_phys_mem_props =
        (PFN_vkGetPhysicalDeviceMemoryProperties)fg->get_instance_proc_addr(fg->instance,
                                                                          "vkGetPhysicalDeviceMemoryProperties");
    fg->get_device_proc =
        (PFN_vkGetDeviceProcAddr)fg->get_instance_proc_addr(fg->instance, "vkGetDeviceProcAddr");
    if (!fg->get_phys_mem_props || !fg->get_device_proc) return 0;
    gdpa = fg->get_device_proc;
    fg->create_image = (PFN_vkCreateImage)gdpa(fg->dev, "vkCreateImage");
    fg->get_image_reqs = (PFN_vkGetImageMemoryRequirements)gdpa(fg->dev, "vkGetImageMemoryRequirements");
    fg->allocate_memory = (PFN_vkAllocateMemory)gdpa(fg->dev, "vkAllocateMemory");
    fg->bind_image_memory = (PFN_vkBindImageMemory)gdpa(fg->dev, "vkBindImageMemory");
    fg->create_image_view = (PFN_vkCreateImageView)gdpa(fg->dev, "vkCreateImageView");
    fg->destroy_image_view = (PFN_vkDestroyImageView)gdpa(fg->dev, "vkDestroyImageView");
    fg->destroy_image = (PFN_vkDestroyImage)gdpa(fg->dev, "vkDestroyImage");
    fg->free_memory = (PFN_vkFreeMemory)gdpa(fg->dev, "vkFreeMemory");
    fg->cmd_pipeline_barrier = (PFN_vkCmdPipelineBarrier)gdpa(fg->dev, "vkCmdPipelineBarrier");
    fg->cmd_copy_image = (PFN_vkCmdCopyImage)gdpa(fg->dev, "vkCmdCopyImage");
    fg->cmd_blit_image = (PFN_vkCmdBlitImage)gdpa(fg->dev, "vkCmdBlitImage");
    fg->device_wait_idle = (PFN_vkDeviceWaitIdle)gdpa(fg->dev, "vkDeviceWaitIdle");
    return fg->create_image && fg->get_image_reqs && fg->allocate_memory && fg->bind_image_memory &&
           fg->create_image_view && fg->destroy_image_view && fg->destroy_image && fg->free_memory &&
           fg->cmd_pipeline_barrier && fg->cmd_copy_image && fg->cmd_blit_image && fg->device_wait_idle;
}

static int fg_library_ready(SnxFgOhos* fg) {
    int ready, supported, has_query;
    if (fg->library_checked) return fg->fn_dispatch != NULL;
    fg->library_checked = 1;

    pthread_mutex_lock(&g_fg_lib_mutex);
    if (!g_fg_lib.attempted) {
        g_fg_lib.attempted = 1;
        g_fg_lib.handle = dlopen("libframegeneration.so", RTLD_NOW | RTLD_LOCAL);
        if (g_fg_lib.handle) {
            SnxFgPfnIsSupported is_supported = NULL;
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_IsFrameGenerationSupported", &g_fg_lib.sym_is_supported,
                         sizeof g_fg_lib.sym_is_supported);
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_CreateContext_VK", &g_fg_lib.sym_create_context,
                         sizeof g_fg_lib.sym_create_context);
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_DestroyContext_VK", &g_fg_lib.sym_destroy_context,
                         sizeof g_fg_lib.sym_destroy_context);
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_SetAlgorithmMode_VK", &g_fg_lib.sym_set_algorithm_mode,
                         sizeof g_fg_lib.sym_set_algorithm_mode);
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_SetResolution_VK", &g_fg_lib.sym_set_resolution,
                         sizeof g_fg_lib.sym_set_resolution);
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_SetImageFormat_VK", &g_fg_lib.sym_set_image_format,
                         sizeof g_fg_lib.sym_set_image_format);
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_SetIntegrationMode_VK", &g_fg_lib.sym_set_integration_mode,
                         sizeof g_fg_lib.sym_set_integration_mode);
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_SetUiPredictionEnabled_VK", &g_fg_lib.sym_set_ui_prediction,
                         sizeof g_fg_lib.sym_set_ui_prediction);
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_SetTargetFps_VK", &g_fg_lib.sym_set_target_fps,
                         sizeof g_fg_lib.sym_set_target_fps);
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_CreateImage_VK", &g_fg_lib.sym_create_image,
                         sizeof g_fg_lib.sym_create_image);
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_DestroyImage_VK", &g_fg_lib.sym_destroy_image,
                         sizeof g_fg_lib.sym_destroy_image);
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_Activate_VK", &g_fg_lib.sym_activate,
                         sizeof g_fg_lib.sym_activate);
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_Deactivate_VK", &g_fg_lib.sym_deactivate,
                         sizeof g_fg_lib.sym_deactivate);
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_IsActive_VK", &g_fg_lib.sym_is_active,
                         sizeof g_fg_lib.sym_is_active);
            (void)fg_sym(g_fg_lib.handle, "HMS_FG_Dispatch_VK", &g_fg_lib.sym_dispatch,
                         sizeof g_fg_lib.sym_dispatch);

            g_fg_lib.symbols_ready = g_fg_lib.sym_create_context && g_fg_lib.sym_destroy_context &&
                                     g_fg_lib.sym_set_algorithm_mode && g_fg_lib.sym_set_resolution &&
                                     g_fg_lib.sym_set_image_format && g_fg_lib.sym_set_integration_mode &&
                                     g_fg_lib.sym_set_target_fps && g_fg_lib.sym_create_image &&
                                     g_fg_lib.sym_destroy_image && g_fg_lib.sym_activate &&
                                     g_fg_lib.sym_deactivate && g_fg_lib.sym_dispatch;
            if (g_fg_lib.symbols_ready && g_fg_lib.sym_is_supported) {
                memcpy(&is_supported, &g_fg_lib.sym_is_supported, sizeof is_supported);
                g_fg_lib.ai_vk_supported = is_supported && is_supported(FG_FEATURE_INTERPOLATION_AI_VULKAN);
            }
        }
    }
    memcpy(&fg->fn_is_supported, &g_fg_lib.sym_is_supported, sizeof fg->fn_is_supported);
    memcpy(&fg->fn_create_context, &g_fg_lib.sym_create_context, sizeof fg->fn_create_context);
    memcpy(&fg->fn_destroy_context, &g_fg_lib.sym_destroy_context, sizeof fg->fn_destroy_context);
    memcpy(&fg->fn_set_algorithm_mode, &g_fg_lib.sym_set_algorithm_mode, sizeof fg->fn_set_algorithm_mode);
    memcpy(&fg->fn_set_resolution, &g_fg_lib.sym_set_resolution, sizeof fg->fn_set_resolution);
    memcpy(&fg->fn_set_image_format, &g_fg_lib.sym_set_image_format, sizeof fg->fn_set_image_format);
    memcpy(&fg->fn_set_integration_mode, &g_fg_lib.sym_set_integration_mode, sizeof fg->fn_set_integration_mode);
    memcpy(&fg->fn_set_ui_prediction, &g_fg_lib.sym_set_ui_prediction, sizeof fg->fn_set_ui_prediction);
    memcpy(&fg->fn_set_target_fps, &g_fg_lib.sym_set_target_fps, sizeof fg->fn_set_target_fps);
    memcpy(&fg->fn_create_fg_image, &g_fg_lib.sym_create_image, sizeof fg->fn_create_fg_image);
    memcpy(&fg->fn_destroy_fg_image, &g_fg_lib.sym_destroy_image, sizeof fg->fn_destroy_fg_image);
    memcpy(&fg->fn_activate, &g_fg_lib.sym_activate, sizeof fg->fn_activate);
    memcpy(&fg->fn_deactivate, &g_fg_lib.sym_deactivate, sizeof fg->fn_deactivate);
    memcpy(&fg->fn_is_active, &g_fg_lib.sym_is_active, sizeof fg->fn_is_active);
    memcpy(&fg->fn_dispatch, &g_fg_lib.sym_dispatch, sizeof fg->fn_dispatch);
    ready = g_fg_lib.symbols_ready;
    supported = g_fg_lib.ai_vk_supported;
    has_query = g_fg_lib.sym_is_supported != NULL;
    pthread_mutex_unlock(&g_fg_lib_mutex);

    if (!g_fg_lib.handle) {
        fg->available = 0;
        fg->fatal_disabled = 1;
        fg_logf(fg, "OHOS_FG_RUNTIME available=0 reason=dlopen_failed");
        return 0;
    }
    if (!ready) {
        fg->available = 0;
        fg->fatal_disabled = 1;
        fg_logf(fg, "OHOS_FG_RUNTIME available=0 reason=missing_required_symbols");
        return 0;
    }
    if (!supported) {
        fg->available = 0;
        fg->fatal_disabled = 1;
        fg_logf(fg, "OHOS_FG_RUNTIME available=0 reason=ai_vk_unsupported query_sym=%d", has_query);
        return 0;
    }
    fg_logf(fg, "OHOS_FG_RUNTIME available=1 mode=INTERPOLATION_AI_VULKAN present=SYSTEM gpu=%s "
                "destroyed_devices=%u",
            fg->gpu_name, (unsigned)atomic_load_explicit(&g_fg_destroyed_devices, memory_order_acquire));
    return 1;
}

/* ------------------------------------------------------------ images and contexts */
static int fg_find_memory_type(const SnxFgOhos* fg, uint32_t type_bits, VkMemoryPropertyFlags flags,
                               uint32_t* out_index) {
    VkPhysicalDeviceMemoryProperties props;
    uint32_t i;
    if (fg->phys == VK_NULL_HANDLE) return 0;
    memset(&props, 0, sizeof props);
    fg->get_phys_mem_props(fg->phys, &props);
    for (i = 0; i < props.memoryTypeCount; i++) {
        if ((type_bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & flags) == flags) {
            *out_index = i;
            return 1;
        }
    }
    return 0;
}

static void fg_destroy_image_resource(SnxFgOhos* fg, SnxFgContextVk* ctx, SnxFgImageResource* res) {
    if (res->fg_image && ctx && fg->fn_destroy_fg_image) {
        (void)fg->fn_destroy_fg_image(ctx, res->fg_image);
        res->fg_image = NULL;
    }
    if (fg->dev != VK_NULL_HANDLE) {
        if (res->view != VK_NULL_HANDLE) {
            fg->destroy_image_view(fg->dev, res->view, NULL);
            res->view = VK_NULL_HANDLE;
        }
        if (res->image != VK_NULL_HANDLE) {
            fg->destroy_image(fg->dev, res->image, NULL);
            res->image = VK_NULL_HANDLE;
        }
        if (res->memory != VK_NULL_HANDLE) {
            fg->free_memory(fg->dev, res->memory, NULL);
            res->memory = VK_NULL_HANDLE;
        }
    }
}

static int fg_create_image_resource(SnxFgOhos* fg, uint32_t width, uint32_t height, VkImageUsageFlags usage,
                                    SnxFgImageResource* out) {
    VkImageCreateInfo ci;
    VkMemoryRequirements req;
    VkMemoryAllocateInfo ai;
    VkImageViewCreateInfo vi;
    uint32_t mem_type = 0;

    memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ci.extent.width = width;
    ci.extent.height = height;
    ci.extent.depth = 1;
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (fg->create_image(fg->dev, &ci, NULL, &out->image) != VK_SUCCESS) {
        fg_destroy_image_resource(fg, fg->ctx, out);
        return 0;
    }

    memset(&req, 0, sizeof req);
    fg->get_image_reqs(fg->dev, out->image, &req);
    if (!fg_find_memory_type(fg, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &mem_type)) {
        fg_destroy_image_resource(fg, fg->ctx, out);
        return 0;
    }
    memset(&ai, 0, sizeof ai);
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = mem_type;
    if (fg->allocate_memory(fg->dev, &ai, NULL, &out->memory) != VK_SUCCESS ||
        fg->bind_image_memory(fg->dev, out->image, out->memory, 0) != VK_SUCCESS) {
        fg_destroy_image_resource(fg, fg->ctx, out);
        return 0;
    }

    memset(&vi, 0, sizeof vi);
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = out->image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    if (fg->create_image_view(fg->dev, &vi, NULL, &out->view) != VK_SUCCESS) {
        fg_destroy_image_resource(fg, fg->ctx, out);
        return 0;
    }
    return 1;
}

static void fg_destroy_retired(SnxFgOhos* fg, SnxFgRetired* r) {
    uint32_t i;
    if (r->context && r->context_active && fg->fn_deactivate) {
        fg->last_deactivate_rc = fg->fn_deactivate(r->context);
        r->context_active = 0;
    }
    for (i = 0; i < FG_FRAMES_IN_FLIGHT; i++) {
        fg_destroy_image_resource(fg, r->context, &r->slots[i].input);
        fg_destroy_image_resource(fg, r->context, &r->slots[i].output);
    }
    if (r->context && fg->fn_destroy_context) {
        SnxFgContextVk* ctx = r->context;
        fg->last_destroy_rc = fg->fn_destroy_context(&ctx);
    }
    r->context = NULL;
    r->context_active = 0;
}

static void fg_clear_active(SnxFgOhos* fg) {
    fg->ctx = NULL;
    fg->ctx_active = 0;
    memset(fg->slots, 0, sizeof fg->slots);
    fg->width = 0;
    fg->height = 0;
    fg->frame_idx = 0;
    fg->last_dispatch_ns = 0;
    fg->last_used_submit = 0;
    fg->has_usage = 0;
    fg_gate_reset(&fg->gate, fg->target_fps);
}

/* The retired context waits for the submission that last used it: pushing is the only way a context leaves service
   while the GPU may still read its images (no vkDeviceWaitIdle while a frame is being recorded). A push that cannot
   grow the list drops the context untracked rather than freeing images in flight: a leak it never reaches in practice
   beats a GPU fault. */
static int fg_push_retired(SnxFgOhos* fg, const SnxFgRetired* r) {
    if (fg->n_retired == fg->cap_retired) {
        uint32_t cap = fg->cap_retired ? fg->cap_retired * 2u : 4u;
        SnxFgRetired* p = (SnxFgRetired*)realloc(fg->retired, (size_t)cap * sizeof *p);
        if (!p) {
            fg_logf(fg, "OHOS_FG_RUNTIME retired_push_failed count=%u: the context is dropped", fg->n_retired);
            return 0;
        }
        fg->retired = p;
        fg->cap_retired = cap;
    }
    fg->retired[fg->n_retired++] = *r;
    return 1;
}

static void fg_retire_current(SnxFgOhos* fg) {
    int has_any = fg->ctx != NULL;
    uint32_t i;
    if (!has_any) {
        for (i = 0; i < FG_FRAMES_IN_FLIGHT; i++) {
            if (fg->slots[i].input.image != VK_NULL_HANDLE || fg->slots[i].input.fg_image != NULL ||
                fg->slots[i].output.image != VK_NULL_HANDLE || fg->slots[i].output.fg_image != NULL) {
                has_any = 1;
                break;
            }
        }
    }
    if (has_any) {
        SnxFgRetired r;
        memset(&r, 0, sizeof r);
        r.context = fg->ctx;
        r.context_active = fg->ctx_active;
        memcpy(r.slots, fg->slots, sizeof r.slots);
        r.retire_after_submit = fg->last_used_submit;
        if (!fg->has_usage || fg->last_finished_submit >= r.retire_after_submit)
            fg_destroy_retired(fg, &r); /* nothing recorded used it */
        else
            (void)fg_push_retired(fg, &r);
    }
    fg_clear_active(fg);
}

static void fg_collect(SnxFgOhos* fg, uint64_t finished_submit) {
    uint32_t i, keep = 0;
    if (finished_submit > fg->last_finished_submit) fg->last_finished_submit = finished_submit;
    if (fg->dev == VK_NULL_HANDLE || fg->n_retired == 0) return;
    for (i = 0; i < fg->n_retired; i++) {
        if (fg->last_finished_submit >= fg->retired[i].retire_after_submit)
            fg_destroy_retired(fg, &fg->retired[i]);
        else {
            if (keep != i) fg->retired[keep] = fg->retired[i];
            keep++;
        }
    }
    fg->n_retired = keep;
}

static void fg_destroy_context_and_slots(SnxFgOhos* fg, int wait_idle) {
    SnxFgRetired active;
    uint32_t i;
    const int has_work = fg->ctx != NULL || fg->width != 0 || fg->n_retired != 0;
    if (wait_idle && fg->dev != VK_NULL_HANDLE && has_work && fg->device_wait_idle) fg->device_wait_idle(fg->dev);
    for (i = 0; i < fg->n_retired; i++) fg_destroy_retired(fg, &fg->retired[i]);
    fg->n_retired = 0;
    memset(&active, 0, sizeof active);
    active.context = fg->ctx;
    active.context_active = fg->ctx_active;
    memcpy(active.slots, fg->slots, sizeof active.slots);
    fg_destroy_retired(fg, &active);
    fg_clear_active(fg);
}

static int fg_ensure_context(SnxFgOhos* fg, uint32_t width, uint32_t height, uint32_t target_fps) {
    SnxFgContextDescriptionVk desc;
    SnxFgAlgorithmModeInfo alg;
    SnxFgResolutionInfo res;
    SnxFgImageFormatVk fmt;
    SnxFgIntegrationInfo integration;
    int32_t alg_rc, res_rc, fmt_rc, int_rc, ui_rc, fps_rc, act_rc;
    uint32_t clamped_fps;
    int slots_ok = 1;
    uint32_t i;

    if (!fg->available || fg->blocked || fg->fatal_disabled || fg->resolution_rejected || fg->portrait_deferred ||
        width < 2 || height < 2)
        return 0;
    fg_collect(fg, fg->last_finished_submit);
    if (!fg_library_ready(fg)) return 0;

    clamped_fps = fg_clamp_fps(target_fps);
    if (fg->ctx && fg->ctx_active && fg->width == width && fg->height == height) {
        if (fg->target_fps != clamped_fps) {
            const int32_t rc = fg->fn_set_target_fps(fg->ctx, (int)clamped_fps);
            if (rc == FG_SUCCESS) {
                fg->target_fps = clamped_fps;
                fg_logf(fg, "OHOS_FG_RUNTIME update_target_fps=%u rc=0", fg->target_fps);
            }
        }
        return 1;
    }

    if (fg->ctx != NULL || fg->width != 0) fg_retire_current(fg);
    /* the old context's images are still in flight: a second one is made once the fence has taken them */
    if (fg->n_retired != 0) return 0;

    memset(&desc, 0, sizeof desc);
    desc.vk_instance = fg->instance;
    desc.vk_physical_device = fg->phys;
    desc.vk_device = fg->dev;
    desc.frames_in_flight = FG_FRAMES_IN_FLIGHT;
    desc.fn_vulkan_loader = fg->get_instance_proc_addr;

    /* the device is marked as one the library ran on before the context is made, so that a failure halfway still
       blocks a rebuild of it */
    atomic_store_explicit(&g_fg_activated_current_device, 1, memory_order_release);
    fg->ctx = fg->fn_create_context(&desc);
    if (!fg->ctx) {
        fg->resolution_rejected = 1;
        fg->rejected_w = width;
        fg->rejected_h = height;
        fg_logf(fg, "OHOS_FG_RUNTIME init=0 reason=create_context_null resolution_rejected=1 w=%u h=%u targetFps=%u",
                width, height, clamped_fps);
        return 0;
    }
    fg->had_context = 1;

    alg.prediction_mode = FG_PREDICTION_INTERPOLATION;
    alg.me_mode = FG_ME_ENHANCED;
    alg_rc = fg->fn_set_algorithm_mode(fg->ctx, &alg);

    memset(&res, 0, sizeof res);
    res.input_color.width = width;
    res.input_color.height = height;
    res.output_color.width = width;
    res.output_color.height = height;
    res_rc = fg->fn_set_resolution(fg->ctx, &res);

    memset(&fmt, 0, sizeof fmt);
    fmt.input_color_format = VK_FORMAT_R8G8B8A8_UNORM;
    fmt.input_depth_stencil_format = VK_FORMAT_UNDEFINED;
    fmt.output_color_format = VK_FORMAT_R8G8B8A8_UNORM;
    fmt_rc = fg->fn_set_image_format(fg->ctx, &fmt);

    memset(&integration, 0, sizeof integration);
    integration.present_mode = FG_PRESENT_BY_SYSTEM;
    integration.texture_cached_by_game = false;
    integration.need_flip_input_color = false;
    integration.need_flip_output_color = false;
    int_rc = fg->fn_set_integration_mode(fg->ctx, &integration);

    ui_rc = fg->fn_set_ui_prediction ? fg->fn_set_ui_prediction(fg->ctx, false) : 0;
    fps_rc = fg->fn_set_target_fps(fg->ctx, (int)clamped_fps);

    if (alg_rc == FG_SUCCESS && res_rc == FG_SUCCESS && fmt_rc == FG_SUCCESS && int_rc == FG_SUCCESS &&
        fps_rc == FG_SUCCESS) {
        const VkImageUsageFlags input_usage =
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
        const VkImageUsageFlags output_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                               VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                               VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        for (i = 0; i < FG_FRAMES_IN_FLIGHT; i++) {
            if (!fg_create_image_resource(fg, width, height, input_usage, &fg->slots[i].input) ||
                !fg_create_image_resource(fg, width, height, output_usage, &fg->slots[i].output)) {
                slots_ok = 0;
                break;
            }
            fg->slots[i].input.fg_image = fg->fn_create_fg_image(fg->ctx, fg->slots[i].input.image,
                                                                fg->slots[i].input.view);
            fg->slots[i].output.fg_image = fg->fn_create_fg_image(fg->ctx, fg->slots[i].output.image,
                                                                 fg->slots[i].output.view);
            if (!fg->slots[i].input.fg_image || !fg->slots[i].output.fg_image) {
                slots_ok = 0;
                break;
            }
        }
    } else
        slots_ok = 0;

    act_rc = FG_CONTEXT_NOT_CONFIG;
    bool queried_active = true;
    int32_t is_active_rc = 0;
    if (slots_ok) {
        atomic_store_explicit(&g_fg_activated_current_device, 1, memory_order_release);
        act_rc = fg->fn_activate(fg->ctx);
        if (act_rc == FG_SUCCESS && fg->fn_is_active) {
            queried_active = false;
            is_active_rc = fg->fn_is_active(fg->ctx, &queried_active);
        }
    }

    const int activate_ok = slots_ok && act_rc == FG_SUCCESS && (is_active_rc != FG_SUCCESS || queried_active);
    const int is_portrait = width < height;
    fg_logf(fg, "OHOS_FG_RUNTIME init=%d w=%u h=%u portrait=%d targetFps=%u present=SYSTEM inFlight=%u alg_rc=%d "
                "res_rc=%d fmt_rc=%d int_rc=%d ui_rc=%d fps_rc=%d slots=%d act_rc=%d is_active=%d is_active_rc=%d",
            activate_ok, width, height, is_portrait, clamped_fps, (unsigned)FG_FRAMES_IN_FLIGHT, alg_rc, res_rc,
            fmt_rc, int_rc, ui_rc, fps_rc, slots_ok, act_rc, queried_active ? 1 : 0, is_active_rc);

    if (!activate_ok) {
        /* the new context is referenced by no command buffer yet: it goes without waiting */
        SnxFgRetired failed;
        memset(&failed, 0, sizeof failed);
        failed.context = fg->ctx;
        memcpy(failed.slots, fg->slots, sizeof failed.slots);
        fg_destroy_retired(fg, &failed);
        fg_clear_active(fg);
        fg->resolution_rejected = 1;
        fg->rejected_w = width;
        fg->rejected_h = height;
        if (is_portrait) {
            /* Portrait swapchains may be rejected by NPU models; defer until swapchain resets to landscape. */
            fg->portrait_deferred = 1;
        }
        return 0;
    }

    fg->ctx_active = 1;
    fg->width = width;
    fg->height = height;
    fg->target_fps = clamped_fps;
    fg->frame_idx = 0;
    fg->consecutive_fails = 0;
    return 1;
}

/* ------------------------------------------------------------ the public interface */
SnxFgOhos* snx_fg_ohos_init(VkInstance instance, VkPhysicalDevice phys, VkDevice dev,
                            PFN_vkGetInstanceProcAddr get_instance_proc_addr, const char* gpu_name,
                            void (*log_fn)(const char*)) {
    SnxFgOhos* fg = (SnxFgOhos*)calloc(1, sizeof *fg);
    uint32_t destroyed;
    int prior;
    if (!fg) return NULL;
    fg->log_fn = log_fn;
    snprintf(fg->gpu_name, sizeof fg->gpu_name, "%s", gpu_name ? gpu_name : "");
    fg->instance = instance;
    fg->phys = phys;
    fg->dev = dev;
    fg->get_instance_proc_addr = get_instance_proc_addr;
    fg->target_fps = 60;
    fg->initialized = 1;

    if (instance == VK_NULL_HANDLE || phys == VK_NULL_HANDLE || dev == VK_NULL_HANDLE ||
        get_instance_proc_addr == NULL) {
        fg_logf(fg, "OHOS_FG_RUNTIME available=0 reason=invalid_vulkan_handles");
        fg->fatal_disabled = 1;
        return fg;
    }
    if (!fg_load_device_calls(fg)) {
        fg_logf(fg, "OHOS_FG_RUNTIME available=0 reason=missing_vulkan_device_calls");
        fg->fatal_disabled = 1;
        return fg;
    }

    /* 逻辑设备重建保护：在已经销毁过逻辑设备的进程里，只要前一设备激活过插帧，或 GPU 是 Maleoon 935 家族，
       就永久禁止本会话激活（华为插帧库在重建设备上二次创建会崩溃或返回错误状态）。 */
    destroyed = atomic_load_explicit(&g_fg_destroyed_devices, memory_order_acquire);
    prior = atomic_load_explicit(&g_fg_activated_prior_device, memory_order_acquire);
    if (destroyed == 0) {
        fg->available = 1;
        return fg;
    }
    if (prior) {
        fg->blocked = 1;
        fg->fatal_disabled = 1;
        fg_logf(fg, "OHOS_FG_RUNTIME available=0 reason=blocked_prior_fg_device_rebuilt gpu=%s destroyed_devices=%u "
                    "prior_fg_activated=1",
                fg->gpu_name, (unsigned)destroyed);
        return fg;
    }
    if (fg_name_holds(fg->gpu_name, "maleoon 935") || fg_name_holds(fg->gpu_name, "maleoon935")) {
        fg->blocked = 1;
        fg->fatal_disabled = 1;
        fg_logf(fg, "OHOS_FG_RUNTIME available=0 reason=blocked_maleoon935_after_device_rebuild gpu=%s "
                    "destroyed_devices=%u prior_fg_activated=0",
                fg->gpu_name, (unsigned)destroyed);
        return fg;
    }
    fg->available = 1;
    return fg;
}

void snx_fg_ohos_reset(SnxFgOhos* fg) {
    if (!fg || !fg->initialized) return;
    /* recording continues right after this: the context waits for the fence, no vkDeviceWaitIdle here */
    fg_retire_current(fg);
    fg_collect(fg, fg->last_finished_submit);
    fg->consecutive_fails = 0;
    fg->portrait_deferred = 0;
    fg->resolution_rejected = 0;
    fg->rejected_w = 0;
    fg->rejected_h = 0;
    fg->pending_w = 0;
    fg->pending_h = 0;
    fg->stable_frames = 0;
}

void snx_fg_ohos_collect(SnxFgOhos* fg, uint64_t finished_submit) {
    if (!fg || !fg->initialized) return;
    fg_collect(fg, finished_submit);
}

void snx_fg_ohos_shutdown(SnxFgOhos* fg) {
    if (!fg || !fg->initialized) return;
    fg_destroy_context_and_slots(fg, 1);
    if (fg->had_context || fg->dispatch_ok || fg->dispatch_collect || fg->dispatch_fail || fg->bypass_skipped) {
        fg_logf(fg, "OHOS_FG_RUNTIME shutdown ok=%llu collect=%llu fail=%llu last_rc=%d targetFps=%u "
                    "bypass_enters=%llu bypass_resumes=%llu bypass_skipped=%llu deact_rc=%d destroy_rc=%d "
                    "destroyed_devices=%u",
                (unsigned long long)fg->dispatch_ok, (unsigned long long)fg->dispatch_collect,
                (unsigned long long)fg->dispatch_fail, fg->last_dispatch_rc, fg->target_fps,
                (unsigned long long)fg->bypass_enters, (unsigned long long)fg->bypass_resumes,
                (unsigned long long)fg->bypass_skipped, fg->last_deactivate_rc, fg->last_destroy_rc,
                (unsigned)atomic_load_explicit(&g_fg_destroyed_devices, memory_order_acquire));
    }
    free(fg->retired);
    /* the library's handle stays resident for the process: never dlclose it */
    fg->initialized = 0;
    fg->available = 0;
    fg->dev = VK_NULL_HANDLE;
    fg->phys = VK_NULL_HANDLE;
    fg->instance = VK_NULL_HANDLE;
    free(fg);
}

void snx_fg_ohos_notify_device_destroyed(void) {
    if (atomic_exchange_explicit(&g_fg_activated_current_device, 0, memory_order_acq_rel))
        atomic_store_explicit(&g_fg_activated_prior_device, 1, memory_order_release);
    atomic_fetch_add_explicit(&g_fg_destroyed_devices, 1u, memory_order_acq_rel);
}

int snx_fg_ohos_dispatch(SnxFgOhos* fg, VkCommandBuffer cb, VkImage swapchain_image, VkFormat swapchain_format,
                         uint32_t width, uint32_t height, uint32_t target_fps, uint64_t submit_id) {
    uint64_t now_ns, interval_ns;
    uint32_t clamped_fps, fg_w, fg_h;
    SnxFgSlot* slot;
    VkImageMemoryBarrier pre[2];
    VkImageMemoryBarrier post[3];
    SnxFgDispatchDescriptionVk desc;
    int32_t rc;

    if (!fg || !fg->initialized || !fg->available || fg->fatal_disabled || fg->blocked) return 0;
    if (cb == VK_NULL_HANDLE || swapchain_image == VK_NULL_HANDLE || width < 2 || height < 2) return 0;
    /* Even-align input/output dimensions so split-screen, foldable or unusual panel widths/heights remain valid. */
    fg_w = width & ~1u;
    fg_h = height & ~1u;
    if (fg_w < 2 || fg_h < 2) return 0;

    /* Self-heal if tri-fold / split-screen resized away from a previously rejected resolution. */
    if (fg->resolution_rejected && (fg_w != fg->rejected_w || fg_h != fg->rejected_h)) {
        fg->resolution_rejected = 0;
        fg->rejected_w = 0;
        fg->rejected_h = 0;
    }
    if (fg->portrait_deferred && fg_w >= fg_h) fg->portrait_deferred = 0;
    if (fg->resolution_rejected || fg->portrait_deferred) return 0;

    now_ns = fg_mono_ns();
    interval_ns = (fg->last_dispatch_ns != 0 && now_ns > fg->last_dispatch_ns) ? now_ns - fg->last_dispatch_ns : 0;
    fg->last_dispatch_ns = now_ns;

    clamped_fps = fg_clamp_fps(target_fps);
    if (fg->ctx != NULL && fg->ctx_active && fg->width == fg_w && fg->height == fg_h) {
        fg->pending_w = fg_w;
        fg->pending_h = fg_h;
        fg->stable_frames = FG_RESIZE_STABLE_FRAMES;
        const int decision = fg_gate_observe(&fg->gate, interval_ns, clamped_fps);
        if (decision == FG_DECISION_BYPASS) {
            fg->bypass_skipped++;
            return 0;
        }
        if (decision == FG_DECISION_ENTER_BYPASS) {
            fg->bypass_skipped++;
            fg->bypass_enters++;
            fg_logf(fg, "OHOS_FG_RUNTIME bypass=1 mode=keep_active nativeFps=%.1f targetFps=%u enters=%llu "
                        "skipped=%llu",
                    fg_gate_fps(&fg->gate), clamped_fps, (unsigned long long)fg->bypass_enters,
                    (unsigned long long)fg->bypass_skipped);
            return 0;
        }
        if (decision == FG_DECISION_EXIT_BYPASS) {
            fg->bypass_resumes++;
            fg_logf(fg, "OHOS_FG_RUNTIME bypass=0 mode=keep_active nativeFps=%.1f targetFps=%u resumes=%llu",
                    fg_gate_fps(&fg->gate), clamped_fps, (unsigned long long)fg->bypass_resumes);
        }
        if (!fg_ensure_context(fg, fg_w, fg_h, clamped_fps)) return 0;
    } else {
        /* Retire any mismatched old context immediately and wait for 2 consecutive stable-size frames before
           activating a new NPU context during tri-fold / split-screen resizing. */
        if (fg->ctx != NULL || fg->width != 0) fg_retire_current(fg);
        fg_collect(fg, fg->last_finished_submit);
        if (fg->pending_w == fg_w && fg->pending_h == fg_h) {
            if (fg->stable_frames < FG_RESIZE_STABLE_FRAMES) fg->stable_frames++;
        } else {
            fg->pending_w = fg_w;
            fg->pending_h = fg_h;
            fg->stable_frames = 1u;
        }
        if (fg->stable_frames < FG_RESIZE_STABLE_FRAMES) return 0;
        if (!fg_ensure_context(fg, fg_w, fg_h, clamped_fps)) return 0;
        (void)fg_gate_observe(&fg->gate, 0, clamped_fps);
    }

    slot = &fg->slots[fg->frame_idx];
    if (!slot->input.fg_image || !slot->output.fg_image) return 0;

    /* 1. the finished swapchain image into the generator's RGBA8 input image */
    memset(pre, 0, sizeof pre);
    pre[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    pre[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    pre[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    pre[0].oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    pre[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    pre[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[0].image = swapchain_image;
    pre[0].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    pre[0].subresourceRange.levelCount = 1;
    pre[0].subresourceRange.layerCount = 1;

    pre[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    pre[1].srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    pre[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    pre[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    pre[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    pre[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[1].image = slot->input.image;
    pre[1].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    pre[1].subresourceRange.levelCount = 1;
    pre[1].subresourceRange.layerCount = 1;

    fg->cmd_pipeline_barrier(cb,
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2, pre);

    if (swapchain_format == VK_FORMAT_R8G8B8A8_UNORM && fg_w == width && fg_h == height) {
        VkImageCopy region;
        memset(&region, 0, sizeof region);
        region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.srcSubresource.layerCount = 1;
        region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.dstSubresource.layerCount = 1;
        region.extent.width = fg_w;
        region.extent.height = fg_h;
        region.extent.depth = 1;
        fg->cmd_copy_image(cb, swapchain_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slot->input.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    } else {
        VkImageBlit blit;
        memset(&blit, 0, sizeof blit);
        blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.layerCount = 1;
        blit.srcOffsets[1].x = (int32_t)width;
        blit.srcOffsets[1].y = (int32_t)height;
        blit.srcOffsets[1].z = 1;
        blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.dstSubresource.layerCount = 1;
        blit.dstOffsets[1].x = (int32_t)fg_w;
        blit.dstOffsets[1].y = (int32_t)fg_h;
        blit.dstOffsets[1].z = 1;
        fg->cmd_blit_image(cb, swapchain_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slot->input.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
    }

    /* 2. the swapchain image back to PRESENT_SRC_KHR, the input sampled and the output general for the dispatch */
    memset(post, 0, sizeof post);
    post[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    post[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    post[0].dstAccessMask = 0;
    post[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    post[0].newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    post[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    post[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    post[0].image = swapchain_image;
    post[0].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    post[0].subresourceRange.levelCount = 1;
    post[0].subresourceRange.layerCount = 1;

    post[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    post[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    post[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    post[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    post[1].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    post[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    post[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    post[1].image = slot->input.image;
    post[1].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    post[1].subresourceRange.levelCount = 1;
    post[1].subresourceRange.layerCount = 1;

    post[2].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    post[2].srcAccessMask = 0;
    post[2].dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    post[2].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    post[2].newLayout = VK_IMAGE_LAYOUT_GENERAL;
    post[2].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    post[2].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    post[2].image = slot->output.image;
    post[2].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    post[2].subresourceRange.levelCount = 1;
    post[2].subresourceRange.layerCount = 1;

    fg->cmd_pipeline_barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                 VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                             0, 0, NULL, 0, NULL, 3, post);

    /* 3. the NPU AI optical flow: inputDepthStencilInfo.image = NULL selects it */
    memset(&desc, 0, sizeof desc);
    desc.input_color_info.image = slot->input.fg_image;
    desc.input_color_info.initial_sync.access_mask = VK_ACCESS_SHADER_READ_BIT;
    desc.input_color_info.initial_sync.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    desc.input_color_info.initial_sync.stages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    desc.input_color_info.final_sync = desc.input_color_info.initial_sync;

    desc.input_depth_stencil_info.image = NULL;

    desc.output_color_info.image = slot->output.fg_image;
    desc.output_color_info.initial_sync.access_mask = VK_ACCESS_SHADER_WRITE_BIT;
    desc.output_color_info.initial_sync.layout = VK_IMAGE_LAYOUT_GENERAL;
    desc.output_color_info.initial_sync.stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    desc.output_color_info.final_sync.access_mask = VK_ACCESS_SHADER_READ_BIT;
    desc.output_color_info.final_sync.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    desc.output_color_info.final_sync.stages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;

    desc.view_proj.data[0] = 1.0f;
    desc.view_proj.data[5] = 1.0f;
    desc.view_proj.data[10] = 1.0f;
    desc.view_proj.data[15] = 1.0f;
    desc.inv_view_proj = desc.view_proj;
    desc.vk_command_buffer = cb;
    desc.frame_idx = fg->frame_idx;

    rc = fg->fn_dispatch(fg->ctx, &desc);
    fg->last_dispatch_rc = rc;
    fg->last_used_submit = submit_id;
    fg->has_usage = 1;
    fg->frame_idx = (uint8_t)((fg->frame_idx + 1) % FG_FRAMES_IN_FLIGHT);

    if (rc == FG_SUCCESS) {
        fg->dispatch_ok++;
        fg->consecutive_fails = 0;
        if (!fg->logged_first_ok || (fg->dispatch_ok % 300) == 0) {
            fg->logged_first_ok = 1;
            fg_logf(fg, "OHOS_FG_RUNTIME dispatch ok=%llu collect=%llu fail=%llu targetFps=%u w=%u h=%u",
                    (unsigned long long)fg->dispatch_ok, (unsigned long long)fg->dispatch_collect,
                    (unsigned long long)fg->dispatch_fail, fg->target_fps, fg->width, fg->height);
        }
        return 1;
    }
    if (rc == FG_COLLECTING_PREVIOUS_FRAMES) {
        /* the library is still taking the frames it interpolates between: expected at the start, not a failure */
        fg->dispatch_collect++;
        fg->consecutive_fails = 0;
        if (!fg->logged_first_collect) {
            fg->logged_first_collect = 1;
            fg_logf(fg, "OHOS_FG_RUNTIME collecting_frames count=%llu targetFps=%u w=%u h=%u",
                    (unsigned long long)fg->dispatch_collect, fg->target_fps, fg->width, fg->height);
        }
        return 1;
    }

    fg->dispatch_fail++;
    fg->consecutive_fails++;
    fg_logf(fg, "OHOS_FG_RUNTIME dispatch_failed rc=%d consecutive=%u total_fail=%llu", rc, fg->consecutive_fails,
            (unsigned long long)fg->dispatch_fail);
    if (fg->consecutive_fails >= FG_MAX_CONSECUTIVE_FAILURES) {
        /* Reject this resolution until snx_fg_ohos_reset() or a surface resize to another dimension. */
        fg_retire_current(fg);
        fg->resolution_rejected = 1;
        fg->rejected_w = fg_w;
        fg->rejected_h = fg_h;
        fg_logf(fg, "OHOS_FG_RUNTIME resolution_rejected_after_consecutive_failures=1 w=%u h=%u", fg_w, fg_h);
    }
    return 0;
}

#else /* !__OHOS__: nothing of this exists off HarmonyOS */

SnxFgOhos* snx_fg_ohos_init(VkInstance instance, VkPhysicalDevice phys, VkDevice dev,
                            PFN_vkGetInstanceProcAddr get_instance_proc_addr, const char* gpu_name,
                            void (*log_fn)(const char*)) {
    (void)instance;
    (void)phys;
    (void)dev;
    (void)get_instance_proc_addr;
    (void)gpu_name;
    (void)log_fn;
    return NULL;
}

int snx_fg_ohos_dispatch(SnxFgOhos* fg, VkCommandBuffer cb, VkImage swapchain_image, VkFormat swapchain_format,
                         uint32_t width, uint32_t height, uint32_t target_fps, uint64_t submit_id) {
    (void)fg;
    (void)cb;
    (void)swapchain_image;
    (void)swapchain_format;
    (void)width;
    (void)height;
    (void)target_fps;
    (void)submit_id;
    return 0;
}

void snx_fg_ohos_reset(SnxFgOhos* fg) { (void)fg; }

void snx_fg_ohos_collect(SnxFgOhos* fg, uint64_t finished_submit) {
    (void)fg;
    (void)finished_submit;
}

void snx_fg_ohos_shutdown(SnxFgOhos* fg) { (void)fg; }

void snx_fg_ohos_notify_device_destroyed(void) {}

#endif
