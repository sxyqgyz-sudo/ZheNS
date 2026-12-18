#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <fcntl.h>
#include <sys/stat.h>
int scarlet_rename_probe(int fd, const char *old, const char *name) { return renameat2(fd, old, fd, name, RENAME_NOREPLACE); }
int scarlet_plain_rename_probe(int fd, const char *old, const char *name) { return renameat(fd, old, fd, name); }
int scarlet_mkdir_probe(int fd, const char *name) { return mkdirat(fd, name, 0700); }
