/* Cycle counter for the ansA timing adapter. */
#include "asm/csfr.h"
#if XIAOTAI_DIAG_PROFILE < 191 || XIAOTAI_DIAG_PROFILE > 209
#error Diagnostic hooks require the 191 baseline
#endif
#define D191_FAST __attribute__((always_inline,section(".os_ram_code")))
#define D191_CNT (q32DSP(0)->TTMR_CNT)
#define D191_PRD (q32DSP(0)->TTMR_PRD)
/* PERF195 still measures ansA wall time without the 191 RTOS probes. */
static inline __attribute__((always_inline)) unsigned d191_cpu(void)
{ unsigned c;__asm__ volatile("%0 = cnum":"=r"(c)::"memory");return c&1; }
static inline __attribute__((always_inline)) unsigned d3_clock(void)
{
    unsigned j=X7_NOW(),v=D191_CNT;
    if(j!=X7_NOW()){j=X7_NOW();v=D191_CNT;}
    return j*(D191_PRD+1u)+v;
}
#ifdef XIAOTAI_PERF195
#include "xiaotai_perf195.inc"
#endif
