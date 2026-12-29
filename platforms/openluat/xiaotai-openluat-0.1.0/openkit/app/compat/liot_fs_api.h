#pragma once
#include "liot_os.h"
typedef struct {uint8_t type;uint8_t reserved[3];uint32_t size;char name[96];} liot_stat_s;
#define LIOT_FS_TYPE_FILE 1
#define LIOT_SEEK_SET 0
#define LFS_stat air_file_stat
int air_file_stat(const char *,liot_stat_s *);
/* Recorder tests descriptor < 0, including in its resume journal. */
typedef intptr_t QFILE,LFILE;
int liot_internal_fs_free_size_get(void);
int liot_remove(const char *);
int liot_rename(const char *,const char *);
LFILE liot_fopen(const char *,const char *);
int liot_fclose(LFILE);
int liot_fsync(LFILE);
int liot_ftruncate(LFILE,uint32_t);
int liot_fseek(LFILE,long,int);
int liot_fread(void *,uint32_t,uint32_t,LFILE);
int liot_fwrite(const void *,uint32_t,uint32_t,LFILE);
