#include <stdint.h>
#include <stdatomic.h>
extern unsigned jiffies_msec(void);
extern const char *os_current_task(void);
extern int xiaotai_log_try_write(int,const char*,const char*,...);
static unsigned clock143(void){return jiffies_msec();}
static uintptr_t task143(void){return (uintptr_t)os_current_task();}
static int in_task143(void){int flags;__asm__ volatile("%0 = icfg":"=r"(flags));return !(flags&0xff);}
#include "tx157.inc"
