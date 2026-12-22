#ifndef XIAOTAI_MEM_DIAG_H
#define XIAOTAI_MEM_DIAG_H
#include <stdint.h>
#if !defined(XMEM_HOST) && __has_include("xiaotai_page_diag_config.h")
#include "xiaotai_page_diag_config.h"
#endif
#ifndef XIAOTAI_MEM_DIAG
#define XIAOTAI_MEM_DIAG 0
#endif
#if XIAOTAI_MEM_DIAG
void xiaotai_mem_init(void);
/* kind: 1 AI, 2 WeChat outgoing, 3 WeChat incoming. ID is boot-local;
 * generation may be zero until an incoming call is accepted. */
void xiaotai_mem_begin(unsigned kind, uint32_t generation, uint32_t call_tag);
void xiaotai_mem_bind_wechat(uint32_t generation);
void xiaotai_mem_tag(uint32_t generation, uint32_t tag);
void xiaotai_mem_mark(uint32_t generation, const char *stage);
void xiaotai_mem_end(uint32_t generation);
void xiaotai_mem_end_wechat(void);
void xiaotai_mem_phase(const char *stage);
/* phase 0 entry / 1 return; rc=INT32_MIN when unavailable. open/enable=-1 unknown,
 * -2 preserves the previously observed component state. */
void xiaotai_mem_component(const char *op, unsigned phase, int rc, int open, int enable);
void xiaotai_mem_run(int enabled);
void xiaotai_mem_sample(void *unused);
void xiaotai_mem_poll(void);
#else
static inline void xiaotai_mem_init(void) {}
static inline void xiaotai_mem_begin(unsigned k,uint32_t g,uint32_t t){(void)k;(void)g;(void)t;}
static inline void xiaotai_mem_bind_wechat(uint32_t g){(void)g;}
static inline void xiaotai_mem_tag(uint32_t g,uint32_t t){(void)g;(void)t;}
static inline void xiaotai_mem_mark(uint32_t g,const char *s){(void)g;(void)s;}
static inline void xiaotai_mem_end(uint32_t g){(void)g;}
static inline void xiaotai_mem_end_wechat(void){}
static inline void xiaotai_mem_phase(const char *s){(void)s;}
static inline void xiaotai_mem_component(const char *o,unsigned p,int r,int a,int e){(void)o;(void)p;(void)r;(void)a;(void)e;}
static inline void xiaotai_mem_run(int e){(void)e;}
static inline void xiaotai_mem_sample(void *u){(void)u;}
static inline void xiaotai_mem_poll(void){}
#endif
#endif
