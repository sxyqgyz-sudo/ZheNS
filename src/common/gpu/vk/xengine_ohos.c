/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* HarmonyOS XEngine Kit Vulkan spatial upscaling (XEG_spatial_upscale, preferred) and AI spatial upscaling
   (XEG_neural_upscale / XEG_neural_upscale2, xengine_ohos.h).
   ABI matches HarmonyOS API 26 headers <xengine/xeg_vulkan_common.h>, <xengine/xeg_vulkan_extension.h>,
   <xengine/xeg_vulkan_neural_upscale.h> and <xengine/xeg_vulkan_spatial_upscale.h>.
   libxengine.so is loaded once for the whole process and is never unloaded: reloading a vendor library can crash, so
   the handle and every entry point live in a process-wide structure. */
#include "common/gpu/vk/xengine_ohos.h"

#if defined(__OHOS__)
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SNX_XEG_MAX_EXTENSION_NAME_SIZE 256
#define SNX_XEG_SPATIAL_UPSCALE_EXT     "XEG_spatial_upscale"
#define SNX_XEG_NEURAL_UPSCALE_EXT      "XEG_neural_upscale"
#define SNX_XEG_NEURAL_UPSCALE2_EXT     "XEG_neural_upscale2"

typedef enum SnxXegStructureType {
    SNX_XEG_STRUCTURE_TYPE_NEURAL_UPSCALE_CREATE_INFO = 8,
    SNX_XEG_STRUCTURE_TYPE_NEURAL_UPSCALE_DESCRIPTION = 9
} SnxXegStructureType;

typedef struct SnxXegExtensionProperties {
    char extensionName[SNX_XEG_MAX_EXTENSION_NAME_SIZE];
    uint32_t version;
} SnxXegExtensionProperties;

/* XEG_neural_upscale / XEG_neural_upscale2 */
typedef struct SnxXegNeuralUpscale_T* SnxXegNeuralUpscale;

typedef struct SnxXegNeuralUpscaleCreateInfo {
    SnxXegStructureType sType;
    const void* pNext;
    VkExtent2D inputSize;
    VkRect2D inputRegion;
    VkExtent2D outputSize;
    VkRect2D outputRegion;
    VkFormat outputFormat;
} SnxXegNeuralUpscaleCreateInfo;

typedef struct SnxXegNeuralUpscaleDescription {
    SnxXegStructureType sType;
    const void* pNext;
    VkImageView inputImage;
    VkImageView outputImage;
    float sharpness;
} SnxXegNeuralUpscaleDescription;

/* XEG_spatial_upscale: no sType / pNext, matching the verified OhosXEngineUpscaler.h */
typedef struct SnxXegSpatialUpscale_T* SnxXegSpatialUpscale;

typedef struct SnxXegSpatialCreateInfo {
    VkExtent2D inputSize;
    VkRect2D inputRegion;
    VkExtent2D outputSize;
    VkRect2D outputRegion;
    VkFormat format;
    float sharpness;
} SnxXegSpatialCreateInfo;

typedef struct SnxXegSpatialDescription {
    VkImageView inputImage;
    VkImageView outputImage;
} SnxXegSpatialDescription;

typedef VkResult(VKAPI_PTR* PfnXegEnumExts)(VkPhysicalDevice, uint32_t*, SnxXegExtensionProperties*);
typedef VkResult(VKAPI_PTR* PfnXegCreateNeural)(VkDevice, const SnxXegNeuralUpscaleCreateInfo*, SnxXegNeuralUpscale*);
typedef VkResult(VKAPI_PTR* PfnXegCmdRenderNeural)(VkCommandBuffer, SnxXegNeuralUpscale,
                                                   const SnxXegNeuralUpscaleDescription*);
typedef void(VKAPI_PTR* PfnXegDestroyNeural)(SnxXegNeuralUpscale);
typedef VkResult(VKAPI_PTR* PfnXegCreateSpatial)(VkDevice, const SnxXegSpatialCreateInfo*, SnxXegSpatialUpscale*);
typedef void(VKAPI_PTR* PfnXegCmdRenderSpatial)(VkCommandBuffer, SnxXegSpatialUpscale, SnxXegSpatialDescription*);
typedef void(VKAPI_PTR* PfnXegDestroySpatial)(SnxXegSpatialUpscale);

#define SNX_XEG_RETIRE_DELAY_FRAMES 8u

typedef struct {
    int spatial;
    SnxXegSpatialUpscale spatial_handle;
    SnxXegNeuralUpscale handle;
    uint64_t retire_after_seq;
} SnxXegRetired;

struct SnxXegUpscaler {
    VkDevice dev;
    void (*log)(const char*);
    int spatial; /* 1 = XEG_spatial_upscale, 0 = XEG_neural_upscale */
    PfnXegCreateNeural create_fn;
    PfnXegCmdRenderNeural render_fn;
    PfnXegDestroyNeural destroy_fn;
    SnxXegNeuralUpscale handle;
    PfnXegCreateSpatial spatial_create_fn;
    PfnXegCmdRenderSpatial spatial_render_fn;
    PfnXegDestroySpatial spatial_destroy_fn;
    SnxXegSpatialUpscale spatial_handle;
    SnxXegRetired* retired;
    uint32_t n_retired;
    uint32_t cap_retired;
    uint64_t dispatch_seq;
    int active_used;
    float sharpness;
    uint32_t in_w, in_h, out_w, out_h;
    VkFormat out_format;
    int failed;
};

/* 0 = unprobed, 1 = unsupported, 2 = neural, 3 = spatial */
static _Atomic int g_xeg_probe_state;

/* the process-wide library handle, loaded once and never dlclosed */
static pthread_mutex_t g_xeg_lib_mutex = PTHREAD_MUTEX_INITIALIZER;
static void* g_xeg_lib;
static int g_xeg_lib_tried; /* 0 = not tried, 1 = loaded, -1 = failed */

static void* xeg_load_library(void) {
    pthread_mutex_lock(&g_xeg_lib_mutex);
    if (!g_xeg_lib_tried) {
        g_xeg_lib = dlopen("libxengine.so", RTLD_NOW | RTLD_LOCAL);
        g_xeg_lib_tried = g_xeg_lib ? 1 : -1;
    }
    void* lib = g_xeg_lib_tried == 1 ? g_xeg_lib : NULL;
    pthread_mutex_unlock(&g_xeg_lib_mutex);
    return lib;
}

static int load_sym(void* lib, const char* name, void* dst, size_t size) {
    void* sym = dlsym(lib, name);
    if (!sym) return 0;
    memcpy(dst, &sym, size);
    return 1;
}

static void xeg_echo(const SnxXegUpscaler* xeg, const char* msg) {
    if (xeg && xeg->log) xeg->log(msg);
}

/* 0 unsupported, 2 neural, 3 spatial: an extension's name and its three symbols must both be present */
static int probe_library_ext(void* lib, VkPhysicalDevice phys) {
    PfnXegEnumExts enum_fn = NULL;
    uint32_t count = 0;
    if (!lib || phys == VK_NULL_HANDLE) return 0;
    if (!load_sym(lib, "HMS_XEG_EnumerateDeviceExtensionProperties", &enum_fn, sizeof enum_fn) || !enum_fn)
        return 0;
    if (enum_fn(phys, &count, NULL) != VK_SUCCESS || count == 0) return 0;
    if (count > 128) count = 128;
    SnxXegExtensionProperties* props = calloc(count, sizeof *props);
    if (!props) return 0;
    int has_spatial = 0, has_neural = 0;
    uint32_t got = count;
    VkResult r = enum_fn(phys, &got, props);
    if (r == VK_SUCCESS || r == VK_INCOMPLETE) {
        for (uint32_t i = 0; i < got; ++i) {
            props[i].extensionName[SNX_XEG_MAX_EXTENSION_NAME_SIZE - 1] = '\0';
            if (!strcmp(props[i].extensionName, SNX_XEG_SPATIAL_UPSCALE_EXT))
                has_spatial = 1;
            else if (!strcmp(props[i].extensionName, SNX_XEG_NEURAL_UPSCALE_EXT) ||
                     !strcmp(props[i].extensionName, SNX_XEG_NEURAL_UPSCALE2_EXT))
                has_neural = 1;
        }
    }
    free(props);
    if (has_spatial) {
        PfnXegCreateSpatial create_fn = NULL;
        PfnXegCmdRenderSpatial render_fn = NULL;
        PfnXegDestroySpatial destroy_fn = NULL;
        if (load_sym(lib, "HMS_XEG_CreateSpatialUpscale", &create_fn, sizeof create_fn) &&
            load_sym(lib, "HMS_XEG_CmdRenderSpatialUpscale", &render_fn, sizeof render_fn) &&
            load_sym(lib, "HMS_XEG_DestroySpatialUpscale", &destroy_fn, sizeof destroy_fn))
            return 3;
    }
    if (has_neural) {
        PfnXegCreateNeural create_fn = NULL;
        PfnXegCmdRenderNeural render_fn = NULL;
        PfnXegDestroyNeural destroy_fn = NULL;
        if (load_sym(lib, "HMS_XEG_CreateNeuralUpscale", &create_fn, sizeof create_fn) &&
            load_sym(lib, "HMS_XEG_CmdRenderNeuralUpscale", &render_fn, sizeof render_fn) &&
            load_sym(lib, "HMS_XEG_DestroyNeuralUpscale", &destroy_fn, sizeof destroy_fn))
            return 2;
    }
    return 0;
}

int snx_xeg_device_probe(VkPhysicalDevice phys) {
    int state = atomic_load_explicit(&g_xeg_probe_state, memory_order_acquire);
    if (state != 0) return state >= 2;
    if (phys == VK_NULL_HANDLE) return 0;
    int found = 0;
    void* lib = xeg_load_library();
    if (lib) found = probe_library_ext(lib, phys);
    atomic_store_explicit(&g_xeg_probe_state, found ? found : 1, memory_order_release);
    return found != 0;
}

int snx_xeg_device_supported(void) {
    return atomic_load_explicit(&g_xeg_probe_state, memory_order_acquire) >= 2;
}

int snx_xeg_device_is_spatial(void) {
    return atomic_load_explicit(&g_xeg_probe_state, memory_order_acquire) == 3;
}

SnxXegUpscaler* snx_xeg_create(VkPhysicalDevice phys, VkDevice dev, void (*log)(const char*)) {
    if (phys == VK_NULL_HANDLE || dev == VK_NULL_HANDLE) return NULL;
    if (!snx_xeg_device_probe(phys)) return NULL;
    void* lib = xeg_load_library();
    if (!lib) {
        const char* err = dlerror();
        if (log) {
            char msg[192];
            snprintf(msg, sizeof msg, "xengine: dlopen(libxengine.so) failed (%s)", err ? err : "unknown");
            log(msg);
        }
        return NULL;
    }
    SnxXegUpscaler* xeg = calloc(1, sizeof *xeg);
    if (!xeg) return NULL;
    xeg->dev = dev;
    xeg->log = log;
    xeg->spatial = snx_xeg_device_is_spatial();
    if (xeg->spatial) {
        if (!load_sym(lib, "HMS_XEG_CreateSpatialUpscale", &xeg->spatial_create_fn, sizeof xeg->spatial_create_fn) ||
            !load_sym(lib, "HMS_XEG_CmdRenderSpatialUpscale", &xeg->spatial_render_fn,
                      sizeof xeg->spatial_render_fn) ||
            !load_sym(lib, "HMS_XEG_DestroySpatialUpscale", &xeg->spatial_destroy_fn, sizeof xeg->spatial_destroy_fn)) {
            xeg_echo(xeg, "xengine: missing required HMS_XEG_*SpatialUpscale symbols in libxengine.so");
            snx_xeg_destroy(xeg);
            return NULL;
        }
    } else {
        if (!load_sym(lib, "HMS_XEG_CreateNeuralUpscale", &xeg->create_fn, sizeof xeg->create_fn) ||
            !load_sym(lib, "HMS_XEG_CmdRenderNeuralUpscale", &xeg->render_fn, sizeof xeg->render_fn) ||
            !load_sym(lib, "HMS_XEG_DestroyNeuralUpscale", &xeg->destroy_fn, sizeof xeg->destroy_fn)) {
            xeg_echo(xeg, "xengine: missing required HMS_XEG_*NeuralUpscale symbols in libxengine.so");
            snx_xeg_destroy(xeg);
            return NULL;
        }
    }
    return xeg;
}

static void xeg_destroy_retired_entry(SnxXegUpscaler* xeg, SnxXegRetired* r) {
    if (r->spatial) {
        if (r->spatial_handle && xeg->spatial_destroy_fn) xeg->spatial_destroy_fn(r->spatial_handle);
        r->spatial_handle = NULL;
    } else {
        if (r->handle && xeg->destroy_fn) xeg->destroy_fn(r->handle);
        r->handle = NULL;
    }
}

/* Deferred handle retirement: never call unlocked vkDeviceWaitIdle on the hot recording path. Retired handles are
   destroyed once SNX_XEG_RETIRE_DELAY_FRAMES presentation dispatches have elapsed past all in-flight frame fences. */
static void xeg_collect_retired(SnxXegUpscaler* xeg, int force_all) {
    uint32_t i, keep = 0;
    for (i = 0; i < xeg->n_retired; ++i) {
        if (force_all || xeg->dispatch_seq >= xeg->retired[i].retire_after_seq) {
            xeg_destroy_retired_entry(xeg, &xeg->retired[i]);
        } else {
            if (keep != i) xeg->retired[keep] = xeg->retired[i];
            ++keep;
        }
    }
    xeg->n_retired = keep;
}

static void xeg_retire_active(SnxXegUpscaler* xeg) {
    SnxXegRetired r;
    memset(&r, 0, sizeof r);
    r.spatial = xeg->spatial;
    r.spatial_handle = xeg->spatial_handle;
    r.handle = xeg->handle;
    r.retire_after_seq = xeg->dispatch_seq + SNX_XEG_RETIRE_DELAY_FRAMES;
    xeg->spatial_handle = NULL;
    xeg->handle = NULL;
    if (!r.spatial_handle && !r.handle) return;
    if (!xeg->active_used) {
        xeg_destroy_retired_entry(xeg, &r);
        return;
    }
    xeg->active_used = 0;
    if (xeg->n_retired == xeg->cap_retired) {
        uint32_t cap = xeg->cap_retired ? xeg->cap_retired * 2u : 8u;
        SnxXegRetired* grown = (SnxXegRetired*)realloc(xeg->retired, (size_t)cap * sizeof *grown);
        if (!grown) {
            xeg_echo(xeg, "xengine: retired queue realloc failed; dropping old handle without unlocked wait");
            return;
        }
        xeg->retired = grown;
        xeg->cap_retired = cap;
    }
    xeg->retired[xeg->n_retired++] = r;
}

void snx_xeg_destroy(SnxXegUpscaler* xeg) {
    if (!xeg) return;
    /* Caller (snx_fx_destroy) synchronizes the device before destroying the upscaler. */
    xeg_collect_retired(xeg, 1);
    free(xeg->retired);
    xeg->retired = NULL;
    if (xeg->spatial) {
        if (xeg->spatial_handle && xeg->spatial_destroy_fn) xeg->spatial_destroy_fn(xeg->spatial_handle);
    } else {
        if (xeg->handle && xeg->destroy_fn) xeg->destroy_fn(xeg->handle);
    }
    free(xeg); /* never dlclose: the library stays loaded for the process */
}

static int xeg_render_spatial(SnxXegUpscaler* xeg, VkCommandBuffer cb, VkImageView input_view, VkImageView output_view,
                              uint32_t in_w, uint32_t in_h, uint32_t out_w, uint32_t out_h, VkFormat out_format,
                              float sharpness) {
    xeg_collect_retired(xeg, 0);
    if (sharpness < 0.0f) sharpness = 0.0f;
    if (sharpness > 1.0f) sharpness = 1.0f;
    if (!xeg->spatial_handle || xeg->in_w != in_w || xeg->in_h != in_h || xeg->out_w != out_w ||
        xeg->out_h != out_h || xeg->out_format != out_format || fabsf(sharpness - xeg->sharpness) > 0.01f) {
        if (xeg->spatial_handle) xeg_retire_active(xeg);
        SnxXegSpatialCreateInfo ci = {
            .inputSize = {in_w, in_h},
            .inputRegion = {{0, 0}, {in_w, in_h}},
            .outputSize = {out_w, out_h},
            .outputRegion = {{0, 0}, {out_w, out_h}},
            .format = out_format,
            .sharpness = sharpness,
        };
        VkResult cr = xeg->spatial_create_fn(xeg->dev, &ci, &xeg->spatial_handle);
        if (cr != VK_SUCCESS || !xeg->spatial_handle) {
            char msg[192];
            snprintf(msg, sizeof msg,
                     "xengine: HMS_XEG_CreateSpatialUpscale failed (VkResult=%d, %ux%u -> %ux%u, fmt=%d)", (int)cr,
                     in_w, in_h, out_w, out_h, (int)out_format);
            xeg_echo(xeg, msg);
            xeg->spatial_handle = NULL;
            xeg->failed = 1;
            return 0;
        }
        xeg->in_w = in_w;
        xeg->in_h = in_h;
        xeg->out_w = out_w;
        xeg->out_h = out_h;
        xeg->out_format = out_format;
        xeg->sharpness = sharpness;
        {
            char msg[192];
            snprintf(msg, sizeof msg, "xengine: spatial upscale ready %ux%u -> %ux%u (fmt=%d, sharpness=%.2f)", in_w,
                     in_h, out_w, out_h, (int)out_format, sharpness);
            xeg_echo(xeg, msg);
        }
    }
    SnxXegSpatialDescription sdesc = {.inputImage = input_view, .outputImage = output_view};
    xeg->spatial_render_fn(cb, xeg->spatial_handle, &sdesc); /* no return value */
    xeg->active_used = 1;
    xeg->dispatch_seq++;
    return 1;
}

int snx_xeg_render(SnxXegUpscaler* xeg, VkCommandBuffer cb, VkImageView input_view, VkImageView output_view,
                   uint32_t in_w, uint32_t in_h, uint32_t out_w, uint32_t out_h, VkFormat out_format, float sharpness) {
    if (!xeg || xeg->failed || cb == VK_NULL_HANDLE || input_view == VK_NULL_HANDLE || output_view == VK_NULL_HANDLE ||
        !in_w || !in_h || !out_w || !out_h)
        return 0;
    if (xeg->spatial)
        return xeg_render_spatial(xeg, cb, input_view, output_view, in_w, in_h, out_w, out_h, out_format, sharpness);
    xeg_collect_retired(xeg, 0);
    if (!xeg->handle || xeg->in_w != in_w || xeg->in_h != in_h || xeg->out_w != out_w || xeg->out_h != out_h ||
        xeg->out_format != out_format) {
        if (xeg->handle) xeg_retire_active(xeg);
        SnxXegNeuralUpscaleCreateInfo ci = {
            .sType = SNX_XEG_STRUCTURE_TYPE_NEURAL_UPSCALE_CREATE_INFO,
            .pNext = NULL,
            .inputSize = {in_w, in_h},
            .inputRegion = {{0, 0}, {in_w, in_h}},
            .outputSize = {out_w, out_h},
            .outputRegion = {{0, 0}, {out_w, out_h}},
            .outputFormat = out_format,
        };
        VkResult cr = xeg->create_fn(xeg->dev, &ci, &xeg->handle);
        if (cr != VK_SUCCESS || !xeg->handle) {
            char msg[192];
            snprintf(msg, sizeof msg,
                     "xengine: HMS_XEG_CreateNeuralUpscale failed (VkResult=%d, %ux%u -> %ux%u, fmt=%d)", (int)cr,
                     in_w, in_h, out_w, out_h, (int)out_format);
            xeg_echo(xeg, msg);
            xeg->handle = NULL;
            xeg->failed = 1;
            return 0;
        }
        xeg->in_w = in_w;
        xeg->in_h = in_h;
        xeg->out_w = out_w;
        xeg->out_h = out_h;
        xeg->out_format = out_format;
        {
            char msg[160];
            snprintf(msg, sizeof msg, "xengine: neural upscale ready %ux%u -> %ux%u (fmt=%d)", in_w, in_h, out_w, out_h,
                     (int)out_format);
            xeg_echo(xeg, msg);
        }
    }
    if (sharpness < 0.0f) sharpness = 0.0f;
    if (sharpness > 1.0f) sharpness = 1.0f;
    SnxXegNeuralUpscaleDescription desc = {
        .sType = SNX_XEG_STRUCTURE_TYPE_NEURAL_UPSCALE_DESCRIPTION,
        .pNext = NULL,
        .inputImage = input_view,
        .outputImage = output_view,
        .sharpness = sharpness,
    };
    VkResult rr = xeg->render_fn(cb, xeg->handle, &desc);
    xeg->active_used = 1;
    xeg->dispatch_seq++;
    if (rr != VK_SUCCESS) {
        char msg[192];
        snprintf(msg, sizeof msg,
                 "xengine: HMS_XEG_CmdRenderNeuralUpscale failed (VkResult=%d, %ux%u -> %ux%u)", (int)rr, in_w, in_h,
                 out_w, out_h);
        xeg_echo(xeg, msg);
        xeg->failed = 1;
        return 0;
    }
    return 1;
}

#else

int snx_xeg_device_probe(VkPhysicalDevice phys) {
    (void)phys;
    return 0;
}

int snx_xeg_device_supported(void) { return 0; }

int snx_xeg_device_is_spatial(void) { return 0; }

SnxXegUpscaler* snx_xeg_create(VkPhysicalDevice phys, VkDevice dev, void (*log)(const char*)) {
    (void)phys;
    (void)dev;
    (void)log;
    return NULL;
}

void snx_xeg_destroy(SnxXegUpscaler* xeg) { (void)xeg; }

int snx_xeg_render(SnxXegUpscaler* xeg, VkCommandBuffer cb, VkImageView input_view, VkImageView output_view,
                   uint32_t in_w, uint32_t in_h, uint32_t out_w, uint32_t out_h, VkFormat out_format, float sharpness) {
    (void)xeg;
    (void)cb;
    (void)input_view;
    (void)output_view;
    (void)in_w;
    (void)in_h;
    (void)out_w;
    (void)out_h;
    (void)out_format;
    (void)sharpness;
    return 0;
}

#endif
