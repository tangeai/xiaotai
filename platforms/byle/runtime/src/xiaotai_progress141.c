/* BR28 health-gated clear. Fixed storage; one control-task owner; no new task.
 * IRQ/work writers publish aligned timestamps only. No spinning or IRQ masking.
 * IRQ alone never qualifies a core: task-return OR genuine idle AND IRQ/tick.
 * This detects core-level loss of progress, not every individual task deadlock. */
#include <stdint.h>
#ifndef HP_HOST
#include "xiaotai_audio_blackbox.h"
#endif
#ifdef HP_HOST
#define RAM
extern unsigned hp_test_now,hp_test_core;
static unsigned now_ms(void){return hp_test_now;}
static unsigned core_id(void){return hp_test_core;}
#else
#define RAM __attribute__((section(".os_ram_code"),noinline))
extern unsigned jiffies_msec(void);
static __attribute__((always_inline)) inline unsigned now_ms(void){
    return *(volatile unsigned*)16769268u ? jiffies_msec() : 0;
}
static __attribute__((always_inline)) inline unsigned core_id(void){unsigned c;__asm__ volatile("%0 = cnum":"=r"(c));return c;}
#endif
extern void hp_idle_read(unsigned *);
extern void hp_hw_clear(void);
#ifndef HP_HOST
extern unsigned byle_get_free_physical_bytes(void);
#endif
extern int xiaotai_log_try_write(int,const char*,const char*,...);
static volatile unsigned hp_irq_ms[2],hp_work_ms[2];
static volatile unsigned hp_armed;
static unsigned hp_used_task[2],hp_used_irq[2],hp_poll_ms,hp_log_ms;
static unsigned hp_requests,hp_returns,hp_last_req,hp_last_ret,hp_blocked;
static unsigned hp_bad,hp_pub_lost,hp_mask,hp_target;
static unsigned hp_snapshot[20],hp_group,hp_part=2;
static int newer(unsigned a,unsigned b){return (int32_t)(a-b)>0;}
static int fresh(unsigned n,unsigned t,unsigned limit){return t && n-t<=limit;}
#if XIAOTAI_AUDIO_BLACKBOX
extern struct os_tcb *OSTCBCur[2];
#endif
RAM void hp_irq(unsigned tick){
    (void)tick;unsigned c=core_id();if(c<2){unsigned n=now_ms();if(n)hp_irq_ms[c]=n;}
#if XIAOTAI_AUDIO_BLACKBOX
    if(tick && c<2) xbb7_tick(c,(unsigned)(uintptr_t)OSTCBCur[c]);
#endif
}
RAM void hp_work(unsigned kind){
    (void)kind;unsigned c=core_id();if(c<2){unsigned n=now_ms();if(n)hp_work_ms[c]=n;}
#if XIAOTAI_AUDIO_BLACKBOX
    xbb6_work(now_ms());
#endif
}
/* All original runtime clear callers reach this gate. Before the existing
 * control task first runs, retain vendor boot clear semantics. Once armed,
 * ONLY hp_poll can call the private original hardware implementation. */
RAM void hp_boot_clear(void){if(!hp_armed)hp_hw_clear();}
void hp_poll(void){
    unsigned n=now_ms();if(!n)return;
    unsigned idle[4];hp_idle_read(idle);
    if(!hp_armed){
        for(unsigned c=0;c<2;c++){
            hp_used_task[c]=(!idle[c] || (hp_work_ms[c] && newer(hp_work_ms[c],idle[c])))?hp_work_ms[c]:idle[c];
            hp_used_irq[c]=hp_irq_ms[c];
        }
        hp_poll_ms=n;hp_armed=1;return;
    }
    if(n-hp_poll_ms<250u)return;
    if(n-hp_poll_ms>=0x80000000u){hp_bad++;hp_poll_ms=n;return;}
    hp_poll_ms=n;hp_mask=0;hp_target=idle[3];
    unsigned task[2],irq[2];
    for(unsigned c=0;c<2;c++){
        unsigned work=hp_work_ms[c];irq[c]=hp_irq_ms[c];
        task[c]=(!idle[c] || (work && newer(work,idle[c])))?work:idle[c];
        /* Consume both edges once per clear, not simply a reusable fresh bit.
         * CPU1 tickless-idle IRQ gaps observed up to 6026ms in140. */
        if(fresh(n,task[c],2000u) && fresh(n,irq[c],8000u) &&
           newer(task[c],hp_used_task[c]) && newer(irq[c],hp_used_irq[c]))hp_mask|=1u<<c;
    }
    if(hp_target==3u && hp_mask==3u){
        for(unsigned c=0;c<2;c++){hp_used_task[c]=task[c];hp_used_irq[c]=irq[c];}
        hp_last_req=n;hp_requests++;
        hp_hw_clear(); /* Original P11/direct-register implementation, unchanged. */
        hp_last_ret=now_ms();hp_returns++;
    }else hp_blocked++;
    /* Two fixed lines / >=2s, one try per control round. Busy loss explicit;
     * collection/feeding is independent of log success; no rolling tables. */
    if(hp_part==2 && n-hp_log_ms>=2000u){
        hp_log_ms=n;hp_group++;hp_part=0;
        unsigned a[]={n,hp_mask,hp_target,idle[2],hp_requests,hp_returns,hp_last_req,hp_last_ret,hp_blocked,hp_bad,
            idle[0],idle[1],task[0],task[1],irq[0],irq[1],hp_pub_lost,hp_armed,2000,8000};
        for(unsigned i=0;i<20;i++)hp_snapshot[i]=a[i];
    }
    if(hp_part<2){unsigned *v=hp_snapshot+10*hp_part;
        unsigned physical=0;
#ifndef HP_HOST
        physical=byle_get_free_physical_bytes();
#endif
        if(xiaotai_log_try_write(2,"WDT","XHP g=%u p=%u v=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u sample_ms=%u phy_free=%u\n",hp_group,hp_part,
            v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],v[8],v[9],n,physical))hp_part++;
        else {hp_pub_lost++;hp_part=2;}
    }
}
