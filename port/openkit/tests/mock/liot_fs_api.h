// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>

/* The pinned file APIs return the byte count. A short operation is a failure. */
typedef int LFILE;
int liot_internal_fs_free_size_get(void);
int liot_file_exist(const char *);
int liot_fsize(LFILE);
LFILE liot_fopen(const char *, const char *);
int liot_fclose(LFILE);
int liot_fread(void *, size_t, size_t, LFILE);
int liot_fwrite(void *, size_t, size_t, LFILE);
int liot_fsync(LFILE);
int liot_rename(const char *, const char *);
int liot_remove(const char *);
