/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Reuse the existing state's pthread adapter and round-trip regression, but link the real platform replacement.
   The actual state_file.c is a separate translation unit. Link --wrap=fopen,fclose,rename. */
#define main state_existing_main
#define plat_replace_file state_existing_replace
#include "state_file.c"
#undef plat_replace_file
#undef main
#include <errno.h>

static const char* tracked_part;
static FILE* tracked_writer;
static int inject_close, injected_closes, replacements;
FILE* __real_fopen(const char*, const char*);
int __real_fclose(FILE*);
int __real_rename(const char*, const char*);
FILE* __wrap_fopen(const char* path, const char* mode) {
    FILE* f = __real_fopen(path, mode);
    if (tracked_part && !strcmp(path, tracked_part) && !strcmp(mode, "wb")) tracked_writer = f;
    return f;
}
int __wrap_fclose(FILE* f) {
    int fail = f == tracked_writer ? inject_close : 0;
    if (f == tracked_writer) tracked_writer = NULL;
    int result = __real_fclose(f);
    if (fail) { ++injected_closes; errno = fail; return EOF; }
    return result;
}
int __wrap_rename(const char* from, const char* to) {
    if (tracked_part && !strcmp(from, tracked_part)) ++replacements;
    return __real_rename(from, to);
}
static int equal_file(const char* path, const void* bytes, size_t size) {
    unsigned char buffer[512];
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    size_t got = fread(buffer, 1, sizeof buffer, f);
    fclose(f);
    return got == size && !memcmp(buffer, bytes, size);
}
static StateWriter* new_state(const char* path, char* why, size_t size) {
    SnxStateHeader h = {.abi = 13, .title_id = 0x0100000000001234ull, .guest_ns = 42};
    static const unsigned char bytes[] = "synthetic state contents";
    StateWriter* w = sw_open(path, &h, NULL, why, size);
    CHECK(w != NULL);
    CHECK(w && !sw_begin(w, "SMALL", 1) && !sw_put(w, bytes, sizeof bytes) && !sw_end(w));
    return w;
}
int main(int argc, char** argv) {
    char root[] = "/tmp/snx-state-close-XXXXXX", path[1024], part[1032], why[256];
    static const char previous[] = "previous complete snapshot";
    CHECK(mkdtemp(root) != NULL);
    char* original_args[] = {argv[0], root, NULL};
    CHECK(!state_existing_main(2, original_args));
    snprintf(path, sizeof path, "%s/state.snxstate", root);
    snprintf(part, sizeof part, "%s.part", path);
    tracked_part = part;
    int baseline = argc == 2 && !strcmp(argv[1], "--expect-baseline-close-publish");
    const int errors[] = {EIO, ENOSPC};
    for (size_t i = 0; i < sizeof errors / sizeof *errors; ++i) {
        FILE* f = fopen(path, "wb");
        CHECK(f && fwrite(previous, 1, sizeof previous, f) == sizeof previous && !fclose(f));
        StateWriter* w = new_state(path, why, sizeof why);
        replacements = 0;
        inject_close = errors[i];
        why[0] = 0;
        int result = sw_finish(w, why, sizeof why);
        int reported_errno = errno;
        inject_close = 0;
        if (baseline) {
            CHECK(!result && replacements == 1 && !equal_file(path, previous, sizeof previous));
        } else {
            char code[32];
            snprintf(code, sizeof code, "errno=%d", errors[i]);
            CHECK(result == -1 && !replacements && reported_errno == errors[i]);
            CHECK(strstr(why, "closed") && strstr(why, code));
            CHECK(equal_file(path, previous, sizeof previous));
        }
        CHECK(access(part, F_OK) != 0);
    }
    CHECK(injected_closes == 2);
    if (!baseline) {
        StateWriter* w = new_state(path, why, sizeof why);
        CHECK(!sw_finish(w, why, sizeof why));
        SnxStateHeader h;
        CHECK(!snx_state_peek(path, &h, NULL, why, sizeof why) && h.guest_ns == 42);
        CHECK(!access(path, F_OK) && access(part, F_OK) != 0);
    }
    CHECK(!remove(path) && !rmdir(root));
    printf("%s: state close %u checks, %u failed (host synthetic snapshots)\n",
           baseline ? "REPRODUCED baseline publish after fclose failure" : "PASS", checks, failures);
    return failures != 0;
}
