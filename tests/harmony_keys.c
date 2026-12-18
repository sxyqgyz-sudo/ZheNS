/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Host regression for the actual setup/container key paths. Build once with -D__OHOS__ and once without it.
   The synthetic key text is intentionally not a usable console key. No production key files are opened. */
#define _POSIX_C_SOURCE 200809L
#include "common/utilities/common.h"
#include "common/utilities/setup.h"
#include "nx/runtime/driver/container.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int checks;
static void check(int ok, const char* what) {
    ++checks;
    if (!ok) { fprintf(stderr, "FAIL: %s\n", what); exit(1); }
}
static void same(char* actual, const char* expected, const char* what) {
    check(actual && !strcmp(actual, expected), what);
    free(actual);
}
static void fixture(const char* path, const char* text) {
    char why[512];
    check(!snx_keys_put(path, text, strlen(text), why, sizeof why), "write synthetic fixture");
}
static void contents(const char* path, const char* expected) {
    size_t size = 0;
    char* text = (char*)snx_read_file(path, &size);
    check(text && size == strlen(expected) && !memcmp(text, expected, size), "installed file bytes match");
    free(text);
}
int main(void) {
    static const char prod[] = "header_key = 00112233\n";
    static const char titles[] = "0100000000000000000000000000000a = 0011aabb\n";
    char root[] = "/tmp/snx-keys-paths-XXXXXX", why[512];
    check(mkdtemp(root) != NULL, "create isolated test root");
    char *data = snx_path_join(root, "private/files/.scarletnx"), *home = snx_path_join(root, "system-home");
    char *picked = snx_path_join(root, "picked"), *pick_prod = snx_path_join(picked, "prod.keys");
    char *pick_titles = snx_path_join(picked, "title.keys"), *outside = snx_path_join(root, "outside.keys");
    check(!setenv("HOME", home, 1) && !unsetenv("XDG_DATA_HOME"), "isolate the process HOME");
    check(!snx_mkdirs(data), "create application private directory");
    char* dir = snx_keys_dir(data);
#ifdef __OHOS__
    char* expected = snx_path_join(data, "keys");
    check(snx_keys_dir(NULL) == NULL && snx_keys_dir("") == NULL,
          "HarmonyOS never installs to the system home when private data is absent");
#else
    char* expected = snx_path_join(home, ".switch");
    same(snx_keys_dir(NULL), expected, "desktop home install destination is unchanged");
#endif
    check(dir && !strcmp(dir, expected), "installer chooses the expected platform directory");
    char *installed_prod = snx_path_join(dir, "prod.keys"), *installed_titles = snx_path_join(dir, "title.keys");
    check(!snx_keys_found(data, "prod.keys"), "no installed key reported before import");
    fixture(pick_prod, prod);
    int has_titles = -1;
    check(!snx_keys_install(picked, dir, &has_titles, why, sizeof why) && !has_titles,
          "install a production-key file without optional title keys");
    contents(installed_prod, prod);
    struct stat st;
    check(!stat(installed_prod, &st) && (st.st_mode & 0777) == 0600, "installed keys retain owner-only permissions");
    same(snx_keys_found(data, "prod.keys"), installed_prod, "setup status finds exactly the installed key");
    same(snx_find_keys(NULL, "prod.keys", data), installed_prod, "embedded driver finds exactly the installed key");
    fixture(pick_titles, titles);
    check(!snx_keys_install(picked, dir, &has_titles, why, sizeof why) && has_titles,
          "install optional title keys beside production keys");
    contents(installed_titles, titles);
    same(snx_keys_found(data, "title.keys"), installed_titles, "setup finds the installed title-key file");
    same(snx_find_keys(NULL, "title.keys", data), installed_titles, "driver finds the installed title-key file");

    fixture(outside, prod);
    SnxSetupKeysOverride before = snx_setup_keys_override_get();
    snx_setup_keys_override_set(outside, NULL);
    same(snx_keys_found(data, "prod.keys"), outside, "explicit setup override retains priority");
    same(snx_find_keys(outside, "prod.keys", data), outside, "explicit driver override retains priority");
    snx_setup_keys_override_set(before.prod, before.title);

    fixture(pick_prod, "this is not key text\n");
    check(snx_keys_install(picked, dir, &has_titles, why, sizeof why) != 0 && strstr(why, "is not a prod.keys"),
          "invalid replacement is rejected with its actual error");
    contents(installed_prod, prod);
    fixture(pick_prod, prod);
    char* blocked = snx_path_join(root, "regular-file-not-a-directory");
    fixture(blocked, "blocked\n");
    check(snx_keys_install(picked, blocked, &has_titles, why, sizeof why) != 0 && strstr(why, "could not be written"),
          "unwritable destination reports an install error");
    contents(installed_prod, prod);

#ifdef __OHOS__
    /* A native caller must work even before the launcher normalizes the process HOME, or when it is absent. */
    check(!unsetenv("HOME"), "remove system HOME for private-path regression");
    same(snx_keys_dir(data), expected, "HarmonyOS install destination is independent of HOME");
    same(snx_keys_found(data, "prod.keys"), installed_prod, "setup still reads private keys without HOME");
    same(snx_find_keys(NULL, "prod.keys", data), installed_prod, "driver still reads private keys without HOME");
    check(!snx_is_dir(home), "HarmonyOS creates no key directory in system HOME");
#else
    /* Existing desktop --data behavior: a key in the given data folder precedes ~/.switch. */
    char* data_key = snx_path_join(data, "prod.keys");
    fixture(data_key, prod);
    same(snx_keys_found(data, "prod.keys"), data_key, "desktop setup keeps data-folder precedence");
    same(snx_find_keys(NULL, "prod.keys", data), data_key, "desktop driver keeps data-folder precedence");
    free(data_key);
#endif
    free(blocked); free(installed_titles); free(installed_prod); free(expected); free(dir);
    free(outside); free(pick_titles); free(pick_prod); free(picked); free(home); free(data);
    check(!snx_remove_tree(root), "clean synthetic data");
#ifdef __OHOS__
    printf("PASS %d HarmonyOS private-key path and installer checks\n", checks);
#else
    printf("PASS %d desktop key-path compatibility checks\n", checks);
#endif
    return 0;
}
