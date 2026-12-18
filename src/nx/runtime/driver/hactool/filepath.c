#include <sys/stat.h>

#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>

#include "types.h"
#include "filepath.h"

#include "ConvertUTF.h"

#ifdef _WIN32
#include <wchar.h>
#endif

void os_strcpy(oschar_t *dst, const char *src) {
#ifdef _WIN32
    if (src == NULL) return;

    const UTF8 *sourceStart = (const UTF8 *)src;
    UTF16 *targetStart = (UTF16 *)dst;
    uint32_t src_len, dst_len;
    src_len = strlen(src);
    dst_len = src_len + 1;
    const UTF8 *sourceEnd = (const UTF8 *)(src + src_len);
    UTF16 *targetEnd = (UTF16 *)(dst + dst_len);

    if (ConvertUTF8toUTF16(&sourceStart, sourceEnd, &targetStart, targetEnd, 0) != conversionOK) {
        fprintf(stderr, "Failed to convert %s to UTF-16!\n", src);
        exit(EXIT_FAILURE);
    }
#else
    strcpy(dst, src);
#endif
}

int os_makedir(const oschar_t *dir) {
#ifdef _WIN32
    return _wmkdir(dir);
#else
    if (!mkdir(dir, 0700)) return 0;
    struct stat state;
    if (errno == EEXIST && !lstat(dir, &state) && S_ISDIR(state.st_mode)) return 0;
    fprintf(stderr, "Cannot create an extraction directory\n");
    exit(EXIT_FAILURE);
#endif
}

int os_rmdir(const oschar_t *dir) {
#ifdef _WIN32
    return _wrmdir(dir);
#else
    return remove(dir);
#endif
}

static void filepath_update(filepath_t *fpath) {
    memset(fpath->os_path, 0, MAX_PATH * sizeof(oschar_t));
    os_strcpy(fpath->os_path, fpath->char_path);
}

void filepath_init(filepath_t *fpath) {
    memset(fpath, 0, sizeof *fpath);
    fpath->valid = VALIDITY_INVALID;
}

void filepath_copy(filepath_t *fpath, filepath_t *copy) {
    if (copy != NULL && copy->valid == VALIDITY_VALID)
        memcpy(fpath, copy, sizeof(filepath_t));
    else
        memset(fpath, 0, sizeof(filepath_t));
}

static void filepath_leaf(filepath_t *fpath, const char *leaf, int length) {
    size_t base = strlen(fpath->char_path);
    size_t separator = strlen(OS_PATH_SEPARATOR);
    if (length <= 0 || (size_t)length >= MAX_PATH || !strcmp(leaf, ".") || !strcmp(leaf, "..") ||
        base >= MAX_PATH || separator + (size_t)length >= MAX_PATH - base) goto invalid;
    for (int i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)leaf[i];
        if (c < 32 || c == 127 || c == '/' || c == '\\' || c == ':') goto invalid;
    }
    memcpy(fpath->char_path + base, OS_PATH_SEPARATOR, separator);
    memcpy(fpath->char_path + base + separator, leaf, (size_t)length + 1);
    filepath_update(fpath);
    return;
invalid:
    fprintf(stderr, "Unsafe or overlong extraction path component\n");
    exit(EXIT_FAILURE);
}
void filepath_append(filepath_t *fpath, const char *format, ...) {
    char tmppath[MAX_PATH];
    va_list args;
    if (fpath->valid == VALIDITY_INVALID) return;
    va_start(args, format);
    int length = vsnprintf(tmppath, sizeof tmppath, format, args);
    va_end(args);
    filepath_leaf(fpath, tmppath, length);
}

void filepath_append_n(filepath_t *fpath, uint32_t n, const char *format, ...) {
    char tmppath[MAX_PATH];
    va_list args;

    if (fpath->valid == VALIDITY_INVALID) return;
    va_start(args, format);
    int length = vsnprintf(tmppath, sizeof tmppath, format, args);
    va_end(args);
    if (length < 0 || (uint32_t)length != n) {
        fprintf(stderr, "Invalid extraction path component length\n");
        exit(EXIT_FAILURE);
    }
    filepath_leaf(fpath, tmppath, length);
}

void filepath_set(filepath_t *fpath, const char *path) {
    if (path && strlen(path) < MAX_PATH) {
        fpath->valid = VALIDITY_VALID;
        memset(fpath->char_path, 0, MAX_PATH);
        strncpy(fpath->char_path, path, MAX_PATH);
        filepath_update(fpath);
    } else {
        memset(fpath, 0, sizeof *fpath);
        fpath->valid = VALIDITY_INVALID;
    }
}

void filepath_set_format(filepath_t *fpath, const char *format, ...) {
    va_list args;

    if (fpath->valid == VALIDITY_INVALID)
        return;

    memset(fpath->char_path, 0, MAX_PATH);

    va_start(args, format);
    int length = vsnprintf(fpath->char_path, MAX_PATH, format, args);
    va_end(args);
    if (length < 0 || length >= MAX_PATH) {
        memset(fpath, 0, sizeof *fpath);
        fprintf(stderr, "Extraction path is too long\n");
        exit(EXIT_FAILURE);
    }
    filepath_update(fpath);
}

oschar_t *filepath_get(filepath_t *fpath) {
    if (fpath->valid == VALIDITY_INVALID)
        return NULL;
    else
        return fpath->os_path;
}
