/* Single SIM, PDP and automatic attach belong to the Air base. Only a
 * manual request, confirmed offline, may ask it to restart the radio.
 * Never cycle the radio as a way to refresh an active call or a badge. */
#include "air_port.h"
#include "route_cache.h"
#include "liot_os.h"
#include "liot_rtc.h"
#include "xt_system.h"
#include "tirtc_runtime.h"
#include <stdio.h>

enum { POLL=1u, RECOVER=2u, RECOVER_MIN_MS=5000u };
static void *network_task;
static volatile unsigned requests;
static uint32_t last_retry;
static bool retried;

static unsigned take_requests(void)
{
    liot_rtos_enter_critical();
    unsigned batch=requests;
    requests=0;
    liot_rtos_exit_critical();
    return batch;
}

static bool can_restart(const xt_cell_t *c)
{
    if (c->sim!=0 || c->online || c->ip[0] || (c->reg!=1 && c->reg!=5)) return false;
    if (retried && liot_rtos_get_running_time()-last_retry < RECOVER_MIN_MS) return false;
    demo_tirtc_connection_snapshot_t media={0};
    demo_tirtc_get_connection_snapshot(&media);
    return media.owner==DEMO_TIRTC_OWNER_NONE;
}

void air_network_poll(bool forced)
{
    unsigned request=take_requests();
    xt_cell_t c={0};
    if (xt_cell_get(&c)) {
        tirtc_network_publish();
        return;
    }
    if ((request & RECOVER) && can_restart(&c)) {
        /* A fresh sample after checking admission avoids flapping the
         * modem when it acquired an IP between the request and the poll. */
        xt_cell_t second={0};
        if (!xt_cell_get(&second)) {
            c=second;
            if (can_restart(&c)) {
                last_retry=liot_rtos_get_running_time();
                retried=true;
                air_route_retrying();
                int rc=xt_cell_reconnect();
                xt->report("live.cell.restart",rc);
                if (xt_cell_get(&c)) return;
            }
        }
    }
    tirtc_ui_network_t u={0};
    liot_rtc_time_s t;
    bool valid=liot_rtc_get_time(&t)==0;
    u.network_status_valid=true;
    u.sim_state=c.sim==0?TIRTC_SIM_READY:c.sim==1?TIRTC_SIM_ABSENT:c.sim==2?TIRTC_SIM_PIN_REQUIRED:TIRTC_SIM_UNKNOWN;
    static const tirtc_ui_registration_t reg[]={TIRTC_REG_NOT_REGISTERED,TIRTC_REG_HOME,TIRTC_REG_SEARCHING,
        TIRTC_REG_DENIED,TIRTC_REG_UNKNOWN,TIRTC_REG_ROAMING};
    u.registration=(unsigned)c.reg<6?reg[c.reg]:TIRTC_REG_UNKNOWN;
    u.network_roaming=c.reg==5;
    u.network_connected=c.online!=0;
    u.network_connecting=c.sim==0&&!c.online&&(c.reg==0||c.reg==2);
    u.signal_valid=c.rsrp>=-145&&c.rsrp<=-35;u.signal_dbm=c.rsrp;
    u.signal_rssi_valid=c.rssi>=-145&&c.rssi<0;u.signal_rssi_dbm=c.rssi;
    u.signal_rsrq_valid=c.rsrq>=-40&&c.rsrq<0;u.signal_rsrq_x2=c.rsrq*2;
    u.signal_snr_valid=c.snr>=-40&&c.snr<=80;u.signal_snr_db=c.snr;
    u.signal_bars=!u.signal_valid?0:c.rsrp>=-90?4:c.rsrp>=-101?3:c.rsrp>=-112?2:1;
    snprintf(u.network_type,sizeof(u.network_type),"4G LTE");
    snprintf(u.operator_name,sizeof(u.operator_name),"%s",c.operator_name);
    snprintf(u.ip_address,sizeof(u.ip_address),"%s",c.ip);
    snprintf(u.apn,sizeof(u.apn),"%s",c.apn);
    const char *text=c.sim==1?"未检测到 SIM 卡":c.sim!=0?"SIM 卡未就绪":c.reg==3?"网络注册被拒绝":
        !c.online?"正在连接移动网络":!valid?"已联网，等待校时":AIR_ONLINE?"网络已连接":"本地调试，平台未连接";
    snprintf(u.network_message,sizeof(u.network_message),"%s",text);
    tirtc_network_snapshot_t before,after;
    tirtc_network_get_snapshot(&before);
    air_route_sample(&u,AIR_ONLINE,valid);
    tirtc_network_get_snapshot(&after);
    if(before.generation!=after.generation||forced||request){
        xt->report("live.cell.sim",c.sim);
        xt->report("live.cell.reg",c.reg);
        xt->report("live.cell.ip",c.online);
        xt->report("live.cell.clock",valid);
        xt->report("live.cell.rsrp",c.rsrp);
    }
}
static void network(void *arg)
{
    (void)arg;
    unsigned seq=0;
    for(;;){
        bool slow=seq++%6==0;
        air_network_poll(slow);
        air_status(slow);
        if(slow)air_storage_poll();
        for(int i=0;i<20&&!requests;i++)liot_rtos_task_sleep_ms(100);
    }
}
int tirtc_network_start(void)
{
    if(network_task)return 0;
    return liot_rtos_task_create(&network_task,10240,8,"cell",network,NULL);
}
int tirtc_network_action(const tirtc_ui_action_t *a,void *ctx)
{
    (void)ctx;
    if(!a||!network_task)return -1;
    unsigned op=a->type==TIRTC_ACTION_NETWORK_RECONNECT?RECOVER:
                a->type==TIRTC_ACTION_NETWORK_REFRESH?POLL:0;
    if(!op)return -1;
    liot_rtos_enter_critical();
    requests|=op;
    liot_rtos_exit_critical();
    return 0;
}
