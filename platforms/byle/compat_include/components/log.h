#ifndef XIAOTAI_COMPAT_COMPONENTS_LOG_H
#define XIAOTAI_COMPAT_COMPONENTS_LOG_H
/* Beken log level constants used by xiaotai_log.h. The Byle implementation
 * routes the BK_LOG* macros to XLOG in xiaotai_log.h. */
#define BK_LOG_NONE 0
#define BK_LOG_ERROR 1
#define BK_LOG_WARN 2
#define BK_LOG_INFO 3
#define BK_LOG_DEBUG 4
#endif
