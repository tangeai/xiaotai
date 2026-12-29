#include "air_port.h"
#include "air_sim.h"
#include "xt_system.h"
#include "port/tirtc_port.h"
#include "liot_os.h"
#include "user_main.h"
#include "tiRTC.h"
#include <string.h>
const xt_services_t *xt;
volatile unsigned air_reporting_video;
void air_report_sim_policy(int value, int rc){
    xt->report("diag.rtc_restricted",value);
    xt->report("diag.rtc_restricted_rc",rc);
}
static void gui(void *arg){
    (void)arg;
    uint32_t stats=xt->now_ms();
    liot_task_t self=NULL;
    uint8_t previous=10;
    bool presenting=false;
    (void)liot_rtos_task_get_current_ref(&self);
    for(;;){
        /* A pending LCD transfer may run ahead of the next camera encode,
         * still below RTC (18) and realtime audio (19). Reset on hangup. */
        bool video=air_reporting_video!=0;
        if(self && video!=presenting){
            if(!liot_rtos_task_change_priority(self,video?11:previous,video?&previous:NULL))
                presenting=video;
        }
        air_ui_step();
        uint32_t now=xt->now_ms();
        if(now-stats>=4000){stats=now;air_ui_stats();}
        xt->sleep_ms(6);
    }
}
int tirtc_port_start(void){
    static liot_task_t owner;
    if(owner)return 0;
    int rc=air_ui_open();
    xt->report("ui.init",rc);
    if(rc)return rc;
    return liot_rtos_task_create(&owner,24*1024,10,"air_gui",gui,NULL);
}
__attribute__((section(".text.xt_entry"),used))
int xt_entry(const xt_services_t *api){
    if(!api||api->abi!=XT_ABI_V1||api->bytes<sizeof(*api))return -500;
    xt=api;
    xt->report("app." XT_VERSION,0);
    xt->report("app.abi",(int32_t)XT_IMPORT_CRC);
    xt->report("app.reset",xt_reset_reason());
#if AIR_ONLINE || AIR_CALLTEST
    /* Native FreeRTOS priority: duplex audio 19, transport 18, video 14.
     * A long burst of network callbacks must not starve the microphone. */
    int service_priority=18;
    int priority_rc=TiRtcSetOption(TIRTC_OPT_SDK_TASK_PRIORITY,
                                    &service_priority,sizeof(service_priority));
    xt->report("diag.rtc_priority",priority_rc?priority_rc:service_priority);
#endif
#if AIR_SELFTEST
    extern int air_diagnostics(void);
    if(!tirtc_port_start())xt->report("diag.result",air_diagnostics());
#endif
    user_main();
    return -501;
}
