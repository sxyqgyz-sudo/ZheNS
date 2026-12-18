#!/usr/bin/env python3
"""Exercise texture.c's actual check scheduling over guest bytes and a modeled upload.

The Vulkan upload is deliberately outside this host test. The source functions are
compiled unchanged, so a delayed check or a quiet fast-path hit leaves observable
stale image bytes. No proprietary shader or texture data is used.
"""
import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile


HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t i32;
typedef int64_t i64;
typedef struct {
    u64 gva, size, gw, hash, shash, q_gw;
    u32 checked, ww_epoch, wseen, stable, tfull, next_check, q_present, q_epoch;
    int upload_valid, piecewise;
} Surf;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define BYTES 65536
static u8 guest[BYTES], uploaded[BYTES];
static u32 g_vk_present = 10, epoch = 100, full_checks, uploads, fail_upload;
static u64 generation = 1;
static u32 g_bud_frame;
static i64 g_bud;
static struct { u64 epochs_kept, presents_kept; } g_tex_checks;
static void vk_surf_touch(Surf* t) { (void)t; }
static void later_cool(Surf* t) { (void)t; }
static int tex_patchable(const Surf* t) { (void)t; return 0; }
static int tex_check_pieces(Surf* t, u64 gva) { (void)t; (void)gva; return 0; }
static void tex_load_pieces(Surf* t) { (void)t; CHECK(0); }
static u64 gpu_mem_generation(void) { return generation; }
static u64 gpu_mem_granules_generation(u64 gva, u64 size) { (void)gva; (void)size; return generation; }
static int gpu_mem_dirty_since(u64 since, u64 gva, u64 size) { (void)gva; (void)size; return since < generation; }
static u32 vk_ww_epoch(void) { return epoch; }
static u32 vk_ww_now(void) { return 0; }
static int tex_written_since(const Surf* t, u64 gva, void* pieces) { (void)t; (void)gva; (void)pieces; return -1; }
static u8* gmem_host(u64 gva, u64 size) { (void)gva; CHECK(size == BYTES); return guest; }
static int vk_written_quick(const u8* p, u64 n, u32 since) { (void)p; (void)n; (void)since; return -1; }
static u64 hash_bytes(const u8* p, u64 n) {
    u64 h = 14695981039346656037ull;
    for (u64 k = 0; k < n; k++) h = (h ^ p[k]) * 1099511628211ull;
    return h;
}
static u64 tex_sample_hash(u64 gva, u64 size) {
    (void)gva;
    CHECK(size == BYTES);
    u8 sample[2176];
    memcpy(sample, guest, 64);
    memcpy(sample + 64, guest + size - 64, 64);
    const u64 step = (size - 32) / 62;
    for (u32 k = 0; k < 62; k++) memcpy(sample + 128 + 32 * k, guest + k * step, 32);
    return hash_bytes(sample, 128 + 62 * 32);
}
static int tex_rehash(Surf* t) {
    full_checks++;
    t->gw = generation;
    int changed = memcmp(guest, uploaded, BYTES) != 0;
    if (changed || !t->upload_valid) {
        if (fail_upload) { t->upload_valid = 0; return changed; }
        memcpy(uploaded, guest, BYTES);
        uploads++;
        t->upload_valid = 1;
    }
    return changed;
}
/* ACTUAL_FUNCTIONS */
static void quiet_baseline(Surf* t) {
    t->q_present = g_vk_present;
    t->q_epoch = epoch;
    t->q_gw = generation;
}
int main(void) {
    memset(guest, 0x11, BYTES);
    memcpy(uploaded, guest, BYTES);
    Surf t = {.gva = 0x100000000ull, .size = BYTES, .gw = generation, .upload_valid = 1,
              .checked = g_vk_present, .ww_epoch = epoch, .stable = 256, .next_check = 1000};
    quiet_baseline(&t);
    t.shash = tex_sample_hash(t.gva, t.size);
    guest[128] = 0x23;
    CHECK(tex_sample_hash(t.gva, t.size) == t.shash); /* outside cmd.c's sampling spans */
    epoch++;
    int why = 0;
    CHECK(!quiet_own(&t, t.gva, &why) && why == 2);
    CHECK(tex_check_memory(&t, t.gva) == &t);
    CHECK(full_checks == 1 && uploads == 1 && !memcmp(uploaded, guest, BYTES));
    quiet_baseline(&t);
    CHECK(quiet_own(&t, t.gva, &why));
    CHECK(tex_check_memory(&t, t.gva) == &t && full_checks == 1); /* same epoch/present reuses the check */

    t.stable = 256;
    t.shash = tex_sample_hash(t.gva, t.size);
    guest[129] = 0x34;
    CHECK(tex_sample_hash(t.gva, t.size) == t.shash);
    g_vk_present++; /* a new present without a changed epoch must also leave the quiet fast path */
    CHECK(!quiet_own(&t, t.gva, &why) && why == 1);
    CHECK(tex_check_memory(&t, t.gva) == &t);
    CHECK(full_checks == 2 && uploads == 2 && !memcmp(uploaded, guest, BYTES));
    quiet_baseline(&t);
    epoch++;
    CHECK(!quiet_own(&t, t.gva, &why) && tex_check_memory(&t, t.gva) == &t);
    CHECK(full_checks == 3 && uploads == 2); /* unchanged bytes need no upload */

    quiet_baseline(&t);
    generation++;
    guest[130] = 0x45;
    CHECK(!quiet_own(&t, t.gva, &why) && why == 3);
    CHECK(tex_check_memory(&t, t.gva) == &t && full_checks == 4 && uploads == 3);
    CHECK(!memcmp(uploaded, guest, BYTES));

    epoch++;
    guest[131] = 0x56;
    fail_upload = 1;
    CHECK(tex_check_memory(&t, t.gva) == NULL && !t.upload_valid);
    fail_upload = 0;
    g_vk_present++;
    CHECK(tex_check_memory(&t, t.gva) == &t && t.upload_valid && !memcmp(uploaded, guest, BYTES));
    puts("OHOS texture coherence: epoch/present mutations outside samples uploaded; quiet reuse and failed uploads verified");
    return 0;
}
'''


def extract_function(source: str, signature: str) -> str:
    # These file-scope definitions end at an unindented brace; no body is rewritten.
    match = re.search(r"(?ms)^" + re.escape(signature) + r"\s*\{.*?^\}", source)
    if not match:
        raise RuntimeError(f"missing production function: {signature}")
    return match.group(0)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--source", type=Path, default=Path(__file__).resolve().parents[1] / "src/nx/gpu/vk/texture.c")
    args = parser.parse_args()
    source = args.source.read_text()
    settled = re.search(r"(?m)^static int tex_settled\(const Surf\* t\) \{[^\n]*\}$", source)
    if not settled:
        raise RuntimeError("missing production function: tex_settled")
    functions = settled.group(0) + "\n"
    for signature in (
        "static void tex_settle(Surf* t, u64 gva, int changed, int count)",
        "static Surf* tex_check_memory(Surf* t, u64 gva)",
        "static int quiet_own(Surf* t, u64 gva, int* why)",
    ):
        functions += extract_function(source, signature) + "\n"
    with tempfile.TemporaryDirectory(prefix="snx-texture-coherence-") as tmp:
        path = Path(tmp)
        cfile, binary = path / "model.c", path / "model"
        cfile.write_text(HARNESS.replace("/* ACTUAL_FUNCTIONS */", functions))
        subprocess.run(shlex.split(args.cc) + ["-std=c11", "-D__OHOS__", "-O1", str(cfile), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
