// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Optional private local command transport, single instance. One line in
 * each direction, same effective UID. Handler returns bytes or negative errno. */
#define XT_LOCAL_LIMIT (256u*1024)
#define XT_LOCAL_LINE 512u
typedef int (*xt_local_handler_t)(const char *line,int32_t pid,char *out,size_t size);
/* Reserve before any state access, listen only after startup, stop accepting
 * commands before teardown, and close the lock last. */
int xt_local_reserve(const char *directory);
int xt_local_listen(xt_local_handler_t handler);
void xt_local_stop(void);
int xt_local_open(const char *directory,xt_local_handler_t handler);
void xt_local_close(void);
int xt_local_send(const char *socket_path,const char *line,char *reply,size_t size);

#ifdef __cplusplus
}
#endif
