#include "air_port.h"
#include "tiRTC.h"
#include <string.h>
#include <stdio.h>

const xt_services_t *xt;
static tirtc_ui_state_t state;
static int diagnostic_action(const tirtc_ui_action_t *a,void *ctx){
    (void)ctx;
    if(a->type==TIRTC_ACTION_RETURN_HOME||a->type==TIRTC_ACTION_ENTER_PAGE)return 0;
    xt->report("live.ui.action",a->type);
    if(a->type==TIRTC_ACTION_AI_START||a->type==TIRTC_ACTION_NETWORK_RECONNECT||
       a->type==TIRTC_ACTION_NETWORK_REFRESH||a->type==TIRTC_ACTION_REFRESH_CONTACTS||
       a->type==TIRTC_ACTION_BIND)tirtc_ui_notify("界面测试中，尚未联网");
    return -1;
}
__attribute__((section(".text.xt_entry"),used))
int xt_entry(const xt_services_t *api){
    if(!api||api->abi!=XT_ABI_V1||api->bytes<sizeof(*api))return -500;
    xt=api;
    xt->report("app." XT_VERSION,0);
    xt->report("app.abi",(int32_t)XT_IMPORT_CRC);
    int rc=air_ui_open();
    xt->report("ui.init",rc);
    if(rc)return rc;
    tirtc_ui_set_backend(diagnostic_action,NULL);
    tirtc_ui_state_defaults(&state);
    snprintf(state.version,sizeof(state.version),"Air780EHV " XT_VERSION);
    snprintf(state.network_message,sizeof(state.network_message),"界面测试，暂未联网");
    tirtc_ui_publish_state(&state);
    static const tirtc_ui_page_t tour[]={
        TIRTC_PAGE_HOME,TIRTC_PAGE_MENU,TIRTC_PAGE_CONTACTS,
        TIRTC_PAGE_SETTINGS,TIRTC_PAGE_NETWORK,TIRTC_PAGE_EXPRESSIONS,TIRTC_PAGE_HOME
    };
    unsigned pos=0;
    uint32_t last=xt->now_ms(),stats=last;
    for(;;){
        air_ui_step();
        uint32_t now=xt->now_ms();
        if(air_input_count())pos=sizeof(tour)/sizeof(*tour);
        if(pos+1<sizeof(tour)/sizeof(*tour)&&now-last>=3200u){
            last=now;
            xt->report("ui.page",tirtc_ui_current_page());
            tirtc_ui_request_page(tour[++pos]);
        }
        if(now-stats>=2000u){stats=now;air_ui_stats();}
        xt->sleep_ms(6);
    }
}
