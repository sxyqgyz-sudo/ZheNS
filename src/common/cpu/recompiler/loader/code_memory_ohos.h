/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* OHOS code storage: private anonymous pages, written before publication and then sealed RX or R.
   The implementation uses public POSIX memory APIs and can also be compiled unchanged by host tests. */
#ifndef SNX_RECOMPILER_LOADER_CODE_MEMORY_OHOS_H
#define SNX_RECOMPILER_LOADER_CODE_MEMORY_OHOS_H
#include <stddef.h>

/* ALL THREE OPERATIONS require an exclusively owned, already reserved private anonymous range of UNPUBLISHED pages.
   at and bytes must be aligned to the runtime page size and [at, at + bytes) must not wrap. In particular,
   no page may contain any previously published code, read-only data, GOT entry, or externally retained address.
   Ownership is the caller's contract, not something these calls infer. No operation unmaps or replaces pages.

   begin changes the range to RW, including when reopening pages from a failed, unpublished load. It preserves
   existing contents: the caller must initialize the entire new batch before publication. seal changes those pages
   to RX (executable != 0) or R (0),
   never RWX. It does NOT perform instruction-cache maintenance, synchronize other threads, or publish addresses:
   the caller must complete the normal code-publication protocol before making any entry point reachable.

   discard changes unpublished pages to PROT_NONE without zeroing or releasing them. A failed protection change
   may have affected part of the range, but does not intentionally unmap it. Register the whole cleanup range before
   attempting begin, and attempt discard after any begin/seal/publication failure. If discard fails, prevent reuse
   of that loader; do not assume its page protections are known. Never change a published page, including dropping
   execute permission from code other threads may be running.
   These calls do not release an arena or alter its allocation/symbol counters. The caller commits those only
   after sealing and publication succeed, and handles rollback before allowing another load.

   Return 0 on success (bytes == 0 is an unconditional no-op), or -1 with errno preserved and a bounded diagnostic
   when error != NULL and error_size != 0. Successful calls leave the error buffer unchanged so cleanup does not
   erase the original failure. These are ordinary libc operations, not signal-handler operations: call them before
   starting a publication rendezvous or after its parked peers have been released. No success logging: the caller
   records its arena/probe backend once. Failures distinguish argument validation from the actual syscall and
   retain its errno. On failure a bounded proc-map observation records only the containing range and permissions;
   it cannot prove effective execution authorization and never changes a protection decision. Successful ordinary
   begin/seal/discard operations do not inspect procfs, including in runtime JIT batches. */
int snx_ohos_code_memory_begin(void* at, size_t bytes, char* error, size_t error_size);
int snx_ohos_code_memory_seal(void* at, size_t bytes, int executable, char* error, size_t error_size);
int snx_ohos_code_memory_discard(void* at, size_t bytes, char* error, size_t error_size);

/* Read-only, bounded observation for the one-page preflight probe, before it requests RX. This is explicitly
   separate from ordinary arena operations to avoid proc-map scans on successful runtime JIT batches. Preserves
   errno, logs no mapping paths, and makes no decision about authorization or mapping/protection behavior. */
void snx_ohos_code_memory_log_mapping(const char* stage, void* at, size_t bytes);

#endif
