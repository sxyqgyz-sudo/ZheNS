/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "nx/gpu/vk/bc_progress.h"
#include <stdio.h>
static unsigned checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static SnxBcProgress s;
int main(void) {
    CHECK(snx_bc_progress_record(&s, 3, 0, 8));
    CHECK(snx_bc_progress_record(&s, 3, 0, 4));
    CHECK(snx_bc_progress_record(&s, 4, 12, 1));
    CHECK(s.recorded[0].dispatches == 2 && s.recorded[0].blocks == 12 && !s.completed[0].dispatches);
    CHECK(!snx_bc_progress_complete(&s, 2, 0));
    CHECK(snx_bc_progress_complete(&s, 3, 0) == 1);
    CHECK(s.completed[0].dispatches == 2 && s.completed[0].blocks == 12 && !s.completed[12].dispatches);
    CHECK(!snx_bc_progress_complete(&s, 3, 0));
    CHECK(snx_bc_progress_complete(&s, 4, 4) == (1u << 12));
    CHECK(!s.completed[12].dispatches && s.unknown[12].dispatches == 1);
    CHECK(snx_bc_progress_record(&s, 5, 12, 2));
    snx_bc_progress_complete(&s, 5, 4);
    CHECK(!s.completed[12].dispatches && s.unknown[12].dispatches == 2);

    memset(&s, 0, sizeof s);
    for (unsigned i = 1; i <= SNX_BC_PROGRESS_PENDING; i++) CHECK(snx_bc_progress_record(&s, i, 0, i));
    CHECK(!snx_bc_progress_record(&s, SNX_BC_PROGRESS_PENDING + 1, 0, 7));
    CHECK(s.unknown[0].dispatches == 1 && s.unknown[0].blocks == 7 && !s.completed[0].dispatches);
    snx_bc_progress_complete(&s, SNX_BC_PROGRESS_PENDING + 1, 0);
    CHECK(s.completed[0].dispatches == SNX_BC_PROGRESS_PENDING);
    CHECK(s.completed[0].blocks == SNX_BC_PROGRESS_PENDING * (SNX_BC_PROGRESS_PENDING + 1) / 2);
    CHECK(snx_bc_progress_record(&s, SNX_BC_PROGRESS_PENDING + 2, 29, 9));
    snx_bc_progress_complete(&s, SNX_BC_PROGRESS_PENDING + 2, 0);
    CHECK(s.completed[29].dispatches == 1 && s.completed[29].blocks == 9 && !s.count);
    CHECK(!snx_bc_progress_record(&s, 0, 0, 2));
    CHECK(s.unknown[0].dispatches == 2 && s.unknown[0].blocks == 9);
    /* A host signal for failed submit 4 can pass unfinished submit 3; only the already observed submit 2 is proved. */
    memset(&s, 0, sizeof s);
    snx_bc_progress_record(&s, 2, 0, 2);
    snx_bc_progress_complete(&s, 2, 0);
    snx_bc_progress_record(&s, 3, 0, 3);
    snx_bc_progress_record(&s, 4, 0, 4);
    snx_bc_progress_complete(&s, 4, 4);
    CHECK(s.completed[0].dispatches == 1 && s.completed[0].blocks == 2 &&
          s.unknown[0].dispatches == 2 && s.unknown[0].blocks == 7);
    memset(&s, 0, sizeof s);
    CHECK(!s.recorded[0].dispatches && !s.count);
    printf("BC conversion progress: %u checks, %u failures (recording, partial completion, host-signaled failure, overflow, reset)\n",
           checks, failures);
    return failures != 0;
}
