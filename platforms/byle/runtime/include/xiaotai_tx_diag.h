#ifndef XIAOTAI_TX_DIAG_H
#define XIAOTAI_TX_DIAG_H
#include <stdint.h>
#if !defined(XAT_HOST) && !defined(XSD_HOST) && !defined(XIAOTAI_TX_DIAG)
#include "xiaotai_page_diag_config.h"
#endif
#ifndef XIAOTAI_TX_DIAG
#define XIAOTAI_TX_DIAG 0
#endif
static inline void xat_begin(void) {}
static inline void xat_poll(void) {}
#endif
