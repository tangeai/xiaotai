/* Numeric samples only. No names, membership, room numbers, QR content,
 * transcripts, device IDs or recording contents are sent to the log. */
#include "air_port.h"
#include "tirtc_remote.h"
#include "tirtc_group.h"
#include "recorder/recorder.h"
#include "tirtc_runtime.h"
#include <string.h>

void air_feature_status(bool force)
{
    static uint32_t old[10];
    demo_tirtc_connection_snapshot_t rtc={0};
    demo_group_snapshot_t room={0};
    tirtc_ui_remote_t web={0};
    rec_view_t recording={0};
    demo_tirtc_get_connection_snapshot(&rtc);
    demo_group_intercom_get_snapshot(&room);
    tirtc_remote_get_snapshot(&web);
    rec_view(&recording);

    if(!rtc.owner && !recording.state && !air_reporting_video)
        air_video_replay_idle();
    const uint32_t current[]={
        (uint32_t)rtc.owner, (uint32_t)room.state, room.mic_on,
        room.tx_dropped, room.rx_dropped, (uint32_t)web.state,
        (uint32_t)(web.video_subscribed | web.audio_subscribed<<1 | web.talkback_active<<2),
        (uint32_t)recording.state, (uint32_t)room.error, (uint32_t)web.error
    };
    static const char *const names[]={
        "live.feature.owner","live.room.state","live.room.mic",
        "live.room.tx_drop","live.room.rx_drop","live.web.state",
        "live.web.streams","live.rec.state","live.room.err","live.web.err"
    };
    _Static_assert(sizeof(old)==sizeof(current),"feature counters");
    _Static_assert(sizeof(names)/sizeof(names[0])==sizeof(old)/sizeof(old[0]),"counter labels");
    for(unsigned i=0;i<sizeof(old)/sizeof(old[0]);i++){
        if(old[i]!=current[i] || force)xt->report(names[i],(int32_t)current[i]);
    }
    memcpy(old,current,sizeof(old));
}
