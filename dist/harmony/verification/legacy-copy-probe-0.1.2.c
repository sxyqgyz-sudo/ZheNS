#define _POSIX_C_SOURCE 200809L
#include "common/utilities/common.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int main(void) {
    char root[] = "/tmp/snx-legacy-copy-probe-XXXXXX";
    if (!mkdtemp(root)) return 2;
    char *from = snx_path_join(root, "source"), *to = snx_path_join(root, "target");
    if (snx_write_file(from, "abc", 3) || snx_write_file(to, "previous complete bytes", 23)) return 2;
    int rc = snx_copy_file_range(from, 0, 5, to);
    SnxU64 size = snx_file_size(to);
    printf("unmodified snx_copy_file_range: rc=%d, target_size=%llu, old_size=23\n", rc, (unsigned long long)size);
    snx_remove_tree(root);
    free(from); free(to);
    return !(rc && size == 0);
}
