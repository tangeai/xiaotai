#pragma once
typedef unsigned xbb_word;
_Static_assert(sizeof(xbb_word)==4 && _Alignof(xbb_word)>=4,"SRAM atomic word ABI");
static inline unsigned xbb_load(const xbb_word *p)
{
    unsigned n;
    __asm__ volatile("csync\n\t%0 = [%1]\n\tcsync" : "=r"(n) : "r"(p) : "memory");
    return n;
}
static inline void xbb_store(xbb_word *p,unsigned n)
{
    __asm__ volatile("csync\n\t[%0] = %1\n\tcsync" : : "r"(p),"r"(n) : "memory");
}
#define xbb_word_init(p,n) xbb_store(p,n)
