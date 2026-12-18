/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#define _POSIX_C_SOURCE 200809L
#include "harmony_execution.h"
#include <accesstoken/ability_access_control.h>
#include <bundle/native_interface_bundle.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static pthread_once_t startup_once = PTHREAD_ONCE_INIT;
static char startup_snapshot[GUI_HARMONY_EXECUTION_SIZE];

static int hex_digit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
/* Only the documented SHA-256 fingerprint enters the log, never a certificate body or another identifier. */
static void certificate_fingerprint(const char* value, char output[65]) {
    strcpy(output, "unknown");
    if (!value) return;
    size_t length = strnlen(value, 96);
    if (length != 64 && length != 95) return;
    char normalized[65];
    for (size_t i = 0; i < 64; ++i) {
        size_t at = length == 64 ? i : (i / 2) * 3 + i % 2;
        char c = value[at];
        if (!hex_digit(c)) return;
        if (length == 95 && (i & 1) && i != 63 && value[at + 1] != ':') return;
        normalized[i] = c >= 'A' && c <= 'F' ? (char)(c + ('a' - 'A')) : c;
    }
    normalized[64] = 0;
    memcpy(output, normalized, sizeof normalized);
}
static const char* bundle_name(const char* name) {
    if (!name) return "unknown";
    size_t length = strnlen(name, 128);
    if (!length || length == 128) return "unknown";
    for (size_t i = 0; i < length; ++i) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '-')) return "unknown";
    }
    return name;
}
static const char* permission_state(const char* permission) {
    /* This API returns only a bool, with no documented per-call error or errno protocol. A false result does
       not identify whether a Profile, declaration or device policy is the cause of a failed RX probe. */
    return OH_AT_CheckSelfPermission(permission) ? "true" : "false";
}
void gui_harmony_execution_snapshot(GuiHarmonyExecutionStage stage, char* output, size_t size) {
    int saved_errno = errno;
    if (!output || !size) return;
    const char* stage_name = stage == GUI_HARMONY_EXECUTION_STARTUP ? "startup" :
                             stage == GUI_HARMONY_EXECUTION_PREFLIGHT ? "preflight" :
                             stage == GUI_HARMONY_EXECUTION_EXPORT ? "export" : "unknown";
    struct timespec now = {0};
    int clock_ok = !clock_gettime(CLOCK_MONOTONIC, &now);
    unsigned long long ns = clock_ok ? (unsigned long long)now.tv_sec * UINT64_C(1000000000) + now.tv_nsec : 0;
    const char* wc = permission_state("ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY");
    const char* fort = permission_state("ohos.permission.kernel.ALLOW_EXECUTABLE_FORT_MEMORY");
    const char* jitfort = permission_state("ohos.permission.kernel.ALLOW_USE_JITFORT_INTERFACE");
    OH_NativeBundle_ApplicationInfo app = OH_NativeBundle_GetCurrentApplicationInfo();
    char fingerprint[65];
    certificate_fingerprint(app.fingerprint, fingerprint);
    /* This optional public API starts at 20; the HAP still supports 16. The cross target's availability
       intrinsic may fold its guard, so resolve presence without a strong ELF dependency on the API20 symbol.
       Its function type comes from the real SDK header, not a copied or private ABI declaration. */
    const char* debug = "unknown(api-unavailable)";
    __typeof__(&OH_NativeBundle_IsDebugMode) query_debug = NULL;
    void* symbol = dlsym(RTLD_DEFAULT, "OH_NativeBundle_IsDebugMode");
    _Static_assert(sizeof query_debug == sizeof symbol, "POSIX dlsym function pointer size");
    memcpy(&query_debug, &symbol, sizeof query_debug);
    if (query_debug) {
        bool value = false;
        debug = query_debug(&value) ? (value ? "true" : "false") : "unknown(query-failed)";
    }
    int written = snprintf(output, size,
        "HarmonyOS execution environment: stage=%s pid=%ld monotonic_ns=%llu clock=%s "
        "WC_check_raw=%s FORT_check_raw=%s JITFORT_check_raw=%s; query=OH_AT_CheckSelfPermission(bool-only) "
        "bundle=%s certSha256=%s debug=%s; profile=not-inspected "
        "security_mode=unknown(sdk-api-unavailable); kernel_policy=not-queried "
        "checks_do_not_establish_RX_or_publication=1",
        stage_name, (long)getpid(), ns, clock_ok ? "ok" : "unknown", wc, fort, jitfort,
        bundle_name(app.bundleName), fingerprint, debug);
    /* Native Bundle returns a struct by value with separately owned fields. */
    free(app.bundleName);
    free(app.fingerprint);
    if (written < 0 || (size_t)written >= size)
        snprintf(output, size, "HarmonyOS execution environment: stage=%s snapshot=unknown(format-limit)", stage_name);
    errno = saved_errno;
}
static void collect_startup(void) {
    gui_harmony_execution_snapshot(GUI_HARMONY_EXECUTION_STARTUP, startup_snapshot, sizeof startup_snapshot);
}
void gui_harmony_execution_startup(void) {
    int saved_errno = errno;
    pthread_once(&startup_once, collect_startup);
    errno = saved_errno;
}
const char* gui_harmony_execution_startup_snapshot(void) {
    gui_harmony_execution_startup();
    return startup_snapshot;
}
void gui_harmony_execution_log(GuiHarmonyExecutionStage stage) {
    int saved_errno = errno;
    char snapshot[GUI_HARMONY_EXECUTION_SIZE];
    gui_harmony_execution_snapshot(stage, snapshot, sizeof snapshot);
    fprintf(stderr, "%s\n", snapshot);
    errno = saved_errno;
}
