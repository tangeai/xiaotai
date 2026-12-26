// SPDX-License-Identifier: MIT
#include "liot_fs_api.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int fail_sync, fail_rename, short_write;
int liot_internal_fs_free_size_get(void) { return 65536; }
int liot_file_exist(const char *name) { return access(name, F_OK) == 0; }
int liot_fsize(LFILE fd)
{
    struct stat st;
    return fstat(fd, &st) ? -1 : (int)st.st_size;
}
LFILE liot_fopen(const char *name, const char *mode)
{
    return open(name, !strcmp(mode, "rb") ? O_RDONLY : O_RDWR | O_CREAT | O_TRUNC, 0600);
}
int liot_fclose(LFILE fd) { return close(fd); }
int liot_fread(void *p, size_t n, size_t count, LFILE fd) { return (int)read(fd, p, n * count); }
int liot_fwrite(void *p, size_t n, size_t count, LFILE fd)
{
    return (int)write(fd, p, n * count - short_write);
}
int liot_fsync(LFILE fd) { return fail_sync ? -1 : fsync(fd); }
int liot_rename(const char *from, const char *to) { return fail_rename ? -1 : rename(from, to); }
int liot_remove(const char *path) { return unlink(path); }
