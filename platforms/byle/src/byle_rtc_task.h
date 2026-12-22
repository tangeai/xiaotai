#pragma once
extern volatile unsigned long jiffies;
#define X7_NOW() ((unsigned)jiffies)
extern struct os_tcb *OSTCBCur[2];
static __attribute__((always_inline)) inline unsigned x7_self(void)
{
    unsigned c,d;
    __asm__ volatile("%0 = cnum":"=r"(c)::"memory");
    unsigned t=(unsigned)(uintptr_t)OSTCBCur[c&1U];
    __asm__ volatile("%0 = cnum":"=r"(d)::"memory");
    return c==d?t:0;
}
#define X7_SELF() x7_self()
#define X7_RAM __attribute__((section(".os_ram_code"),noinline))
