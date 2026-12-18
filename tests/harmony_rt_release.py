#!/usr/bin/env python3
"""Run surface.c's actual release/watch/publish dispatch over a modeled byte landing.

This verifies that no-trap releases request the existing writeback operation. It
does not replace the renderer's layout, synchronization, or GPU readback tests.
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
typedef struct {
    u64 gva, bytes;
    u32 cpu_asked, w, h, layers;
    int in_linear, in_bl, fail_publish;
    struct { int vk; } f;
    u8 pixels[64], memory[64];
} Surf;
typedef struct { Surf** s; u32 n, cap; } DrawnList;
static DrawnList g_linear, g_bl;
static struct { u64 publishes, arms; } g_vk_rt_watch;
static u32 g_vk_present, publishes, flushes;
enum { VK_PUB_NO_TRAPS, VK_PUB_CPU_LATELY, VK_PUB_IMPORT };
#define KEEP_CPU_PRESENTS 1200
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define LOG(...) ((void)0)
static u64 rt_bytes(const Surf* s) { return s->bytes; }
static u64 flush_bytes(const Surf* s) { return s->bytes; }
static int own_traps(void) { return 0; }
static u64 gmmu_run(u64 a, u64 n, u64* cpu) { (void)a; (void)n; (void)cpu; CHECK(0); return 0; }
static int own_covered(u64 cpu, u64 size) { (void)cpu; (void)size; CHECK(0); return 0; }
static int vk_own_watch(u64 cpu, u64 size) { (void)cpu; (void)size; CHECK(0); return 0; }
static int vk_uma_held(u64 cpu, u64 size) { (void)cpu; (void)size; CHECK(0); return 0; }
static int vk_uma_region_held(u64 cpu, u64 size) { (void)cpu; (void)size; CHECK(0); return 0; }
static int publish_why(Surf* s, int why) {
    CHECK(why == VK_PUB_NO_TRAPS);
    publishes++;
    if (s->fail_publish) return 0;
    memcpy(s->memory, s->pixels, sizeof s->memory);
    return 1;
}
static void vk_surf_flush(Surf* s, const u8* original) {
    CHECK(original == NULL);
    flushes++;
    memcpy(s->memory, s->pixels, sizeof s->memory);
}
/* ACTUAL_FUNCTIONS */
static void initialize(Surf* s, u64 gva, u8 value) {
    *s = (Surf){.gva = gva, .bytes = 64, .w = 4, .h = 4, .layers = 1};
    memset(s->memory, 0x11, sizeof s->memory);
    memset(s->pixels, value, sizeof s->pixels);
}
int main(void) {
    Surf linear, block, fallback, internal, empty;
    initialize(&linear, 0x1000, 0x23);
    initialize(&block, 0x2000, 0x34);
    initialize(&fallback, 0x3000, 0x45);
    initialize(&internal, 1ull << 63, 0x56);
    initialize(&empty, 0x4000, 0x67);
    fallback.fail_publish = 1;
    empty.bytes = 0;
    linear.in_linear = 1;
    block.in_bl = fallback.in_bl = internal.in_bl = empty.in_bl = 1;
    Surf* lines[] = {&linear};
    Surf* blocks[] = {&block, &fallback, &internal, &empty};
    g_linear = (DrawnList){lines, 1, 1};
    g_bl = (DrawnList){blocks, 4, 4};
    vk_rt_publish_drawn();
    CHECK(!memcmp(linear.memory, linear.pixels, 64));
    CHECK(!memcmp(block.memory, block.pixels, 64)); /* a direct CPU read after the release sees the new pixels */
    CHECK(!memcmp(fallback.memory, fallback.pixels, 64));
    CHECK(publishes == 3 && flushes == 1);
    CHECK(internal.memory[0] == 0x11 && empty.memory[0] == 0x11);
    CHECK(!g_linear.n && !g_bl.n && !linear.in_linear && !block.in_bl && !fallback.in_bl);
    vk_rt_publish_drawn();
    CHECK(publishes == 3 && flushes == 1); /* targets not drawn again request no extra writeback */
    CHECK(!g_vk_rt_watch.arms);
    puts("OHOS no-trap release: block-linear targets publish, failed publishes flush, drawn lists drain once");
    return 0;
}
'''


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--source", type=Path, default=Path(__file__).resolve().parents[1] / "src/nx/gpu/vk/surface.c")
    args = parser.parse_args()
    source = args.source.read_text()
    functions = []
    for signature in (
        "static void rt_publish_now(Surf* s, int why)",
        "static void rt_watch(Surf* s)",
        "void vk_rt_publish_drawn(void)",
    ):
        match = re.search(r"(?ms)^" + re.escape(signature) + r"\s*\{.*?^\}", source)
        if not match:
            raise RuntimeError(f"missing production function: {signature}")
        functions.append(match.group(0))
    with tempfile.TemporaryDirectory(prefix="snx-rt-release-") as tmp:
        path = Path(tmp)
        cfile, binary = path / "model.c", path / "model"
        cfile.write_text(HARNESS.replace("/* ACTUAL_FUNCTIONS */", "\n".join(functions)))
        subprocess.run(shlex.split(args.cc) + ["-std=c11", "-D__OHOS__", "-O1", str(cfile), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
