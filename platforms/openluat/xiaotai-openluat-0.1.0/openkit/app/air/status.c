/* Metrics are numeric. No log strings, QR content, contacts or identifiers. */
#include "air_port.h"
#include "device_binding.h"
#include "formal_mqtt.h"
#include "tirtc_runtime.h"
#include "tirtc_calls.h"
#include "xt_pcm.h"
#include "xt_system.h"
#include "liot_os.h"
static const char *const names[]={
    "svc.status","svc.resources","svc.network","svc.platform","svc.runtime","svc.contacts",
    "svc.video","svc.calls","svc.remote","svc.ai","svc.group"
};
static volatile unsigned started,failed;
void air_service(unsigned i,int rc){
    if(i>=sizeof(names)/sizeof(*names))return;
    xt->report(names[i],rc);
    liot_rtos_enter_critical();
    started|=1u<<i;
    if(rc)failed|=1u<<i;else failed&=~(1u<<i);
    liot_rtos_exit_critical();
}
extern void air_ai_counts(uint32_t *);
extern void air_mic_summary(void);
void air_status(bool force){
    static uint32_t previous[19],snapshot_at;
    static unsigned snapshot_count;
    static int last_bind=-1,last_ready=-1,last_call=-1;
    static unsigned bad=~0u;
    if(started==2047){
        air_call_watch();
        air_feature_status(force&&!air_reporting_video);
    }
    if(air_reporting_video){
        uint32_t t=xt->now_ms();
        if(snapshot_count>=10 || (snapshot_count&&t-snapshot_at<8500u))return;
        snapshot_at=t;snapshot_count++;
        force=false;
    }else snapshot_count=0;
    if(force||failed!=bad){
        bad=failed;
        xt->report("live.services",started);xt->report("live.failures",failed);
        xt->report("live.heap.max",xt_heap_max());xt->report("live.config.online",AIR_ONLINE);
    }
    if(started!=2047)return;
    if(force)air_mic_summary();
    demo_binding_snapshot_t b={0};
    demo_binding_get_snapshot(&b);
    if(force||last_bind!=(int)b.state){
        last_bind=b.state;
        xt->report("live.bind.state",b.state);xt->report("live.bind.error",b.error);
        xt->report("live.bind.required",b.binding_required);
    }
    memset(&b,0,sizeof(b));
    int ready=demo_tirtc_is_ready();
    if(force||last_ready!=ready){
        last_ready=ready;
        xt->report("live.mqtt.online",demo_formal_mqtt_is_online());
        xt->report("live.rtc.ready",ready);xt->report("live.rtc.error",demo_tirtc_get_error());
    }
    tirtc_calls_snapshot_t call={0};
    tirtc_calls_get_snapshot(&call);
    if(force||last_call!=(int)call.state||call.state==TIRTC_CALL_CONNECTED){
        last_call=call.state;
        xt->report("live.call.state",call.state);xt->report("live.call.wx",call.wechat);
        xt->report("live.call.video",call.type==TIRTC_CALL_VIDEO);
        xt->report("live.call.err",call.error);
    }
    static uint32_t saved[4];
    extern void air_call_counts(uint32_t *);
    uint32_t c[4];air_call_counts(c);
    if(force||memcmp(saved,c,sizeof(c))){
        memcpy(saved,c,sizeof(c));
        xt->report("live.call.tx",c[0]);xt->report("live.call.rx",c[1]);
        xt->report("live.call.play",c[2]);xt->report("live.call.drop",c[3]);
    }
    uint32_t ai[19];
    air_ai_counts(ai);
    if(force||memcmp(ai,previous,sizeof(ai))){
        static const char *const keys[]={"live.ai.state","live.ai.active","live.ai.tx","live.ai.rx","live.ai.play",
                                        "live.ai.tx_drop","live.ai.rx_drop","live.ai.play_err",
                                        "live.ai.duplex_tx","live.ai.play_tx","live.ai.voice_cut",
                                        "live.ai.user_groups","live.ai.user_play","live.ai.rounds",
                                        "live.ai.ends","live.ai.cut_rx","live.ai.worker_max_ms",
                                        "live.ai.resume_count","live.ai.resume_max_ms"};
        _Static_assert(sizeof(keys)/sizeof(keys[0])==sizeof(ai)/sizeof(ai[0]),"AI counters");
        memcpy(previous,ai,sizeof(ai));
        for(unsigned i=0;i<sizeof(ai)/sizeof(ai[0]);i++)xt->report(keys[i],ai[i]);
    }
    if(call.state==TIRTC_CALL_CONNECTED||ai[1]){
        xt_pcm_stats_t p;
        xt_pcm_state(&p);
        xt->report("live.pcm.in",p.input);xt->report("live.pcm.out",p.output);
        xt->report("live.pcm.samples",p.submitted);xt->report("live.pcm.overflow",p.overflows);
        xt->report("live.pcm.gap",p.underruns);xt->report("live.pcm.busy",p.busy);
    }
}
