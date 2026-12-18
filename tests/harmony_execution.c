/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Production formatting/cache logic with public SDK responses mocked. No phone or actual permission is queried. */
#define _POSIX_C_SOURCE 200809L
#include "gui/harmony_execution.h"
#include <accesstoken/ability_access_control.h>
#include <bundle/native_interface_bundle.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks, permission_calls, bundle_calls, released;
static bool permissions[] = {true, false, true};
static int debug_mode = 1; /* 0: absent, 1: debug, 2: release, 3: failed query */
static const char* bundle = "org.scarletnx.harmony";
static const char* fingerprint = "AB:CD:EF:01:23:45:67:89:AB:CD:EF:01:23:45:67:89:AB:CD:EF:01:23:45:67:89:AB:CD:EF:01:23:45:67:89";
static void* owned[2];
#define CHECK(condition) do { ++checks; if (!(condition)) { \
    fprintf(stderr, "harmony_execution:%d: %s\n", __LINE__, #condition); exit(1); } } while (0)

bool OH_AT_CheckSelfPermission(const char* permission) {
    static const char* names[] = {"ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY",
        "ohos.permission.kernel.ALLOW_EXECUTABLE_FORT_MEMORY", "ohos.permission.kernel.ALLOW_USE_JITFORT_INTERFACE"};
    unsigned index = permission_calls++ % 3;
    CHECK(!strcmp(permission, names[index]));
    errno = EACCES; /* public API documents no errno contract; caller must preserve its own */
    return permissions[index];
}
OH_NativeBundle_ApplicationInfo OH_NativeBundle_GetCurrentApplicationInfo(void) {
    CHECK(!owned[0] && !owned[1]);
    ++bundle_calls;
    owned[0] = bundle ? strdup(bundle) : NULL;
    owned[1] = fingerprint ? strdup(fingerprint) : NULL;
    return (OH_NativeBundle_ApplicationInfo){owned[0], owned[1]};
}
bool OH_NativeBundle_IsDebugMode(bool* value) {
    CHECK(debug_mode != 0);
    *value = debug_mode == 1;
    return debug_mode != 3;
}
void* __wrap_dlsym(void* handle, const char* name) {
    CHECK(handle == RTLD_DEFAULT && !strcmp(name, "OH_NativeBundle_IsDebugMode"));
    if (!debug_mode) return NULL;
    __typeof__(&OH_NativeBundle_IsDebugMode) function = OH_NativeBundle_IsDebugMode;
    void* result;
    memcpy(&result, &function, sizeof result);
    return result;
}
void __real_free(void* value);
void __wrap_free(void* value) {
    for (int i = 0; i < 2; ++i) if (value && value == owned[i]) { owned[i] = NULL; ++released; }
    __real_free(value);
}
static void snapshot(char* out) {
    errno = EINVAL;
    gui_harmony_execution_snapshot(GUI_HARMONY_EXECUTION_EXPORT, out, GUI_HARMONY_EXECUTION_SIZE);
    CHECK(errno == EINVAL && !owned[0] && !owned[1]);
    CHECK(strstr(out, "stage=export") && strstr(out, "profile=not-inspected") &&
          strstr(out, "security_mode=unknown(sdk-api-unavailable)") && strstr(out, "kernel_policy=not-queried"));
    CHECK(!strchr(out, '\n') && strlen(out) < GUI_HARMONY_EXECUTION_SIZE);
}
int main(void) {
    char out[GUI_HARMONY_EXECUTION_SIZE], initial[GUI_HARMONY_EXECUTION_SIZE];
    errno = EIO;
    gui_harmony_execution_startup();
    CHECK(errno == EIO && permission_calls == 3 && bundle_calls == 1 && released == 2);
    strcpy(initial, gui_harmony_execution_startup_snapshot());
    CHECK(permission_calls == 3 && strstr(initial, "stage=startup"));
    CHECK(strstr(initial, "WC_check_raw=true FORT_check_raw=false JITFORT_check_raw=true") && strstr(initial, "debug=true"));
    CHECK(strstr(initial, "certSha256=abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789"));
    permissions[0] = permissions[1] = permissions[2] = false;
    snapshot(out);
    CHECK(strstr(out, "WC_check_raw=false FORT_check_raw=false JITFORT_check_raw=false"));
    CHECK(!strcmp(initial, gui_harmony_execution_startup_snapshot()) && bundle_calls == 2);
    debug_mode = 0;
    snapshot(out);
    CHECK(strstr(out, "debug=unknown(api-unavailable)"));
    debug_mode = 3;
    snapshot(out);
    CHECK(strstr(out, "debug=unknown(query-failed)"));
    debug_mode = 2;
    bundle = fingerprint = NULL;
    snapshot(out);
    CHECK(strstr(out, "bundle=unknown certSha256=unknown debug=false"));
    bundle = "private\nidentifier";
    fingerprint = "-----BEGIN CERTIFICATE-----\nnot-a-fingerprint";
    snapshot(out);
    CHECK(strstr(out, "bundle=unknown certSha256=unknown") && !strstr(out, "CERTIFICATE"));
    bundle = "org.scarletnx.harmony";
    fingerprint = "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789";
    snapshot(out);
    CHECK(strstr(out, fingerprint));
    fingerprint = "abcdef0123456789abcdef0123456789abcdef0123456789abcdef012345678g";
    snapshot(out);
    CHECK(strstr(out, "certSha256=unknown"));
    char tiny[96];
    errno = ENOSPC;
    gui_harmony_execution_snapshot(GUI_HARMONY_EXECUTION_PREFLIGHT, tiny, sizeof tiny);
    CHECK(errno == ENOSPC && strstr(tiny, "snapshot=unknown(format-limit)"));
    unsigned before = permission_calls;
    gui_harmony_execution_snapshot(GUI_HARMONY_EXECUTION_EXPORT, NULL, 0);
    CHECK(permission_calls == before && errno == ENOSPC);
    gui_harmony_execution_log(GUI_HARMONY_EXECUTION_PREFLIGHT);
    CHECK(errno == ENOSPC && !owned[0] && !owned[1]);
    CHECK(released == bundle_calls * 2 - 2); /* the single NULL result owned no fields */
    printf("PASS %u checks; public SDK calls mocked, no device execution\n", checks);
    return 0;
}
