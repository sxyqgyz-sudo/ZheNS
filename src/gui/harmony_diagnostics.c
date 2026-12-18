/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* HarmonyOS read-only device capability diagnostics probe (NAPI: runDeviceDiagnostics)
   and shared pre-launch Vulkan 1.3 admission gate.
   Probes CPU features & topology, JIT/code-publish + software interpreter availability,
   Vulkan 1.3 (or 1.2 + full 9 backport extensions & 6 features) admission & auxiliary caps,
   HarmonyOS NPU AI Frame Generation (libframegeneration.so), XEngine upscaling (libxengine.so),
   GameServiceKit (libgame_performance.z.so), and peripherals/display sync.
   IMPORTANT: Never dlclose vendor/system libraries (libframegeneration.so, libgame_performance.z.so,
   libxengine.so, libvulkan.so) — keep static process-lifetime handles to avoid vendor unload crashes. */
#define _POSIX_C_SOURCE 200809L
#include "harmony_diagnostics.h"
#include "harmony_execution.h"
#include "harmony_frontend_internal.h"
#include "common/cpu/recompiler/loader/code_publish_ohos.h"
#include "yyjson.h"
#include <accesstoken/ability_access_control.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <time.h>
#include <unistd.h>
#if defined(SNX_GUI_VULKAN)
#include <vulkan/vulkan.h>
#endif

/* Safe AArch64 HWCAP bit fallbacks for older NDK headers. */
#ifndef HWCAP_ASIMD
#define HWCAP_ASIMD (1UL << 1)
#endif
#ifndef HWCAP_CRC32
#define HWCAP_CRC32 (1UL << 7)
#endif
#ifndef HWCAP_ATOMICS
#define HWCAP_ATOMICS (1UL << 8)
#endif
#ifndef HWCAP_FPHP
#define HWCAP_FPHP (1UL << 9)
#endif
#ifndef HWCAP_ASIMDHP
#define HWCAP_ASIMDHP (1UL << 10)
#endif
#ifndef HWCAP_JSCVT
#define HWCAP_JSCVT (1UL << 18)
#endif
#ifndef HWCAP_ASIMDDP
#define HWCAP_ASIMDDP (1UL << 20)
#endif
#ifndef HWCAP_SVE
#define HWCAP_SVE (1UL << 22)
#endif
#ifndef HWCAP2_I8MM
#define HWCAP2_I8MM (1UL << 13)
#endif
#ifndef HWCAP2_BF16
#define HWCAP2_BF16 (1UL << 14)
#endif

#if defined(SNX_GUI_VULKAN)
#ifndef VK_API_VERSION_1_1
#define VK_API_VERSION_1_1 VK_MAKE_VERSION(1, 1, 0)
#endif
#ifndef VK_API_VERSION_1_2
#define VK_API_VERSION_1_2 VK_MAKE_VERSION(1, 2, 0)
#endif
#ifndef VK_API_VERSION_1_3
#define VK_API_VERSION_1_3 VK_MAKE_VERSION(1, 3, 0)
#endif
#endif

#define DIAG_MAX_MISSING_REQS 24
#define DIAG_MAX_REQ_NAME     64
#define DIAG_MAX_XEG_EXTS     16

static pthread_mutex_t g_diag_lib_mutex = PTHREAD_MUTEX_INITIALIZER;

static void* load_resident_lib(void** slot, const char* soname) {
    void* handle = NULL;
    pthread_mutex_lock(&g_diag_lib_mutex);
    if (*slot == NULL) {
        *slot = dlopen(soname, RTLD_NOW | RTLD_LOCAL);
    }
    handle = *slot;
    pthread_mutex_unlock(&g_diag_lib_mutex);
    return handle;
}

static bool resolve_sym(void* lib, const char* name, void* out_fn, size_t fn_size) {
    if (!lib || !name) return false;
    void* sym = dlsym(lib, name);
    if (!sym) return false;
    memcpy(out_fn, &sym, fn_size);
    return true;
}

static int64_t now_unix_ms(void) {
    struct timespec ts = {0};
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static void add_cpu_section(yyjson_mut_doc* doc, yyjson_mut_val* root) {
    yyjson_mut_val* cpu = yyjson_mut_obj_add_obj(doc, root, "cpu");
    if (!cpu) return;

    long cores_online = sysconf(_SC_NPROCESSORS_ONLN);
    long page_size = sysconf(_SC_PAGESIZE);
    if (cores_online < 0) cores_online = 0;
    if (page_size < 0) page_size = 4096;

    const char* arch = "unknown";
    unsigned long hwcap = 0;
    unsigned long hwcap2 = 0;
#if defined(__aarch64__)
    arch = "arm64";
    hwcap = getauxval(AT_HWCAP);
    hwcap2 = getauxval(AT_HWCAP2);
#elif defined(__x86_64__)
    arch = "x86_64";
#endif

    /* Probe per-core max frequencies for heterogeneous cluster summary. */
    int max_scan = (cores_online > 0 && cores_online <= 64) ? (int)cores_online : 16;
    uint32_t freqs[64];
    uint32_t unique_freqs[16];
    int unique_count = 0;
    int readable_cores = 0;
    uint32_t max_freq_khz = 0;
    memset(freqs, 0, sizeof freqs);
    for (int i = 0; i < max_scan; ++i) {
        char path[128];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
        FILE* fp = fopen(path, "r");
        if (!fp) continue;
        unsigned long khz = 0;
        if (fscanf(fp, "%lu", &khz) == 1 && khz > 0) {
            uint32_t f = (uint32_t)khz;
            freqs[i] = f;
            ++readable_cores;
            if (f > max_freq_khz) max_freq_khz = f;
            bool seen = false;
            for (int u = 0; u < unique_count; ++u) {
                if (unique_freqs[u] == f) {
                    seen = true;
                    break;
                }
            }
            if (!seen && unique_count < 16) unique_freqs[unique_count++] = f;
        }
        fclose(fp);
    }

    /* Sort unique frequencies descending. */
    for (int a = 0; a < unique_count; ++a) {
        for (int b = a + 1; b < unique_count; ++b) {
            if (unique_freqs[b] > unique_freqs[a]) {
                uint32_t tmp = unique_freqs[a];
                unique_freqs[a] = unique_freqs[b];
                unique_freqs[b] = tmp;
            }
        }
    }

    int prime_cores = 0, big_cores = 0, mid_cores = 0, little_cores = 0;
    if (readable_cores > 0 && unique_count > 0) {
        for (int i = 0; i < max_scan; ++i) {
            uint32_t f = freqs[i];
            if (f == 0) continue;
            if (unique_count == 1) {
                ++big_cores;
            } else if (unique_count == 2) {
                if (f == unique_freqs[0])
                    ++big_cores;
                else
                    ++little_cores;
            } else if (unique_count == 3) {
                if (f == unique_freqs[0])
                    ++prime_cores;
                else if (f == unique_freqs[1])
                    ++mid_cores;
                else
                    ++little_cores;
            } else {
                if (f == unique_freqs[0])
                    ++prime_cores;
                else if (f == unique_freqs[1])
                    ++big_cores;
                else if (f == unique_freqs[unique_count - 1])
                    ++little_cores;
                else
                    ++mid_cores;
            }
        }
    }

    static void* g_qos_lib = NULL;
    bool qos_supported = dlsym(RTLD_DEFAULT, "OH_QoS_SetThreadQoS") != NULL;
    if (!qos_supported) {
        void* lib = load_resident_lib(&g_qos_lib, "libqos.so");
        if (lib) qos_supported = dlsym(lib, "OH_QoS_SetThreadQoS") != NULL;
    }

    yyjson_mut_obj_add_strcpy(doc, cpu, "arch", arch);
    yyjson_mut_obj_add_int(doc, cpu, "coresOnline", (int64_t)cores_online);
    yyjson_mut_obj_add_int(doc, cpu, "pageSize", (int64_t)page_size);
    yyjson_mut_obj_add_bool(doc, cpu, "topologyReadable", readable_cores > 0);
    yyjson_mut_obj_add_int(doc, cpu, "primeCores", prime_cores);
    yyjson_mut_obj_add_int(doc, cpu, "bigCores", big_cores);
    yyjson_mut_obj_add_int(doc, cpu, "midCores", mid_cores);
    yyjson_mut_obj_add_int(doc, cpu, "littleCores", little_cores);
    yyjson_mut_obj_add_uint(doc, cpu, "maxFreqKhz", max_freq_khz);
    yyjson_mut_obj_add_bool(doc, cpu, "qosSupported", qos_supported);

    yyjson_mut_val* features = yyjson_mut_obj_add_obj(doc, cpu, "features");
    if (features) {
        yyjson_mut_obj_add_bool(doc, features, "asimd", (hwcap & HWCAP_ASIMD) != 0);
        yyjson_mut_obj_add_bool(doc, features, "crc32", (hwcap & HWCAP_CRC32) != 0);
        yyjson_mut_obj_add_bool(doc, features, "lse", (hwcap & HWCAP_ATOMICS) != 0);
        yyjson_mut_obj_add_bool(doc, features, "fp16", ((hwcap & HWCAP_FPHP) != 0) && ((hwcap & HWCAP_ASIMDHP) != 0));
        yyjson_mut_obj_add_bool(doc, features, "dotprod", (hwcap & HWCAP_ASIMDDP) != 0);
        yyjson_mut_obj_add_bool(doc, features, "jscvt", (hwcap & HWCAP_JSCVT) != 0);
        yyjson_mut_obj_add_bool(doc, features, "bf16", (hwcap2 & HWCAP2_BF16) != 0);
        yyjson_mut_obj_add_bool(doc, features, "i8mm", (hwcap2 & HWCAP2_I8MM) != 0);
        yyjson_mut_obj_add_bool(doc, features, "sve", (hwcap & HWCAP_SVE) != 0);
    }
}

static void add_execution_section(yyjson_mut_doc* doc, yyjson_mut_val* root) {
    yyjson_mut_val* exec = yyjson_mut_obj_add_obj(doc, root, "execution");
    if (!exec) return;

    bool wc = OH_AT_CheckSelfPermission("ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY");
    bool fort = OH_AT_CheckSelfPermission("ohos.permission.kernel.ALLOW_EXECUTABLE_FORT_MEMORY");
    bool jitfort = OH_AT_CheckSelfPermission("ohos.permission.kernel.ALLOW_USE_JITFORT_INTERFACE");

    char snapshot[GUI_HARMONY_EXECUTION_SIZE];
    snapshot[0] = '\0';
    gui_harmony_execution_snapshot(GUI_HARMONY_EXECUTION_PREFLIGHT, snapshot, sizeof snapshot);

    char probe_err[512];
    probe_err[0] = '\0';
    bool probe_ok = (snx_ohos_code_publish_probe(probe_err, sizeof probe_err) == 0);

    yyjson_mut_obj_add_bool(doc, exec, "allowWritableCodeMemory", wc);
    yyjson_mut_obj_add_bool(doc, exec, "allowExecutableFortMemory", fort);
    yyjson_mut_obj_add_bool(doc, exec, "allowUseJitfortInterface", jitfort);
    yyjson_mut_obj_add_bool(doc, exec, "codePublishOk", probe_ok);
    yyjson_mut_obj_add_bool(doc, exec, "aotJitReady", probe_ok);
    yyjson_mut_obj_add_bool(doc, exec, "interpreterAvailable", true);
    yyjson_mut_obj_add_strcpy(doc, exec, "codePublishDetail", probe_ok ? "ok" : probe_err);
    yyjson_mut_obj_add_strcpy(doc, exec, "snapshot", snapshot);
}

typedef struct {
    char device_name[256];
    const char* device_type;
    uint32_t vendor_id;
    uint32_t device_id;
    uint32_t driver_version;
    uint32_t api_raw;
    int api_major;
    int api_minor;
    int api_patch;
    char api_version_str[32];
    char driver_version_str[64];
    int graphics_compute_queues;
    bool timeline_semaphore_feature;
    bool meets_vulkan13_core;
    bool render_ready;
    int score;

    /* Device extensions */
    bool ext_swapchain;
    bool ext_sync2;
    bool ext_dyn_render;
    bool ext_dyn_state;
    bool ext_dyn_state2;
    bool ext_maint4;
    bool ext_fmt_flags2;
    bool ext_demote;
    bool ext_pipe_feedback;
    bool ext_load_store_none;
    bool ext_timeline;
    bool ext_push_desc;
    bool ext_desc_index;
    bool ext_shader_obj;
    bool ext_cache_control;

    /* Texture compression & format capabilities */
    bool tc_astc_ldr;
    bool tc_bc;
    bool tc_etc2;
    bool fmt_bc1;
    bool fmt_bc2;
    bool fmt_bc3;

    /* Auxiliary GPU features & subgroup properties */
    bool feat_geometry_shader;
    bool feat_depth_clamp;
    bool feat_cache_control;
    uint32_t subgroup_size;

    char missing[DIAG_MAX_MISSING_REQS][DIAG_MAX_REQ_NAME];
    size_t missing_count;
} DiagVkDeviceEval;

typedef struct {
    bool loader_available;
    int device_count;
    char instance_api_version[32];
    bool ohos_surface_supported;
    char error[256];
    DiagVkDeviceEval chosen;

    bool xeg_loaded;
    bool xeg_neural;
    bool xeg_spatial;
    bool xeg_vrs;
    bool xeg_supported;
    char xeg_exts[DIAG_MAX_XEG_EXTS][256];
    size_t xeg_ext_count;
} DiagVulkanProbeResult;

static void add_missing_req(DiagVkDeviceEval* eval, const char* req) {
    if (!eval || !req || !req[0]) return;
    for (size_t i = 0; i < eval->missing_count; ++i) {
        if (!strcmp(eval->missing[i], req)) return;
    }
    if (eval->missing_count < DIAG_MAX_MISSING_REQS) {
        snprintf(eval->missing[eval->missing_count], DIAG_MAX_REQ_NAME, "%s", req);
        eval->missing_count++;
    }
}

#if defined(SNX_GUI_VULKAN)
typedef struct {
    char extensionName[256];
    uint32_t specVersion;
} DiagXegExtProp;

typedef VkResult(VKAPI_PTR* DiagXegEnumExtsFn)(VkPhysicalDevice, uint32_t*, DiagXegExtProp*);

typedef struct {
    PFN_vkGetPhysicalDeviceProperties get_props;
    PFN_vkGetPhysicalDeviceProperties2 get_props2;
    PFN_vkGetPhysicalDeviceFeatures get_features;
    PFN_vkGetPhysicalDeviceFeatures2 get_features2;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties get_queues;
    PFN_vkGetPhysicalDeviceFormatProperties get_fmt_props;
    PFN_vkEnumerateDeviceExtensionProperties enum_dev_exts;
} DiagVkInstDispatch;

static const char* vk_device_type_name(VkPhysicalDeviceType type) {
    switch (type) {
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated";
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "discrete";
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "virtual";
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return "cpu";
        default: return "other";
    }
}

static bool resolve_vk_global(PFN_vkGetInstanceProcAddr get_ipa, void* vk_lib, const char* name,
                              void* out_fn, size_t fn_size) {
    PFN_vkVoidFunction fn = get_ipa ? get_ipa(VK_NULL_HANDLE, name) : NULL;
    if (fn) {
        memcpy(out_fn, &fn, fn_size);
        return true;
    }
    return resolve_sym(vk_lib, name, out_fn, fn_size);
}

static bool resolve_vk_inst(PFN_vkGetInstanceProcAddr get_ipa, VkInstance inst, const char* name,
                            void* out_fn, size_t fn_size) {
    PFN_vkVoidFunction fn = (get_ipa && inst != VK_NULL_HANDLE) ? get_ipa(inst, name) : NULL;
    if (!fn) return false;
    memcpy(out_fn, &fn, fn_size);
    return true;
}

static void link_vk_struct(void** head, void* node) {
    if (!head || !node) return;
    memcpy((unsigned char*)node + offsetof(VkBaseOutStructure, pNext), head, sizeof *head);
    *head = node;
}

static bool format_pair_has_optimal(PFN_vkGetPhysicalDeviceFormatProperties get_fmt_props, VkPhysicalDevice phys,
                                    VkFormat unorm_fmt, VkFormat srgb_fmt) {
    if (!get_fmt_props) return false;
    VkFormatProperties p_unorm = {0};
    VkFormatProperties p_srgb = {0};
    get_fmt_props(phys, unorm_fmt, &p_unorm);
    get_fmt_props(phys, srgb_fmt, &p_srgb);
    return (p_unorm.optimalTilingFeatures != 0) && (p_srgb.optimalTilingFeatures != 0);
}

/* Evaluates a single VkPhysicalDevice against ScarletNX's exact admission rules in src/nx/gpu/vk/device.c. */
static void evaluate_vk_device(VkPhysicalDevice phys, const DiagVkInstDispatch* d, uint32_t inst_ver,
                               uint32_t create_api_ver, bool inst_khr_surface, bool inst_ohos_surface,
                               DiagVkDeviceEval* out) {
    memset(out, 0, sizeof *out);
    out->device_type = "other";
    out->score = -1;

    VkPhysicalDeviceProperties props;
    memset(&props, 0, sizeof props);
    if (d->get_props) {
        d->get_props(phys, &props);
    }
    snprintf(out->device_name, sizeof out->device_name, "%s", props.deviceName);
    out->vendor_id = props.vendorID;
    out->device_id = props.deviceID;
    out->driver_version = props.driverVersion;
    out->device_type = vk_device_type_name(props.deviceType);
    out->api_raw = props.apiVersion;
    out->api_major = (int)VK_API_VERSION_MAJOR(props.apiVersion);
    out->api_minor = (int)VK_API_VERSION_MINOR(props.apiVersion);
    out->api_patch = (int)VK_API_VERSION_PATCH(props.apiVersion);
    snprintf(out->api_version_str, sizeof out->api_version_str, "%u.%u.%u",
             (unsigned)VK_API_VERSION_MAJOR(props.apiVersion),
             (unsigned)VK_API_VERSION_MINOR(props.apiVersion),
             (unsigned)VK_API_VERSION_PATCH(props.apiVersion));
    snprintf(out->driver_version_str, sizeof out->driver_version_str, "%u.%u.%u (0x%x)",
             (unsigned)VK_API_VERSION_MAJOR(props.driverVersion),
             (unsigned)VK_API_VERSION_MINOR(props.driverVersion),
             (unsigned)VK_API_VERSION_PATCH(props.driverVersion),
             (unsigned)props.driverVersion);

    /* 1. Instance surface prerequisites. */
    if (inst_ver < VK_API_VERSION_1_1) {
        add_missing_req(out, "Vulkan 1.1+ Instance");
    }
    if (!inst_khr_surface) {
        add_missing_req(out, "VK_KHR_surface");
    }
    if (!inst_ohos_surface) {
        add_missing_req(out, "VK_OHOS_surface");
    }

    /* 2. Device extensions enumeration. */
    if (d->enum_dev_exts) {
        uint32_t ext_count = 0;
        if (d->enum_dev_exts(phys, NULL, &ext_count, NULL) == VK_SUCCESS && ext_count > 0 && ext_count <= 4096) {
            VkExtensionProperties* exts = (VkExtensionProperties*)calloc(ext_count, sizeof(VkExtensionProperties));
            if (exts) {
                VkResult er = d->enum_dev_exts(phys, NULL, &ext_count, exts);
                if (er == VK_SUCCESS || er == VK_INCOMPLETE) {
                    for (uint32_t i = 0; i < ext_count; ++i) {
                        const char* n = exts[i].extensionName;
                        if (!strcmp(n, "VK_KHR_swapchain")) out->ext_swapchain = true;
                        else if (!strcmp(n, "VK_KHR_synchronization2")) out->ext_sync2 = true;
                        else if (!strcmp(n, "VK_KHR_dynamic_rendering")) out->ext_dyn_render = true;
                        else if (!strcmp(n, "VK_EXT_extended_dynamic_state")) out->ext_dyn_state = true;
                        else if (!strcmp(n, "VK_EXT_extended_dynamic_state2")) out->ext_dyn_state2 = true;
                        else if (!strcmp(n, "VK_KHR_maintenance4")) out->ext_maint4 = true;
                        else if (!strcmp(n, "VK_KHR_format_feature_flags2")) out->ext_fmt_flags2 = true;
                        else if (!strcmp(n, "VK_EXT_shader_demote_to_helper_invocation")) out->ext_demote = true;
                        else if (!strcmp(n, "VK_EXT_pipeline_creation_feedback")) out->ext_pipe_feedback = true;
                        else if (!strcmp(n, "VK_KHR_load_store_op_none") ||
                                 !strcmp(n, "VK_EXT_load_store_op_none"))
                            out->ext_load_store_none = true;
                        else if (!strcmp(n, "VK_KHR_timeline_semaphore")) out->ext_timeline = true;
                        else if (!strcmp(n, "VK_KHR_push_descriptor")) out->ext_push_desc = true;
                        else if (!strcmp(n, "VK_EXT_descriptor_indexing")) out->ext_desc_index = true;
                        else if (!strcmp(n, "VK_EXT_shader_object")) out->ext_shader_obj = true;
                        else if (!strcmp(n, "VK_EXT_pipeline_creation_cache_control")) out->ext_cache_control = true;
                    }
                }
                free(exts);
            }
        }
    }
    if (!out->ext_swapchain) {
        add_missing_req(out, "VK_KHR_swapchain");
    }

    /* 3. Queue families: must have a family supporting both VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT. */
    if (d->get_queues) {
        uint32_t qcount = 0;
        d->get_queues(phys, &qcount, NULL);
        if (qcount > 0 && qcount <= 128) {
            VkQueueFamilyProperties* qprops =
                (VkQueueFamilyProperties*)calloc(qcount, sizeof(VkQueueFamilyProperties));
            if (qprops) {
                d->get_queues(phys, &qcount, qprops);
                const VkQueueFlags need_flags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
                for (uint32_t i = 0; i < qcount; ++i) {
                    if ((qprops[i].queueFlags & need_flags) == need_flags && qprops[i].queueCount > 0) {
                        out->graphics_compute_queues = (int)qprops[i].queueCount;
                        break;
                    }
                }
                free(qprops);
            }
        }
    }
    if (out->graphics_compute_queues <= 0) {
        add_missing_req(out, "VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT");
    }

    /* Auxiliary base features & format-level BC1..BC3 probes. */
    if (d->get_features) {
        VkPhysicalDeviceFeatures base_feat;
        memset(&base_feat, 0, sizeof base_feat);
        d->get_features(phys, &base_feat);
        out->tc_astc_ldr = (base_feat.textureCompressionASTC_LDR == VK_TRUE);
        out->tc_bc = (base_feat.textureCompressionBC == VK_TRUE);
        out->tc_etc2 = (base_feat.textureCompressionETC2 == VK_TRUE);
        out->feat_geometry_shader = (base_feat.geometryShader == VK_TRUE);
        out->feat_depth_clamp = (base_feat.depthClamp == VK_TRUE);
    }

    out->fmt_bc1 = format_pair_has_optimal(d->get_fmt_props, phys,
                                           VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC1_RGBA_SRGB_BLOCK);
    out->fmt_bc2 = format_pair_has_optimal(d->get_fmt_props, phys,
                                           VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC2_SRGB_BLOCK);
    out->fmt_bc3 = format_pair_has_optimal(d->get_fmt_props, phys,
                                           VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_BC3_SRGB_BLOCK);

    if (d->get_props2 && props.apiVersion >= VK_API_VERSION_1_1 && create_api_ver >= VK_API_VERSION_1_1) {
        VkPhysicalDeviceSubgroupProperties subgroup;
        VkPhysicalDeviceProperties2 pp2;
        memset(&subgroup, 0, sizeof subgroup);
        memset(&pp2, 0, sizeof pp2);
        subgroup.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        pp2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        pp2.pNext = &subgroup;
        d->get_props2(phys, &pp2);
        out->subgroup_size = subgroup.subgroupSize;
    }

    /* 4 & 5. Vulkan 1.2 + timelineSemaphore feature, and Vulkan 1.3 core (or 1.2 + 9 extensions + 6 features). */
    const bool is_core13 = (props.apiVersion >= VK_API_VERSION_1_3) && (create_api_ver >= VK_API_VERSION_1_3);
    if (props.apiVersion < VK_API_VERSION_1_2) {
        add_missing_req(out, "Vulkan 1.2+");
        add_missing_req(out, "Vulkan 1.3");
    } else if (!d->get_features2) {
        add_missing_req(out, "vkGetPhysicalDeviceFeatures2");
    } else {
        VkPhysicalDeviceFeatures2 f2;
        VkPhysicalDeviceVulkan12Features q12;
        VkPhysicalDeviceVulkan13Features q13;
        VkPhysicalDeviceSynchronization2Features qsync2;
        VkPhysicalDeviceDynamicRenderingFeatures qrendering;
        VkPhysicalDeviceMaintenance4Features qmaint4;
        VkPhysicalDeviceShaderDemoteToHelperInvocationFeatures qdemote;
        VkPhysicalDeviceExtendedDynamicStateFeaturesEXT qeds;
        VkPhysicalDeviceExtendedDynamicState2FeaturesEXT qeds2;
        VkPhysicalDevicePipelineCreationCacheControlFeatures qcache;

        memset(&f2, 0, sizeof f2);
        memset(&q12, 0, sizeof q12);
        memset(&q13, 0, sizeof q13);
        memset(&qsync2, 0, sizeof qsync2);
        memset(&qrendering, 0, sizeof qrendering);
        memset(&qmaint4, 0, sizeof qmaint4);
        memset(&qdemote, 0, sizeof qdemote);
        memset(&qeds, 0, sizeof qeds);
        memset(&qeds2, 0, sizeof qeds2);
        memset(&qcache, 0, sizeof qcache);

        f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        q12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        q13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        qsync2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES;
        qrendering.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES;
        qmaint4.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_FEATURES;
        qdemote.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES;
        qeds.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT;
        qeds2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT;
        qcache.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES;

        /* Only link extension feature structs whose extension is actually supported on this device,
           matching device.c's pNext safety rule on HarmonyOS vendor ICDs. */
        void* chain = NULL;
        if (is_core13) {
            link_vk_struct(&chain, &q13);
        } else {
            if (out->ext_cache_control) link_vk_struct(&chain, &qcache);
            if (out->ext_dyn_state2) link_vk_struct(&chain, &qeds2);
            if (out->ext_dyn_state) link_vk_struct(&chain, &qeds);
            if (out->ext_demote) link_vk_struct(&chain, &qdemote);
            if (out->ext_maint4) link_vk_struct(&chain, &qmaint4);
            if (out->ext_dyn_render) link_vk_struct(&chain, &qrendering);
            if (out->ext_sync2) link_vk_struct(&chain, &qsync2);
        }
        link_vk_struct(&chain, &q12);
        f2.pNext = chain;

        d->get_features2(phys, &f2);

        out->timeline_semaphore_feature = (q12.timelineSemaphore == VK_TRUE);
        if (!out->timeline_semaphore_feature) {
            add_missing_req(out, "feature:timelineSemaphore");
        }

        if (is_core13) {
            bool f_sync2 = (q13.synchronization2 == VK_TRUE);
            bool f_dyn_render = (q13.dynamicRendering == VK_TRUE);
            bool f_maint4 = (q13.maintenance4 == VK_TRUE);
            bool f_demote = (q13.shaderDemoteToHelperInvocation == VK_TRUE);
            out->feat_cache_control = (q13.pipelineCreationCacheControl == VK_TRUE);

            if (!f_sync2) add_missing_req(out, "feature:synchronization2");
            if (!f_dyn_render) add_missing_req(out, "feature:dynamicRendering");
            if (!f_maint4) add_missing_req(out, "feature:maintenance4");
            if (!f_demote) add_missing_req(out, "feature:shaderDemoteToHelperInvocation");

            /* extendedDynamicState and extendedDynamicState2 are mandatory core in Vulkan 1.3. */
            out->meets_vulkan13_core = f_sync2 && f_dyn_render && f_maint4 && f_demote;
        } else {
            out->feat_cache_control = out->ext_cache_control && (qcache.pipelineCreationCacheControl == VK_TRUE);

            if (!out->ext_sync2) add_missing_req(out, "VK_KHR_synchronization2");
            if (!out->ext_dyn_render) add_missing_req(out, "VK_KHR_dynamic_rendering");
            if (!out->ext_dyn_state) add_missing_req(out, "VK_EXT_extended_dynamic_state");
            if (!out->ext_dyn_state2) add_missing_req(out, "VK_EXT_extended_dynamic_state2");
            if (!out->ext_maint4) add_missing_req(out, "VK_KHR_maintenance4");
            if (!out->ext_fmt_flags2) add_missing_req(out, "VK_KHR_format_feature_flags2");
            if (!out->ext_demote) add_missing_req(out, "VK_EXT_shader_demote_to_helper_invocation");
            if (!out->ext_pipe_feedback) add_missing_req(out, "VK_EXT_pipeline_creation_feedback");
            if (!out->ext_load_store_none) add_missing_req(out, "VK_KHR_load_store_op_none");

            bool f_sync2 = out->ext_sync2 && (qsync2.synchronization2 == VK_TRUE);
            bool f_dyn_render = out->ext_dyn_render && (qrendering.dynamicRendering == VK_TRUE);
            bool f_maint4 = out->ext_maint4 && (qmaint4.maintenance4 == VK_TRUE);
            bool f_demote = out->ext_demote && (qdemote.shaderDemoteToHelperInvocation == VK_TRUE);
            bool f_eds = out->ext_dyn_state && (qeds.extendedDynamicState == VK_TRUE);
            bool f_eds2 = out->ext_dyn_state2 && (qeds2.extendedDynamicState2 == VK_TRUE);

            if (out->ext_sync2 && !f_sync2) add_missing_req(out, "feature:synchronization2");
            if (out->ext_dyn_render && !f_dyn_render) add_missing_req(out, "feature:dynamicRendering");
            if (out->ext_maint4 && !f_maint4) add_missing_req(out, "feature:maintenance4");
            if (out->ext_demote && !f_demote) add_missing_req(out, "feature:shaderDemoteToHelperInvocation");
            if (out->ext_dyn_state && !f_eds) add_missing_req(out, "feature:extendedDynamicState");
            if (out->ext_dyn_state2 && !f_eds2) add_missing_req(out, "feature:extendedDynamicState2");

            bool all_exts = out->ext_sync2 && out->ext_dyn_render && out->ext_dyn_state && out->ext_dyn_state2 &&
                            out->ext_maint4 && out->ext_fmt_flags2 && out->ext_demote && out->ext_pipe_feedback &&
                            out->ext_load_store_none;
            bool all_feats = f_sync2 && f_dyn_render && f_maint4 && f_demote && f_eds && f_eds2;
            out->meets_vulkan13_core = all_exts && all_feats;
        }
    }

    out->render_ready = (inst_ver >= VK_API_VERSION_1_1) && inst_khr_surface && inst_ohos_surface &&
                        out->ext_swapchain && (out->graphics_compute_queues > 0) &&
                        (props.apiVersion >= VK_API_VERSION_1_2) && (d->get_features2 != NULL) &&
                        out->timeline_semaphore_feature && out->meets_vulkan13_core && (out->missing_count == 0);

    if (out->render_ready) {
        int type_score = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)     ? 6
                       : (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) ? 4
                                                                                       : 2;
        out->score = type_score + (is_core13 ? 1 : 0);
    } else {
        out->score = -1;
    }
}
#endif

static pthread_mutex_t g_vk_probe_mutex = PTHREAD_MUTEX_INITIALIZER;
static bool g_vk_probe_cached_valid = false;
/* A diagnostics-mode probe never keeps the launch VkInstance (pending_vk). A later launch admission must probe again
   in launch mode so the startup compatibility check cannot cost the game its prepared GameAware instance. */
static bool g_vk_probe_cached_for_launch = false;
static DiagVulkanProbeResult g_vk_probe_cached;

#if defined(SNX_GUI_VULKAN)
/* Do not tear down the GameAware dispatch table between admission and SDL's first surface. */
static struct {
    VkInstance instance;
    PFN_vkGetInstanceProcAddr loader;
    PFN_vkDestroyInstance destroy;
    const char* extensions[5];
    uint32_t count;
} pending_vk;

VkInstance gui_harmony_take_vulkan_instance(PFN_vkGetInstanceProcAddr loader, const char* const* extensions,
                                            uint32_t count) {
    pthread_mutex_lock(&g_vk_probe_mutex);
    VkInstance instance = pending_vk.instance;
    pending_vk.instance = VK_NULL_HANDLE;
    if (instance) {
        bool match = loader == pending_vk.loader && count == pending_vk.count;
        for (uint32_t i = 0; match && i < count; ++i) {
            uint32_t j = 0;
            while (j < count && strcmp(pending_vk.extensions[i], extensions[j])) ++j;
            match = j < count;
        }
        if (!match) {
            pending_vk.destroy(instance, NULL);
            instance = VK_NULL_HANDLE;
        }
    }
    pthread_mutex_unlock(&g_vk_probe_mutex);
    return instance;
}
#endif

static void probe_vulkan_and_xengine_uncached(DiagVulkanProbeResult* res, bool diagnostics) {
    (void)diagnostics;
    memset(res, 0, sizeof *res);
    res->chosen.device_type = "other";
    res->chosen.score = -1;

    static void* g_xeg_lib = NULL;
    void* xeg_lib = load_resident_lib(&g_xeg_lib, "libxengine.so");
    bool xeg_has_neural_syms = false;
    bool xeg_has_spatial_syms = false;
    res->xeg_loaded = (xeg_lib != NULL);
    if (xeg_lib) {
        xeg_has_neural_syms = dlsym(xeg_lib, "HMS_XEG_CreateNeuralUpscale") != NULL &&
                              dlsym(xeg_lib, "HMS_XEG_CmdRenderNeuralUpscale") != NULL &&
                              dlsym(xeg_lib, "HMS_XEG_DestroyNeuralUpscale") != NULL;
        xeg_has_spatial_syms = dlsym(xeg_lib, "HMS_XEG_CreateSpatialUpscale") != NULL &&
                               dlsym(xeg_lib, "HMS_XEG_CmdRenderSpatialUpscale") != NULL &&
                               dlsym(xeg_lib, "HMS_XEG_DestroySpatialUpscale") != NULL;
    }

#if defined(SNX_GUI_VULKAN)
    static void* g_vk_lib = NULL;
    void* vk_lib = load_resident_lib(&g_vk_lib, "libvulkan.so");
    PFN_vkGetInstanceProcAddr get_ipa = NULL;
    if (!vk_lib || !resolve_sym(vk_lib, "vkGetInstanceProcAddr", &get_ipa, sizeof get_ipa) || !get_ipa) {
        snprintf(res->error, sizeof res->error, "libvulkan.so unavailable");
        add_missing_req(&res->chosen, "libvulkan.so");
        return;
    }

    res->loader_available = true;
    uint32_t inst_ver = VK_API_VERSION_1_0;
    PFN_vkEnumerateInstanceVersion enum_inst_ver = NULL;
    if (resolve_vk_global(get_ipa, vk_lib, "vkEnumerateInstanceVersion", &enum_inst_ver, sizeof enum_inst_ver) &&
        enum_inst_ver != NULL) {
        uint32_t queried = 0;
        if (enum_inst_ver(&queried) == VK_SUCCESS && queried >= VK_API_VERSION_1_0) {
            inst_ver = queried;
        }
    }
    snprintf(res->instance_api_version, sizeof res->instance_api_version, "%u.%u.%u",
             (unsigned)VK_API_VERSION_MAJOR(inst_ver),
             (unsigned)VK_API_VERSION_MINOR(inst_ver),
             (unsigned)VK_API_VERSION_PATCH(inst_ver));

    bool caps2 = false, colorspace = false, portability = false;
    bool inst_khr_surface = false;
    bool inst_ohos_surface = false;
    PFN_vkEnumerateInstanceExtensionProperties enum_inst_exts = NULL;
    if (resolve_vk_global(get_ipa, vk_lib, "vkEnumerateInstanceExtensionProperties",
                          &enum_inst_exts, sizeof enum_inst_exts) &&
        enum_inst_exts != NULL) {
        uint32_t icount = 0;
        if (enum_inst_exts(NULL, &icount, NULL) == VK_SUCCESS && icount > 0 && icount <= 2048) {
            VkExtensionProperties* iexts = (VkExtensionProperties*)calloc(icount, sizeof(VkExtensionProperties));
            if (iexts) {
                VkResult ir = enum_inst_exts(NULL, &icount, iexts);
                if (ir == VK_SUCCESS || ir == VK_INCOMPLETE) {
                    for (uint32_t i = 0; i < icount; ++i) {
                        if (!strcmp(iexts[i].extensionName, "VK_KHR_surface")) inst_khr_surface = true;
                        else if (!strcmp(iexts[i].extensionName, "VK_OHOS_surface")) inst_ohos_surface = true;
                        else if (!strcmp(iexts[i].extensionName, "VK_KHR_get_surface_capabilities2")) caps2 = true;
                        else if (!strcmp(iexts[i].extensionName, "VK_EXT_swapchain_colorspace")) colorspace = true;
                        else if (!strcmp(iexts[i].extensionName, "VK_KHR_portability_enumeration")) portability = true;
                    }
                }
                free(iexts);
            }
        }
    }
    res->ohos_surface_supported = inst_khr_surface && inst_ohos_surface;

    PFN_vkCreateInstance create_inst = NULL;
    if (!resolve_vk_global(get_ipa, vk_lib, "vkCreateInstance", &create_inst, sizeof create_inst) || !create_inst) {
        snprintf(res->error, sizeof res->error, "vkCreateInstance unavailable");
        add_missing_req(&res->chosen, "vkCreateInstance");
        return;
    }

    uint32_t create_api_ver = VK_API_VERSION_1_0;
    if (inst_ver >= VK_API_VERSION_1_1) {
        create_api_ver = (inst_ver < VK_API_VERSION_1_3) ? inst_ver : VK_API_VERSION_1_3;
    }

    VkApplicationInfo app_info;
    memset(&app_info, 0, sizeof app_info);
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "ZheNSDiagnostics";
    app_info.applicationVersion = 1;
    app_info.pEngineName = "ScarletNX";
    app_info.engineVersion = 1;
    app_info.apiVersion = create_api_ver;

    /* Explicit diagnostics remain a short-lived non-WSI probe. Only a normal 1.3 launch
       prepares the instance that device.c will use, with the same app identity and extensions. */
    bool launch = !diagnostics && create_api_ver == VK_API_VERSION_1_3 &&
                  inst_khr_surface && inst_ohos_surface;
    VkInstanceCreateInfo ci;
    memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &app_info;
    if (launch) {
        app_info.pApplicationName = "ScarletNX";
        app_info.applicationVersion = app_info.engineVersion = 0;
        pending_vk.extensions[0] = "VK_KHR_surface";
        pending_vk.extensions[1] = "VK_OHOS_surface";
        pending_vk.count = 2;
        if (caps2) pending_vk.extensions[pending_vk.count++] = "VK_KHR_get_surface_capabilities2";
        if (colorspace) pending_vk.extensions[pending_vk.count++] = "VK_EXT_swapchain_colorspace";
        if (portability) {
            pending_vk.extensions[pending_vk.count++] = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
            ci.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        }
        ci.enabledExtensionCount = pending_vk.count;
        ci.ppEnabledExtensionNames = pending_vk.extensions;
    }

    VkInstance inst = VK_NULL_HANDLE;
    VkResult vr = create_inst(&ci, NULL, &inst);
    if (vr != VK_SUCCESS || inst == VK_NULL_HANDLE) {
        snprintf(res->error, sizeof res->error, "vkCreateInstance failed (%d)", (int)vr);
        add_missing_req(&res->chosen, res->error);
        return;
    }

    PFN_vkDestroyInstance destroy_inst = NULL;
    PFN_vkEnumeratePhysicalDevices enum_phys = NULL;
    DiagVkInstDispatch dispatch;
    memset(&dispatch, 0, sizeof dispatch);

    (void)resolve_vk_inst(get_ipa, inst, "vkDestroyInstance", &destroy_inst, sizeof destroy_inst);
    (void)resolve_vk_inst(get_ipa, inst, "vkEnumeratePhysicalDevices", &enum_phys, sizeof enum_phys);
    (void)resolve_vk_inst(get_ipa, inst, "vkGetPhysicalDeviceProperties",
                          &dispatch.get_props, sizeof dispatch.get_props);
    if (!resolve_vk_inst(get_ipa, inst, "vkGetPhysicalDeviceProperties2",
                         &dispatch.get_props2, sizeof dispatch.get_props2)) {
        (void)resolve_vk_inst(get_ipa, inst, "vkGetPhysicalDeviceProperties2KHR",
                              &dispatch.get_props2, sizeof dispatch.get_props2);
    }
    (void)resolve_vk_inst(get_ipa, inst, "vkGetPhysicalDeviceFeatures",
                          &dispatch.get_features, sizeof dispatch.get_features);
    if (!resolve_vk_inst(get_ipa, inst, "vkGetPhysicalDeviceFeatures2",
                         &dispatch.get_features2, sizeof dispatch.get_features2)) {
        (void)resolve_vk_inst(get_ipa, inst, "vkGetPhysicalDeviceFeatures2KHR",
                              &dispatch.get_features2, sizeof dispatch.get_features2);
    }
    (void)resolve_vk_inst(get_ipa, inst, "vkGetPhysicalDeviceQueueFamilyProperties",
                          &dispatch.get_queues, sizeof dispatch.get_queues);
    (void)resolve_vk_inst(get_ipa, inst, "vkGetPhysicalDeviceFormatProperties",
                          &dispatch.get_fmt_props, sizeof dispatch.get_fmt_props);
    (void)resolve_vk_inst(get_ipa, inst, "vkEnumerateDeviceExtensionProperties",
                          &dispatch.enum_dev_exts, sizeof dispatch.enum_dev_exts);

    uint32_t count = 0;
    if (enum_phys && enum_phys(inst, &count, NULL) == VK_SUCCESS && count > 0) {
        res->device_count = (int)count;
        uint32_t take = count > 32 ? 32 : count;
        VkPhysicalDevice* phys_list = (VkPhysicalDevice*)calloc(take, sizeof(VkPhysicalDevice));
        if (phys_list) {
            VkResult pr = enum_phys(inst, &take, phys_list);
            if ((pr == VK_SUCCESS || pr == VK_INCOMPLETE) && take > 0) {
                uint32_t chosen_idx = 0;
                int best_score = -1;
                bool have_first = false;
                DiagVkDeviceEval first_eval;
                memset(&first_eval, 0, sizeof first_eval);

                for (uint32_t i = 0; i < take; ++i) {
                    DiagVkDeviceEval cand;
                    evaluate_vk_device(phys_list[i], &dispatch, inst_ver, create_api_ver,
                                       inst_khr_surface, inst_ohos_surface, &cand);
                    if (!have_first) {
                        first_eval = cand;
                        have_first = true;
                    }
                    if (cand.score > best_score) {
                        best_score = cand.score;
                        res->chosen = cand;
                        chosen_idx = i;
                    }
                }
                if (best_score < 0 && have_first) {
                    res->chosen = first_eval;
                    chosen_idx = 0;
                }

                /* Probe XEngine extensions on the selected physical device before destroying VkInstance. */
                if (xeg_lib) {
                    DiagXegEnumExtsFn xeg_enum = NULL;
                    if (resolve_sym(xeg_lib, "HMS_XEG_EnumerateDeviceExtensionProperties",
                                    &xeg_enum, sizeof xeg_enum) &&
                        xeg_enum != NULL) {
                        uint32_t xcount = 0;
                        if (xeg_enum(phys_list[chosen_idx], &xcount, NULL) == VK_SUCCESS &&
                            xcount > 0 && xcount <= 128) {
                            DiagXegExtProp* xprops = (DiagXegExtProp*)calloc(xcount, sizeof(DiagXegExtProp));
                            if (xprops) {
                                uint32_t got = xcount;
                                VkResult xr = xeg_enum(phys_list[chosen_idx], &got, xprops);
                                if (xr == VK_SUCCESS || xr == VK_INCOMPLETE) {
                                    bool has_neural_ext = false;
                                    bool has_spatial_ext = false;
                                    for (uint32_t i = 0; i < got; ++i) {
                                        xprops[i].extensionName[255] = '\0';
                                        const char* xn = xprops[i].extensionName;
                                        if (!strcmp(xn, "XEG_neural_upscale") ||
                                            !strcmp(xn, "XEG_neural_upscale2")) {
                                            has_neural_ext = true;
                                        } else if (!strcmp(xn, "XEG_spatial_upscale")) {
                                            has_spatial_ext = true;
                                        } else if (!strcmp(xn, "XEG_adaptive_vrs")) {
                                            res->xeg_vrs = true;
                                        }
                                        if (xn[0] && res->xeg_ext_count < DIAG_MAX_XEG_EXTS) {
                                            snprintf(res->xeg_exts[res->xeg_ext_count],
                                                     sizeof res->xeg_exts[res->xeg_ext_count], "%s", xn);
                                            res->xeg_ext_count++;
                                        }
                                    }
                                    res->xeg_spatial = has_spatial_ext && xeg_has_spatial_syms;
                                    res->xeg_neural = has_neural_ext && xeg_has_neural_syms;
                                }
                                free(xprops);
                            }
                        }
                    }
                }
            } else {
                snprintf(res->error, sizeof res->error, "vkEnumeratePhysicalDevices failed (%d)", (int)pr);
                add_missing_req(&res->chosen, res->error);
            }
            free(phys_list);
        } else {
            snprintf(res->error, sizeof res->error, "out of memory enumerating Vulkan devices");
            add_missing_req(&res->chosen, "out of memory");
        }
    } else {
        snprintf(res->error, sizeof res->error, "no physical Vulkan devices");
        add_missing_req(&res->chosen, "no physical Vulkan devices");
    }

    if (launch && res->chosen.render_ready && destroy_inst) {
        pending_vk.instance = inst;
        pending_vk.loader = get_ipa;
        pending_vk.destroy = destroy_inst;
    } else if (destroy_inst) {
        destroy_inst(inst, NULL);
    }
    res->xeg_supported = res->xeg_loaded && (res->xeg_spatial || res->xeg_neural);
#else
    (void)xeg_has_neural_syms;
    (void)xeg_has_spatial_syms;
    snprintf(res->error, sizeof res->error, "built without Vulkan headers");
    add_missing_req(&res->chosen, "built without Vulkan headers");
#endif
}

static void probe_vulkan_and_xengine(DiagVulkanProbeResult* res, bool diagnostics) {
    pthread_mutex_lock(&g_vk_probe_mutex);
    if (!g_vk_probe_cached_valid || (!diagnostics && !g_vk_probe_cached_for_launch)) {
        probe_vulkan_and_xengine_uncached(&g_vk_probe_cached, diagnostics);
        g_vk_probe_cached_valid = true;
        g_vk_probe_cached_for_launch = !diagnostics;
    }
    *res = g_vk_probe_cached;
    pthread_mutex_unlock(&g_vk_probe_mutex);
}

static void format_render_block_message(const DiagVulkanProbeResult* probe, char* error_out, size_t error_size) {
    char missing_buf[768];
    missing_buf[0] = '\0';
    size_t pos = 0;
    for (size_t i = 0; i < probe->chosen.missing_count && pos + 1 < sizeof missing_buf; ++i) {
        int w = snprintf(missing_buf + pos, sizeof missing_buf - pos, "%s%s",
                         i > 0 ? ", " : "", probe->chosen.missing[i]);
        if (w <= 0) break;
        size_t adv = (size_t)w;
        pos += (adv < sizeof missing_buf - pos) ? adv : (sizeof missing_buf - pos - 1);
    }

    if (probe->loader_available && probe->device_count > 0 && probe->chosen.device_name[0]) {
        snprintf(error_out, error_size,
                 "当前设备图形驱动未满足 ScarletNX 所需的 Vulkan 1.3（或 1.2 全套 1.3 扩展）要求，暂无法运行游戏。\n"
                 "当前 GPU：%s（Vulkan %s，驱动 %s）\n"
                 "缺失能力：%s",
                 probe->chosen.device_name,
                 probe->chosen.api_version_str[0] ? probe->chosen.api_version_str : "未知",
                 probe->chosen.driver_version_str[0] ? probe->chosen.driver_version_str : "未知",
                 missing_buf[0] ? missing_buf : "Vulkan 1.3 核心扩展与特性");
    } else {
        const char* reason = probe->error[0] ? probe->error : (missing_buf[0] ? missing_buf : "未检测到可用 Vulkan 驱动");
        snprintf(error_out, error_size,
                 "当前设备图形驱动未满足 ScarletNX 所需的 Vulkan 1.3（或 1.2 全套 1.3 扩展）要求，暂无法运行游戏。\n"
                 "当前 GPU：未检测到可用 Vulkan 设备\n"
                 "原因：%s",
                 reason);
    }
}

bool gui_harmony_probe_vulkan_render_ready(char* error_out, size_t error_size) {
    if (error_out && error_size > 0) error_out[0] = '\0';

    DiagVulkanProbeResult probe;
    probe_vulkan_and_xengine(&probe, false);
    if (probe.chosen.render_ready) {
        return true;
    }
    if (error_out && error_size > 0) format_render_block_message(&probe, error_out, error_size);
    return false;
}

/* NAPI checkRenderAdmission(): lightweight, read-only Vulkan admission summary for the first-run compatibility
   notice. Runs in diagnostics mode (no launch VkInstance kept), probes no frame generation or sensors. */
napi_value gui_harmony_check_render_admission(napi_env env, napi_callback_info info) {
    (void)info;
    DiagVulkanProbeResult probe;
    probe_vulkan_and_xengine(&probe, true);
    const DiagVkDeviceEval* c = &probe.chosen;

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        char* err = hf_json_error("error", "创建兼容性检查结果失败：内存不足");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_bool(doc, root, "renderReady", c->render_ready);
    yyjson_mut_obj_add_strcpy(doc, root, "deviceName", c->device_name);
    yyjson_mut_obj_add_strcpy(doc, root, "apiVersion", c->api_version_str);
    yyjson_mut_obj_add_strcpy(doc, root, "driverVersionText", c->driver_version_str);
    yyjson_mut_val* missing_arr = yyjson_mut_obj_add_arr(doc, root, "missingRequirements");
    if (missing_arr) {
        for (size_t i = 0; i < c->missing_count; ++i) yyjson_mut_arr_add_strcpy(doc, missing_arr, c->missing[i]);
    }
    char message[1024];
    message[0] = '\0';
    if (!c->render_ready) format_render_block_message(&probe, message, sizeof message);
    yyjson_mut_obj_add_strcpy(doc, root, "message", message);

    char* json = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    if (!json) json = hf_json_error("error", "序列化兼容性检查结果失败");
    napi_value ret = hf_napi_json_string(env, json);
    free(json);
    return ret;
}

static void add_vulkan_and_xengine_sections(yyjson_mut_doc* doc, yyjson_mut_val* root) {
    yyjson_mut_val* vk_obj = yyjson_mut_obj_add_obj(doc, root, "vulkan");
    yyjson_mut_val* xeg_obj = yyjson_mut_obj_add_obj(doc, root, "xengine");
    if (!vk_obj || !xeg_obj) return;

    DiagVulkanProbeResult probe;
    probe_vulkan_and_xengine(&probe, true);
    const DiagVkDeviceEval* c = &probe.chosen;

    yyjson_mut_obj_add_bool(doc, vk_obj, "loaderAvailable", probe.loader_available);
    yyjson_mut_obj_add_strcpy(doc, vk_obj, "instanceApiVersion", probe.instance_api_version);
    yyjson_mut_obj_add_bool(doc, vk_obj, "ohosSurfaceSupported", probe.ohos_surface_supported);
    yyjson_mut_obj_add_int(doc, vk_obj, "deviceCount", probe.device_count);
    yyjson_mut_obj_add_strcpy(doc, vk_obj, "deviceName", c->device_name);
    yyjson_mut_obj_add_uint(doc, vk_obj, "vendorId", c->vendor_id);
    yyjson_mut_obj_add_uint(doc, vk_obj, "deviceId", c->device_id);
    yyjson_mut_obj_add_strcpy(doc, vk_obj, "deviceType", c->device_type);
    yyjson_mut_obj_add_strcpy(doc, vk_obj, "apiVersion", c->api_version_str);
    yyjson_mut_obj_add_int(doc, vk_obj, "apiMajor", c->api_major);
    yyjson_mut_obj_add_int(doc, vk_obj, "apiMinor", c->api_minor);
    yyjson_mut_obj_add_int(doc, vk_obj, "apiPatch", c->api_patch);
    yyjson_mut_obj_add_uint(doc, vk_obj, "driverVersion", c->driver_version);
    yyjson_mut_obj_add_strcpy(doc, vk_obj, "driverVersionText", c->driver_version_str);
    yyjson_mut_obj_add_int(doc, vk_obj, "graphicsComputeQueues", c->graphics_compute_queues);
    yyjson_mut_obj_add_bool(doc, vk_obj, "timelineSemaphoreFeature", c->timeline_semaphore_feature);
    yyjson_mut_obj_add_bool(doc, vk_obj, "meetsVulkan13Core", c->meets_vulkan13_core);
    yyjson_mut_obj_add_bool(doc, vk_obj, "renderReady", c->render_ready);
    yyjson_mut_obj_add_strcpy(doc, vk_obj, "error", probe.error);

    yyjson_mut_val* missing_arr = yyjson_mut_obj_add_arr(doc, vk_obj, "missingRequirements");
    if (missing_arr) {
        for (size_t i = 0; i < c->missing_count; ++i) {
            yyjson_mut_arr_add_strcpy(doc, missing_arr, c->missing[i]);
        }
    }

    yyjson_mut_val* vk_exts = yyjson_mut_obj_add_obj(doc, vk_obj, "extensions");
    if (vk_exts) {
        yyjson_mut_obj_add_bool(doc, vk_exts, "swapchain", c->ext_swapchain);
        yyjson_mut_obj_add_bool(doc, vk_exts, "synchronization2", c->ext_sync2);
        yyjson_mut_obj_add_bool(doc, vk_exts, "dynamicRendering", c->ext_dyn_render);
        yyjson_mut_obj_add_bool(doc, vk_exts, "extendedDynamicState", c->ext_dyn_state);
        yyjson_mut_obj_add_bool(doc, vk_exts, "extendedDynamicState2", c->ext_dyn_state2);
        yyjson_mut_obj_add_bool(doc, vk_exts, "maintenance4", c->ext_maint4);
        yyjson_mut_obj_add_bool(doc, vk_exts, "formatFeatureFlags2", c->ext_fmt_flags2);
        yyjson_mut_obj_add_bool(doc, vk_exts, "shaderDemoteToHelperInvocation", c->ext_demote);
        yyjson_mut_obj_add_bool(doc, vk_exts, "pipelineCreationFeedback", c->ext_pipe_feedback);
        yyjson_mut_obj_add_bool(doc, vk_exts, "loadStoreOpNone", c->ext_load_store_none);
        yyjson_mut_obj_add_bool(doc, vk_exts, "timelineSemaphore", c->ext_timeline);
        yyjson_mut_obj_add_bool(doc, vk_exts, "pushDescriptor", c->ext_push_desc);
        yyjson_mut_obj_add_bool(doc, vk_exts, "descriptorIndexing", c->ext_desc_index);
        yyjson_mut_obj_add_bool(doc, vk_exts, "shaderObject", c->ext_shader_obj);
    }

    yyjson_mut_val* tc_obj = yyjson_mut_obj_add_obj(doc, vk_obj, "textureCompression");
    if (tc_obj) {
        yyjson_mut_obj_add_bool(doc, tc_obj, "astcLdr", c->tc_astc_ldr);
        yyjson_mut_obj_add_bool(doc, tc_obj, "bc", c->tc_bc);
        yyjson_mut_obj_add_bool(doc, tc_obj, "etc2", c->tc_etc2);
        yyjson_mut_obj_add_bool(doc, tc_obj, "formatBc1", c->fmt_bc1);
        yyjson_mut_obj_add_bool(doc, tc_obj, "formatBc2", c->fmt_bc2);
        yyjson_mut_obj_add_bool(doc, tc_obj, "formatBc3", c->fmt_bc3);
    }

    yyjson_mut_val* feat_obj = yyjson_mut_obj_add_obj(doc, vk_obj, "features");
    if (feat_obj) {
        yyjson_mut_obj_add_bool(doc, feat_obj, "geometryShader", c->feat_geometry_shader);
        yyjson_mut_obj_add_bool(doc, feat_obj, "depthClamp", c->feat_depth_clamp);
        yyjson_mut_obj_add_bool(doc, feat_obj, "pipelineCreationCacheControl", c->feat_cache_control);
        yyjson_mut_obj_add_uint(doc, feat_obj, "subgroupSize", c->subgroup_size);
    }

    yyjson_mut_obj_add_bool(doc, xeg_obj, "libraryLoaded", probe.xeg_loaded);
    yyjson_mut_obj_add_bool(doc, xeg_obj, "neuralUpscale", probe.xeg_neural);
    yyjson_mut_obj_add_bool(doc, xeg_obj, "spatialUpscale", probe.xeg_spatial);
    yyjson_mut_obj_add_bool(doc, xeg_obj, "adaptiveVrs", probe.xeg_vrs);
    yyjson_mut_obj_add_bool(doc, xeg_obj, "supported", probe.xeg_supported);
    yyjson_mut_val* xeg_exts_arr = yyjson_mut_obj_add_arr(doc, xeg_obj, "extensions");
    if (xeg_exts_arr) {
        for (size_t i = 0; i < probe.xeg_ext_count; ++i) {
            yyjson_mut_arr_add_strcpy(doc, xeg_exts_arr, probe.xeg_exts[i]);
        }
    }
}

/* Strictly aligned with src/common/gpu/vk/framegen_ohos.c:
   ScarletNX only activates FG_FEATURE_INTERPOLATION_AI_VULKAN (mode 4) when all 12 core symbols
   plus HMS_FG_IsFrameGenerationSupported are present and mode 4 returns true. */
static void add_frame_generation_section(yyjson_mut_doc* doc, yyjson_mut_val* root) {
    yyjson_mut_val* fg = yyjson_mut_obj_add_obj(doc, root, "frameGeneration");
    if (!fg) return;

    static void* g_fg_lib = NULL;
    void* lib = load_resident_lib(&g_fg_lib, "libframegeneration.so");
    bool loaded = (lib != NULL);
    bool create_vk = loaded && dlsym(lib, "HMS_FG_CreateContext_VK") != NULL;
    bool dispatch_vk = loaded && dlsym(lib, "HMS_FG_Dispatch_VK") != NULL;
    bool core_syms_ready = create_vk && dispatch_vk &&
                           dlsym(lib, "HMS_FG_DestroyContext_VK") != NULL &&
                           dlsym(lib, "HMS_FG_SetAlgorithmMode_VK") != NULL &&
                           dlsym(lib, "HMS_FG_SetResolution_VK") != NULL &&
                           dlsym(lib, "HMS_FG_SetImageFormat_VK") != NULL &&
                           dlsym(lib, "HMS_FG_SetIntegrationMode_VK") != NULL &&
                           dlsym(lib, "HMS_FG_SetTargetFps_VK") != NULL &&
                           dlsym(lib, "HMS_FG_CreateImage_VK") != NULL &&
                           dlsym(lib, "HMS_FG_DestroyImage_VK") != NULL &&
                           dlsym(lib, "HMS_FG_Activate_VK") != NULL &&
                           dlsym(lib, "HMS_FG_Deactivate_VK") != NULL;

    typedef bool (*FgIsSupportedFn)(int32_t);
    FgIsSupportedFn is_supported = NULL;
    bool query_sym = loaded && resolve_sym(lib, "HMS_FG_IsFrameGenerationSupported", &is_supported, sizeof is_supported);

    bool mode_ok[5] = {false, false, false, false, false};
    char modes_buf[128] = "";
    if (query_sym && is_supported) {
        static const char* const mode_names[5] = {"gpu_gles", "gpu_vk", "extrap_gles", "extrap_vk", "ai_vk"};
        size_t pos = 0;
        for (int32_t m = 0; m < 5; ++m) {
            mode_ok[m] = is_supported(m);
            if (mode_ok[m] && pos + 1 < sizeof modes_buf) {
                int w = snprintf(modes_buf + pos, sizeof modes_buf - pos, "%s%s", pos ? "," : "", mode_names[m]);
                if (w > 0) {
                    size_t adv = (size_t)w;
                    pos += (adv < sizeof modes_buf - pos) ? adv : (sizeof modes_buf - pos - 1);
                }
            }
        }
    }

    bool gpu_vk_supported = mode_ok[1];
    bool ai_vk_supported = core_syms_ready && query_sym && mode_ok[4];
    const char* status = ai_vk_supported ? "supported" : "unavailable";
    char detail[256] = "";

    if (!loaded) {
        snprintf(detail, sizeof detail, "libframegeneration.so 不可用（设备或系统不支持鸿蒙插帧）");
    } else if (!core_syms_ready) {
        snprintf(detail, sizeof detail, "已加载插帧库但缺少 NPU AI 插帧所需的核心 Vulkan 接口符号");
    } else if (!query_sym) {
        snprintf(detail, sizeof detail, "已加载插帧库但缺少 HMS_FG_IsFrameGenerationSupported 查询符号，ZheNS 不会启用");
    } else if (mode_ok[4]) {
        snprintf(detail, sizeof detail, "支持 Vulkan NPU AI 光流插帧 (modes=%s)",
                 modes_buf[0] ? modes_buf : "ai_vk");
    } else if (mode_ok[1]) {
        snprintf(detail, sizeof detail, "设备仅开放旧式 GPU 插帧（无 NPU AI 光流插帧），ZheNS 不会启用 (modes=%s)",
                 modes_buf);
    } else {
        snprintf(detail, sizeof detail, "系统库存在，但当前设备未开放 NPU AI 光流插帧能力 (modes=%s)",
                 modes_buf[0] ? modes_buf : "none");
    }

    yyjson_mut_obj_add_bool(doc, fg, "libraryLoaded", loaded);
    yyjson_mut_obj_add_bool(doc, fg, "vkCreateContextSymbol", create_vk);
    yyjson_mut_obj_add_bool(doc, fg, "vkDispatchSymbol", dispatch_vk);
    yyjson_mut_obj_add_bool(doc, fg, "coreSymbolsReady", core_syms_ready);
    yyjson_mut_obj_add_bool(doc, fg, "querySupportedSymbol", query_sym);
    yyjson_mut_obj_add_bool(doc, fg, "aiVulkanSupported", ai_vk_supported);
    yyjson_mut_obj_add_bool(doc, fg, "gpuVulkanSupported", gpu_vk_supported);
    yyjson_mut_obj_add_bool(doc, fg, "vulkanSupported", ai_vk_supported);
    yyjson_mut_obj_add_strcpy(doc, fg, "supportedModes", modes_buf);
    yyjson_mut_obj_add_strcpy(doc, fg, "status", status);
    yyjson_mut_obj_add_strcpy(doc, fg, "detail", detail);
}

static void add_game_service_section(yyjson_mut_doc* doc, yyjson_mut_val* root) {
    yyjson_mut_val* gs = yyjson_mut_obj_add_obj(doc, root, "gameService");
    if (!gs) return;

    static void* g_gs_lib = NULL;
    void* lib = load_resident_lib(&g_gs_lib, "libgame_performance.z.so");
    bool loaded = (lib != NULL);
    bool init_sym = loaded && dlsym(lib, "HMS_GamePerformance_Init") != NULL;
    bool scene_sym = loaded && dlsym(lib, "HMS_GamePerformance_UpdateSceneInfo") != NULL;
    bool thermal_sym = loaded && (dlsym(lib, "HMS_GamePerformance_RegisterDeviceInfoChangedCallback") != NULL ||
                                  dlsym(lib, "HMS_GamePerformance_RegisterThermalLevelCallback") != NULL);

    yyjson_mut_obj_add_bool(doc, gs, "libraryLoaded", loaded);
    yyjson_mut_obj_add_bool(doc, gs, "initSymbol", init_sym);
    yyjson_mut_obj_add_bool(doc, gs, "sceneSymbol", scene_sym);
    yyjson_mut_obj_add_bool(doc, gs, "thermalCallbackSymbol", thermal_sym);
}

static void add_peripherals_section(yyjson_mut_doc* doc, yyjson_mut_val* root) {
    yyjson_mut_val* peri = yyjson_mut_obj_add_obj(doc, root, "peripherals");
    if (!peri) return;

    static void* g_sensor_lib = NULL;
    static void* g_controller_lib = NULL;
    static void* g_soloist_lib = NULL;

    void* sensor_lib = load_resident_lib(&g_sensor_lib, "libohsensor.so");
    bool sensor_loaded = (sensor_lib != NULL);
    bool has_accel = false;
    bool has_gyro = false;
    if (sensor_lib) {
        typedef int32_t (*GetInfosFn)(void**, uint32_t*);
        typedef void** (*CreateInfosFn)(uint32_t);
        typedef int32_t (*DestroyInfosFn)(void**, uint32_t);
        typedef int32_t (*GetTypeFn)(void*, int32_t*);
        GetInfosFn get_infos = NULL;
        CreateInfosFn create_infos = NULL;
        DestroyInfosFn destroy_infos = NULL;
        GetTypeFn get_type = NULL;
        if (resolve_sym(sensor_lib, "OH_Sensor_GetInfos", &get_infos, sizeof get_infos) &&
            resolve_sym(sensor_lib, "OH_Sensor_CreateInfos", &create_infos, sizeof create_infos) &&
            resolve_sym(sensor_lib, "OH_Sensor_DestroyInfos", &destroy_infos, sizeof destroy_infos) &&
            resolve_sym(sensor_lib, "OH_SensorInfo_GetType", &get_type, sizeof get_type)) {
            uint32_t count = 0;
            if (get_infos(NULL, &count) == 0 && count > 0 && count <= 256) {
                void** infos = create_infos(count);
                if (infos) {
                    if (get_infos(infos, &count) == 0) {
                        for (uint32_t i = 0; i < count; ++i) {
                            if (!infos[i]) continue;
                            int32_t stype = 0;
                            if (get_type(infos[i], &stype) == 0) {
                                if (stype == 1) has_accel = true;
                                else if (stype == 2) has_gyro = true;
                            }
                        }
                    }
                    destroy_infos(infos, count);
                }
            }
        }
    }

    void* ctrl_lib = load_resident_lib(&g_controller_lib, "libohgame_controller.z.so");
    bool ctrl_ok = ctrl_lib && dlsym(ctrl_lib, "OH_GameDevice_RegisterDeviceMonitor") != NULL;

    void* soloist_lib = load_resident_lib(&g_soloist_lib, "libnative_display_soloist.so");
    bool soloist_ok = soloist_lib && dlsym(soloist_lib, "OH_DisplaySoloist_Create") != NULL;

    yyjson_mut_obj_add_bool(doc, peri, "sensorLibraryLoaded", sensor_loaded);
    yyjson_mut_obj_add_bool(doc, peri, "hasAccelerometer", has_accel);
    yyjson_mut_obj_add_bool(doc, peri, "hasGyroscope", has_gyro);
    yyjson_mut_obj_add_bool(doc, peri, "gameControllerLibraryLoaded", ctrl_ok);
    yyjson_mut_obj_add_bool(doc, peri, "displaySoloistLibraryLoaded", soloist_ok);
}

napi_value gui_harmony_run_device_diagnostics(napi_env env, napi_callback_info info) {
    (void)info;
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        char* err = hf_json_error("error", "创建诊断文档失败：内存不足");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_int(doc, root, "timestampMs", now_unix_ms());

    add_cpu_section(doc, root);
    add_execution_section(doc, root);
    add_vulkan_and_xengine_sections(doc, root);
    add_frame_generation_section(doc, root);
    add_game_service_section(doc, root);
    add_peripherals_section(doc, root);

    char* json = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    if (!json) json = hf_json_error("error", "序列化诊断报告失败");
    napi_value ret = hf_napi_json_string(env, json);
    free(json);
    return ret;
}
