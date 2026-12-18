/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* A native object pack loaded through the ordinary JIT arena, without the system DSO loader. */
#ifndef SNX_RECOMPILER_LOADER_PACK_LOADER_H
#define SNX_RECOMPILER_LOADER_PACK_LOADER_H
#include "common/cpu/recompiler/loader/code_loader.h"

typedef struct {
    size_t input_bytes, object_count;
    size_t need[3]; /* code, read-only data, data; measured before the arena is reserved */
    size_t used_bytes;
} SnxCodePackInfo;

/* Read path, load runtime first when non-NULL, then its relocatable objects into one new arena. symbol may be NULL;
   otherwise its address is returned in address. Other exports can be read with snx_code_lookup. The returned loader
   owns all loaded code/data and must outlive every pointer or call into them. NULL releases all temporary input and
   arena memory and reports the failed stage in error. info, when supplied, includes measurements reached before a
   failure. This still uses the platform's normal JIT mappings and instruction-cache synchronization checks. */
SnxCodeLoader* snx_code_pack_load(const char* path, const SnxLinkInput* runtime, const char* symbol, SnxU64* address,
                                 SnxCodePackInfo* info, char* error, size_t error_size);

#endif
