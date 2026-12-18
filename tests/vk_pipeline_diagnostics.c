/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* No Vulkan driver is needed: exercise crash-time retention, exact submitted byte capture, input lifetime,
   bounded growth, concurrent reservations, rotation, and rejected symlink/hardlink writes. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
static int failures_logged, fsync_fail;
static void diagnostic_log(const char* format, ...) {
    char out[2048];
    va_list ap;
    va_start(ap, format); vsnprintf(out, sizeof out, format, ap); va_end(ap);
    if (strstr(out, "failure") || strstr(out, "INCOMPLETE")) failures_logged++;
}
static int diagnostic_fsync(int fd) {
    if (fsync_fail) { errno = EIO; return -1; }
    return fsync(fd);
}
#define SNX_PD_LOG(...) diagnostic_log(__VA_ARGS__)
#define SNX_PD_SLOTS 8u
#define SNX_PD_FAILED_SHADERS 2u
#define SNX_PD_FILE_MAX (64u * 1024u)
#define SNX_PD_MODULE_BUDGET 1024u
#define fsync diagnostic_fsync
#include "nx/gpu/vk/pipeline_diagnostics.h"
#undef fsync

static char* read_file(const char* path) {
    FILE* f = fopen(path, "rb");
    assert(f && !fseek(f, 0, SEEK_END));
    long n = ftell(f);
    assert(n >= 0 && !fseek(f, 0, SEEK_SET));
    char* p = malloc((size_t)n + 1);
    assert(p && fread(p, 1, (size_t)n, f) == (size_t)n);
    p[n] = 0; fclose(f); return p;
}
static void reset_capture(void) {
    if (g_pd.directory >= 0) close(g_pd.directory);
    for (unsigned i = 0; i < SNX_PD_MODULES; i++) free(g_pd.modules[i].code);
    for (unsigned i = 0; i < SNX_PD_OBJECTS; i++) free(g_pd.objects[i].text);
    memset(g_pd.slots, 0, sizeof g_pd.slots);
    memset(g_pd.modules, 0, sizeof g_pd.modules);
    memset(g_pd.objects, 0, sizeof g_pd.objects);
    memset(g_pd.failures, 0, sizeof g_pd.failures);
    g_pd.nfailures = g_pd.failure_cap_logged = 0;
    g_pd.asked = 0; g_pd.directory = -1; g_pd.seq = 0; g_pd.module_bytes = 0;
}
static void capture_path(char* out, size_t n, const char* root, const char* run, unsigned slot) {
    snprintf(out, n, "%s/gpu-diagnostics/%s/capture-%03u.txt", root, run, slot);
}
static void assert_named_blob_bytes(const char* text, const char* name, const unsigned char* expected, size_t bytes) {
    char prefix[128];
    snprintf(prefix, sizeof prefix, "BLOB name=%s ", name);
    const char* p = strstr(text, prefix);
    assert(p);
    p = strchr(p, '\n') + 1;
    for (size_t i = 0; i < bytes; i++) {
        while (*p == '\n') p++;
        unsigned x = 999;
        assert(sscanf(p, "%2x", &x) == 1 && x == expected[i]); p += 2;
    }
    if (bytes) assert(*p++ == '\n');
    assert(!strncmp(p, "END-BLOB", 8));
}
static void assert_blob_bytes(const char* text, const unsigned char* expected, size_t bytes) {
    assert_named_blob_bytes(text, "SPIRV-BYTES-HEX", expected, bytes);
}
static const uint32_t spirv[] = {0x07230203, 0x00010600, 0x00000000, 19, 0, 0x00020011, 1};
static VkShaderModuleCreateInfo module_info(const uint32_t* code, size_t bytes) {
    return (VkShaderModuleCreateInfo){.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = bytes, .pCode = code};
}
static void* compile_thread(void* arg) {
    VkShaderModuleCreateInfo mi = module_info(spirv, sizeof spirv);
    PdToken* t = arg;
    *t = pd_module_begin(&mi);
    return NULL; /* deliberate: a driver that has not returned must keep its slot */
}
static void unlistable_ancestor(const char* root) {
    char ancestor[2048], anchor[2048], state[2048];
    snprintf(ancestor, sizeof ancestor, "%s/unlistable", root);
    snprintf(anchor, sizeof anchor, "%s/unlistable/app", root);
    snprintf(state, sizeof state, "%s/unlistable/app/state", root);
    assert(!mkdir(ancestor, 0700) && !mkdir(anchor, 0755) && !mkdir(state, 0755));
    assert(!chmod(ancestor, 0111) && !chmod(root, 0755));
    pid_t child = fork(); assert(child >= 0);
    if (!child) {
        if (!getuid() && (setgid(65534) || setuid(65534))) _exit(77);
        errno = 0;
        int forbidden = open(ancestor, O_RDONLY | O_DIRECTORY);
        if (forbidden >= 0 || errno != EACCES) _exit(1);
        int fd = pd_directory(anchor, state);
        if (fd < 0) _exit(2);
        close(fd); _exit(0);
    }
    int status = 0; assert(waitpid(child, &status, 0) == child && WIFEXITED(status));
    if (WEXITSTATUS(status) == 77) puts("unlistable ancestor test skipped: cannot drop root credentials");
    else assert(WEXITSTATUS(status) == 0);
    assert(!chmod(ancestor, 0700) && !rmdir(state) && !rmdir(anchor) && !rmdir(ancestor) && !chmod(root, 0700));
}
int main(void) {
    char root[] = "/tmp/snx-gpu-diagnostics-XXXXXX", path[2048], other[2048];
    assert(mkdtemp(root));
    unlistable_ancestor(root);
    pd_init(root, root);
    assert(g_pd.directory >= 0);
    VkShaderModuleCreateInfo mi = module_info(spirv, sizeof spirv);
    PdToken module = pd_module_begin(&mi);
    assert(module.seq);
    capture_path(path, sizeof path, root, "current", module.slot);
    char* text = read_file(path);
    assert_blob_bytes(text, (const unsigned char*)spirv, sizeof spirv);
    assert(strstr(text, "DRIVER-CALL-BEGIN") && !strstr(text, "DRIVER-CALL-COMPLETE")); free(text);
    uint32_t temporary[sizeof spirv / sizeof *spirv]; memcpy(temporary, spirv, sizeof spirv);
    VkShaderModule handle = (VkShaderModule)(uintptr_t)0x123;
    pd_module_keep(handle, temporary, sizeof temporary);
    memset(temporary, 0xab, sizeof temporary); /* caller destroys its source after vkCreateShaderModule */
    pd_complete(module, VK_SUCCESS, 0x123);
    VkDescriptorSetLayoutBinding binding = {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                         .bindingCount = 1, .pBindings = &binding};
    VkDescriptorSetLayout set = (VkDescriptorSetLayout)(uintptr_t)0x456;
    pd_object_keep(0x456, 1, &dl);
    VkPushConstantRange push = {VK_SHADER_STAGE_VERTEX_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pl = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                    .setLayoutCount = 1, .pSetLayouts = &set,
                                    .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    pd_object_keep(0x789, 2, &pl);
    VkPipelineShaderStageCreateInfo stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                            .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = handle, .pName = "main"};
    VkFormat format = VK_FORMAT_R16G16B16A16_SFLOAT;
    VkPipelineRenderingCreateInfo render = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                            .colorAttachmentCount = 1, .pColorAttachmentFormats = &format};
    VkDynamicState dynamic = VK_DYNAMIC_STATE_VIEWPORT;
    VkPipelineDynamicStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                          .dynamicStateCount = 1, .pDynamicStates = &dynamic};
    VkGraphicsPipelineCreateInfo gi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &render,
                                      .stageCount = 1, .pStages = &stage, .pDynamicState = &ds,
                                      .layout = (VkPipelineLayout)(uintptr_t)0x789};
    PdToken graphics = pd_graphics_begin(0x76261ff913d63f28ull, "test exact inputs", VK_NULL_HANDLE, VK_NULL_HANDLE, &gi);
    capture_path(path, sizeof path, root, "current", graphics.slot);
    text = read_file(path);
    assert_blob_bytes(text, (const unsigned char*)spirv, sizeof spirv);
    assert(strstr(text, "capture_status=COMPLETE_INPUTS") && strstr(text, "descriptor_set_layout") &&
           strstr(text, "pColorAttachmentFormats") && strstr(text, "pDynamicStates") && strstr(text, "pPushConstantRanges"));
    free(text);
    int before = failures_logged;
    fsync_fail = 1; pd_complete(graphics, VK_ERROR_OUT_OF_DEVICE_MEMORY, 0); fsync_fail = 0;
    assert(failures_logged > before);
    text = read_file(path); assert(strstr(text, "result=-2") && strstr(text, "DRIVER-CALL-COMPLETE")); free(text);
    /* A GPL link has no stages of its own: handles alone cannot describe the linked libraries' inputs. */
    VkPipeline library = (VkPipeline)(uintptr_t)0x777;
    VkPipelineLibraryCreateInfoKHR libraries = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR,
                                               .libraryCount = 1, .pLibraries = &library};
    VkGraphicsPipelineCreateInfo link_info = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &libraries};
    PdToken linked = pd_graphics_begin(3, "GPL link", VK_NULL_HANDLE, VK_NULL_HANDLE, &link_info);
    capture_path(path, sizeof path, root, "current", linked.slot);
    text = read_file(path);
    assert(strstr(text, "referenced_library_object_state_not_captured") && strstr(text, "capture_status=INCOMPLETE"));
    free(text); pd_complete(linked, VK_SUCCESS, 3);
    /* Complete captures can be overwritten, but every in-flight slot remains untouched under concurrency. */
    pthread_t workers[SNX_PD_SLOTS]; PdToken pending[SNX_PD_SLOTS];
    for (unsigned i = 0; i < SNX_PD_SLOTS; i++) assert(!pthread_create(&workers[i], NULL, compile_thread, &pending[i]));
    for (unsigned i = 0; i < SNX_PD_SLOTS; i++) { assert(!pthread_join(workers[i], NULL)); assert(pending[i].seq); }
    assert(!pd_module_begin(&mi).seq);
    for (unsigned i = 0; i < SNX_PD_SLOTS; i++) {
        capture_path(path, sizeof path, root, "current", pending[i].slot);
        text = read_file(path);
        char sequence[64]; snprintf(sequence, sizeof sequence, "sequence=%" PRIu64 " ", pending[i].seq);
        assert(strstr(text, sequence) && !strstr(text, "DRIVER-CALL-COMPLETE")); free(text);
    }
    unsigned oldslot = pending[0].slot;
    pd_complete(pending[0], VK_SUCCESS, 0x111);
    PdToken next = pd_module_begin(&mi); assert(next.seq && next.slot == oldslot);
    /* A second initialization in the same process (launcher revisit) cannot rotate the pending evidence. */
    pd_init(root, root); capture_path(path, sizeof path, root, "current", next.slot); assert(!access(path, R_OK));
    reset_capture(); pd_init(root, root);
    capture_path(path, sizeof path, root, "previous", next.slot);
    text = read_file(path); assert(strstr(text, "DRIVER-CALL-BEGIN") && !strstr(text, "DRIVER-CALL-COMPLETE")); free(text);
    /* Missing and oversized module input is explicit, and no file may exceed the advertised cap. */
    PdToken missing = pd_graphics_begin(1, "missing", VK_NULL_HANDLE, VK_NULL_HANDLE, &gi);
    capture_path(path, sizeof path, root, "current", missing.slot);
    text = read_file(path); assert(strstr(text, "module_not_captured_or_evicted") && strstr(text, "capture_status=INCOMPLETE")); free(text);
    pd_complete(missing, VK_SUCCESS, 1);
    uint32_t* huge = calloc(10000, sizeof *huge); assert(huge);
    VkShaderModuleCreateInfo big = module_info(huge, 40000);
    PdToken over = pd_module_begin(&big);
    capture_path(path, sizeof path, root, "current", over.slot);
    text = read_file(path); assert(strstr(text, "capture_byte_cap") && strlen(text) <= SNX_PD_FILE_MAX); free(text); free(huge);
    pd_complete(over, VK_SUCCESS, 2);
    uint32_t code[128] = {0};
    for (unsigned i = 0; i < 4; i++) pd_module_keep((VkShaderModule)(uintptr_t)(i + 1), code, sizeof code);
    assert(g_pd.module_bytes <= SNX_PD_MODULE_BUDGET);
    /* A translation that failed before a driver call must retain its actual guest instructions independently of
       subsequent successful compiles, and must never masquerade as valid SPIR-V or an unfinished driver call. */
    reset_capture(); pd_init(root, root);
    unsigned char guest[96];
    for (unsigned i = 0; i < sizeof guest; i++) guest[i] = (unsigned char)(i ^ 0x5a);
    uint32_t info[8] = {4, 1}, caps[4] = {1, 0, 1, 0}, key[4] = {17, 3}, reads[4] = {1, 0x40, 1, 0xabcd};
    PdShaderFailure failure = {
        .hash = 0x51630a51c00a2f35ull, .stage = 4, .scan_bytes = 32, .window_bytes = sizeof guest,
        .cbuf_count = 1, .reason = "untracked texture handle R10 of TEX.B", .build = "synthetic test",
        .configuration = "maximal_reconvergence=0", .code = guest, .code_bytes = sizeof guest,
        .initial_info = info, .info_bytes = sizeof info, .caps = caps, .caps_bytes = sizeof caps,
        .key = key, .key_bytes = sizeof key, .cbuf_reads = reads, .cbuf_bytes = sizeof reads
    };
    errno = EACCES;
    assert(pd_shader_failed(&failure) && errno == EACCES && g_pd.nfailures == 1);
    capture_path(path, sizeof path, root, "current", 0);
    text = read_file(path);
    assert_named_blob_bytes(text, "MAXWELL-CODE-BYTES-HEX", guest, sizeof guest);
    assert_named_blob_bytes(text, "SHADER-INITIAL-INFO-ABI-HEX", (const unsigned char*)info, sizeof info);
    assert_named_blob_bytes(text, "SHADER-CBUF-READS-ABI-HEX", (const unsigned char*)reads, sizeof reads);
    assert(strstr(text, "operation=shader-translate-failed") && strstr(text, "SHADER-TRANSLATE-FAILED") &&
           strstr(text, "capture_status=COMPLETE_SHADER_EVIDENCE") && !strstr(text, "DRIVER-CALL-BEGIN") &&
           !strstr(text, "SPIRV-BYTES-HEX"));
    char* pinned = text;
    assert(pd_shader_failed(&failure) && g_pd.nfailures == 1 && g_pd.seq == 1);
    memset(guest, 0xa5, sizeof guest); /* diagnostics do not retain a pointer to this caller-owned buffer */
    for (unsigned i = 0; i < 3 * SNX_PD_SLOTS; i++) {
        PdToken success = pd_module_begin(&mi);
        assert(success.seq && success.slot != 0);
        pd_complete(success, VK_SUCCESS, i + 1);
    }
    text = read_file(path); assert(!strcmp(text, pinned)); free(text);
    /* A malformed declared range is reported without dereferencing beyond the owned bytes. */
    failure.hash++;
    failure.code_bytes = sizeof guest + 1;
    failure.cbuf_count = 0; failure.cbuf_reads = NULL; failure.cbuf_bytes = 0;
    assert(pd_shader_failed(&failure) && g_pd.nfailures == 2);
    unsigned malformed_slot = 0;
    while (malformed_slot < SNX_PD_SLOTS && (malformed_slot == 0 || g_pd.slots[malformed_slot].active != 2))
        malformed_slot++;
    assert(malformed_slot < SNX_PD_SLOTS);
    capture_path(other, sizeof other, root, "current", malformed_slot);
    text = read_file(other);
    assert(strstr(text, "outside_owned_code_window") && strstr(text, "capture_status=INCOMPLETE") &&
           !strstr(text, "BLOB name=MAXWELL-CODE-BYTES-HEX"));
    assert_named_blob_bytes(text, "SHADER-CBUF-READS-ABI-HEX", NULL, 0);
    assert(strlen(text) <= SNX_PD_FILE_MAX); free(text);
    failure.hash++;
    before = failures_logged;
    assert(!pd_shader_failed(&failure) && failures_logged > before && g_pd.nfailures == SNX_PD_FAILED_SHADERS);
    /* Pinned failures leave all remaining slots available for real in-flight driver work. */
    for (unsigned i = 0; i < SNX_PD_SLOTS - SNX_PD_FAILED_SHADERS; i++) {
        pending[i] = pd_module_begin(&mi);
        assert(pending[i].seq && pending[i].slot != 0 && pending[i].slot != malformed_slot);
    }
    assert(!pd_module_begin(&mi).seq);
    reset_capture(); pd_init(root, root);
    capture_path(path, sizeof path, root, "previous", 0);
    text = read_file(path); assert(!strcmp(text, pinned)); free(text); free(pinned);
    /* Symlinks and hardlinks cannot redirect/truncate writes outside the capture directory. */
    reset_capture(); pd_init(root, root);
    snprintf(other, sizeof other, "%s/protected.txt", root);
    FILE* f = fopen(other, "wb"); assert(f); fputs("DO NOT CHANGE", f); fclose(f);
    capture_path(path, sizeof path, root, "current", 0);
    assert(!symlink(other, path)); assert(!pd_module_begin(&mi).seq); assert(!unlink(path));
    assert(!link(other, path)); assert(!pd_module_begin(&mi).seq); assert(!unlink(path));
    text = read_file(other); assert(!strcmp(text, "DO NOT CHANGE")); free(text);
    reset_capture();
    snprintf(path, sizeof path, "%s/link", root); assert(!symlink(root, path));
    pd_init(root, path); assert(g_pd.directory < 0);
    reset_capture();
    /* Delete only test-created, fixed files; no recursive traversal of untrusted content. */
    int base = pd_directory(root, root), parent = pd_subdir(base, "gpu-diagnostics", 0);
    assert(base >= 0 && parent >= 0 && !pd_remove_previous(parent));
    assert(!renameat(parent, "current", parent, "previous") && !pd_remove_previous(parent));
    close(parent); assert(!unlinkat(base, "gpu-diagnostics", AT_REMOVEDIR));
    assert(!unlinkat(base, "link", 0) && !unlinkat(base, "protected.txt", 0)); close(base); assert(!rmdir(root));
    puts("pipeline diagnostics: exact SPIR-V/state, failed guest shader evidence, pinned/in-flight retention, caps, rotation, errno and no-follow writes passed");
    return 0;
}
