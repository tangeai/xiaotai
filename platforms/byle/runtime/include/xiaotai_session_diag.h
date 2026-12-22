#ifndef XIAOTAI_SESSION_DIAG_H
#define XIAOTAI_SESSION_DIAG_H
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#ifndef XSD_HOST
#include "xiaotai_page_diag_config.h"
#endif
#ifndef XIAOTAI_LOW_LOG
#define XIAOTAI_LOW_LOG 0
#endif
#ifndef XIAOTAI_SESSION_DIAG
#define XIAOTAI_SESSION_DIAG 0
#endif
#define xsd_audio_malloc malloc
#define xsd_audio_free free
static inline void xsd_begin(uint32_t g) {(void)g;}
static inline void xsd_stage(const char *s) {(void)s;}
static inline void xsd_poll(void) {}
static inline void xsd_request_sample(void) {}
static inline void xsd_observe(unsigned o, uintptr_t h, unsigned n, int r)
{(void)o;(void)h;(void)n;(void)r;}
#endif
