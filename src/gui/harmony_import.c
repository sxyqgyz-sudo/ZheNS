/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#define _GNU_SOURCE
#include "harmony_import.h"
#include "harmony_frontend_internal.h"
#include "gui/i18n.h"
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#include <time.h>
#include <unistd.h>

#define IMPORT_CHUNK (4u * 1024u * 1024u)
#define KEYS_LIMIT   (16u * 1024u * 1024u)

static int failed(char* error, size_t size, const char* what) {
    if (error && size) snprintf(error, size, "%s", what);
    return -1;
}
static int os_failed(char* error, size_t size, const char* what) {
    const int code = errno;
    if (error && size) snprintf(error, size, "%s: %s (errno=%d)", what, strerror(code), code);
    return -1;
}
static bool safe_name(const char* name) {
    if (!name || !*name || strlen(name) > 240 || !strcmp(name, ".") || !strcmp(name, "..")) return false;
    for (const unsigned char* p = (const unsigned char*)name; *p; ++p)
        if (*p < 32 || *p == 127 || *p == '/' || *p == '\\' || *p == ':') return false;
    return true;
}
static bool extension(const char* name, const char* suffix) {
    size_t n = strlen(name), m = strlen(suffix);
    if (n < m) return false;
    for (size_t i = 0; i < m; ++i) {
        unsigned char c = (unsigned char)name[n - m + i];
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c != (unsigned char)suffix[i]) return false;
    }
    return true;
}
static int file_kind(int fd, const char* name, bool keys, uint64_t size, char* error, size_t error_size) {
    if (keys) {
        if (!extension(name, ".keys") && !extension(name, ".txt"))
            return failed(error, error_size, snx_tr("Choose a .keys or .txt key file"));
        if (!size || size > KEYS_LIMIT) return failed(error, error_size, snx_tr("The key file must be 1 byte to 16 MiB"));
        return 0;
    }
    bool pfs = extension(name, ".nsp") || extension(name, ".nsz") || extension(name, ".dnsp");
    bool xci = extension(name, ".xci") || extension(name, ".xcz") || extension(name, ".dxci");
    bool nro = extension(name, ".nro");
    if (!pfs && !xci && !nro) return failed(error, error_size, snx_tr("Choose an NSP, XCI, NSZ, XCZ, DNSP, DXCI or NRO file"));
    unsigned char header[0x1104] = {0};
    size_t need = size < sizeof header ? (size_t)size : sizeof header;
    size_t have = 0;
    while (have < need) {
        ssize_t n = pread(fd, header + have, need - have, (off_t)have);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return os_failed(error, error_size, snx_tr("Cannot read the selected file"));
        if (!n) return failed(error, error_size, snx_tr("The selected file became shorter while it was read"));
        have += (size_t)n;
    }
    if (pfs && have >= 16 && !memcmp(header, "PFS0", 4)) return 0;
    if (xci && ((have >= 0x104 && (!memcmp(header + 0x100, "HEAD", 4) || !memcmp(header + 0x100, "DXCI", 4))) ||
                (have >= 0x1104 && (!memcmp(header + 0x1100, "HEAD", 4) || !memcmp(header + 0x1100, "DXCI", 4)))))
        return 0;
    if (nro && have >= 0x80 && !memcmp(header + 0x10, "NRO0", 4)) return 0;
    return failed(error, error_size, snx_tr("The selected file has no matching Switch container header"));
}

#if defined(__linux__) && defined(SYS_copy_file_range)
static ssize_t try_kernel_copy_range(int fd_in, off_t* off_in, int fd_out, off_t* off_out, size_t len) {
    return (ssize_t)syscall(SYS_copy_file_range, fd_in, off_in, fd_out, off_out, len, 0u);
}
#endif

int gui_harmony_import_fd_progress(const char* root, int fd, const char* name, int64_t expected_size,
                                   const char* kind, int (*stop)(void*), void* stop_data,
                                   SnxHarmonyImportProgressFn progress_cb, void* progress_data,
                                   char* output, size_t output_size, char* error, size_t error_size) {
    int parent = -1, directory = -1, target = -1, result = -1;
    bool keys = kind && !strcmp(kind, "keys"), committed = false;
    unsigned char* buffer = NULL;
    char temporary[96] = {0}, final[256] = {0};
    const char* sub = keys ? "imported_keys" : "dumps";
    if (output && output_size) output[0] = 0;
    if (error && error_size) error[0] = 0;
    if (!root || !output || !output_size || !safe_name(name) || !kind || (!keys && strcmp(kind, "game")) ||
        expected_size < -1)
        return failed(error, error_size, snx_tr("Invalid file import request"));
    if (strlen(root) + strlen(sub) + strlen(name) + 16 >= output_size)
        return failed(error, error_size, snx_tr("The destination path is too long"));
    struct stat source;
    if (fstat(fd, &source)) return os_failed(error, error_size, snx_tr("Cannot inspect the selected file"));
    if (!S_ISREG(source.st_mode) || source.st_size < 0)
        return failed(error, error_size, snx_tr("The picker must supply a readable regular file"));
    uint64_t total = (uint64_t)source.st_size;
    if (expected_size >= 0 && (uint64_t)expected_size != total)
        return failed(error, error_size, snx_tr("The selected file size changed before import"));
    if (file_kind(fd, name, keys, total, error, error_size)) return -1;
    parent = open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (parent < 0) { os_failed(error, error_size, snx_tr("Cannot open the app's private folder")); goto done; }
    if (mkdirat(parent, sub, 0700) && errno != EEXIST) {
        os_failed(error, error_size, snx_tr("Cannot create the import folder")); goto done;
    }
    directory = openat(parent, sub, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0) { os_failed(error, error_size, snx_tr("Cannot open the import folder")); goto done; }
    struct statvfs space;
    if (fstatvfs(directory, &space)) { os_failed(error, error_size, snx_tr("Cannot check available storage")); goto done; }
    uint64_t block = space.f_frsize ? space.f_frsize : space.f_bsize;
    if (block && total / block + (total % block != 0) > space.f_bavail) {
        failed(error, error_size, snx_tr("There is not enough private storage for this file")); goto done;
    }
    struct timespec now = {0};
    clock_gettime(CLOCK_MONOTONIC, &now);
    for (unsigned i = 0; i < 128; ++i) {
        snprintf(temporary, sizeof temporary, ".snx-import-%ld-%lld-%ld-%u.part", (long)getpid(),
                 (long long)now.tv_sec, now.tv_nsec, i);
        target = openat(directory, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (target >= 0 || errno != EEXIST) break;
    }
    if (target < 0) { temporary[0] = 0; os_failed(error, error_size, snx_tr("Cannot create the imported file")); goto done; }

    if (progress_cb) progress_cb(0, total, progress_data);

    uint64_t copied = 0;
#if defined(__linux__) && defined(SYS_copy_file_range)
    bool can_cfr = true;
#endif
    while (copied < total) {
        if (stop && stop(stop_data)) { failed(error, error_size, snx_tr("Import canceled")); goto done; }
        size_t chunk = (total - copied) < IMPORT_CHUNK ? (size_t)(total - copied) : (size_t)IMPORT_CHUNK;
#if defined(__linux__) && defined(SYS_copy_file_range)
        if (can_cfr) {
            off_t in_off = (off_t)copied;
            off_t out_off = (off_t)copied;
            ssize_t cfr = try_kernel_copy_range(fd, &in_off, target, &out_off, chunk);
            if (cfr < 0 && errno == EINTR) continue;
            if (cfr > 0) {
                copied += (uint64_t)cfr;
                if (progress_cb) progress_cb(copied, total, progress_data);
                continue;
            }
            if (cfr < 0 && (errno == ENOSPC || errno == EDQUOT)) {
                os_failed(error, error_size, snx_tr("Cannot write the imported file"));
                goto done;
            }
            can_cfr = false;
        }
#endif
        if (!buffer) {
            buffer = (unsigned char*)malloc(IMPORT_CHUNK);
            if (!buffer) {
                failed(error, error_size, "导入缓冲区内存不足");
                goto done;
            }
        }
        ssize_t n = pread(fd, buffer, chunk, (off_t)copied);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { os_failed(error, error_size, snx_tr("Cannot read the selected file")); goto done; }
        if (!n) { failed(error, error_size, snx_tr("The selected file became shorter during import")); goto done; }
        if (lseek(target, (off_t)copied, SEEK_SET) < 0) {
            os_failed(error, error_size, snx_tr("Cannot write the imported file"));
            goto done;
        }
        for (size_t written = 0; written < (size_t)n;) {
            ssize_t m = write(target, buffer + written, (size_t)n - written);
            if (m < 0 && errno == EINTR) continue;
            if (m <= 0) {
                if (!m) errno = EIO;
                os_failed(error, error_size, snx_tr("Cannot write the imported file")); goto done;
            }
            written += (size_t)m;
        }
        copied += (uint64_t)n;
        if (progress_cb) progress_cb(copied, total, progress_data);
    }
    unsigned char probe_byte = 0;
    ssize_t extra;
    do { extra = pread(fd, &probe_byte, 1, (off_t)total); } while (extra < 0 && errno == EINTR);
    if (extra != 0) { failed(error, error_size, snx_tr("The selected file changed during import")); goto done; }
    if (stop && stop(stop_data)) { failed(error, error_size, snx_tr("Import canceled")); goto done; }
    if (fsync(target)) { os_failed(error, error_size, snx_tr("Cannot finish writing the imported file")); goto done; }
    if (close(target)) { target = -1; os_failed(error, error_size, snx_tr("Cannot close the imported file")); goto done; }
    target = -1;
    const char* dot = strrchr(name, '.');
    size_t stem = dot ? (size_t)(dot - name) : strlen(name);
    for (unsigned i = 0; i < 10000; ++i) {
        if (!i) snprintf(final, sizeof final, "%s", name);
        else snprintf(final, sizeof final, "%.*s (%u)%s", (int)stem, name, i, dot ? dot : "");
        /* HarmonyOS may allow writing our private file while denying hard links
           to it. Rename the completed file with the SDK's atomic no-replace
           operation instead: one copy, no visible placeholder, and no existing
           file can be overwritten between a probe and the commit. */
        if (!renameat2(directory, temporary, directory, final, RENAME_NOREPLACE)) { committed = true; break; }
        if (errno != EEXIST) break;
    }
    if (!committed) {
        /* Unsupported or denied renameat2 stays an explicit failure. A plain
           renameat fallback could silently replace a concurrently created file. */
        os_failed(error, error_size, snx_tr("Cannot commit the imported file (renameat2/RENAME_NOREPLACE)"));
        goto done;
    }
    temporary[0] = 0;
    if (fsync(directory)) {
        os_failed(error, error_size, snx_tr("Cannot commit the import directory"));
        unlinkat(directory, final, 0);
        committed = false;
        goto done;
    }
    snprintf(output, output_size, "%s/%s/%s", root, sub, final);
    result = 0;
done:
    free(buffer);
    if (target >= 0) close(target);
    if (directory >= 0 && temporary[0]) unlinkat(directory, temporary, 0);
    if (directory >= 0) close(directory);
    if (parent >= 0) close(parent);
    return result;
}

int gui_harmony_import_fd(const char* root, int fd, const char* name, int64_t expected_size, const char* kind,
                          int (*stop)(void*), void* stop_data, char* output, size_t output_size,
                          char* error, size_t error_size) {
    return gui_harmony_import_fd_progress(root, fd, name, expected_size, kind, stop, stop_data, NULL, NULL,
                                          output, output_size, error, error_size);
}
