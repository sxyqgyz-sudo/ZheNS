/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Crash-surviving, bounded recordings of the bytes actually handed to the Vulkan compiler, and of shader
   translator failures. Included by pipeline.c only on OHOS, and by its host regression test. Callers supply owned
   code and translation records; this never reads guest memory, resources, keys or saves.

   Layout: g_statedir/gpu-diagnostics/{current,previous}/session.txt and capture-000.txt..capture-063.txt.
   Each BLOB is byte hex (not text SPIR-V or retranslated code). Native Vulkan structures include their ABI
   padding/pointers, with pointed-to inputs recorded separately; no pointer is useful outside that process.
   Unknown pNext nodes, missing/evicted objects and caps are explicitly INCOMPLETE, never claimed replayable.
   A slot stays reserved until the driver returns. Up to eight shader failures stay pinned for the session, so
   later successful pipeline compiles cannot erase their guest instruction evidence. Other completed slots are
   reused oldest-first; reopening only the
   launcher does not rotate anything. Starting this game's next Vulkan session preserves current as previous. */
#ifndef SNX_VK_PIPELINE_DIAGNOSTICS_H
#define SNX_VK_PIPELINE_DIAGNOSTICS_H

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef SNX_PD_LOG
#define SNX_PD_LOG(...) fprintf(stderr, __VA_ARGS__)
#endif
#ifndef SNX_PD_TID
#define SNX_PD_TID() ((uint32_t)(uintptr_t)pthread_self())
#endif
#ifndef SNX_PD_SLOTS
#define SNX_PD_SLOTS 64u
#endif
#ifndef SNX_PD_FILE_MAX
#define SNX_PD_FILE_MAX (512u * 1024u)
#endif
#ifndef SNX_PD_MODULE_BUDGET
#define SNX_PD_MODULE_BUDGET (32u * 1024u * 1024u)
#endif
#ifndef SNX_PD_FAILED_SHADERS
#define SNX_PD_FAILED_SHADERS 8u
#endif
#if SNX_PD_FAILED_SHADERS >= SNX_PD_SLOTS
#error "Shader failure retention must leave slots for in-flight driver calls"
#endif
#define SNX_PD_MODULES 4096u
#define SNX_PD_OBJECTS 192u
#define SNX_PD_OBJECT_MAX (32u * 1024u)
#define SNX_PD_END_RESERVE 1024u

typedef struct { unsigned slot; uint64_t seq; } PdToken;
typedef struct {
    FILE* f;
    char* mem;
    size_t size, limit;
    int incomplete, io_error;
} PdWriter;
typedef struct { uint64_t handle, seq, hash; size_t size; unsigned char* code; } PdModule;
typedef struct {
    uint64_t handle, seq, refs[32];
    size_t size;
    char* text;
    unsigned kind, nrefs;
    int incomplete;
} PdObject;
/* Every buffer is an owned CPU snapshot, bounded by its declared allocation. No callback may read guest memory
   while recording a failure. The ABI blobs and capabilities are evidence, not a promise of automatic replay. */
typedef struct {
    uint64_t hash;
    uint32_t stage, sm86, shipped, scan_bytes, window_bytes, cbuf_count;
    const char *reason, *build, *configuration;
    const void *code, *initial_info, *caps, *key, *cbuf_reads;
    size_t code_bytes, info_bytes, caps_bytes, key_bytes, cbuf_bytes;
} PdShaderFailure;
static int pd_note_is_pinned_target(const char* note) {
    if (!note) return 0;
    return strstr(note, "5095d14dd9395688") || strstr(note, "e552d471a295f610") ||
           strstr(note, "eabaa63b2db7c767") || strstr(note, "85a0e8f4451a36f0");
}
static struct {
    pthread_mutex_t lock;
    int asked, directory;
    uint64_t seq, epoch;
    struct { uint64_t seq; int active; } slots[SNX_PD_SLOTS]; /* active: 1 driver call, 2 pinned failure */
    struct { uint64_t hash, key_hash, reads_hash; uint32_t stage, sm86, shipped; } failures[SNX_PD_FAILED_SHADERS];
    unsigned nfailures, failure_cap_logged;
    PdModule modules[SNX_PD_MODULES];
    size_t module_bytes;
    PdObject objects[SNX_PD_OBJECTS];
} g_pd = {.lock = PTHREAD_MUTEX_INITIALIZER, .directory = -1};

static uint64_t pd_ns(void) {
    struct timespec t = {0};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
static uint64_t pd_hash(const void* data, size_t bytes) {
    const unsigned char* p = data;
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < bytes; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}
static void pd_error(const char* op, int error) {
    SNX_PD_LOG("gpu-diagnostics: capture failure operation=%s errno=%d (%s); game execution is unchanged\n",
               op, error, strerror(error));
}
/* Open the trusted application filesDir directly. OHOS permits using that directory while denying open/readdir
   on /data and other ancestors. Only the suffix is walked: no untrusted symlinks, traversal or re-resolution. */
static int pd_directory(const char* anchor, const char* path) {
    if (!anchor || anchor[0] != '/' || !path || path[0] != '/') { errno = EINVAL; return -1; }
    size_t root = strlen(anchor);
    while (root > 1 && anchor[root - 1] == '/') root--;
    if (root <= 1 || strncmp(anchor, path, root) || (path[root] && path[root] != '/')) { errno = EINVAL; return -1; }
    char trusted[2048];
    if (root >= sizeof trusted) { errno = ENAMETOOLONG; return -1; }
    memcpy(trusted, anchor, root); trusted[root] = 0;
    int fd = open(trusted, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    path += root;
    while (*path) {
        while (*path == '/') path++;
        if (!*path) break;
        const char* end = strchr(path, '/');
        size_t n = end ? (size_t)(end - path) : strlen(path);
        char name[256];
        if (!n || n >= sizeof name || (n == 1 && path[0] == '.') ||
            (n == 2 && path[0] == '.' && path[1] == '.')) {
            close(fd); errno = EINVAL; return -1;
        }
        memcpy(name, path, n); name[n] = 0;
        int next = openat(fd, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        int saved = errno;
        close(fd);
        if (next < 0) { errno = saved; return -1; }
        fd = next;
        path += n;
    }
    return fd;
}
static int pd_subdir(int parent, const char* name, int create) {
    if (create && mkdirat(parent, name, 0700) && errno != EEXIST) return -1;
    return openat(parent, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
}
static int pd_regular(int dir, const char* name, int append) {
    int fd = openat(dir, name, O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK |
                                 (append ? O_APPEND : O_CREAT), 0600);
    if (fd < 0) return -1;
    struct stat s;
    if (fstat(fd, &s)) { int e = errno; close(fd); errno = e; return -1; }
    if (!S_ISREG(s.st_mode) || s.st_nlink != 1) { close(fd); errno = EINVAL; return -1; }
    if (!append && ftruncate(fd, 0)) { int e = errno; close(fd); errno = e; return -1; }
    return fd;
}
static int pd_remove_previous(int parent) {
    int fd = pd_subdir(parent, "previous", 0);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    int result = 0;
    for (unsigned i = 0; i < SNX_PD_SLOTS; i++) {
        char name[32];
        snprintf(name, sizeof name, "capture-%03u.txt", i);
        if (unlinkat(fd, name, 0) && errno != ENOENT) result = -1;
    }
    if (unlinkat(fd, "session.txt", 0) && errno != ENOENT) result = -1;
    close(fd);
    if (!result && unlinkat(parent, "previous", AT_REMOVEDIR)) result = -1;
    return result;
}
static void pd_write(PdWriter* w, const char* text, size_t bytes) {
    if (w->io_error) return;
    if (bytes > w->limit - w->size) { w->incomplete = 1; return; }
    if (w->f) {
        if (fwrite(text, 1, bytes, w->f) != bytes) { w->io_error = errno ? errno : EIO; return; }
    } else memcpy(w->mem + w->size, text, bytes);
    w->size += bytes;
}
static void pd_text(PdWriter* w, const char* format, ...) {
    char out[2048];
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(out, sizeof out, format, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof out) { w->incomplete = 1; return; }
    pd_write(w, out, (size_t)n);
}
static void pd_missing(PdWriter* w, const char* name, const char* why, size_t bytes) {
    w->incomplete = 1;
    pd_text(w, "INCOMPLETE name=%s reason=%s original_bytes=%zu\n", name, why, bytes);
}
static void pd_blob(PdWriter* w, const char* name, const void* data, size_t bytes) {
    if (bytes && !data) { pd_missing(w, name, "null_pointer", bytes); return; }
    /* Whole blobs only: a partial SPIR-V module is never presented as an actual compiler input. */
    if (bytes > SNX_PD_FILE_MAX || bytes > (w->limit - w->size) / 3 ||
        w->limit - w->size < 256) { pd_missing(w, name, "capture_byte_cap", bytes); return; }
    pd_text(w, "BLOB name=%s bytes=%zu encoding=bytes-hex fnv1a64=%016" PRIx64 "\n",
            name, bytes, pd_hash(data, bytes));
    const unsigned char* p = data;
    static const char hex[] = "0123456789abcdef";
    for (size_t at = 0; at < bytes;) {
        char line[131];
        size_t n = bytes - at < 64 ? bytes - at : 64;
        for (size_t j = 0; j < n; j++) { line[2*j] = hex[p[at+j] >> 4]; line[2*j+1] = hex[p[at+j] & 15]; }
        line[2*n] = '\n';
        pd_write(w, line, 2*n+1);
        at += n;
    }
    pd_text(w, "END-BLOB name=%s\n", name);
}
static void pd_array(PdWriter* w, const char* name, const void* data, size_t count, size_t element) {
    if (count > 65536 || (element && count > SIZE_MAX / element)) {
        pd_missing(w, name, "array_count_cap", count); return;
    }
    pd_blob(w, name, data, count * element);
}
#define PD_STRUCT(w, v) pd_blob(w, #v, v, sizeof *(v))
#define PD_ARRAY(w, v, n) pd_array(w, #v, v, n, sizeof *(v))

static void pd_chain_depth(PdWriter* w, const void* chain, unsigned depth) {
    if (chain && depth >= 8) { pd_missing(w, "pNext", "nested_chain_depth_cap", depth); return; }
    const VkBaseInStructure* p = chain;
    unsigned n = 0;
    for (; p && n < 32; p = p->pNext, n++) {
        pd_text(w, "pNext[%u].sType=%u address=%p\n", n, (unsigned)p->sType, (const void*)p);
#define PD_NODE(tag, Type) case tag: { const Type* v = (const Type*)p; \
    pd_text(w, "pNext_type=" #Type " sizeof=%zu\n", sizeof(Type)); PD_STRUCT(w, v);
#define PD_END break; }
        switch (p->sType) {
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, VkPipelineRenderingCreateInfo)
            pd_text(w, "rendering.viewMask=%u colorCount=%u depthFormat=%u stencilFormat=%u\n", v->viewMask,
                    v->colorAttachmentCount, (unsigned)v->depthAttachmentFormat, (unsigned)v->stencilAttachmentFormat);
            for (uint32_t i = 0; v->pColorAttachmentFormats && i < v->colorAttachmentCount && i < 32; i++)
                pd_text(w, "color[%u].format=%u\n", i, (unsigned)v->pColorAttachmentFormats[i]);
            PD_ARRAY(w, v->pColorAttachmentFormats, v->colorAttachmentCount); PD_END
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT,
                VkPipelineRasterizationDepthClipStateCreateInfoEXT)
            pd_text(w, "depthClipEnable=%u flags=%u\n", v->depthClipEnable, v->flags); PD_END
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT,
                VkPipelineRasterizationProvokingVertexStateCreateInfoEXT)
            pd_text(w, "provokingVertexMode=%u\n", (unsigned)v->provokingVertexMode); PD_END
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT,
                VkPipelineRasterizationConservativeStateCreateInfoEXT) PD_END
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT, VkPipelineRobustnessCreateInfoEXT) PD_END
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO,
                VkPipelineShaderStageRequiredSubgroupSizeCreateInfo) PD_END
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO, VkPipelineCreateFlags2CreateInfo) PD_END
        PD_NODE(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT,
                VkGraphicsPipelineLibraryCreateInfoEXT) PD_END
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, VkPipelineLibraryCreateInfoKHR)
            PD_ARRAY(w, v->pLibraries, v->libraryCount);
            if (v->libraryCount) pd_missing(w, "pipeline_libraries", "referenced_library_object_state_not_captured", 0);
            PD_END
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT,
                VkPipelineVertexInputDivisorStateCreateInfoEXT)
            PD_ARRAY(w, v->pVertexBindingDivisors, v->vertexBindingDivisorCount); PD_END
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_COVERAGE_TO_COLOR_STATE_CREATE_INFO_NV,
                VkPipelineCoverageToColorStateCreateInfoNV) PD_END
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_COVERAGE_MODULATION_STATE_CREATE_INFO_NV,
                VkPipelineCoverageModulationStateCreateInfoNV)
            PD_ARRAY(w, v->pCoverageModulationTable, v->coverageModulationTableCount); PD_END
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_SAMPLE_LOCATIONS_STATE_CREATE_INFO_EXT,
                VkPipelineSampleLocationsStateCreateInfoEXT)
            PD_ARRAY(w, v->sampleLocationsInfo.pSampleLocations, v->sampleLocationsInfo.sampleLocationsCount);
            pd_chain_depth(w, v->sampleLocationsInfo.pNext, depth + 1); PD_END
        PD_NODE(VK_STRUCTURE_TYPE_ATTACHMENT_SAMPLE_COUNT_INFO_NV, VkAttachmentSampleCountInfoNV)
            PD_ARRAY(w, v->pColorAttachmentSamples, v->colorAttachmentCount); PD_END
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_ADVANCED_STATE_CREATE_INFO_EXT,
                VkPipelineColorBlendAdvancedStateCreateInfoEXT) PD_END
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, VkPipelineCreationFeedbackCreateInfo)
            pd_text(w, "creation_feedback=output_only_not_dereferenced\n"); PD_END
        PD_NODE(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
                VkDescriptorSetLayoutBindingFlagsCreateInfo)
            PD_ARRAY(w, v->pBindingFlags, v->bindingCount); PD_END
        PD_NODE(VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR,
                VkPipelineFragmentShadingRateStateCreateInfoKHR) PD_END
        default: pd_missing(w, "pNext", "unrecognized_structure_not_dereferenced", (size_t)p->sType); break;
        }
#undef PD_NODE
#undef PD_END
    }
    if (p) pd_missing(w, "pNext", "chain_count_cap_or_cycle", n);
}
static void pd_chain(PdWriter* w, const void* chain) { pd_chain_depth(w, chain, 0); }
static int pd_flush(PdWriter* w, const char* where) {
    int error = w->io_error;
    if (fflush(w->f) && !error) error = errno ? errno : EIO;
    if (fsync(fileno(w->f)) && !error) error = errno ? errno : EIO;
    if (fclose(w->f) && !error) error = errno ? errno : EIO;
    w->f = NULL;
    if (error) pd_error(where, error);
    return error;
}
static void pd_init(const char* filesdir, const char* statedir) {
    pthread_mutex_lock(&g_pd.lock);
    if (g_pd.asked) { pthread_mutex_unlock(&g_pd.lock); return; }
    g_pd.asked = 1;
    int base = pd_directory(filesdir, statedir), parent = -1, current = -1;
    if (base >= 0) parent = pd_subdir(base, "gpu-diagnostics", 1);
    if (parent >= 0) {
        current = pd_subdir(parent, "current", 0);
        if (current >= 0) {
            close(current); current = -1;
            if (pd_remove_previous(parent) || renameat(parent, "current", parent, "previous")) goto fail;
        } else if (errno != ENOENT) goto fail;
        current = pd_subdir(parent, "current", 1);
    }
    if (current < 0) goto fail;
    g_pd.directory = current;
    g_pd.epoch = pd_ns();
    {
        int fd = pd_regular(current, "session.txt", 0);
        FILE* f = fd < 0 ? NULL : fdopen(fd, "w");
        if (!f) { if (fd >= 0) close(fd); goto fail; }
        PdWriter w = {.f = f, .limit = SNX_PD_FILE_MAX};
        uint32_t endian = 1;
        pd_text(&w, "SCARLETNX-GPU-DIAGNOSTICS 1\nsession=%" PRIu64 " pid=%ld pointer_bytes=%zu endian=%s\n"
                "slots=%u file_cap=%u module_cache_cap=%u shader_failure_cap=%u\n"
                "retention=last_completed_and_all_in_flight_and_pinned_shader_failures; previous=preceding_game_vulkan_session\n"
                "encoding=bytes-hex; structure_blobs=native_ABI_with_separate_pointed_inputs\n"
                "INCOMPLETE_marks_missing_data; begin_without_complete_may_mean_crash_or_currently_running\n",
                g_pd.epoch, (long)getpid(), sizeof(void*), *(unsigned char*)&endian ? "little" : "big",
                SNX_PD_SLOTS, SNX_PD_FILE_MAX, SNX_PD_MODULE_BUDGET, SNX_PD_FAILED_SHADERS);
        pd_text(&w, "sizeof.VkGraphicsPipelineCreateInfo=%zu sizeof.VkShaderModuleCreateInfo=%zu "
                "sizeof.VkPipelineShaderStageCreateInfo=%zu sizeof.VkDescriptorSetLayoutBinding=%zu\n"
                "replay=not_directly_replayable; handles_and_pointer_values_are_process_local\n",
                sizeof(VkGraphicsPipelineCreateInfo), sizeof(VkShaderModuleCreateInfo),
                sizeof(VkPipelineShaderStageCreateInfo), sizeof(VkDescriptorSetLayoutBinding));
        pd_flush(&w, "session.flush/fdatasync");
    }
    if (fsync(parent)) pd_error("session.directory.fsync", errno);
    SNX_PD_LOG("gpu-diagnostics: enabled directory=%s/gpu-diagnostics/current session=%" PRIu64
               " slots=%u file_cap=%u; preceding capture kept in previous\n",
               statedir, g_pd.epoch, SNX_PD_SLOTS, SNX_PD_FILE_MAX);
    goto done;
fail:
    pd_error("initialize/rotate", errno ? errno : EIO);
    if (current >= 0) close(current);
    g_pd.directory = -1;
done:
    if (parent >= 0) close(parent);
    if (base >= 0) close(base);
    pthread_mutex_unlock(&g_pd.lock);
}
/* Called while holding g_pd.lock. A new attempt can never overwrite an in-flight compilation. */
static PdToken pd_begin(PdWriter* w, const char* operation, uint64_t hash) {
    PdToken token = {SNX_PD_SLOTS, 0};
    if (g_pd.directory < 0) return token;
    unsigned slot = SNX_PD_SLOTS;
    for (unsigned i = 0; i < SNX_PD_SLOTS; i++)
        if (!g_pd.slots[i].active && (slot == SNX_PD_SLOTS || g_pd.slots[i].seq < g_pd.slots[slot].seq)) slot = i;
    if (slot == SNX_PD_SLOTS) {
        SNX_PD_LOG("gpu-diagnostics: INCOMPLETE reason=all_slots_in_flight operation=%s hash=%016" PRIx64 "\n",
                   operation, hash);
        return token;
    }
    char name[32];
    snprintf(name, sizeof name, "capture-%03u.txt", slot);
    int fd = pd_regular(g_pd.directory, name, 0);
    if (fd < 0) { pd_error("capture.open", errno); return token; }
    FILE* f = fdopen(fd, "w");
    if (!f) { int e = errno; close(fd); pd_error("capture.fdopen", e); return token; }
    token = (PdToken){slot, ++g_pd.seq};
    g_pd.slots[slot].seq = token.seq;
    g_pd.slots[slot].active = 1;
    *w = (PdWriter){.f = f, .limit = SNX_PD_FILE_MAX - SNX_PD_END_RESERVE};
    pd_text(w, "SCARLETNX-GPU-CAPTURE 1\nsession=%" PRIu64 " sequence=%" PRIu64 " slot=%u pid=%ld tid=%u\n"
            "operation=%s hash=%016" PRIx64 " begin_monotonic_ns=%" PRIu64 "\n",
            g_pd.epoch, token.seq, slot, (long)getpid(), (unsigned)SNX_PD_TID(), operation, hash, pd_ns());
    return token;
}
/* Keep the first distinct failures until session rotation. A shader that fails before vkCreateShaderModule has
   no SPIR-V: labelling this as a driver call or returning a successful module would conceal the missing draw. */
static int pd_shader_failed_record(const PdShaderFailure* e) {
    if (!e || g_pd.directory < 0) return 0;
    pthread_mutex_lock(&g_pd.lock);
    uint64_t key_hash = e->key ? pd_hash(e->key, e->key_bytes) : 0;
    uint64_t reads_hash = e->cbuf_reads ? pd_hash(e->cbuf_reads, e->cbuf_bytes) : 0;
    for (unsigned i = 0; i < g_pd.nfailures; i++)
        if (g_pd.failures[i].hash == e->hash && g_pd.failures[i].stage == e->stage &&
            g_pd.failures[i].sm86 == e->sm86 && g_pd.failures[i].shipped == e->shipped &&
            g_pd.failures[i].key_hash == key_hash && g_pd.failures[i].reads_hash == reads_hash) {
            pthread_mutex_unlock(&g_pd.lock);
            return 1;
        }
    if (g_pd.nfailures == SNX_PD_FAILED_SHADERS) {
        if (!g_pd.failure_cap_logged) {
            SNX_PD_LOG("gpu-diagnostics: INCOMPLETE name=shader_failure reason=failure_slot_cap limit=%u "
                       "first_omitted_hash=%016" PRIx64 "; earlier failures remain pinned\n",
                       SNX_PD_FAILED_SHADERS, e->hash);
            g_pd.failure_cap_logged = 1;
        }
        pthread_mutex_unlock(&g_pd.lock);
        return 0;
    }
    PdWriter w = {0};
    PdToken t = pd_begin(&w, "shader-translate-failed", e->hash);
    if (!w.f) { pthread_mutex_unlock(&g_pd.lock); return 0; }
    uint32_t endian = 1;
    pd_text(&w, "SHADER-FAILURE stage=%u isa=%s phase=%s scan_bytes=%u stored_bytes=%zu window_bytes=%u\n"
                "reason=%.*s\nbuild=%.*s\nconfiguration=%.*s\n"
                "shader_info_bytes=%zu caps_bytes=%zu key_bytes=%zu cbuf_count=%u cbuf_bytes=%zu "
                "native_endian=%s pointer_bytes=%zu\n"
                "code_coverage=scanner_prefix_with_lookahead; tail_outside_prefix_not_captured\n"
                "replay=not_verified; initial_info_and_caps_are_native_ABI; external_cbuf_reads_need_replay\n",
            e->stage, e->sm86 ? "sm86" : "maxwell", e->shipped ? "pretranslate" : "runtime", e->scan_bytes,
            e->code_bytes, e->window_bytes, 192, e->reason ? e->reason : "unknown", 256,
            e->build ? e->build : "unknown", 768, e->configuration ? e->configuration : "unknown",
            e->info_bytes, e->caps_bytes, e->key_bytes, e->cbuf_count, e->cbuf_bytes,
            *(unsigned char*)&endian ? "little" : "big", sizeof(void*));
    if (e->scan_bytes > e->code_bytes || e->code_bytes > e->window_bytes)
        pd_missing(&w, "GUEST-CODE-BYTES-HEX", "outside_owned_code_window", e->code_bytes);
    else
        pd_blob(&w, e->sm86 ? "SM86-CODE-BYTES-HEX" : "MAXWELL-CODE-BYTES-HEX", e->code, e->code_bytes);
    pd_blob(&w, "SHADER-INITIAL-INFO-ABI-HEX", e->initial_info, e->info_bytes);
    pd_blob(&w, "SHADER-CAPS-ABI-HEX", e->caps, e->caps_bytes);
    pd_blob(&w, "SHADER-KEY-WORDS-HEX", e->key, e->key_bytes);
    pd_blob(&w, "SHADER-CBUF-READS-ABI-HEX", e->cbuf_reads, e->cbuf_bytes);
    w.limit = SNX_PD_FILE_MAX;
    pd_text(&w, "capture_status=%s\nSHADER-TRANSLATE-FAILED sequence=%" PRIu64
                " tid=%u end_monotonic_ns=%" PRIu64 " driver_call=not_attempted pinned_until=session_rotation\n",
            w.incomplete ? "INCOMPLETE" : "COMPLETE_SHADER_EVIDENCE", t.seq, (unsigned)SNX_PD_TID(), pd_ns());
    int error = pd_flush(&w, "shader_failure.flush/fsync");
    g_pd.slots[t.slot].active = 2;
    unsigned i = g_pd.nfailures++;
    g_pd.failures[i].hash = e->hash;
    g_pd.failures[i].stage = e->stage;
    g_pd.failures[i].sm86 = e->sm86;
    g_pd.failures[i].shipped = e->shipped;
    g_pd.failures[i].key_hash = key_hash;
    g_pd.failures[i].reads_hash = reads_hash;
    pthread_mutex_unlock(&g_pd.lock);
    SNX_PD_LOG("gpu-diagnostics: shader_failure sequence=%" PRIu64 " slot=%u stage=%u hash=%016" PRIx64
               " capture=%s flushed=%s retained=session\n", t.seq, t.slot, e->stage, e->hash,
               w.incomplete ? "INCOMPLETE" : "complete", error ? "no" : "yes");
    return !error;
}
static int pd_shader_failed(const PdShaderFailure* e) {
    int saved = errno;
    int result = pd_shader_failed_record(e);
    errno = saved;
    return result;
}
static void pd_begin_ready(PdToken t, PdWriter* w) {
    if (!w->f) return;
    w->limit = SNX_PD_FILE_MAX - SNX_PD_END_RESERVE / 2;
    pd_text(w, "capture_status=%s\nDRIVER-CALL-BEGIN sequence=%" PRIu64 " tid=%u\n",
            w->incomplete ? "INCOMPLETE" : "COMPLETE_INPUTS", t.seq, (unsigned)SNX_PD_TID());
    int error = pd_flush(w, "capture.begin.flush/fsync");
    SNX_PD_LOG("gpu-diagnostics: begin sequence=%" PRIu64 " slot=%u tid=%u capture=%s flushed=%s\n",
               t.seq, t.slot, (unsigned)SNX_PD_TID(), w->incomplete ? "INCOMPLETE" : "complete", error ? "no" : "yes");
}
static void pd_complete(PdToken t, VkResult result, uint64_t handle) {
    if (!t.seq) return;
    pthread_mutex_lock(&g_pd.lock);
    if (t.slot >= SNX_PD_SLOTS || g_pd.slots[t.slot].seq != t.seq) {
        SNX_PD_LOG("gpu-diagnostics: INCOMPLETE complete_sequence_mismatch=%" PRIu64 "\n", t.seq);
        pthread_mutex_unlock(&g_pd.lock); return;
    }
    char name[32];
    snprintf(name, sizeof name, "capture-%03u.txt", t.slot);
    int fd = pd_regular(g_pd.directory, name, 1);
    FILE* f = fd < 0 ? NULL : fdopen(fd, "a");
    if (f) {
        struct stat s;
        if (fstat(fd, &s) || s.st_size < 0 || (uint64_t)s.st_size > SNX_PD_FILE_MAX - 256) {
            fclose(f); pd_error("capture.complete.size", EFBIG);
        } else {
            PdWriter w = {.f = f, .size = (size_t)s.st_size, .limit = SNX_PD_FILE_MAX};
            pd_text(&w, "DRIVER-CALL-COMPLETE sequence=%" PRIu64 " tid=%u result=%d handle=%016" PRIx64
                    " end_monotonic_ns=%" PRIu64 "\n", t.seq, (unsigned)SNX_PD_TID(), (int)result, handle, pd_ns());
            pd_flush(&w, "capture.complete.flush/fsync");
        }
    } else { if (fd >= 0) close(fd); pd_error("capture.complete.open", errno); }
    if (g_pd.slots[t.slot].active != 2) g_pd.slots[t.slot].active = 0;
    pthread_mutex_unlock(&g_pd.lock);
    SNX_PD_LOG("gpu-diagnostics: complete sequence=%" PRIu64 " slot=%u tid=%u result=%d handle=%016" PRIx64 "\n",
               t.seq, t.slot, (unsigned)SNX_PD_TID(), (int)result, handle);
}
static void pd_module_keep(VkShaderModule module, const void* code, size_t bytes) {
    if (!module || !code || g_pd.directory < 0) return;
    pthread_mutex_lock(&g_pd.lock);
    uint64_t h = (uint64_t)(uintptr_t)module;
    unsigned slot = SNX_PD_MODULES;
    for (unsigned i = 0; i < SNX_PD_MODULES; i++)
        if (g_pd.modules[i].handle == h) { slot = i; break; }
    if (slot < SNX_PD_MODULES) {
        g_pd.module_bytes -= g_pd.modules[slot].size;
        free(g_pd.modules[slot].code); memset(&g_pd.modules[slot], 0, sizeof g_pd.modules[slot]);
    }
    if (bytes > SNX_PD_MODULE_BUDGET) {
        SNX_PD_LOG("gpu-diagnostics: INCOMPLETE module=%016" PRIx64 " original_bytes=%zu reason=module_cache_cap\n", h, bytes);
        pthread_mutex_unlock(&g_pd.lock); return;
    }
    while (slot == SNX_PD_MODULES || g_pd.module_bytes + bytes > SNX_PD_MODULE_BUDGET) {
        unsigned oldest = 0;
        for (unsigned i = 0; i < SNX_PD_MODULES; i++) {
            if (!g_pd.modules[i].code) { if (slot == SNX_PD_MODULES) slot = i; }
            else if (!g_pd.modules[oldest].code || g_pd.modules[i].seq < g_pd.modules[oldest].seq) oldest = i;
        }
        if (slot < SNX_PD_MODULES && g_pd.module_bytes + bytes <= SNX_PD_MODULE_BUDGET) break;
        PdModule* e = &g_pd.modules[oldest];
        if (!e->code) break;
        SNX_PD_LOG("gpu-diagnostics: module_cache_evict handle=%016" PRIx64 " bytes=%zu; later missing inputs marked\n",
                   e->handle, e->size);
        g_pd.module_bytes -= e->size; free(e->code); memset(e, 0, sizeof *e);
        if (slot == SNX_PD_MODULES) slot = oldest;
    }
    unsigned char* copy = malloc(bytes ? bytes : 1);
    if (copy && slot < SNX_PD_MODULES) {
        memcpy(copy, code, bytes);
        g_pd.modules[slot] = (PdModule){h, g_pd.seq, pd_hash(code, bytes), bytes, copy};
        g_pd.module_bytes += bytes;
    } else { free(copy); pd_error("module_cache.copy", ENOMEM); }
    pthread_mutex_unlock(&g_pd.lock);
}
static PdToken pd_module_begin(const VkShaderModuleCreateInfo* mi) {
    PdWriter w = {0};
    pthread_mutex_lock(&g_pd.lock);
    PdToken t = pd_begin(&w, "vkCreateShaderModule", 0);
    if (w.f) {
        pd_text(&w, "shader_module.codeSize=%zu flags=%u sizeof=%zu\n", mi->codeSize, mi->flags, sizeof *mi);
        PD_STRUCT(&w, mi); pd_chain(&w, mi->pNext);
        pd_blob(&w, "SPIRV-BYTES-HEX", mi->pCode, mi->codeSize);
        pd_begin_ready(t, &w);
    }
    pthread_mutex_unlock(&g_pd.lock);
    return t;
}
/* Snapshot descriptor/pipeline layout input while its pointers are alive, before later pipeline compilation. */
static void pd_object_keep(uint64_t handle, unsigned kind, const void* info) {
    if (!handle || g_pd.directory < 0) return;
    char* text = malloc(SNX_PD_OBJECT_MAX);
    if (!text) { pd_error("layout_capture.allocate", ENOMEM); return; }
    PdWriter w = {.mem = text, .limit = SNX_PD_OBJECT_MAX - 256};
    uint64_t refs[32] = {0}; unsigned nrefs = 0;
    pd_text(&w, "OBJECT kind=%s handle=%016" PRIx64 "\n", kind == 1 ? "descriptor_set_layout" : "pipeline_layout", handle);
    if (kind == 1) {
        const VkDescriptorSetLayoutCreateInfo* dl = info;
        PD_STRUCT(&w, dl); pd_chain(&w, dl->pNext);
        pd_text(&w, "descriptor_layout.flags=%u bindingCount=%u\n", dl->flags, dl->bindingCount);
        PD_ARRAY(&w, dl->pBindings, dl->bindingCount);
        for (uint32_t i = 0; dl->pBindings && i < dl->bindingCount && i < 256; i++) {
            const VkDescriptorSetLayoutBinding* binding = &dl->pBindings[i];
            pd_text(&w, "binding[%u].binding=%u type=%u count=%u stages=%u\n", i, binding->binding,
                    (unsigned)binding->descriptorType, binding->descriptorCount, binding->stageFlags);
            if (dl->pBindings[i].pImmutableSamplers) {
                PD_ARRAY(&w, dl->pBindings[i].pImmutableSamplers, dl->pBindings[i].descriptorCount);
                pd_missing(&w, "immutable_samplers", "sampler_creation_state_not_captured", 0);
            }
        }
    } else {
        const VkPipelineLayoutCreateInfo* pl = info;
        PD_STRUCT(&w, pl); pd_chain(&w, pl->pNext);
        pd_text(&w, "pipeline_layout.flags=%u setCount=%u pushConstantRangeCount=%u\n", pl->flags,
                pl->setLayoutCount, pl->pushConstantRangeCount);
        PD_ARRAY(&w, pl->pSetLayouts, pl->setLayoutCount);
        PD_ARRAY(&w, pl->pPushConstantRanges, pl->pushConstantRangeCount);
        if (pl->setLayoutCount > 32) pd_missing(&w, "set_layouts", "object_reference_cap", pl->setLayoutCount);
        nrefs = pl->pSetLayouts ? (pl->setLayoutCount < 32 ? pl->setLayoutCount : 32) : 0;
        for (unsigned i = 0; i < nrefs; i++) refs[i] = (uint64_t)(uintptr_t)pl->pSetLayouts[i];
    }
    w.limit = SNX_PD_OBJECT_MAX;
    if (w.incomplete) pd_text(&w, "INCOMPLETE object_capture\n");
    pthread_mutex_lock(&g_pd.lock);
    unsigned slot = 0;
    for (unsigned i = 0; i < SNX_PD_OBJECTS; i++) {
        if (!g_pd.objects[i].text || (g_pd.objects[i].handle == handle && g_pd.objects[i].kind == kind)) { slot = i; break; }
        if (g_pd.objects[i].seq < g_pd.objects[slot].seq) slot = i;
    }
    free(g_pd.objects[slot].text);
    PdObject* object = &g_pd.objects[slot];
    *object = (PdObject){.handle = handle, .seq = g_pd.seq, .size = w.size, .text = text, .kind = kind, .nrefs = nrefs,
                         .incomplete = w.incomplete};
    memcpy(object->refs, refs, sizeof refs);
    pthread_mutex_unlock(&g_pd.lock);
}
static void pd_object_dump(PdWriter* w, uint64_t handle, unsigned kind) {
    if (!handle) return;
    for (unsigned i = 0; i < SNX_PD_OBJECTS; i++) {
        const PdObject* o = &g_pd.objects[i];
        if (o->handle != handle || o->kind != kind || !o->text) continue;
        pd_write(w, o->text, o->size);
        w->incomplete |= o->incomplete;
        if (kind == 2) for (unsigned j = 0; j < o->nrefs; j++) pd_object_dump(w, o->refs[j], 1);
        return;
    }
    pd_text(w, "object_missing handle=%016" PRIx64 " kind=%u\n", handle, kind);
    pd_missing(w, "layout", "not_captured_or_evicted", 0);
}
static PdToken pd_graphics_begin(uint64_t hash, const char* note, VkDevice device, VkPipelineCache cache,
                                 const VkGraphicsPipelineCreateInfo* gi) {
    PdWriter w = {0};
    pthread_mutex_lock(&g_pd.lock);
    PdToken t = pd_begin(&w, "vkCreateGraphicsPipelines", hash);
    if (!w.f) { pthread_mutex_unlock(&g_pd.lock); return t; }
    if (pd_note_is_pinned_target(note)) {
        unsigned pinned = 0;
        for (unsigned pi = 0; pi < SNX_PD_SLOTS; pi++)
            if (g_pd.slots[pi].active == 2) pinned++;
        if (pinned < 16u) g_pd.slots[t.slot].active = 2;
    }
    pd_text(&w, "note=%s\ndevice=%016" PRIx64 " pipeline_cache=%016" PRIx64 " create_count=1 allocator=NULL\n",
            note ? note : "", (uint64_t)(uintptr_t)device, (uint64_t)(uintptr_t)cache);
    pd_text(&w, "graphics.flags=%u stages=%u layout=%016" PRIx64 " renderPass=%016" PRIx64
            " subpass=%u basePipeline=%016" PRIx64 " baseIndex=%d sizeof=%zu\n", gi->flags, gi->stageCount,
            (uint64_t)(uintptr_t)gi->layout, (uint64_t)(uintptr_t)gi->renderPass, gi->subpass,
            (uint64_t)(uintptr_t)gi->basePipelineHandle, gi->basePipelineIndex, sizeof *gi);
    PD_STRUCT(&w, gi); pd_chain(&w, gi->pNext);
    if (gi->renderPass) pd_missing(&w, "renderPass", "object_creation_state_not_captured", 0);
    if (gi->stageCount && !gi->pStages) pd_missing(&w, "pStages", "null_pointer", gi->stageCount);
    for (uint32_t i = 0; gi->pStages && i < gi->stageCount && i < 8; i++) {
        const VkPipelineShaderStageCreateInfo* s = &gi->pStages[i];
        pd_text(&w, "STAGE index=%u stage=%u module=%016" PRIx64 " entry=%s\n", i, (unsigned)s->stage,
                (uint64_t)(uintptr_t)s->module, s->pName ? s->pName : "<null>");
        pd_text(&w, "stage.flags=%u sizeof=%zu\n", s->flags, sizeof *s);
        PD_STRUCT(&w, s); pd_chain(&w, s->pNext);
        if (s->pSpecializationInfo) {
            PD_STRUCT(&w, s->pSpecializationInfo);
            PD_ARRAY(&w, s->pSpecializationInfo->pMapEntries, s->pSpecializationInfo->mapEntryCount);
            pd_blob(&w, "specialization_data", s->pSpecializationInfo->pData, s->pSpecializationInfo->dataSize);
        }
        PdModule* found = NULL;
        for (unsigned j = 0; j < SNX_PD_MODULES; j++)
            if (g_pd.modules[j].handle == (uint64_t)(uintptr_t)s->module && g_pd.modules[j].code) { found = &g_pd.modules[j]; break; }
        if (found) {
            found->seq = t.seq;
            pd_text(&w, "module_binary_hash=%016" PRIx64 "\n", found->hash);
            pd_blob(&w, "SPIRV-BYTES-HEX", found->code, found->size);
        } else pd_missing(&w, "SPIRV-BYTES-HEX", "module_not_captured_or_evicted", 0);
    }
    if (gi->stageCount > 8) pd_missing(&w, "stages", "stage_count_cap", gi->stageCount);
#define PD_STATE(field) if (gi->field) { PD_STRUCT(&w, gi->field); pd_chain(&w, gi->field->pNext);
#define PD_DONE }
    PD_STATE(pVertexInputState)
        pd_text(&w, "vertex_input.bindingCount=%u attributeCount=%u\n", gi->pVertexInputState->vertexBindingDescriptionCount,
                gi->pVertexInputState->vertexAttributeDescriptionCount);
        PD_ARRAY(&w, gi->pVertexInputState->pVertexBindingDescriptions, gi->pVertexInputState->vertexBindingDescriptionCount);
        PD_ARRAY(&w, gi->pVertexInputState->pVertexAttributeDescriptions, gi->pVertexInputState->vertexAttributeDescriptionCount); PD_DONE
    PD_STATE(pInputAssemblyState)
        pd_text(&w, "assembly.topology=%u primitiveRestart=%u\n", (unsigned)gi->pInputAssemblyState->topology,
                gi->pInputAssemblyState->primitiveRestartEnable); PD_DONE
    PD_STATE(pTessellationState) PD_DONE
    PD_STATE(pViewportState)
        if (gi->pViewportState->pViewports) PD_ARRAY(&w, gi->pViewportState->pViewports, gi->pViewportState->viewportCount);
        if (gi->pViewportState->pScissors) PD_ARRAY(&w, gi->pViewportState->pScissors, gi->pViewportState->scissorCount); PD_DONE
    PD_STATE(pRasterizationState)
        const VkPipelineRasterizationStateCreateInfo* rs = gi->pRasterizationState;
        pd_text(&w, "rasterization.depthClamp=%u discard=%u polygonMode=%u cullMode=%u frontFace=%u "
                "depthBias=%u depthBiasConstant=%a depthBiasClamp=%a depthBiasSlope=%a lineWidth=%a\n",
                rs->depthClampEnable, rs->rasterizerDiscardEnable, (unsigned)rs->polygonMode, rs->cullMode,
                (unsigned)rs->frontFace, rs->depthBiasEnable, (double)rs->depthBiasConstantFactor,
                (double)rs->depthBiasClamp, (double)rs->depthBiasSlopeFactor, (double)rs->lineWidth); PD_DONE
    PD_STATE(pMultisampleState)
        pd_text(&w, "multisample.samples=%u sampleShading=%u minimum=%a alphaToCoverage=%u alphaToOne=%u\n",
                (unsigned)gi->pMultisampleState->rasterizationSamples, gi->pMultisampleState->sampleShadingEnable,
                (double)gi->pMultisampleState->minSampleShading, gi->pMultisampleState->alphaToCoverageEnable,
                gi->pMultisampleState->alphaToOneEnable);
        if (gi->pMultisampleState->pSampleMask) PD_ARRAY(&w, gi->pMultisampleState->pSampleMask,
                                                      ((unsigned)gi->pMultisampleState->rasterizationSamples + 31) / 32); PD_DONE
    PD_STATE(pDepthStencilState)
        const VkPipelineDepthStencilStateCreateInfo* ds = gi->pDepthStencilState;
        pd_text(&w, "depth_stencil.depthTest=%u depthWrite=%u compare=%u depthBounds=%u stencilTest=%u min=%a max=%a\n",
                ds->depthTestEnable, ds->depthWriteEnable, (unsigned)ds->depthCompareOp, ds->depthBoundsTestEnable,
                ds->stencilTestEnable, (double)ds->minDepthBounds, (double)ds->maxDepthBounds); PD_DONE
    PD_STATE(pColorBlendState)
        pd_text(&w, "blend.attachmentCount=%u logicOpEnable=%u logicOp=%u\n", gi->pColorBlendState->attachmentCount,
                gi->pColorBlendState->logicOpEnable, (unsigned)gi->pColorBlendState->logicOp);
        PD_ARRAY(&w, gi->pColorBlendState->pAttachments, gi->pColorBlendState->attachmentCount); PD_DONE
    PD_STATE(pDynamicState)
        for (uint32_t i = 0; gi->pDynamicState->pDynamicStates && i < gi->pDynamicState->dynamicStateCount && i < 256; i++)
            pd_text(&w, "dynamic[%u]=%u\n", i, (unsigned)gi->pDynamicState->pDynamicStates[i]);
        PD_ARRAY(&w, gi->pDynamicState->pDynamicStates, gi->pDynamicState->dynamicStateCount); PD_DONE
#undef PD_STATE
#undef PD_DONE
    pd_object_dump(&w, (uint64_t)(uintptr_t)gi->layout, 2);
    pd_begin_ready(t, &w);
    pthread_mutex_unlock(&g_pd.lock);
    return t;
}
#undef PD_STRUCT
#undef PD_ARRAY
#endif
