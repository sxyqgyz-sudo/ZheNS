/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "common/cpu/recompiler/loader/pack_loader.h"
#include "common/cpu/recompiler/object/objects_pack.h"
#include "common/utilities/endian.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static void progress(const char* stage, const SnxCodePackInfo* info) {
#ifdef __OHOS__
    const int saved = errno;
    fprintf(stderr,
            "HarmonyOS code pack: stage=%s; input_bytes=%zu; objects=%zu; need_code=%zu; need_rodata=%zu; "
            "need_data=%zu; used_bytes=%zu\n",
            stage, info->input_bytes, info->object_count, info->need[0], info->need[1], info->need[2],
            info->used_bytes);
    fflush(stderr);
    errno = saved;
#else
    (void)stage;
    (void)info;
#endif
}

/* Only a failed stdio/allocation operation supplies errno. Format/ABI/relocation errors use the loader's own text,
   never a successful operation's remaining errno (a platform namespace refusal can leave that stale as well). */
static void io_error(char* error, size_t size, const char* operation, int number) {
    if (number)
        snprintf(error, size, "read/%s: errno=%d (%s)", operation, number, strerror(number));
    else
        snprintf(error, size, "read/%s: operation failed without a system error number", operation);
}

static unsigned char* read_pack(const char* path, size_t* size, char* error, size_t error_size) {
    FILE* f = NULL;
    unsigned char *data = NULL, head[16];
    int64_t length;
    uint64_t count;
    int failed = 1;
    errno = 0;
    f = snx_fopen(path, "rb");
    if (!f) {
        io_error(error, error_size, "open", errno);
        goto done;
    }
    errno = 0;
#ifdef _WIN32
    const int seek_failed = _fseeki64(f, 0, SEEK_END);
#else
    const int seek_failed = fseeko(f, 0, SEEK_END);
#endif
    if (seek_failed) {
        io_error(error, error_size, "seek-end", errno);
        goto done;
    }
    errno = 0;
    length = snx_tell(f);
    if (length < 0) {
        io_error(error, error_size, "size", errno);
        goto done;
    }
    if ((uint64_t)length > SIZE_MAX || length < (int64_t)sizeof head) {
        snprintf(error, error_size, "unpack: invalid pack file size %llu", (unsigned long long)length);
        goto done;
    }
    *size = (size_t)length;
    errno = 0;
    if (snx_seek(f, 0)) {
        io_error(error, error_size, "seek-start", errno);
        goto done;
    }
    errno = 0;
    if (fread(head, 1, sizeof head, f) != sizeof head) {
        if (ferror(f)) io_error(error, error_size, "header", errno);
        else snprintf(error, error_size, "read/header: file became shorter while it was read");
        goto done;
    }
    count = snx_ld_le64(head + 8);
    if (memcmp(head, "snx-objs", 8) || !count || count > (*size - sizeof head) / 8 ||
        count > SIZE_MAX / sizeof(SnxLinkInput)) {
        snprintf(error, error_size, "unpack: invalid magic or object count %llu", (unsigned long long)count);
        goto done;
    }
    errno = 0;
    data = (unsigned char*)malloc(*size);
    if (!data) {
        io_error(error, error_size, "allocate", errno);
        goto done;
    }
    memcpy(data, head, sizeof head);
    errno = 0;
    if (fread(data + sizeof head, 1, *size - sizeof head, f) != *size - sizeof head) {
        if (ferror(f)) io_error(error, error_size, "objects", errno);
        else snprintf(error, error_size, "read/objects: file became shorter while it was read");
        goto done;
    }
    errno = 0;
    if (fgetc(f) != EOF || ferror(f)) {
        if (ferror(f)) io_error(error, error_size, "end", errno);
        else snprintf(error, error_size, "read/end: file grew while it was read");
        goto done;
    }
    failed = 0;
done:
    if (f) {
        errno = 0;
        if (fclose(f) && !failed) {
            io_error(error, error_size, "close", errno);
            failed = 1;
        }
    }
    if (failed) {
        free(data);
        data = NULL;
    }
    return data;
}

SnxCodeLoader* snx_code_pack_load(const char* path, const SnxLinkInput* runtime, const char* symbol, SnxU64* address,
                                 SnxCodePackInfo* info, char* error, size_t error_size) {
    SnxCodePackInfo measured = {0};
    SnxCodeLoader* loader = NULL;
    SnxLinkInput* inputs = NULL;
    unsigned char* data = NULL;
    size_t runtime_need[3] = {0}, at = 16;
    char reason[768] = {0};
    const char* stage = NULL;
    SnxU64 result = 0;
    int ok = 0;
    if (address) *address = 0;
    if (info) *info = measured;
    if (error_size) error[0] = 0;
    if (!path || !*path || (symbol && !address)) {
        snprintf(error, error_size, "read: invalid path or symbol output");
        return NULL;
    }
    progress("read.begin", &measured);
    data = read_pack(path, &measured.input_bytes, error, error_size);
    if (!data) goto done;
    /* Check every record before unpack allocates the input table, including trailing bytes. Arithmetic is bounded
       by the already measured file, so neither a hostile count nor an object length can wrap an offset. */
    measured.object_count = (size_t)snx_ld_le64(data + 8);
    for (size_t i = 0; i < measured.object_count; ++i) {
        if (at > measured.input_bytes || measured.input_bytes - at < 8) {
            snprintf(error, error_size, "unpack: truncated object header %zu", i);
            goto done;
        }
        uint64_t length = snx_ld_le64(data + at);
        if (!length || length > measured.input_bytes - at - 8) {
            snprintf(error, error_size, "unpack: invalid size of object %zu", i);
            goto done;
        }
        at += 8 + (size_t)length;
    }
    if (at != measured.input_bytes) {
        snprintf(error, error_size, "unpack: %zu trailing bytes", measured.input_bytes - at);
        goto done;
    }
    inputs = snx_objects_unpack(data, measured.input_bytes, path, &measured.object_count);
    if (!inputs) {
        snprintf(error, error_size, "unpack: cannot allocate the object table");
        goto done;
    }
    if (runtime && snx_code_need(runtime, 1, runtime_need, reason, sizeof reason)) {
        stage = "measure-rtlib";
        goto done;
    }
    if (snx_code_need(inputs, measured.object_count, measured.need, reason, sizeof reason)) {
        stage = "measure-pack";
        goto done;
    }
    for (size_t k = 0; k < 3; ++k) {
        if (runtime_need[k] > SIZE_MAX - measured.need[k]) {
            snprintf(error, error_size, "measure-pack: region %zu size overflows", k);
            goto done;
        }
        measured.need[k] += runtime_need[k];
    }
    progress("reserve.begin", &measured);
    loader = snx_code_loader_new_regions(measured.need, reason, sizeof reason);
    if (!loader) {
        stage = "reserve-arena";
        goto done;
    }
    progress("load.begin", &measured);
    if (runtime && snx_code_load(loader, runtime, 1, NULL, 0, NULL, reason, sizeof reason)) {
        stage = "load-rtlib";
        goto done;
    }
    if (snx_code_load(loader, inputs, measured.object_count, symbol ? &symbol : NULL, symbol ? 1 : 0,
                       symbol ? &result : NULL, reason, sizeof reason)) {
        stage = "load-objects";
        goto done;
    }
    measured.used_bytes = snx_code_used(loader);
    progress("complete", &measured);
    if (address) *address = result;
    ok = 1;
done:
    if (stage) snprintf(error, error_size, "%s: %s", stage, reason);
    free(inputs);
    free(data);
    if (!ok) {
        snx_code_loader_free(loader);
        loader = NULL;
    }
    if (info) *info = measured;
    return loader;
}
