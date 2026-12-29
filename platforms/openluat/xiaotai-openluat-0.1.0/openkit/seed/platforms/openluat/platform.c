#include "common_api.h"
#include "luat_rtos.h"
#include "luat_gpio.h"
#include "luat_uart.h"
#include "luat_debug.h"
#include "luat_mcu.h"
#include "luat_mem.h"
#include "slpman.h"
#include "xt_internal.h"
#include <stdio.h>
#include <string.h>
#if !defined(TYPE_EC718HM) || defined(__LUATOS__)
#error "Native EC718HM CSDK required"
#endif
static luat_rtos_task_handle task;
static int vuart;
volatile xt_counters_t xt_counts;
static char trace[1800];
static unsigned used;
static uint32_t last_replay;
static uint32_t now(void){return (uint32_t)luat_mcu_tick64_ms();}
/* Read the PMU's configured digital I/O level. This is not a voltmeter on J1. */
static int normal_mv(void){
    unsigned v=(unsigned)slpManNormalIOVoltGet();
    if (v<=IOVOLT_2_00V)return (int)(1650+50*v);
    if (v<=IOVOLT_3_40V)return (int)(2650+50*(v-IOVOLT_2_65V));
    return -1;
}
static void pause_ms(uint32_t n){
    if (vuart && used && now()-last_replay>=4000u) {
        last_replay=now();
        luat_uart_write(LUAT_VUART_ID_0,trace,used);
    }
    luat_rtos_task_sleep(n);
}
void xt_report(const char *name,int32_t value){
    char line[114];
    int n=snprintf(line,sizeof(line),"[XT] %.70s %ld\r\n",name,(long)value);
    if (n<=0 || (unsigned)n>=sizeof(line)) return;
    if (vuart) luat_uart_write(LUAT_VUART_ID_0,line,n);
    if (used+(unsigned)n<sizeof(trace) && strncmp(name,"live.",5)) {
        memcpy(trace+used,line,n);
        used+=n;
    }
}
int xt_pin(unsigned pin,unsigned high){
    luat_gpio_cfg_t c;
    luat_gpio_set_default_cfg(&c);
    c.pin=pin;
    c.mode=LUAT_GPIO_OUTPUT;
    c.alt_fun=(pin==16 || pin==17)?4:0;
    c.output_level=!!high;
    return luat_gpio_open(&c);
}
static void counters(xt_counters_t *out){
    *out=xt_counts;
    uint32_t all=0,inuse=0,peak=0;
    luat_meminfo_opt_sys(LUAT_HEAP_SRAM,&all,&inuse,&peak);
    out->heap_free=all-inuse;
    luat_meminfo_opt_sys(LUAT_HEAP_PSRAM,&all,&inuse,&peak);
    out->heap_psram_free=all-inuse;
}
const xt_services_t xt_services={
    XT_ABI_V1,sizeof(xt_services_t),xt_report,pause_ms,now,
    xt_screen_init,xt_screen_write,counters,&xt_cam,&xt_audio,xt_screen_light,&xt_video,sizeof(xt_video)
};
static void run(void *unused){
    (void)unused;
    luat_rtos_task_sleep(900);
    luat_uart_t cfg={.id=LUAT_VUART_ID_0};
    vuart=(luat_uart_setup(&cfg)==0);
    xt_report("base.ec718hm.1",0);
    xt_report("base.abi",(int32_t)xt_base_crc());
    xt_report("base.normalio.mv",normal_mv());
    int rc=xt_launch();
    xt_report("app.return",rc);
    for(;;) pause_ms(1000);
}
static void launch(void){
    int rc=luat_rtos_task_create(&task,24*1024,40,"xt_main",run,NULL,0);
    if (rc) luat_debug_print("[XT] task.create %d",rc);
}
INIT_TASK_EXPORT(launch,"2");
