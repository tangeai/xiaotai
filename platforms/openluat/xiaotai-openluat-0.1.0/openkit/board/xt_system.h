#pragma once
#include <stdint.h>
#include <stddef.h>
/* Generic board services. No product or server identifiers in this header. */
typedef struct {
    int32_t sim,reg,online,csq,rsrp,rsrq,snr,rssi;
    char ip[40],operator_name[48],apn[64];
} xt_cell_t;
int xt_cell_get(xt_cell_t *);
int xt_cell_identity(int which,char *buffer,size_t len);
int xt_cell_reconnect(void);
uint32_t xt_heap_max(void);
int xt_entropy(void *,size_t);
int xt_reset_reason(void);
uint32_t xt_system_heap_bytes(void);
/* Numeric health sample in volatile RAM. No retention guarantee on power loss. */
void xt_trace_point(uint32_t phase,uint32_t ms,uint32_t sent,uint32_t received);
int xt_keys_read(void);
int xt_store_info(uint32_t *capacity,uint32_t *available);
int xt_store_stat(const char *path,uint32_t *size);
void *xt_store_open(const char *path,const char *mode);
int xt_store_read(void *fd,void *data,unsigned n);
int xt_store_write(void *fd,const void *data,unsigned n);
int xt_store_sync(void *);
int xt_store_seek(void *,int offset,int origin);
int xt_store_resize(void *,uint32_t);
int xt_store_close(void *);
int xt_store_rename(const char *,const char *);
int xt_store_remove(const char *);
typedef struct xt_stream xt_stream_t;
xt_stream_t *xt_stream_open(const char *host,uint16_t port,int timeout_ms,const char *trust_pem,int *err);
int xt_stream_read(xt_stream_t *,void *,unsigned,int timeout_ms);
int xt_stream_write(xt_stream_t *,const void *,unsigned,int timeout_ms);
void xt_stream_close(xt_stream_t *);
