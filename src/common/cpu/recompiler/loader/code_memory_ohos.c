/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "common/cpu/recompiler/loader/code_memory_ohos.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef struct {
    const char* status;
    uintptr_t begin, end;
    char permissions[5];
    int number;
    size_t read_bytes;
} MemoryMap;

/* A bounded, read-only observation of the mapping containing the requested start address. It is diagnostic,
   not an authority check, and cannot establish a kernel policy or a signing-profile grant. Read only the maps
   fields needed here; never export other mappings or their paths. No allocation or stdio buffering is needed. */
static MemoryMap memory_map(void* at) {
    MemoryMap map = {.status = "scan-limit"};
    int saved = errno;
    int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        map.status = "open-failed";
        map.number = errno;
    } else {
        char block[4096], line[128];
        size_t used = 0;
        /* Also bound interrupted reads. A concurrent maps change or inaccessible procfs must not stall launch. */
        for (unsigned reads = 0; reads < 128 && map.read_bytes < 256 * 1024; ++reads) {
            ssize_t got = read(fd, block, sizeof block);
            if (got < 0) {
                if (errno == EINTR) continue;
                map.status = "read-failed";
                map.number = errno;
                break;
            }
            if (!got) {
                map.status = "not-found";
                break;
            }
            map.read_bytes += (size_t)got;
            for (ssize_t i = 0; i < got; ++i) {
                if (block[i] != '\n') {
                    if (used < sizeof line - 1) line[used++] = block[i];
                    continue;
                }
                line[used] = 0;
                uintptr_t begin, end;
                char permissions[5] = {0};
                if (sscanf(line, "%" SCNxPTR "-%" SCNxPTR " %4s", &begin, &end, permissions) == 3 &&
                    begin <= (uintptr_t)at && (uintptr_t)at < end) {
                    map.status = "matched";
                    map.begin = begin;
                    map.end = end;
                    memcpy(map.permissions, permissions, sizeof map.permissions);
                    goto close_map;
                }
                used = 0;
            }
        }
close_map:
        close(fd);
    }
    errno = saved;
    return map;
}

static void memory_map_log(const char* operation, const char* snapshot, const MemoryMap* map,
                           void* at, size_t bytes) {
    int saved = errno;
    const char* covers = "unknown";
    if (!strcmp(map->status, "matched"))
        covers = map->begin <= (uintptr_t)at && (uintptr_t)at < map->end && bytes <= map->end - (uintptr_t)at
                     ? "1" : "0";
    fprintf(stderr,
            "HarmonyOS code memory map: operation=%s, snapshot=%s, status=%s, "
            "range=%#" PRIxPTR "-%#" PRIxPTR ", permissions=%s, covers_request=%s, "
            "read_bytes=%zu, errno=%d\n",
            operation, snapshot, map->status, map->begin, map->end,
            map->permissions[0] ? map->permissions : "unknown",
            covers,
            map->read_bytes, map->number);
    errno = saved;
}

void snx_ohos_code_memory_log_mapping(const char* stage, void* at, size_t bytes) {
    MemoryMap map = memory_map(at);
    memory_map_log("observe", stage ? stage : "unknown", &map, at, bytes);
}

static int memory_failed(const char* source, const char* operation, void* at, size_t bytes, int protection,
                         long page, int result, int number,
                         char* error, size_t error_size) {
    if (error && error_size)
        snprintf(error, error_size,
                 "OHOS code memory failed: backend=anonymous-wx, operation=%s, address=%p, bytes=%zu, "
                 "prot=%#x, flags=0, errno=%d (%s), source=%s, rc=%d, page=%ld, address_aligned=%d, "
                 "length_aligned=%d%s",
                 operation, at, bytes, protection, number, strerror(number), source, result, page,
                 page > 0 && (uintptr_t)at % (uintptr_t)page == 0,
                 page > 0 && bytes % (size_t)page == 0,
                 !strcmp(source, "mprotect") && (protection & PROT_EXEC)
                     ? "; anonymous RX request rejected; code is not published" : "");
    errno = number; /* formatting must not replace the system call's failure */
    return -1;
}

static int memory_range(const char* operation, void* at, size_t bytes, int protection, long* page,
                        char* error, size_t error_size) {
    errno = 0;
    *page = sysconf(_SC_PAGESIZE);
    if (*page <= 0)
        return memory_failed("sysconf", operation, at, bytes, protection, *page, -1, errno ? errno : EINVAL,
                             error, error_size);
    uintptr_t address = (uintptr_t)at;
    if (!at || address % (uintptr_t)*page || bytes % (size_t)*page || bytes > UINTPTR_MAX - address)
        return memory_failed("range-validation", operation, at, bytes, protection, *page, -1, EINVAL, error, error_size);
    return 0;
}

/* Keep the arena reservation intact even when a protection change fails partway. In particular, MAP_FIXED is not
   a rollback operation: it can lose ownership of a range if the replacement fails after removing old mappings. */
static int memory_protect(const char* operation, void* at, size_t bytes, int protection,
                          char* error, size_t error_size) {
    if (!bytes) return 0;
    long page;
    if (memory_range(operation, at, bytes, protection, &page, error, error_size)) return -1;
    int result = mprotect(at, bytes, protection);
    if (result) {
        int number = errno;
        MemoryMap after = memory_map(at);
        memory_map_log(operation, "after", &after, at, bytes);
        return memory_failed("mprotect", operation, at, bytes, protection, page, result, number, error, error_size);
    }
    return 0;
}

int snx_ohos_code_memory_begin(void* at, size_t bytes, char* error, size_t error_size) {
    return memory_protect("begin.mprotect", at, bytes, PROT_READ | PROT_WRITE, error, error_size);
}

int snx_ohos_code_memory_seal(void* at, size_t bytes, int executable, char* error, size_t error_size) {
    return memory_protect("seal.mprotect", at, bytes, PROT_READ | (executable ? PROT_EXEC : 0), error, error_size);
}

int snx_ohos_code_memory_discard(void* at, size_t bytes, char* error, size_t error_size) {
    return memory_protect("discard.mprotect", at, bytes, PROT_NONE, error, error_size);
}
