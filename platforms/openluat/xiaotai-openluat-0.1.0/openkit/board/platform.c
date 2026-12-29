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
#include "unilog.h"
#include "debug_trace.h"
#include "xt_system.h"
#if !defined(TYPE_EC718HM) || defined(__LUATOS__)
#error "Native EC718HM CSDK required"
#endif
static luat_rtos_task_handle task;
static int vuart;
volatile xt_counters_t xt_counts;
static char trace[1800];
static unsigned used;
static uint32_t last_replay;
/* Diagnostic UART producer. Only one task may submit USB transfers.
 * During camera acquisition limit the bus to the camera, panel and audio. */
static struct {
    volatile unsigned gate,head,tail,lost,txbusy,drain_wait,quiet_start;
    uint8_t data[32768];
} stats;
static struct {uint8_t data[512];} packets[8];
static uint32_t wr_packet;
static volatile uint32_t serial_finished;
/* This SDK has a second raw console sent via channel 1 even when
 * uniLog is stopped. Defer no traffic on the AT or VUART endpoints. */
extern int __real_am_usb_direct_output(unsigned,const void *,uint16_t);
static volatile uint32_t raw_console_skips;
int __wrap_am_usb_direct_output(unsigned channel,const void *data,uint16_t len){
    if(channel==1u&&(stats.gate||stats.drain_wait)){
        ++raw_console_skips;
        return 0;
    }
    return __real_am_usb_direct_output(channel,data,len);
}
/* SDK completion is a weak, empty hook on the native C target.
 * Observe it in ISR context without doing memory allocation or I/O. */
void soc_usb_serial_output_done(uint8_t channel){
    if(channel==3)++serial_finished;
}
static void push_stats(const void *bytes,unsigned n){
    if(!n||n>sizeof(stats.data))return;
    uint32_t token=luat_rtos_entry_critical();
    unsigned h=stats.head;
    if(h-stats.tail+n>sizeof(stats.data))stats.lost++;
    else{
        unsigned pos=h&(sizeof(stats.data)-1);
        unsigned part=sizeof(stats.data)-pos;
        if(part>n)part=n;
        memcpy(stats.data+pos,bytes,part);
        if(part<n)memcpy(stats.data,(const uint8_t*)bytes+part,n-part);
        stats.head=h+n;
    }
    luat_rtos_exit_critical(token);
}
/* Either a camera-only preview or an entire duplex session may own
 * the USB gate. The inbound decoder starts before the camera. Closing
 * the sensor must not re-enable USB writes during a live session. */
static void gate_change(unsigned bit,int on){
    if(!on)luat_rtos_task_sleep(55);
    uint32_t token=luat_rtos_entry_critical();
    unsigned prev=stats.gate;
    if(on)stats.gate|=bit;
    else{
        stats.gate&=~bit;
        if(prev&&!stats.gate){
            /* Media shutdown precedes the final RTC disconnect. Keep USB
             * quiet through the teardown and any immediate redial. */
            stats.quiet_start=(uint32_t)luat_mcu_tick64_ms();
            stats.drain_wait=1;
        }
    }
    luat_rtos_exit_critical(token);
    if(on&&!prev){
        while(stats.txbusy)luat_rtos_task_sleep(2);
        /* uniLogStopHwLog alone does not stop the separate USB modem
         * trace channel. Stop it through the SDK when media first needs
         * the bus. Leave the AT, download and diagnostic CDC devices up.
         * USB re-enumeration may enable this trace channel again. */
        int was=uniLogIsInitialized()&&uniLogGetPherType()==USB_FOR_UNILOG;
        if(was)uniLogStop();
        xt_report("live.usb.log_before",was);
        xt_report("live.usb.log_after",uniLogIsInitialized());
        luat_rtos_task_sleep(95);
    }
}
void xt_video_gate(int on){gate_change(1,on);}
void xt_video_session_gate(int on){gate_change(2,on);}
static void stats_worker(void *arg){
    (void)arg;
    unsigned last_ack=0;
    uint32_t last_write=0;
    for(;;){
        luat_rtos_task_sleep(34);
        if(!vuart||stats.gate)continue;
        if(stats.drain_wait){
            if((uint32_t)luat_mcu_tick64_ms()-stats.quiet_start<4000u)continue;
            stats.drain_wait=0;
            if(!stats.gate)xt_trace_point(0,0,0,0);
            xt_report("live.usb.console_skips",raw_console_skips);
        }
        /* Only a single producer. Allow for SDK variants that do not
         * signal completion after a USB host has closed the port. */
        if(last_write&&last_ack==serial_finished&&
           (uint32_t)luat_mcu_tick64_ms()-last_write<66u)continue;
        uint32_t token=luat_rtos_entry_critical();
        unsigned t=stats.tail,n=stats.head-t;
        unsigned pos=t&(sizeof(stats.data)-1);
        if(n>335)n=335;
        if(n>sizeof(stats.data)-pos)n=sizeof(stats.data)-pos;
        if(stats.gate)n=0;
        stats.txbusy=n>0;
        luat_rtos_exit_critical(token);
        if(!n)continue;
        uint8_t *payload=packets[wr_packet++&7].data;
        memcpy(payload,stats.data+pos,n);
        last_ack=serial_finished;
        last_write=(uint32_t)luat_mcu_tick64_ms();
        luat_uart_write(LUAT_VUART_ID_0,payload,n);
        stats.tail=t+n;
        stats.txbusy=0;
    }
}

static uint32_t now(void){return (uint32_t)luat_mcu_tick64_ms();}
/* Read the PMU's configured digital I/O level. This is not a voltmeter on J1. */
static int normal_mv(void){
    unsigned v=(unsigned)slpManNormalIOVoltGet();
    if (v<=IOVOLT_2_00V)return (int)(1650+50*v);
    if (v<=IOVOLT_3_40V)return (int)(2650+50*(v-IOVOLT_2_65V));
    return -1;
}
static void pause_ms(uint32_t n){
    if (vuart && !stats.gate && !stats.drain_wait && used && now()-last_replay>=4000u) {
        last_replay=now();
        push_stats(trace,used);
    }
    luat_rtos_task_sleep(n);
}
void xt_report(const char *name,int32_t value){
    char line[114];
    int n=snprintf(line,sizeof(line),"[XT] %.70s %ld\r\n",name,(long)value);
    if (n<=0 || (unsigned)n>=sizeof(line)) return;
    if(vuart)push_stats(line,n);
    uint32_t token=luat_rtos_entry_critical();
    if (used+(unsigned)n<sizeof(trace) && strncmp(name,"live.",5)
        && strncmp(name,"audio.",6) && strncmp(name,"camera.",7)) {
        memcpy(trace+used,line,n);
        used+=n;
    }
    luat_rtos_exit_critical(token);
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
/* Absolute addresses supplied by the checked EC718HM AP linker script. */
extern uint8_t end_ap_data_psram[],heap_endAddr_psram[];
uint32_t xt_system_heap_bytes(void){
    return (uint32_t)((uintptr_t)heap_endAddr_psram-(uintptr_t)end_ap_data_psram);
}
static void run(void *unused){
    (void)unused;
    luat_rtos_task_sleep(900);
    /* Product diagnostics have a dedicated, bounded numeric queue. Do not let
     * a second CSDK printf transport feed the USB path in parallel. */
    luat_debug_print_onoff(0);
    /* Quiet high-rate hardware and modem diagnostics on the shared USB
     * controller. Preserve error logs, all SDK assertions, watchdogs,
     * the AT/download interfaces and the numeric application monitor.
     * This is a RAM-only setting and does not change saved NVRAM. */
    int quiet=uniLogIsInitialized()&&uniLogGetPherType()==USB_FOR_UNILOG;
    if(quiet){
        uniLogDebugLevelSet(P_ERROR);
        uniLogStopHwLog();
    }
    luat_uart_t cfg={.id=LUAT_VUART_ID_0};
    vuart=(luat_uart_setup(&cfg)==0);
    static luat_rtos_task_handle transport;
    if(luat_rtos_task_create(&transport,6144,32,"xt_diag",stats_worker,NULL,0))return;
    xt_report("base.ec718hm.1",0);
    xt_report("base.quiet",quiet);
    xt_report("base.heap.bytes",xt_system_heap_bytes());
    xt_report("base.heap.end",(int32_t)(uintptr_t)heap_endAddr_psram);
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
