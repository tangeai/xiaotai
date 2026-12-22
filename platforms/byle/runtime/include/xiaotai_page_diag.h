#ifndef XIAOTAI_PAGE_DIAG_H
#define XIAOTAI_PAGE_DIAG_H
#include <stdint.h>
#ifndef XPD_HOST
#include "xiaotai_page_diag_config.h"
#endif
#ifndef XIAOTAI_PAGE_DIAG
#define XIAOTAI_PAGE_DIAG 0
#endif
#ifndef XIAOTAI_PAGE_BENCH
#define XIAOTAI_PAGE_BENCH 0
#endif
static inline void xiaotai_page_diag_arm(void) {}
static inline void xiaotai_page_diag_poll(void) {}
#endif
