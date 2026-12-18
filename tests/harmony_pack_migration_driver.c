/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The production prepared/made path, stopped at its existing PLAY_PREPARE boundary. */
#include "nx/runtime/driver/driver.c"

int harmony_test_prepared(const char* input, char** folder, char** name) {
    return prepared_game(input, folder, name);
}
int harmony_test_prepare(const char* input, const char* root) {
    SnxPaths paths = {.repo = root, .build = root, .executable = "synthetic-scarletnx-driver"};
    return play_dump_at(input, &paths, PLAY_PREPARE, NULL, NULL, NULL, 0, NULL, 0, NULL, 0, NULL, NULL, 0);
}
