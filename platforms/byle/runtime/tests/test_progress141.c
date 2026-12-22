#define HP_HOST
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
unsigned hp_test_now,hp_test_core,idles[4],clears,logs;int busy;
#include "../src/xiaotai_progress141.c"
void hp_idle_read(unsigned *p){memcpy(p,idles,sizeof(idles));}
void hp_hw_clear(void){clears++;}
int xiaotai_log_try_write(int x,const char*y,const char*z,...){(void)x;(void)y;(void)z;logs++;return !busy;}
static void reset(void){
 hp_armed=0;hp_poll_ms=hp_log_ms=hp_requests=hp_returns=hp_last_req=hp_last_ret=hp_blocked=hp_bad=hp_pub_lost=hp_group=hp_mask=clears=logs=busy=0;hp_part=2;
 memset((void*)hp_irq_ms,0,sizeof(hp_irq_ms));memset((void*)hp_work_ms,0,sizeof(hp_work_ms));
 memset(hp_used_task,0,sizeof(hp_used_task));memset(hp_used_irq,0,sizeof(hp_used_irq));memset(idles,0,sizeof(idles));idles[2]=2;idles[3]=3;
 hp_test_now=100;hp_poll();assert(hp_armed);
}
static void beat(unsigned n,int tasks,int irq){hp_test_now=n;for(hp_test_core=0;hp_test_core<2;hp_test_core++){
 if(tasks&(1<<hp_test_core))hp_work(0);
 if(irq&(1<<hp_test_core))hp_irq(0);}}
int main(void){
 hp_boot_clear();assert(clears==1);reset();hp_boot_clear();assert(!clears);
 /*140 fault pattern: CPU0 work progresses; only CPU1 idle bit is set.*/
 beat(400,3,3);hp_poll();assert(clears==1 && hp_requests==hp_returns);
 hp_test_now=700;hp_poll();assert(clears==1); /* cannot reuse edges */
 beat(1000,0,3);hp_poll();assert(clears==1); /* IRQ-only task hang rejected */
 beat(1300,3,0);hp_poll();assert(clears==2); /* each domain advanced since last feed */
 beat(1600,1,3);hp_poll();assert(clears==2); /* missing core1 task progress */
 idles[1]=1900;beat(1900,1,3);hp_poll();assert(clears==3); /* idle1 is real task progress */
 beat(2200,3,0);hp_poll();assert(clears==3); /* missing new IRQ both cores */
 beat(2500,3,1);hp_poll();assert(clears==3); /* one-core IRQ does not qualify */
 beat(8500,3,3);hp_poll();assert(clears==4); /* CPU1 tickless gap allowed */
 beat(8800,3,0);hp_test_now=17000;hp_poll();assert(clears==4); /* stale task and IRQ */
 beat(17300,3,3);idles[3]=1;hp_poll();assert(clears==4); /* topology fail closed */
 idles[3]=3;beat(17600,3,3);busy=1;hp_poll();assert(clears==5 && hp_pub_lost);
 hp_boot_clear();assert(clears==5); /* idle/other original clear cannot bypass */
 reset();hp_test_now=0xfffffe00u;hp_poll_ms=hp_test_now-300u;
 for(unsigned c=0;c<2;c++)hp_used_task[c]=hp_used_irq[c]=hp_test_now-100u;
 beat(hp_test_now,3,3);hp_poll();
 hp_test_now=0x100;beat(hp_test_now,3,3);hp_poll();assert(clears==2); /* modular wrap */
 puts("progress141: bootstrap, dual-domain/core starvation, no stale reuse, idle1, topology, busy log, wrap passed");
}
