/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_CODE_PUBLISH_OHOS_H
#define SNX_CODE_PUBLISH_OHOS_H
#include <stddef.h>

/* OHOS/AArch64 only. Ordinary PRIVATE_EXPEDITED is not a substitute for SYNC_CORE. */
enum { SNX_OHOS_PUBLISH_SYNC_CORE = 1, SNX_OHOS_PUBLISH_RENDEZVOUS = 2 };
/* A positive strategy above, or 0 with a diagnostic. Does not publish any code. */
int snx_ohos_code_publish_prepare(char* error, size_t error_size);
/* Clean the writable alias, invalidate the executable alias, and synchronize every process thread before any
   address of the new code becomes reachable. 0 on success, -1 on failure: the code must remain unreachable. */
int snx_ohos_code_publish(int strategy, void* writable, void* executable, size_t size, char* error,
                          size_t error_size);
/* Map one shared page through RW/RX aliases, use the same publication backend as the object loader, and execute a
   tiny host function to check its result. This does not reserve the real game's arena, relocate a pack, or prove
   later runtime/GPU success. 0, or -1 with a diagnostic. Safe to repeat; a reserved signal stays installed for life. */
int snx_ohos_code_publish_probe(char* error, size_t error_size);
/* The reserved application realtime signal, or 0 before a signal has been reserved. Diagnostic only. */
int snx_ohos_code_publish_signal(void);
#endif
