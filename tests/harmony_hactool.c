/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* In-process failure tests of the actual parser/extractor, using synthetic decrypted NCAs only. */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "nx/runtime/driver/hactool/nca.h"
#include "nx/runtime/driver/hactool/pfs0.h"
#include "nx/runtime/driver/hactool/hfs0.h"
#include "nx/runtime/driver/hactool/xci.h"
#include "nx/runtime/driver/hactool/sha.h"
#include "nx/runtime/driver/hactool/snx_hac.h"
static struct { unsigned checks; int fail_write, fail_close; } test;
static void check(bool good, const char* expression, int line) {
    ++test.checks;
    if (!good) { fprintf(stderr, "harmony_hactool:%d failed: %s\n", line, expression); exit(1); }
}
#define CHECK(x) check((x) != 0, #x, __LINE__)
#include "hac_synth.h"
size_t __real_fwrite(const void* data, size_t size, size_t count, FILE* file);
int __real_fclose(FILE* file);
size_t __wrap_fwrite(const void* data, size_t size, size_t count, FILE* file) {
    if (test.fail_write) { errno = ENOSPC; return 0; }
    return __real_fwrite(data, size, count, file);
}
int __wrap_fclose(FILE* file) {
    int result = __real_fclose(file);
    if (test.fail_close) { test.fail_close = 0; errno = ENOSPC; return EOF; }
    return result;
}
static void put(const char* path, const void* data, size_t size) {
    FILE* file = fopen(path, "wb");
    CHECK(file && fwrite(data, 1, size, file) == size && !fclose(file));
}
static unsigned descriptors(void) {
    DIR* dir = opendir("/proc/self/fd");
    CHECK(dir);
    unsigned count = 0;
    while (readdir(dir)) ++count;
    closedir(dir);
    return count;
}
static void remove_tree(const char* path) {
    DIR* dir = opendir(path);
    if (!dir) return;
    struct dirent* e;
    while ((e = readdir(dir))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char child[4096];
        snprintf(child, sizeof child, "%s/%s", path, e->d_name);
        struct stat st;
        if (!lstat(child, &st) && S_ISDIR(st.st_mode)) remove_tree(child);
        else unlink(child);
    }
    closedir(dir);
    rmdir(path);
}
static SnxHac* open_game(const char* dump, const char* leaf) {
    unsigned char npdm[0x80] = {'M', 'E', 'T', 'A'};
    blob_t content = {(unsigned char*)"synthetic content", 17};
    romfs_file_t exefs[] = {{"main.npdm", {npdm, sizeof npdm}}, {"main", content}, {leaf, content}};
    romfs_file_t romfs[] = {{"data.bin", content}};
    blob_t nca = dnca_build(NCACONTENTTYPE_PROGRAM, 0x0100000000AB0000ull, exefs, 3, romfs, 1);
    romfs_file_t files[] = {{"program.nca", nca}};
    blob_t nsp = partition_build(MAGIC_PFS0, files, 1, 1);
    put(dump, nsp.data, nsp.size);
    free(nsp.data);
    free(nca.data);
    SnxHac* hac = snx_hac_new();
    CHECK(hac && snx_hac_open(hac, dump, 0) == 0);
    return hac;
}
static void cancel(uint64_t bytes, void* data) { (void)bytes; (void)data; snx_hac_cancel(); }
int main(void) {
    char root[] = "/tmp/snx-hac-guard-XXXXXX", dump[4096], exefs[4096], romfs[4096], file[4096];
    CHECK(mkdtemp(root));
    snprintf(dump, sizeof dump, "%s/fixture.nsp", root);
    snprintf(exefs, sizeof exefs, "%s/exefs", root);
    snprintf(romfs, sizeof romfs, "%s/romfs", root);
    unsigned before = descriptors();
    put(dump, "PFS0", 4);
    SnxHac* broken = snx_hac_new();
    CHECK(broken);
    for (unsigned i = 0; i < 40; ++i) CHECK(snx_hac_open(broken, dump, 0) == -1);
    snx_hac_free(broken);
    CHECK(descriptors() == before);
    SnxHac* hac = open_game(dump, "percent%n.txt");
    CHECK(!snx_hac_extract(hac, 0, 0, -1, 0, exefs, romfs));
    snprintf(file, sizeof file, "%s/percent%%n.txt", exefs);
    CHECK(!access(file, F_OK));
    unsigned opened = descriptors();
    test.fail_write = 1;
    CHECK(snx_hac_extract(hac, 0, 0, -1, 0, exefs, romfs) == -1);
    test.fail_write = 0;
    CHECK(strstr(snx_hac_message(), "write") && descriptors() == opened);
    CHECK(!snx_hac_extract(hac, 0, 0, -1, 0, exefs, romfs));
    test.fail_close = 1;
    CHECK(snx_hac_extract(hac, 0, 0, -1, 0, exefs, romfs) == -1);
    CHECK(strstr(snx_hac_message(), "close") && descriptors() == opened);
    snx_hac_progress(cancel, NULL);
    CHECK(snx_hac_extract(hac, 0, 0, -1, 0, exefs, romfs) == -1);
    snx_hac_progress(NULL, NULL);
    CHECK(strstr(snx_hac_message(), "canceled") && descriptors() == opened);
    CHECK(!snx_hac_extract(hac, 0, 0, -1, 0, exefs, romfs));
    snx_hac_free(hac);
    remove_tree(exefs);
    remove_tree(romfs);
    hac = open_game(dump, "../escaped");
    CHECK(snx_hac_extract(hac, 0, 0, -1, 0, exefs, romfs) == -1);
    snprintf(file, sizeof file, "%s/escaped", root);
    CHECK(access(file, F_OK) && strstr(snx_hac_message(), "Unsafe"));
    snx_hac_free(hac);
    remove_tree(exefs);
    remove_tree(romfs);
    hac = open_game(dump, "regular.txt");
    CHECK(!mkdir(exefs, 0700));
    char outside[4096];
    snprintf(outside, sizeof outside, "%s/outside", root);
    put(outside, "unchanged", 9);
    snprintf(file, sizeof file, "%s/main", exefs);
    CHECK(!symlink(outside, file));
    CHECK(snx_hac_extract(hac, 0, 0, -1, 0, exefs, romfs) == -1);
    FILE* kept = fopen(outside, "rb");
    char bytes[16] = {0};
    CHECK(kept && fread(bytes, 1, sizeof bytes, kept) == 9 && !strcmp(bytes, "unchanged"));
    fclose(kept);
    snx_hac_free(hac);
    CHECK(descriptors() == before);
    remove_tree(root);
    printf("PASS: %u in-process hactool recovery checks (synthetic decrypted containers only)\n", test.checks);
    return 0;
}
