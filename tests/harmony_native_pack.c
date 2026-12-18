/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Run the actual pack reader, ELF relocator, executable JIT arena and OHOS guest_jit NRO branch on a native Linux
   host. runtime_variants supplies its established runtime mocks; --wrap only observes actual pack loads/frees. */
int runtime_variants_main(int argc, char** argv);
#define main runtime_variants_main
#include "runtime_variants.c"
#undef main
#include "common/cpu/recompiler/loader/pack_loader.h"
#include "common/cpu/recompiler/object/objects_pack.h"
#include "common/utilities/endian.h"
#include <errno.h>

/* The existing runtime fixture does not enable an attached debugger or perf map. */
unsigned char* snx_gdb_jit_copy(const void* owner, const void* object, size_t size) {
    (void)owner; (void)object; (void)size;
    return NULL;
}
void snx_gdb_jit_add(unsigned char* copy) { free(copy); }
void snx_gdb_jit_remove(const void* owner) { (void)owner; }

static unsigned checks, pack_loads, pack_frees;
static int capture;
static SnxCodeLoader* captured;
#undef CHECK
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); ++failures; } } while (0)

SnxCodeLoader* __real_snx_code_pack_load(const char*, const SnxLinkInput*, const char*, SnxU64*, SnxCodePackInfo*, char*, size_t);
SnxCodeLoader* __wrap_snx_code_pack_load(const char*, const SnxLinkInput*, const char*, SnxU64*, SnxCodePackInfo*, char*, size_t);
void __real_snx_code_loader_free(SnxCodeLoader*);
void __wrap_snx_code_loader_free(SnxCodeLoader*);
SnxCodeLoader* __wrap_snx_code_pack_load(const char* path, const SnxLinkInput* rt, const char* sym, SnxU64* address,
                                        SnxCodePackInfo* info, char* error, size_t size) {
    SnxCodeLoader* loader = __real_snx_code_pack_load(path, rt, sym, address, info, error, size);
    if (capture) {
        captured = loader;
        ++pack_loads;
    }
    return loader;
}
void __wrap_snx_code_loader_free(SnxCodeLoader* loader) {
    if (loader) ++pack_frees;
    __real_snx_code_loader_free(loader);
}
static SnxU64 lookup(SnxCodeLoader* loader, const char* name) {
    SnxU64 value = 0;
    CHECK(loader && snx_code_lookup(loader, name, &value) && value);
    return value;
}
static char native_imports_call(SnxCodeLoader* loader) {
    RtAPI rt = {.cas128 = snx_runtime_cas128, .miss = import_miss};
    const SnxNroImports* (*get)(void) = (const SnxNroImports* (*)(void))(uintptr_t)lookup(loader, "snx_imports");
    const SnxNroImports* im = get();
    GuestFn f[2];
    CPU cpu = {0};
    int game = g_called2, table = g_called, hook = g_override_called[0], nvn = g_override_called[1];
    memcpy(f, im->function, sizeof f);
    cpu.rt = &rt;
    cpu.disp = g_disp;
    cpu.code_lo = g_code_lo;
    cpu.code_hi = g_code_hi;
    g_import_missed = 0;
    f[0](&cpu, 0x2400);
    f[1](&cpu, 0x2500);
    game = g_called2 - game, table = g_called - table + g_import_missed / 100;
    hook = g_override_called[0] - hook, nvn = g_override_called[1] - nvn;
    if (g_import_missed % 100 != 1 || cpu.x[1] == 0xD1) return '!';
    if (game + table + hook + nvn != 1) return '?';
    if (game) return f[0] == test_fn2 ? 'G' : '?';
    if (hook) return f[0] == override_fn ? 'H' : '?';
    if (nvn) return f[0] == override_fn2 ? 'N' : '?';
    return 'T';
}
static int write_pack(const char* path, SnxLinkInput* inputs, size_t count) {
    char error[1024];
    size_t size;
    int rc = snx_objects_pack_write(inputs, count, path, &size, NULL, NULL, NULL, error, sizeof error);
    if (rc) fprintf(stderr, "fixture pack write: %s\n", error);
    CHECK(!rc);
    return rc;
}
static void refused_pack(const char* path, const char* stage) {
    char error[1024];
    SnxU64 address = 9;
    SnxCodePackInfo info;
    SnxCodeLoader* loader = snx_code_pack_load(path, NULL, "snx_module", &address, &info, error, sizeof error);
    CHECK(!loader && !address && strstr(error, stage));
    if (loader) snx_code_loader_free(loader);
}
int main(int argc, char** argv) {
    if (argc != 6) {
        fprintf(stderr, "usage: harmony_native_pack rtlib.o fixture.o bad-abi.o armlib.o arm-fixture.o\n");
        return 2;
    }
    /* Reuse the runtime mocks, not the desktop-only suite's expectation that JIT cache keys use O2: OHOS uses O0. */
    char *root = snx_temp_dir(NULL), *main_path, *thin_path, *bad_path, *arm_path, *folder;
    char error[1024], name[80];
    SnxLinkInput object[5];
    size_t size = 0;
    SnxCodePackInfo info;
    SnxU64 address = 0;
    CPU cpu = {0};
    CHECK(root != NULL);
    if (!root) return 1;
    memset(object, 0, sizeof object);
    for (int k = 0; k < 5; ++k) {
        object[k].data = snx_read_file(argv[k + 1], &object[k].size);
        object[k].name = argv[k + 1];
        CHECK(object[k].data && object[k].size);
    }
    if (failures) return 1;
    main_path = snx_path_join(root, "main.snxobj");
    thin_path = snx_path_join(root, "thin.snxobj");
    bad_path = snx_path_join(root, "bad.snxobj");
    arm_path = snx_path_join(root, "arm.snxobj");
    CHECK(!write_pack(main_path, object, 2));
    SnxCodeLoader* loader = snx_code_pack_load(main_path, NULL, NULL, NULL, &info, error, sizeof error);
    if (!loader) fprintf(stderr, "main pack failed: %s\n", error);
    CHECK(loader && info.object_count == 2 && info.input_bytes > object[0].size && info.used_bytes);
    if (!loader) return 1;
    const SnxModule* (*get)(void) = (const SnxModule* (*)(void))(uintptr_t)lookup(loader, "snx_module");
    const SnxModule* module = get();
    CHECK(module && module->abi == SNX_ABI && module->nentries == 2);
    module->fn[0](&cpu, 0x1100);
    CHECK(cpu.x[0] == 0x1100);
    const SnxRoutes* (*routes)(void) = (const SnxRoutes* (*)(void))(uintptr_t)lookup(loader, "snx_routes");
    const SnxVariants* (*variants)(void) = (const SnxVariants* (*)(void))(uintptr_t)lookup(loader, "snx_variants");
    const SnxNros* (*nros)(void) = (const SnxNros* (*)(void))(uintptr_t)lookup(loader, "snx_nros");
    CHECK(routes()->version == SNX_ROUTES_VERSION && variants()->version == SNX_VARIANTS_VERSION);
    CHECK(nros()->version == SNX_NROS_VERSION && nros()->count == 1);
    snx_code_loader_free(loader);
    /* Existing Apple-style thin packs still resolve the host runtime supplied separately. */
    CHECK(!write_pack(thin_path, &object[1], 1));
    loader = snx_code_pack_load(thin_path, &object[0], "snx_module", &address, &info, error, sizeof error);
    CHECK(loader && address && info.object_count == 1);
    if (loader) snx_code_loader_free(loader);
    /* Native 32-bit guest packs retain armlib and export the correct distinct descriptor. */
    CHECK(!write_pack(arm_path, &object[3], 2));
    loader = snx_code_pack_load(arm_path, NULL, "snx_module_arm", &address, &info, error, sizeof error);
    if (!loader) fprintf(stderr, "ARM pack failed: %s\n", error);
    CHECK(loader && address);
    if (loader) {
        const SnxArmModule* (*get_arm)(void) = (const SnxArmModule* (*)(void))(uintptr_t)address;
        CHECK(get_arm()->abi == SNX_ARM_MODULE_ABI && get_arm()->nmods == 1);
        CHECK(!snx_code_lookup(loader, "snx_module", &address));
        snx_code_loader_free(loader);
    }
    /* No system-loader errors are reused for missing, truncated or corrupt pack input. */
    errno = ENOMEM;
    loader = snx_code_pack_load("/definitely-not-a-scarletnx-pack", NULL, NULL, NULL, &info, error, sizeof error);
    CHECK(!loader && strstr(error, "read/open") && strstr(error, "errno=2"));
    unsigned char* packed = snx_read_file(main_path, &size);
    CHECK(packed && size > 24);
    CHECK(!snx_write_file(bad_path, packed, 15));
    refused_pack(bad_path, "unpack:");
    unsigned char saved = packed[0]; packed[0] = 0;
    CHECK(!snx_write_file(bad_path, packed, size)); refused_pack(bad_path, "unpack:"); packed[0] = saved;
    unsigned char field[8]; memcpy(field, packed + 8, 8); memset(packed + 8, 0xff, 8);
    CHECK(!snx_write_file(bad_path, packed, size)); refused_pack(bad_path, "unpack:"); memcpy(packed + 8, field, 8);
    memcpy(field, packed + 16, 8); memset(packed + 16, 0xff, 8);
    CHECK(!snx_write_file(bad_path, packed, size)); refused_pack(bad_path, "unpack:"); memcpy(packed + 16, field, 8);
    CHECK(!snx_write_file(bad_path, packed, size - 1)); refused_pack(bad_path, "unpack:");
    /* Unknown or foreign machine: a valid pack never gets an executable function pointer. */
    unsigned char machine[2]; memcpy(machine, packed + 24 + 18, 2);
    packed[24 + 18] = 0xff; packed[24 + 19] = 0xff;
    CHECK(!snx_write_file(bad_path, packed, size)); refused_pack(bad_path, "measure-pack:");
    memcpy(packed + 24 + 18, machine, 2);
    loader = snx_code_pack_load(main_path, NULL, "absent_export", &address, &info, error, sizeof error);
    CHECK(!loader && !address && strstr(error, "load-objects:") && strstr(error, "absent_export"));
    /* Actual guest_jit path: native NRO code, direct imports, hook override, remap and invalid ABI/ID. */
    static SnxNroSlot slots[4];
    static SnxNros table = {SNX_NROS_VERSION, 4, CODE_LO, CODE_HI, slots};
    static const u64 game_addr[1] = {0x2400};
    static _Atomic GuestFn game_fn[1] = {test_fn2};
    u8 id[32], other[32];
    u32 entries = 9;
    memset(id, 0x42, 32); memset(other, 0x24, 32);
    memset(g_disp, 0, sizeof g_dispatch);
    g_module.nentries = 1; g_module.entry_addr = game_addr; g_module.entry_fn = game_fn;
    g_disp[(0x2400 - CODE_LO) / 4] = test_fn2;
    snprintf(g_exedir, sizeof g_exedir, "%s/", root);
    folder = snx_format("%s/%s" SNX_NROS_FOLDER, root, g_exename);
    CHECK(!snx_mkdirs(folder));
    for (int k = 0; k < 4; ++k) {
        memset(slots[k].hash, 0x11 * (k + 1), 32);
        slots[k].base = 0x1000; slots[k].size = 0x1000;
        memset(name, "1234"[k], 64); strcpy(name + 64, ".snxobj");
        char* file = snx_path_join(folder, name);
        if (k == 0 || k == 3) CHECK(!snx_copy_file(main_path, file));
        else if (k == 1) { SnxLinkInput bad[] = {object[0], object[2]}; CHECK(!write_pack(file, bad, 2)); }
        else CHECK(!snx_write_file(file, "broken pack", 11));
        free(file);
    }
    g_nros = &table;
    capture = 1;
    g_warned[0] = 0;
    CHECK(jit_nro_added(slots[0].hash, 0x1000, 0x1000, id, &entries) == 0 && entries == 2);
    CHECK(captured && pack_loads == 1 && !g_warned[0]);
    if (!captured) return 1;
    loader = captured;
    get = (const SnxModule* (*)(void))(uintptr_t)lookup(loader, "snx_module");
    module = get();
    CHECK(g_disp[(0x1100 - CODE_LO) / 4] == module->fn[0]);
    g_disp[(0x1200 - CODE_LO) / 4](&cpu, 0x1200);
    CHECK(cpu.x[0] == 0x1200 && native_imports_call(loader) == 'G');
    g_hook_addr = 0x2400; g_hook_fn = override_fn;
    g_disp[(0x2400 - CODE_LO) / 4] = override_fn;
    jit_nro_removed(0x1000);
    unsigned held = pack_frees;
    CHECK(jit_nro_added(slots[0].hash, 0x1000, 0x1000, id, &entries) == 0);
    CHECK(pack_loads == 1 && pack_frees == held && native_imports_call(loader) == 'H');
    jit_slot_taken(0x2400, override_fn2);
    CHECK(native_imports_call(loader) == 'N');
    jit_code_changed(0x1120, 64);
    CHECK(module->stale[0] && !g_disp[(0x1100 - CODE_LO) / 4]);
    jit_nro_removed(0x1000);
    CHECK(jit_nro_added(slots[0].hash, 0x1000, 0x1000, id, &entries) == 0 && entries == 2);
    CHECK(!module->stale[0]);
    jit_nro_removed(0x1000);
    CHECK(jit_nro_added(slots[0].hash, 0x1000, 0x1000, other, &entries) == -1);
    CHECK(pack_frees == held + 1 && strstr(g_warned, "made from another NRO"));
    g_warned[0] = 0;
    CHECK(jit_nro_added(slots[1].hash, 0x1000, 0x1000, id, &entries) == -1);
    CHECK(strstr(g_warned, "of ABI") && pack_frees == held + 2);
    g_warned[0] = 0;
    CHECK(jit_nro_added(slots[2].hash, 0x1000, 0x1000, id, &entries) == -1);
    CHECK(strstr(g_warned, "unpack:") && !g_disp[(0x1100 - CODE_LO) / 4]);
    g_warned[0] = 0;
    CHECK(jit_nro_added(slots[3].hash, 0x1000, 0x1000, other, &entries) == -1);
    CHECK(strstr(g_warned, "made from another NRO") && !g_disp[(0x1100 - CODE_LO) / 4]);
    capture = 0;
    g_nros = NULL;
    free(packed);
    for (int k = 0; k < 5; ++k) free((void*)object[k].data);
    free(main_path); free(thin_path); free(bad_path); free(arm_path); free(folder);
    CHECK(!snx_remove_tree(root)); free(root);
    if (failures) { fprintf(stderr, "harmony_native_pack: %d failures in %u checks\n", failures, checks); return 1; }
    printf("harmony_native_pack: %u checks passed; real executable main/ARM/NRO packs, imports, retention and rejection\n", checks);
    return 0;
}
