/* Minimal AP context using no-init memory and one optional 32-byte
 * fatal-video marker in a dedicated sector of the installed app image.
 * Always continue to the stock SDK assertion handler with unmodified args. */
#include "xt_system.h"
#include "xt_internal.h"
#include <stdint.h>

typedef struct {
    uint32_t magic,phase,ms,sent,received;
    uint32_t line,caller,exception,seal;
} retained_t;
#define TAG 0x58414d33u
static volatile retained_t side_a
    __attribute__((section(".sect_platPANoInit_bss.xt_fault"),aligned(4)));
static volatile retained_t side_m
    __attribute__((section(".sect_platMsmbNoInit.xt_fault"),aligned(4)));

static inline __attribute__((always_inline)) void note(volatile retained_t *r,
        uint32_t phase, uint32_t ms, uint32_t sent, uint32_t received) {
    r->phase=phase;r->ms=ms;r->sent=sent;r->received=received;
}
void xt_trace_point(uint32_t phase,uint32_t ms,uint32_t sent,uint32_t received) {
    note(&side_a,phase,ms,sent,received);
    note(&side_m,phase,ms,sent,received);
}
static inline __attribute__((always_inline)) void fault(volatile retained_t *r,
        uint32_t line,uint32_t caller,uint32_t ipsr) {
    r->line=line;r->caller=caller;r->exception=ipsr;
    r->seal=~(TAG^caller^line^ipsr^r->phase^r->ms^r->sent^r->received);
}
/* Reset mode 4 discards no-init RAM on this board. A new app explicitly
 * owns one erased sector beyond its CRC-checked code and data. A validated
 * footer identifies that sector. No SDK exception area, LFS, FOTA, or
 * configuration space is used. A normal session never writes flash. */
#include "exception_process.h"
#include "plat_config.h"
#define APP_PHYS   0x00350000u
#define APP_LIMIT  0x004ee000u
#define FLASH_MAP  0x00800000u
#define STAMP      0x58544343u
#define DIAG_TAG   0x31474458u
#define DIAG_SIZE  4096u
typedef struct {
    uint32_t stamp,abi,pc,line,context,elapsed,video,check;
} trace_slot_t;
_Static_assert(sizeof(trace_slot_t)==32,"fault record layout");
static volatile uint32_t fault_addr,fault_guard;
static uint32_t fault_abi;
extern uint8_t xt_hw_record_write(uint8_t*,uint32_t,uint32_t) __asm__("FLASH_write");
static const volatile trace_slot_t *slot_at(uint32_t off){
    return (const volatile trace_slot_t *)(uintptr_t)(FLASH_MAP+off);
}
static int blank_slot(uint32_t off){
    const volatile uint32_t *q=(const volatile uint32_t*)(uintptr_t)(FLASH_MAP+off);
    for(unsigned i=0;i<8;i++)if(q[i]!=UINT32_MAX)return 0;
    return 1;
}
static uint32_t slot_check(const volatile trace_slot_t *v){
    return ~(v->stamp^v->abi^v->pc^v->line^v->context^v->elapsed^v->video^0x193d71cbu);
}
/* The launcher has already checked the image CRC. Re-validate the
 * optional footer, ABI, span, alignment and bounds independently. */
static uint32_t diag_offset(void){
    const volatile uint32_t *h=(const volatile uint32_t*)(FLASH_MAP+APP_PHYS);
    uint32_t n=h[3];
    if(h[0]!=0x31505458u||h[1]!=64u||h[2]!=XT_ABI_V1||
       h[5]!=fault_abi||h[12]!=FLASH_MAP+APP_PHYS||h[13]||h[14]||
       n<16u||(n&3u)||n>APP_LIMIT-APP_PHYS-64u-DIAG_SIZE)return 0;
    const volatile uint32_t *f=h+(64u+n-16u)/4u;
    uint32_t pos=(64u+n+DIAG_SIZE-1u)&~(DIAG_SIZE-1u);
    if(f[0]!=DIAG_TAG||f[1]!=pos||f[2]!=~pos||f[3]!=DIAG_SIZE||
       pos>APP_LIMIT-APP_PHYS-DIAG_SIZE)return 0;
    return APP_PHYS+pos;
}
void xt_diag_prepare(unsigned ap){
    fault_addr=0;fault_guard=0;
    if(BSP_GetPlatConfigItemValue(PLAT_CONFIG_ITEM_FAULT_ACTION)!=4u)return;
    fault_abi=xt_base_crc();
    uint32_t off=diag_offset();
    if(!off){xt_report("diag.reserve",-2);return;}
    const volatile trace_slot_t *p=slot_at(off);
    if(!blank_slot(off)){
        if(p->stamp!=STAMP||p->check!=slot_check(p)||p->abi!=fault_abi){
            xt_report("diag.reserve",-1);return;
        }
        xt_report("diag.prev_slot",1);
        if(ap==5u){
            xt_report("diag.prev_pc",p->pc);xt_report("diag.prev_line",p->line);
            xt_report("diag.prev_ipsr",p->context&511u);
            xt_report("diag.prev_phase",p->context>>9);
            xt_report("diag.prev_ms",p->elapsed);
            xt_report("diag.prev_tx",p->video&65535u);
            xt_report("diag.prev_rx",p->video>>16);
        }
    }else if(ap!=4u&&ap!=5u){
        for(uint32_t i=sizeof(*p);i<DIAG_SIZE;i+=sizeof(*p)){
            if(!blank_slot(off+i)){xt_report("diag.reserve",-1);return;}
        }
        fault_guard=~off;fault_addr=off;
    }
    xt_report("diag.reserve",fault_addr?1:0);
}
static void record_fatal_video(void){
    uint32_t off=fault_addr;
    fault_addr=0;
    if(off<=APP_PHYS||off>APP_LIMIT-DIAG_SIZE||(off&(DIAG_SIZE-1u))||
       fault_guard!=~off||off!=diag_offset()||
       side_m.phase<10u||side_m.phase>19u||side_m.magic!=TAG||
       side_m.phase!=side_a.phase||side_m.caller!=side_a.caller||!blank_slot(off))return;
    trace_slot_t marker={STAMP,fault_abi,side_m.caller,side_m.line,
        (side_m.phase<<9)|(side_m.exception&511u),side_m.ms,
        ((side_m.received&65535u)<<16)|(side_m.sent&65535u),0};
    marker.check=slot_check(&marker);
    (void)xt_hw_record_write((uint8_t*)&marker,off,sizeof(marker));
}

extern void __real_excepEcAssert(const char *,uint32_t,uint32_t,uint32_t,uint32_t);
__attribute__((noinline,used)) void __wrap_excepEcAssert(const char *func,
        uint32_t line,uint32_t a,uint32_t b,uint32_t c) {
    uint32_t ipsr;
    __asm volatile ("mrs %0, ipsr" : "=r"(ipsr) :: "memory");
    uint32_t caller=(uint32_t)(uintptr_t)__builtin_return_address(0);
    fault(&side_a,line,caller,ipsr);
    fault(&side_m,line,caller,ipsr);
    __asm volatile ("dsb" ::: "memory");
    record_fatal_video();
    __real_excepEcAssert(func,line,a,b,c);
}
static int intact(const volatile retained_t *r) {
    return r->magic==TAG&&r->seal==~(TAG^r->caller^r->line^r->exception^
           r->phase^r->ms^r->sent^r->received);
}
void xt_trace_boot(unsigned ap) {
    unsigned survived=(side_a.magic==TAG?1u:0u)|(side_m.magic==TAG?2u:0u);
    xt_report("diag.retained",survived);
    if(ap==5u) {
        const volatile retained_t *r=intact(&side_a)?&side_a:intact(&side_m)?&side_m:0;
        xt_report("diag.saved",r!=0);
        if(r){
            xt_report("diag.line",r->line);xt_report("diag.pc",r->caller);
            xt_report("diag.ipsr",r->exception);xt_report("diag.phase",r->phase);
            xt_report("diag.ms",r->ms);xt_report("diag.sent",r->sent);
            xt_report("diag.received",r->received);
        }
    }
    side_a=(retained_t){.magic=TAG};
    side_m=(retained_t){.magic=TAG};
}
