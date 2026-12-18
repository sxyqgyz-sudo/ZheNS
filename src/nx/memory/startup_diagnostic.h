/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_MEMORY_STARTUP_DIAGNOSTIC_H
#define SNX_MEMORY_STARTUP_DIAGNOSTIC_H
#include <stddef.h>
#include <stdint.h>

#define SNX_MEMORY_STARTUP_REPORT_SIZE 2048

/* A bounded, read-only snapshot for startup failures. The guest span is a virtual
   reservation, not resident RAM. Only RLIMIT_AS/RSS/DATA and the four selected
   /proc/self/status memory fields are reported. No maps or arbitrary proc lines
   are copied. Preserves errno, allocates no memory, and never terminates startup.
   Unavailable measurements carry an operation/errno or missing-field diagnostic.
   out is always terminated when it is non-NULL and capacity is nonzero. */
void snx_memory_startup_report(const char* phase, uintptr_t guest_base, uint64_t guest_span,
                               char* out, size_t capacity);
#endif
