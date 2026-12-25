// SPDX-License-Identifier: MIT
/* The real framework, async identity store, owner and actions. Only the
 * external transport and the physical media engine are controlled here. */
#include "companion.h"
#include "xiaotai/resource_lease.h"
#include "xiaotai/ui_contract.h"
#include "companion_console.h"
#include "xiaotai/ui_details.h"
#include "xiaotai/terminal_service.h"
#include "xiaotai/stream.h"
#include "xiaotai/video_canvas.h"
#include "xiaotai/identity.h"
#include "xiaotai_kv_host.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/os.h"
#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

extern atomic_uint analysis_calls;
extern atomic_bool fake_incident,hold_snapshot;
extern atomic_uint skipped_snapshot;
static xiaotai_queue_t cloud_q,link_q;
static char reply[256*1024];
static atomic_uint quick_dials,open_requests;
static atomic_bool quick_fixture,second_wx;
static atomic_uint indexed_dials;
static atomic_bool dial_fixture;
static atomic_uint searches,declined,accepted,tool_calls;
static atomic_uint search_mode,held_serial;
static atomic_uint wifi_calls,assignment_reads,presence_joins;
static atomic_uint assignment_version=7;
static atomic_bool device_fixture;
static atomic_uint direct_calls;
static atomic_bool fail_assignment;
static int snapshot_wifi(AppNetworkSnapshot *net) { *net=(AppNetworkSnapshot){0};return 0; }
static int connect_wifi(const char *ssid,AppWifiSecurity security,int hidden,const char *password)
{
    assert(xiaotai_on_owner() && !strcmp(ssid,"setup") && hidden && security==APP_WIFI_WPA2_PSK);
    assert(!strcmp(password,"test-fixture"));
    ++wifi_calls;
    return 0;
}
static int forget_wifi(const char *ssid,AppWifiSecurity security,int allow)
{
    assert(xiaotai_on_owner() && !strcmp(ssid,"setup") && security==APP_WIFI_WPA2_PSK && !allow);
    return -ESTALE;
}
static const XtConnectivity wireless={.snapshot=snapshot_wifi,.connect=connect_wifi,.forget=forget_wifi};
static void command(const char *s,bool accepted)
{
    assert(xt_console_request(s,17,reply,sizeof(reply))>0);
    assert(strstr(reply,accepted?"\"accepted\":true":"\"accepted\":false"));
}
static atomic_uint epoch,open_generation,close_generation,last_mode,acknowledged,rejected,starts,ends;
static atomic_int media_phase,unmute;
static atomic_uint deferred,ai_starts;
static atomic_bool automatic_close,hold_sensor,hold_media,hold_ai_ready,deny_ai;
static atomic_bool brief_reply,drain_pending;
static AppUiSnapshot v;
static uint32_t media;
static void cloud(XtCloudEvent e)
{
    if (!e.epoch) e.epoch=atomic_load(&epoch);
    assert(xiaotai_queue_send(&cloud_q,&e,0));
}
static void link_event(XtLinkEvent e)
{
    if (!e.epoch) e.epoch=atomic_load(&epoch);
    assert(xiaotai_queue_send(&link_q,&e,0));
}
bool xt_cloud_next(XtCloudEvent *out) { return xiaotai_queue_receive(&cloud_q,out,0); }
bool xt_link_next(XtLinkEvent *out) { return xiaotai_queue_receive(&link_q,out,0); }
static atomic_bool taken,allow_receipt,damage_readback,duplicate_conflict;
static atomic_uint damaged;
xiaotai_err_t __real_xiaotai_kv_get(const char *,const char *,void *,size_t *,uint32_t);
xiaotai_err_t __wrap_xiaotai_kv_get(const char *space,const char *key,void *value,size_t *n,uint32_t ms)
{
    int err=__real_xiaotai_kv_get(space,key,value,n,ms);
    if (!err && damage_readback && !strcmp(space,"identity") && !strcmp(key,"identity")) {
        assert(*n==322 && value);
        ((unsigned char *)value)[65]^=1;
        ++damaged;
    }
    return err;
}
static atomic_uint submissions,retries,grants_read;
int xt_cloud_grant_take(const XtGrantLease *lease)
{
    assert(!xiaotai_on_owner() && lease->epoch==epoch && !atomic_exchange(&taken,true));
    assert(lease->ref.opaque[0]==5 && lease->ref.opaque[1]==9);
    return 0;
}
int xt_cloud_grant_check(const XtGrantLease *lease,xiaotai_cloud_service_bind_reason *reason)
{
    assert(!xiaotai_on_owner() && taken && lease->epoch==epoch);
    *reason=XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE;
    if (duplicate_conflict) {
        *reason=XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH;
        return XIAOTAI_ERR_INVALID_RESPONSE;
    }
    return 0;
}
int xt_cloud_grant_read(const XtGrantLease *lease,xiaotai_cloud_service_identity *out)
{
    assert(!xiaotai_on_owner() && taken && lease->epoch==epoch);
    ++grants_read;
    *out=(xiaotai_cloud_service_identity){.device_id="id",.device_key="key"};
    return 0;
}
int xt_cloud_grant_deliver(const XtGrantLease *lease,const xiaotai_cloud_service_identity *retry,
                           uint32_t ms,xiaotai_cloud_service_delivery *delivery,
                           xiaotai_cloud_service_bind_reason *why)
{
    assert(!xiaotai_on_owner() && taken && lease->epoch==epoch && ms);
    assert(xiaotai_identity_matches("id","key"));
    *why=XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE;
    if (!retry) {
        ++submissions;
        /* Keep the acknowledgment outstanding until the owner publishes
         * durable BOUND. Reads and local UI must still run in the meantime. */
        int64_t end=xiaotai_time_us()+3000000;
        while (!allow_receipt && xiaotai_time_us()<end) xiaotai_delay_ms(2);
        assert(allow_receipt);
        *delivery=XIAOTAI_CLOUD_SERVICE_UNKNOWN;
        return XIAOTAI_ERR_TIMEOUT;
    }
    assert(!strcmp(retry->device_id,"id") && !strcmp(retry->device_key,"key"));
    ++retries;
    ++acknowledged;
    *delivery=XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED;
    return 0;
}
void xt_cloud_grant_return(const XtGrantLease *lease)
{
    assert(!xiaotai_on_owner() && lease->epoch==epoch && atomic_exchange(&taken,false));
}
int xt_cloud_submit(const XtCloudJob *q)
{
    assert(xiaotai_on_owner());
    XtCloudEvent reply={.type=q->op,.serial=q->serial,.epoch=q->epoch};
    if (q->op==XT_C_BIND) {
        epoch=q->epoch;
        strcpy(reply.binding,"123456");
        reply.expires=(uint64_t)xiaotai_clock_unix_ms()/1000+188;
        cloud(reply);
        cloud((XtCloudEvent){.type=XT_C_ONLINE});
        return 0;
    } else if (q->op==XT_C_LOGIN) {
        assert(!strcmp(q->device,"id") && !strcmp(q->key,"key") && acknowledged);
        epoch=q->epoch;
        reply.access.ref=(XtAccessRef){.opaque={1,1}};
        reply.expires=(uint64_t)xiaotai_clock_unix_ms()/1000+3700;
        cloud(reply);
        cloud((XtCloudEvent){.type=XT_C_ONLINE});
        return 0;
    } else if (q->op==XT_C_AI || q->op==XT_C_ANSWER || q->op==XT_C_ROOM_TOKEN) {
        if (q->op==XT_C_AI) {
            assert(media && !unmute);
            if (deny_ai) reply.error=-EACCES;
        }
        reply.access.ref=(XtAccessRef){.opaque={1,2}};
    } else if (device_fixture && q->op==XT_C_CONTACTS) {
        reply.count=1;
        reply.people[0]=(XtPerson){.id="Device-A",.name="Kitchen",.online=true,.online_known=true};
    } else if (device_fixture && q->op==XT_C_CALL) {
        assert(!strcmp(q->person.id,"Device-A") && q->video);
        ++direct_calls;
        reply.error=-EACCES;
    } else if (dial_fixture && q->op==XT_C_CONTACTS) {
        assert(!strcmp(q->contact_query,"Kitchen"));
        ++searches;
        unsigned mode=search_mode;
        if (mode==3) { held_serial=q->serial; return 0; }
        reply.count=mode?1:2;
        reply.people[0]=(XtPerson){.id="new-id",.name="Alias",.online=mode!=1,.online_known=true};
        reply.people[1]=(XtPerson){.id="second-id",.name="Kitchen",.online=true};
    } else if (dial_fixture && q->op==XT_C_CALL) {
        assert(!strcmp(q->person.id,"new-id") && !q->video);
        ++tool_calls;
        reply.error=-EACCES;
    } else if (q->op==XT_C_ASSIGNMENT) {
        ++assignment_reads;
        if (atomic_exchange(&fail_assignment,false)) reply.error=-ETIMEDOUT;
        else {
            reply.version=atomic_load(&assignment_version);
            reply.assigned=reply.version==7;
            if (reply.assigned) {
                strcpy(reply.room,"r7");
                strcpy(reply.room_code,"654321");
            }
        }
    } else if (q->op==XT_C_LEAVE) {
        reply.version=q->version+1;
        strcpy(reply.room,q->room);
    } else if (q->op==XT_C_CREATE || q->op==XT_C_JOIN) {
        if (q->password[0]) {
            assert(!strcmp(q->password,"0123"));
            reply.version=q->op==XT_C_CREATE?13:11;
            if (q->op==XT_C_JOIN) assert(!strcmp(q->code,"000123"));
            reply.assigned=true;
            strcpy(reply.room,q->op==XT_C_CREATE?"my-room":"invited");
            strcpy(reply.room_code,q->op==XT_C_CREATE?"007123":"000123");
            cloud(reply);
            return 0;
        }
        assert(!q->password[0]);
        assert(q->op==XT_C_CREATE || !strcmp(q->code,"000123"));
        ++open_requests;
        if (open_requests==3) {
            assert(q->op==XT_C_JOIN);
            reply.assigned=true;
            reply.version=10;
            strcpy(reply.room,"wrong");
            strcpy(reply.room_code,"000124");
            cloud(reply);
            return 0;
        }
        /* A refusal leaves the current assignment untouched. */
        reply.status=403;
        reply.error=-EACCES;
    } else if (q->op==XT_C_PRESENCE) {
        if (q->presence==XIAOTAI_CLOUD_SERVICE_JOINED) ++presence_joins;
    } else if (q->op==XT_C_DIAL_WX && second_wx) {
        assert(!q->video && !strcmp(q->person.id,"wx-another") && !strcmp(q->person.app,"app2"));
        ++indexed_dials;
        reply.error=-ETIMEDOUT;
    } else if (q->op==XT_C_DIAL_WX && quick_fixture) {
        assert(q->video && !strcmp(q->person.id,"wx-friend") && !strcmp(q->person.app,"app"));
        ++quick_dials;
        reply.error=-ETIMEDOUT; /* Release the session before the tap guard expires. */
    } else if (q->op==XT_C_REJECT) ++rejected;
    else if (q->op==XT_C_WX_CONTACTS) {
        reply.count=1;
        reply.people[0]=(XtPerson){.wx=true,.id="wx-friend",.name="friend",.app="app",.model="m"};
        if (second_wx) {
            reply.count=2;
            reply.people[1]=(XtPerson){.wx=true,.id="wx-another",.name="Another",.app="app2",.model="m"};
        }
    }
    cloud(reply);
    return 0;
}
static atomic_uint last_refusal,cuts,begins,applied_cut;
int xt_link_submit(const XtLinkJob *j)
{
    assert(xiaotai_on_owner());
    if (j->op==XT_LINK_REFUSE) last_refusal=j->ticket;
    if (j->op==XT_LINK_ROUND_APPLIED) applied_cut=j->round;
    if (j->op==XT_LINK_LOGIN) link_event((XtLinkEvent){.type=XT_LE_ONLINE});
    if (j->op==XT_LINK_OPEN || j->op==XT_LINK_ADOPT) {
        last_mode=j->kind;
        open_generation=j->generation;
        if (j->kind==XT_W_AI && j->defer_ai_start) { deferred=j->generation;return 0; }
        if (j->kind==XT_W_AI && hold_ai_ready) return 0;
        link_event((XtLinkEvent){.type=XT_LE_READY,.generation=j->generation,.audio=true,.video=j->video});
        if (j->kind==XT_W_AI && brief_reply) {
            link_event((XtLinkEvent){.type=XT_LE_MESSAGE,.generation=j->generation,.wire={.type=XT_W_BEGIN}});
            link_event((XtLinkEvent){.type=XT_LE_MESSAGE,.generation=j->generation,.wire={.type=XT_W_ENDED}});
        }
    }
    if (j->op==XT_LINK_CONTROL && j->action==XT_WC_START) {
        assert(j->generation==deferred && media_phase==XT_STREAM_READY && !unmute);
        ++ai_starts;
        link_event((XtLinkEvent){.type=XT_LE_READY,.generation=j->generation,.audio=true,.video=true});
    }
    if (j->op==XT_LINK_REJECT) {
        assert(j->reason==XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED);
        ++rejected;
    }
    if (j->op==XT_LINK_CONTROL && j->action==XT_WC_DIAL_OK) ++accepted;
    if (j->op==XT_LINK_CONTROL && j->action==XT_WC_DIAL_FAILED) ++declined;
    if (j->op==XT_LINK_CLOSE) {
        close_generation=j->generation;
        if (automatic_close) link_event((XtLinkEvent){.type=XT_LE_RELEASED,.generation=j->generation});
    }
    if (j->op==XT_LINK_LOGOUT) link_event((XtLinkEvent){.type=XT_LE_OFFLINE,.epoch=j->epoch});
    return 0;
}
int xt_stream_begin(const xt_stream_config_t *cfg)
{
    assert(xiaotai_on_owner() && !media && cfg->generation && !xiaotai_lease_idle());
    assert(!cfg->boost); /* No call type can bypass the shared speaker gain. */
    if (cfg->opus) assert(cfg->buffered && !cfg->send_audio && !cfg->camera);
    media=cfg->generation;
    media_phase=hold_media?XT_STREAM_IDLE:XT_STREAM_READY;
    ++starts;
    return 0;
}
void xt_stream_end(uint32_t gen)
{
    if (media==gen) { media=0; media_phase=XT_STREAM_IDLE; ++ends; }
}
xt_stream_phase_t xt_stream_phase(void) { return atomic_load(&media_phase); }
void xt_stream_publish(uint32_t gen,bool audio,bool video)
{
    (void)video;
    if (gen==media) unmute=audio;
}
bool xt_stream_camera_idle(uint32_t gen) { return media==gen && !hold_sensor; }
int xt_stream_privacy(uint32_t gen,bool mic,bool camera) { (void)mic;(void)camera;return media==gen?0:-1; }
void xt_stream_key(uint32_t gen) { (void)gen; }
void xt_stream_volume(int value) { (void)value; }
int xt_stream_error(void) { return 0; }
void xt_stream_interrupt(uint32_t gen) { assert(gen==media); ++cuts; }
void xt_stream_round_begin(uint32_t gen) { assert(gen==media); ++begins; }
void xt_stream_round_end(uint32_t gen) { assert(gen==media); if (brief_reply) drain_pending=true; }
bool xt_stream_drained(uint32_t gen) { (void)gen;return !drain_pending; }
int app_video_reset_fitted(int kind,uint64_t gen,unsigned degrees,AppVideoFit fit)
{ (void)kind;(void)gen;(void)degrees;(void)fit;return 0; }
void app_video_flush(int kind,uint64_t gen) { (void)kind;(void)gen; }

/* Sample real framework ownership on the owner. Do not read its internal
 * state from the test thread or infer hardware release from the UI. */
static xiaotai_lease_key_t keys[8];
static atomic_uint flushes;
xiaotai_err_t __real_xiaotai_kv_flush(uint32_t);
xiaotai_err_t __wrap_xiaotai_kv_flush(uint32_t ms)
{
    if (ms==3000) ++flushes;
    return __real_xiaotai_kv_flush(ms);
}
xiaotai_err_t __real_xiaotai_lease_request(const xiaotai_lease_request_t *,xiaotai_lease_key_t *);
xiaotai_err_t __wrap_xiaotai_lease_request(const xiaotai_lease_request_t *r,xiaotai_lease_key_t *key)
{
    assert(xiaotai_on_owner());
    int rc=__real_xiaotai_lease_request(r,key);
    if (rc) return rc;
    xiaotai_lease_snapshot_t v;
    for (unsigned i=0;i<sizeof(keys)/sizeof(*keys);++i) {
        if (keys[i].id && !xiaotai_lease_snapshot(keys[i],&v)) continue;
        keys[i]=*key;
        return rc;
    }
    assert(0);
    return XIAOTAI_FAIL;
}
typedef struct { xiaotai_signal_t done; uint32_t mask; } Observation;
static void observe_leases(void *ctx)
{
    Observation *o=ctx;
    xiaotai_lease_snapshot_t v;
    for (unsigned i=0;i<sizeof(keys)/sizeof(*keys);++i)
        if (keys[i].id && !xiaotai_lease_snapshot(keys[i],&v)) o->mask|=v.held|v.recovering;
    xiaotai_signal_give(&o->done);
}
static uint32_t held_resources(void)
{
    Observation o={0};
    assert(!xiaotai_signal_init(&o.done));
    assert(!xiaotai_run(observe_leases,&o) && xiaotai_signal_take(&o.done,2000));
    xiaotai_signal_deinit(&o.done);
    return o.mask;
}

#define WAIT(condition) do { int64_t until=xiaotai_time_us()+5000000; \
    for (;;) { xiaotai_ui_companion_read(&(AppUiRead){.state=&v}); if (condition) break; \
      if (xiaotai_time_us()>=until) { fprintf(stderr,"wait %s: phase %d session %d %s %s\n", \
            #condition,v.phase,v.session,v.status,v.error); assert(0); } xiaotai_delay_ms(5); } } while (0)
static xiaotai_ui_snapshot_t shared_view(void)
{
    xiaotai_ui_snapshot_t s={.version=XIAOTAI_UI_CONTRACT_VERSION,.size=sizeof(s)};
    int err;
    int64_t until=xiaotai_time_us()+500000;
    while ((err=xiaotai_ui_snapshot(&s))==XIAOTAI_ERR_BUSY && xiaotai_time_us()<until)
        xiaotai_delay_ms(1);
    assert(!err);
    return s;
}
static xiaotai_ui_request_t request(unsigned action,uint64_t generation)
{
    return (xiaotai_ui_request_t){.version=XIAOTAI_UI_CONTRACT_VERSION,.size=sizeof(xiaotai_ui_request_t),
        .action=action,.generation=generation};
}
static int post(xiaotai_ui_request_t q)
{
    int err;
    int64_t until=xiaotai_time_us()+500000;
    while ((err=xiaotai_ui_post(&q))==XIAOTAI_ERR_BUSY && xiaotai_time_us()<until)
        xiaotai_delay_ms(1);
    xiaotai_identity_wipe(&q,sizeof(q));
    return err;
}
static void contract_inputs(void)
{
    xiaotai_ui_wechat_view_t wx={.guide=99};
    xiaotai_ui_video_view_t video={.up_video=99};
    xiaotai_ui_room_member_t member={.name="untouched"};
    assert(xiaotai_ui_wechat_view(0,NULL)==XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_wechat_view(UINT64_MAX,&wx)==XIAOTAI_ERR_INVALID_STATE && wx.guide==99);
    assert(xiaotai_ui_video_view(UINT64_MAX,&video)==XIAOTAI_ERR_INVALID_STATE && video.up_video==99);
    assert(xiaotai_ui_room_member(UINT64_MAX,0,&member)==XIAOTAI_ERR_INVALID_STATE);
    assert(!strcmp(member.name,"untouched"));
    xiaotai_ui_snapshot_t current=shared_view();
    assert(!xiaotai_ui_video_view(current.revision,&video));
    assert(video.up_mask==2 && video.down_mask==4 && video.duplex_mask==2);
    assert(!video.up_video && !video.down_video);
    assert(!xiaotai_ui_wechat_view(current.revision,&wx) && !wx.guide);
    assert(xiaotai_ui_room_member(current.revision,0,&member)==XIAOTAI_ERR_NOT_FOUND);
    assert(!strcmp(member.name,"untouched"));
    assert(xiaotai_ui_post_external(&(xiaotai_ui_request_t){
        .version=XIAOTAI_UI_CONTRACT_VERSION,.size=sizeof(xiaotai_ui_request_t),
        .action=XIAOTAI_UI_FACTORY_RESET})==XIAOTAI_ERR_NOT_ALLOWED);
    xiaotai_ui_snapshot_t bad={.version=0,.revision=321};
    assert(xiaotai_ui_snapshot(NULL)==XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_snapshot(&bad)==XIAOTAI_ERR_NOT_SUPPORTED && bad.revision==321);
    bad.version=XIAOTAI_UI_CONTRACT_VERSION;
    assert(xiaotai_ui_snapshot(&bad)==XIAOTAI_ERR_INVALID_SIZE && bad.revision==321);
    assert(xiaotai_ui_post(NULL)==XIAOTAI_ERR_INVALID_ARG);
    xiaotai_ui_request_t q=request(XIAOTAI_UI_AI_START,0);
    ++q.version;
    assert(post(q)==XIAOTAI_ERR_NOT_SUPPORTED);
    --q.version;
    --q.size;
    assert(post(q)==XIAOTAI_ERR_INVALID_SIZE);
    ++q.size;
    q.reserved[3]=1;
    assert(post(q)==XIAOTAI_ERR_INVALID_ARG);
    q=request(XIAOTAI_UI_AI_START,53);
    assert(post(q)==XIAOTAI_ERR_INVALID_ARG);
    q=request(XIAOTAI_UI_SET_OUTPUT,0);
    q.value=101;
    assert(post(q)==XIAOTAI_ERR_INVALID_ARG);
    q.value=65;
    q.muted=2;
    assert(post(q)==XIAOTAI_ERR_INVALID_ARG);
    q.muted=1;
    assert(!post(q));
    WAIT(shared_view().muted && v.live.volume_percent==65);
    command("volume 57",true);
    WAIT(!shared_view().muted && shared_view().volume_percent==57);
    q=request(XIAOTAI_UI_ROOM_JOIN_INVITE,0);
    strcpy(q.invite.code,"000123");
    strcpy(q.invite.password,"012");
    assert(post(q)==XIAOTAI_ERR_INVALID_ARG);
    strcpy(q.invite.password,"012x");
    assert(post(q)==XIAOTAI_ERR_INVALID_ARG);
    strcpy(q.invite.password,"0123");
    q.invite.code[6]='1';
    assert(post(q)==XIAOTAI_ERR_INVALID_ARG);
    q.invite.code[6]=0;
    assert(xiaotai_ui_post_external(&q)==XIAOTAI_ERR_NOT_ALLOWED);
    xiaotai_identity_wipe(&q,sizeof(q));
    xiaotai_ui_room_password_t p={.digits="1999"};
    assert(xiaotai_ui_room_password_local(0,&p)==XIAOTAI_ERR_INVALID_ARG);
    assert(!memcmp(&p,&(xiaotai_ui_room_password_t){0},sizeof(p)));
    assert(xiaotai_ui_room_password_local(1,&p)==XIAOTAI_ERR_INVALID_STATE);
    q=request(XIAOTAI_UI_ROOM_CREATE_PROTECTED,0);
    q.invite.password[2]='1'; /* Empty passwords have no hidden suffix. */
    assert(post(q)==XIAOTAI_ERR_INVALID_ARG);
    strcpy(q.invite.password,"0123");
    q.invite.code[3]='7';
    assert(post(q)==XIAOTAI_ERR_INVALID_ARG);
    xiaotai_identity_wipe(&q,sizeof(q));
    q=request(XIAOTAI_UI_SETTING_SET,0);
    q.muted=XIAOTAI_UI_SETTING_BRIGHTNESS;
    q.value=101;
    assert(post(q)==XIAOTAI_ERR_INVALID_ARG);
    q.value=63;
    assert(!post(q));
    WAIT(v.settings.brightness_percent==63);
    current=shared_view();
    xiaotai_ui_settings_view_t settings={.brightness_percent=42};
    assert(xiaotai_ui_settings_view(0,&settings)==XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_settings_view(UINT64_MAX,&settings)==XIAOTAI_ERR_INVALID_STATE &&
           settings.brightness_percent==42);
    assert(!xiaotai_ui_settings_view(current.settings_revision,&settings));
    assert(settings.brightness_percent==63 && settings.volume_percent==57 && settings.speaker_enabled);
    assert(settings.supported_mask&(1U<<XIAOTAI_UI_SETTING_BRIGHTNESS));
    xiaotai_ui_network_view_t net={0};
    xiaotai_ui_diag_view_t diag={0};
    xiaotai_ui_recent_call_t recent={.duration_s=11};
    assert(!xiaotai_ui_network_view(current.network_revision,&net) && net.cloud_connected==current.online);
    assert(!xiaotai_ui_diag_view(current.diag_revision,&diag) && !diag.bound);
    assert(xiaotai_ui_recent_call(current.recent_calls_revision,0,&recent)==XIAOTAI_ERR_NOT_FOUND);
    assert(recent.duration_s==11);
    puts("UI v3: shape, local origin, output, settings, private invites and revision-gated reads passed");
}
static void action(AppUiAction a)
{
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=a,.action_scope=v.action_scope,
        .media_generation=v.media_generation,.room_generation=v.room.action_generation}));
}
static void ring(const char *id,bool wx)
{
    XtCloudEvent e={.type=XT_C_INCOMING,.invite={.wx=wx,.from="peer",.name="caller",
                    .access={.opaque={1,3}},.app="a",.model="m",.video=true}};
    strcpy(e.invite.room,id);
    cloud(e);
}
static int quick(uint64_t owner)
{
    int rc;
    int64_t until=xiaotai_time_us()+1000000;
    while ((rc=xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_QUICK_WECHAT,
        .contact_owner_epoch=owner}))==-EAGAIN && xiaotai_time_us()<until)
        xiaotai_delay_ms(1);
    return rc;
}
static void test_call_handover(void)
{
    WAIT(v.live.online && v.session==APP_UI_IDLE && !v.incoming && xiaotai_lease_idle());
    const unsigned before=starts;
    link_event((XtLinkEvent){.type=XT_LE_INBOUND,.ticket=800,.epoch=epoch+1});
    link_event((XtLinkEvent){.type=XT_LE_INBOUND,.ticket=0});
    link_event((XtLinkEvent){.type=XT_LE_INBOUND,.ticket=801});
    WAIT(v.session==APP_UI_STREAM && v.connected);
    const uint32_t view=v.media_generation;
    assert(starts==before+1 && view && last_mode==XT_W_VIEW);
    assert(shared_view().view.generation==view && shared_view().view_video);
    assert(held_resources() & XIAOTAI_RESOURCE_CAMERA);
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_CAMERA_MUTE,.value=1,.media_generation=view}));
    WAIT(v.camera_muted && !shared_view().view_video);
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_CAMERA_MUTE,.value=0,.media_generation=view}));
    WAIT(!v.camera_muted && shared_view().view_video);
    ring("view-reject",false);
    WAIT(v.incoming);
    /* The app renders the invitation over the active view. The v2
     * snapshot and lease still identify the underlying session. */
    xiaotai_ui_session_t underneath=shared_view().view;
    assert(underneath.generation==view && underneath.state==XIAOTAI_UI_SESSION_ACTIVE);
    assert(post(request(XIAOTAI_UI_VIEW_CLOSE,view))==XIAOTAI_ERR_INVALID_STATE);
    action(APP_UI_ACT_REJECT);
    WAIT(!v.incoming && v.session==APP_UI_STREAM && v.connected);
    assert(v.media_generation==view && starts==before+1);
    ring("view-to-call",false);
    WAIT(v.incoming);
    action(APP_UI_ACT_ACCEPT);
    WAIT(v.session==APP_UI_CALL && v.connected);
    const uint32_t current=v.media_generation;
    assert(current!=view && close_generation==view && starts==before+2);
    assert(post(request(XIAOTAI_UI_VIEW_CLOSE,view))==XIAOTAI_ERR_INVALID_STATE);
    link_event((XtLinkEvent){.type=XT_LE_INBOUND,.ticket=802});
    WAIT(last_refusal==802);
    assert(v.media_generation==current && v.session==APP_UI_CALL && v.connected && starts==before+2);
    ring("call-decline",true);
    WAIT(v.incoming);
    assert(open_generation==current && close_generation==view && starts==before+2 && !xiaotai_lease_idle());
    action(APP_UI_ACT_REJECT);
    WAIT(!v.incoming);
    assert(v.connected && v.session==APP_UI_CALL && v.media_generation==current);
    ring("call-to-wx",true);
    WAIT(v.incoming);
    action(APP_UI_ACT_ACCEPT);
    WAIT(v.session==APP_UI_WECHAT && v.connected && !v.incoming);
    assert(close_generation==current && starts==before+3 && v.media_generation!=current);
    link_event((XtLinkEvent){.type=XT_LE_FAILED,.generation=current,.error=-1});
    link_event((XtLinkEvent){.type=XT_LE_INBOUND,.ticket=803});
    WAIT(last_refusal==803);
    assert(v.session==APP_UI_WECHAT && v.connected);
    action(APP_UI_ACT_HANGUP);
    WAIT(xiaotai_lease_idle() && v.session==APP_UI_IDLE);
    link_event((XtLinkEvent){.type=XT_LE_INBOUND,.ticket=804});
    WAIT(v.connected && v.session==APP_UI_STREAM);
    assert(v.media_generation!=view && post(request(XIAOTAI_UI_VIEW_CLOSE,view))==XIAOTAI_ERR_INVALID_STATE);
    assert(!post(request(XIAOTAI_UI_VIEW_CLOSE,v.media_generation)));
    WAIT(xiaotai_lease_idle() && v.session==APP_UI_IDLE);
    assert(starts==ends && starts==before+4);
    puts("handover: view privacy, reject, busy refusal, call replacement, late event and view close passed");
}
int main(void)
{
    assert(!xiaotai_queue_init(&cloud_q,16,sizeof(XtCloudEvent),XIAOTAI_MEM_BULK));
    assert(!xiaotai_queue_init(&link_q,16,sizeof(XtLinkEvent),XIAOTAI_MEM_BULK));
    const char *clock="system";
    assert(!xiaotai_clock_init(&(xiaotai_clock_config_t){.servers=&clock,.server_count=1,.trust_kept_time=true}));
    assert(!xt_terminal_prepare(&(XtTerminalConfig){.wifi=&wireless,.ring_timeout_ms=1200,.answer_timeout_ms=2400,.sound_monitor=true,.vision_monitor=true}));
    const xiaotai_module_t *modules[]={xt_terminal_module()};
    const xiaotai_framework_config_t cfg={.modules=modules,.module_count=1,.queue_depth=32,
        .owner_stack_bytes=768*1024,.available_needs=UINT32_MAX};
    assert(!xiaotai_framework_start(&cfg));
    assert(xiaotai_intent_exists("terminal.accept"));
    assert(xiaotai_intent_exists("terminal.ptt.stop"));
    assert(xiaotai_intent_exists("terminal.wifi.forget"));
    assert(xiaotai_intent_post_external("terminal.wifi.forget",NULL)==XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_intent_post_external("terminal.accept",NULL)==XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_intent_post("terminal.accept",NULL)==XIAOTAI_ERR_INVALID_ARG);
    contract_inputs();
    AppUiRequest wifi={.action=APP_UI_ACT_WIFI_CONNECT,.text="setup",.secret="test-fixture",
                       .value=1,.index=APP_WIFI_WPA2_PSK};
    assert(!xiaotai_ui_companion_post(&wifi));
    memset(&wifi,0,sizeof(wifi));
    WAIT(wifi_calls==1);
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_WIFI_FORGET,
        .text="setup",.index=APP_WIFI_WPA2_PSK}));
    AppNetworkSnapshot net;
    WAIT(!xiaotai_ui_companion_read(&(AppUiRead){.network=&net}) && net.forget_generation==1 && net.forget_result==-ESTALE);
    assert(xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_WIFI_SAVED,.index=APP_WIFI_OPEN})==-EINVAL);
    xt_terminal_network(1,"02:00:00:00:00:01");
    WAIT(v.phase==APP_UI_BINDING && !strcmp(v.live.binding.code,"123456"));
    XtCloudEvent grant={.type=XT_C_GRANT,.grant={.opaque={5,9}}};
    cloud(grant);
#ifndef XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM
    /* Default production policy: no touch/key event. Keep the receipt fenced
     * behind verified persistence and do not expose a confirmation ticket. */
    WAIT(v.bound || v.binding_ticket);
    assert(v.bound && !v.binding_ticket && !*v.live.binding.code);
    WAIT(submissions==1 && shared_view().binding.state==XIAOTAI_UI_BOUND);
    assert(!acknowledged && !v.live.online && taken);
    allow_receipt=true;
    WAIT(v.live.online && v.bound && v.contact_count==1);
    assert(acknowledged==1 && retries==1 && submissions==1 && !taken);
    assert(shared_view().binding.delivery==XIAOTAI_UI_DELIVERY_CONFIRMED);
    xt_terminal_request_stop();
    WAIT(xt_terminal_idle());
    xiaotai_framework_reset();
    xt_terminal_release();
    xiaotai_queue_deinit(&link_q);
    xiaotai_queue_deinit(&cloud_q);
    puts("identity: first binding without local action, durable grant and confirmed receipt passed");
    return 0;
#endif
    WAIT(v.binding_ticket);
    xiaotai_ui_binding_t pending=shared_view().binding;
    assert(pending.state==XIAOTAI_UI_BIND_PENDING_CONFIRM && !pending.code[0] && pending.generation);
    xiaotai_ui_request_t confirm=request(XIAOTAI_UI_BIND_CONFIRM,pending.generation);
    assert(xiaotai_ui_post_external(&confirm)==XIAOTAI_ERR_NOT_ALLOWED);
    uint32_t ticket=v.binding_ticket, initial_epoch=epoch;
    char decision[80];
    command("bind-confirm 0",false);
    snprintf(decision,sizeof(decision),"bind-confirm %u",ticket+1);
    command(decision,false);
    cloud(grant);
    xiaotai_delay_ms(80);
    xiaotai_ui_companion_read(&(AppUiRead){.state=&v});
    assert(!acknowledged && !v.bound && v.binding_ticket==ticket);
    assert(xiaotai_identity_state()==XIAOTAI_IDENTITY_ABSENT);
    snprintf(decision,sizeof(decision),"bind-decline %u",ticket);
    command(decision,true);
    WAIT(epoch!=initial_epoch && v.phase==APP_UI_BINDING && !v.binding_ticket);
    cloud(grant);
    WAIT(v.binding_ticket && v.binding_ticket!=ticket);
    assert(post(confirm)==XIAOTAI_ERR_INVALID_STATE);
    assert(!acknowledged && !v.bound);
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_BIND_CONFIRM,
                           .action_scope={.ticket_generation=ticket}}));
    xiaotai_delay_ms(35);
    assert(!acknowledged);
    assert(xt_console_request("binding",17,reply,sizeof(reply))>0);
    assert(strstr(reply,"\"ticket\":") && !strstr(reply,"device_key"));
    assert(!v.live.binding.code[0] && !strstr(reply,"binding_code") && !strstr(reply,"123456"));
    xiaotai_kv_host_fail(XIAOTAI_FAIL);
    snprintf(decision,sizeof(decision),"bind-confirm %u",v.binding_ticket);
    command(decision,true);
    WAIT(v.phase==APP_UI_ERROR && !v.binding_ticket);
    assert(shared_view().binding.state==XIAOTAI_UI_BIND_SAVE_FAILED);
    xiaotai_kv_host_fail(XIAOTAI_OK);
    assert(!acknowledged && xiaotai_identity_state()!=XIAOTAI_IDENTITY_VALID);
    action(APP_UI_ACT_RECONNECT);
    WAIT(v.phase==APP_UI_BINDING);
    cloud(grant);
    WAIT(v.binding_ticket);
    /* Permit the write but break verification. No cache-only success,
     * no receipt. The next attempt needs another local approval. */
    xiaotai_kv_host_fail_open_space("identity",XIAOTAI_FAIL);
    snprintf(decision,sizeof(decision),"bind-confirm %u",v.binding_ticket);
    command(decision,true);
    WAIT(acknowledged || (v.phase==APP_UI_ERROR && !v.binding_ticket));
    assert(!acknowledged && !v.bound && xiaotai_identity_state()!=XIAOTAI_IDENTITY_VALID);
    assert(!submissions && !retries && !taken);
    xiaotai_kv_host_fail_open_space(NULL,XIAOTAI_OK);
    /* A contradictory duplicate received during the confirmation prompt
     * invalidates the first grant before any identity can be read. */
    unsigned prior_reads=grants_read;
    action(APP_UI_ACT_RECONNECT);
    WAIT(v.phase==APP_UI_BINDING);
    cloud(grant);
    WAIT(v.binding_ticket);
    duplicate_conflict=true;
    action(APP_UI_ACT_BIND_CONFIRM); /* no ticket is intentionally ignored */
    xiaotai_delay_ms(30);
    assert(grants_read==prior_reads);
    snprintf(decision,sizeof(decision),"bind-confirm %u",v.binding_ticket);
    command(decision,true);
    WAIT(v.phase==APP_UI_ERROR && !v.binding_ticket);
    assert(!taken && !submissions && grants_read==prior_reads && !v.bound);
    duplicate_conflict=false;
    action(APP_UI_ACT_RECONNECT);
    WAIT(v.phase==APP_UI_BINDING);
    cloud(grant);
    WAIT(v.binding_ticket);
    damage_readback=true;
    snprintf(decision,sizeof(decision),"bind-confirm %u",v.binding_ticket);
    command(decision,true);
    WAIT(v.phase==APP_UI_ERROR && !v.binding_ticket);
    assert(damaged==1 && !taken && !submissions && !v.bound);
    assert(shared_view().binding.state==XIAOTAI_UI_BIND_SAVE_FAILED);
    assert(xiaotai_identity_state()!=XIAOTAI_IDENTITY_VALID);
    damage_readback=false;
    puts("identity: conflicting grant and corrupt key readback rejected without receipt");
    assert(!post(request(XIAOTAI_UI_BIND_RETRY,shared_view().binding.generation)));
    WAIT(v.phase==APP_UI_BINDING);
    cloud(grant);
    WAIT(v.binding_ticket);
    snprintf(decision,sizeof(decision),"bind-confirm %u",v.binding_ticket);
    command(decision,true);
    WAIT(v.bound && submissions==1 && shared_view().binding.state==XIAOTAI_UI_BOUND);
    assert(!acknowledged && !v.live.online && taken);
    command("volume 58",true);
    WAIT(v.live.volume_percent==58);
    allow_receipt=true;
    WAIT(v.live.online && v.bound && v.contact_count==1);
    assert(submissions==1 && retries==1 && acknowledged==1 && !taken && grants_read>=5);
    puts("identity: write and read failures, approval, verified BOUND before receipt, retry once passed");
    assert(shared_view().binding.state==XIAOTAI_UI_BOUND &&
           shared_view().binding.delivery==XIAOTAI_UI_DELIVERY_CONFIRMED);
    /* Account recovery and broker reconnect never read the room assignment. */
    assert(!assignment_reads && !v.room.known);
    cloud((XtCloudEvent){.type=XT_C_OFFLINE});
    WAIT(!v.live.online);
    assert(quick(v.contact_owner_epoch)==-ENETDOWN);
    cloud((XtCloudEvent){.type=XT_C_ONLINE});
    WAIT(v.live.online && v.bound && v.contact_count==1);
    assert(!assignment_reads && !v.room.known);
    assert(xt_console_request("status",17,reply,sizeof(reply))>0);
    assert(strstr(reply,"\"pid\":17,") && strstr(reply,"\"process_running\":true"));
    assert(strstr(reply,"\"ui_phase\":5,") && !strstr(reply,"device_key"));
    command("wxcall 0 video surplus",false);
    command("wxcall 48 audio",false);
    command("camera off",false);
    assert(quick(v.contact_owner_epoch+1)==-ESTALE);
    quick_fixture=true;
    assert(!quick(v.contact_owner_epoch));
    WAIT(quick_dials==1 && v.session==APP_UI_IDLE && xiaotai_lease_idle());
    assert(quick(v.contact_owner_epoch)==-EBUSY);
    xiaotai_delay_ms(1520);
    assert(!quick(v.contact_owner_epoch));
    WAIT(quick_dials==2 && v.session==APP_UI_IDLE && xiaotai_lease_idle());
    quick_fixture=false;
    second_wx=true;
    assert(!post(request(XIAOTAI_UI_CONTACTS_REFRESH,0)));
    WAIT(!v.contacts_loading && shared_view().wechat_count==2);
    xiaotai_ui_snapshot_t wxlist=shared_view();
    xiaotai_ui_wechat_contact_t second={0};
    assert(!xiaotai_ui_wechat_contact(wxlist.wechat_contacts_revision,1,&second));
    assert(!strcmp(second.name,"Another") && second.video_capable);
    assert(xiaotai_ui_wechat_contact(wxlist.wechat_contacts_revision,2,&second)==XIAOTAI_ERR_NOT_FOUND);
    assert(!strcmp(second.name,"Another"));
    xiaotai_ui_request_t dial_wx=request(XIAOTAI_UI_WECHAT_AUDIO_DIAL,wxlist.contacts_generation);
    dial_wx.value=2;
    assert(post(dial_wx)==XIAOTAI_ERR_NOT_FOUND);
    dial_wx.value=1;
    assert(!post(dial_wx));
    WAIT(indexed_dials==1 && v.session==APP_UI_IDLE && xiaotai_lease_idle());
    second_wx=false;
    assert(!post(request(XIAOTAI_UI_CONTACTS_REFRESH,0)));
    WAIT(!v.contacts_loading && shared_view().wechat_count==1);
    assert(post(dial_wx)==XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_ui_wechat_contact(wxlist.wechat_contacts_revision,1,&second)==XIAOTAI_ERR_INVALID_STATE);
    assert(!strcmp(second.name,"Another") && indexed_dials==1);
    puts("UI v3: second WeChat destination, refresh and stale selection passed");
    hold_ai_ready=true;
    command("ai",true);
    WAIT(v.session==APP_UI_AI && v.media_generation && open_generation==v.media_generation);
    uint32_t ai=v.media_generation;
    assert(media_phase==XT_STREAM_READY && !v.connected && !unmute);
    hold_ai_ready=false;
    link_event((XtLinkEvent){.type=XT_LE_READY,.generation=ai,.audio=true,.video=true});
    WAIT(v.session==APP_UI_AI && v.connected && unmute);
    puts("session: AI device warm-up overlaps access, uplink waits for handshake");
    assert(shared_view().ai.generation==ai && shared_view().ai.state==XIAOTAI_UI_SESSION_ACTIVE);
    assert(ai && starts==1 && last_mode==XT_W_AI);
    xiaotai_delay_ms(1520);
    assert(quick(v.contact_owner_epoch)==-EBUSY && quick_dials==2);
    puts("shortcut: offline, epoch, first WeChat video, rapid repeat, retry and busy passed");
    VisionMonitorSnapshot picture;
    xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_VISION,.value=1});
    WAIT((xiaotai_ui_companion_read(&(AppUiRead){.vision=&picture}),picture.state==VISION_ACTIVE));
    command("ai vision on",true);
    WAIT(v.ai_vision_enabled && (xiaotai_ui_companion_read(&(AppUiRead){.vision=&picture}),picture.state==VISION_PAUSED));
    hold_sensor=true;
    command("ai vision off",true);
    WAIT(!v.ai_vision_enabled);
    xiaotai_delay_ms(80);
    assert((held_resources()&XIAOTAI_RESOURCE_CAMERA) &&
           (xiaotai_ui_companion_read(&(AppUiRead){.vision=&picture}),picture.state==VISION_PAUSED));
    hold_sensor=false;
    WAIT((xiaotai_ui_companion_read(&(AppUiRead){.vision=&picture}),picture.state==VISION_ACTIVE));
    xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_VISION,.value=0});
    WAIT(!(held_resources()&XIAOTAI_RESOURCE_CAMERA));
    link_event((XtLinkEvent){.type=XT_LE_MESSAGE,.generation=ai,.wire={
        .type=XT_W_CAPTION,.speaker=1,.utterance="u1",.sequence=1,.text="hello"}});
    WAIT(!strcmp(v.ai_text,"hello"));
    link_event((XtLinkEvent){.type=XT_LE_MESSAGE,.generation=ai,.wire={
        .type=XT_W_CAPTION,.speaker=1,.utterance="u1",.sequence=2,.append=true,.text=" world"}});
    link_event((XtLinkEvent){.type=XT_LE_MESSAGE,.generation=ai,.wire={
        .type=XT_W_CAPTION,.speaker=1,.utterance="u1",.sequence=1,.text="late"}});
    WAIT(!strcmp(v.ai_text,"hello world"));
    assert(shared_view().ai_speaker==XIAOTAI_UI_SPEAKER_ASSISTANT);
    link_event((XtLinkEvent){.type=XT_LE_MESSAGE,.generation=ai,.wire={
        .type=XT_W_CAPTION,.speaker=1,.utterance="u2",.sequence=1,.text="欸，"}});
    WAIT(!strcmp(v.ai_text,"欸，"));
    link_event((XtLinkEvent){.type=XT_LE_MESSAGE,.generation=ai,.wire={
        .type=XT_W_CAPTION,.speaker=1,.utterance="u2",.sequence=2,.append=true,.text="诶😊"}});
    WAIT(!strcmp(v.ai_text,"欸，诶😊"));
    XtLinkEvent paragraph={.type=XT_LE_MESSAGE,.generation=ai,.wire={
        .type=XT_W_CAPTION,.speaker=1,.utterance="u3",.sequence=1}};
    memset(paragraph.wire.text,'a',sizeof(v.ai_text)-5);
    link_event(paragraph);
    WAIT(!strcmp(v.ai_text,paragraph.wire.text));
    paragraph.wire.append=true;
    paragraph.wire.sequence++;
    strcpy(paragraph.wire.text,"欸诶");
    link_event(paragraph);
    WAIT(strlen(v.ai_text)==sizeof(v.ai_text)-2);
    assert(!strcmp(v.ai_text+sizeof(v.ai_text)-5,"欸"));
    /* Local cut races a peer cut and a BEGIN already in the event queue. */
    unsigned before_cuts=cuts,before_begins=begins;
    command("interrupt",true);
    WAIT(cuts==before_cuts+1);
    link_event((XtLinkEvent){.type=XT_LE_MESSAGE,.generation=ai,.wire={.type=XT_W_BEGIN}});
    link_event((XtLinkEvent){.type=XT_LE_MESSAGE,.generation=ai,.round=1,.wire={.type=XT_W_INTERRUPT}});
    link_event((XtLinkEvent){.type=XT_LE_MESSAGE,.generation=ai,.round=1,.wire={.type=XT_W_BEGIN}});
    link_event((XtLinkEvent){.type=XT_LE_MESSAGE,.generation=ai,.round=2,.wire={.type=XT_W_BEGIN}});
    WAIT(applied_cut==1 && v.talking);
    assert(cuts==before_cuts+2 && begins==before_begins+1);
    puts("session: crossed local and remote interrupts fence obsolete begins");
    dial_fixture=true;
    XtLinkEvent tool={.type=XT_LE_MESSAGE,.generation=ai,.round=2,.wire={
        .type=XT_W_DIAL,.source="device",.target="Kitchen",.request="ambiguous"}};
    link_event(tool);
    WAIT(declined==1);
    assert(searches==1 && !tool_calls && !accepted && v.session==APP_UI_AI);
    link_event(tool);
    xiaotai_delay_ms(70);
    assert(searches==1 && declined==1);
    search_mode=1;
    strcpy(tool.wire.request,"offline");
    link_event(tool);
    WAIT(declined==2);
    assert(!accepted && !tool_calls);
    search_mode=2;
    strcpy(tool.wire.request,"pending");
    link_event(tool);
    WAIT(accepted==1);
    /* Wrong-generation and unrelated receipts cannot release a dial. */
    XtLinkEvent sent={.type=XT_LE_DIAL_REPLY_SENT,.generation=ai+1,.wire={.request="pending"}};
    link_event(sent);
    sent.generation=ai;
    strcpy(sent.wire.request,"unrelated");
    link_event(sent);
    xiaotai_delay_ms(300);
    assert(!tool_calls && v.session==APP_UI_AI);
    strcpy(sent.wire.request,"pending");
    link_event(sent);
    ring("a",false);
    WAIT(v.incoming);
    xiaotai_delay_ms(300);
    assert(!tool_calls);
    dial_fixture=false;
    WAIT(v.incoming);
    XtActionScope old=v.action_scope;
    assert(!ends && !close_generation);
    action(APP_UI_ACT_REJECT);
    WAIT(!v.incoming && v.session==APP_UI_AI && v.connected && rejected==1);
    assert(v.media_generation==ai);
    ring("b",false);
    ring("b",false);
    ring("c",true);
    WAIT(v.incoming_count==2);
    assert(shared_view().call.ringing && shared_view().ai.state==XIAOTAI_UI_SESSION_ACTIVE &&
           shared_view().call.generation==v.ringing[0].scope.ticket_generation);
    assert(v.live.call.generation==v.ringing[0].scope.ticket_generation);
    assert(post(request(XIAOTAI_UI_ANSWER,old.ticket_generation))==XIAOTAI_ERR_INVALID_STATE);
    assert(post(request(XIAOTAI_UI_REJECT,old.ticket_generation))==XIAOTAI_ERR_INVALID_STATE);
    uint32_t answered=v.ringing[1].scope.ticket_generation;
    command("accept",false);
    command("reject 0",false);
    (void)xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_ACCEPT,.action_scope=old});
    xiaotai_delay_ms(70);
    assert(!close_generation);
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_ACCEPT,.action_scope=v.ringing[1].scope}));
    WAIT(close_generation==ai && rejected==2);
    assert(last_mode==XT_W_AI && starts==1 && !ends && !xiaotai_lease_idle());
    /* Owner approval starts a new setup deadline. The ringing budget can
     * expire while we are still waiting for the old media to return. */
    xiaotai_delay_ms(1300);
    xiaotai_ui_companion_read(&(AppUiRead){.state=&v});
    assert(rejected==2 && v.session==APP_UI_WECHAT && v.action_scope.pending==2);
    xiaotai_ui_call_t call=shared_view().call;
    assert(call.generation==answered && call.ringing && !call.previous_released &&
        call.state==XIAOTAI_UI_CALL_ANSWERING && call.busy_rejects==1);
    assert(post(request(XIAOTAI_UI_ANSWER,answered))==XIAOTAI_ERR_INVALID_STATE);
    link_event((XtLinkEvent){.type=XT_LE_RELEASED,.generation=ai});
    WAIT(v.connected && v.session==APP_UI_WECHAT);
    assert(v.media_generation!=ai && last_mode==XT_W_WECHAT && starts==2 && ends==1);
    call=shared_view().call;
    assert(call.generation==answered && call.state==XIAOTAI_UI_CALL_TALKING &&
           !call.ringing && call.cloud_connected && call.previous_released && call.media_ready);
    link_event((XtLinkEvent){.type=XT_LE_FAILED,.generation=ai,.error=-1});
    cloud((XtCloudEvent){.type=XT_C_CALL_END,.invite={.room="a"}});
    xiaotai_delay_ms(60);
    assert(close_generation==ai);
    uint32_t wx=v.media_generation;
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_MICROPHONE_MUTE,.value=1,.media_generation=wx}));
    WAIT(v.microphone_muted);
    assert(shared_view().call_mic_muted && shared_view().call_is_wechat);
    assert(post(request(XIAOTAI_UI_CALL_MIC_TOGGLE,answered+1))==XIAOTAI_ERR_INVALID_STATE);
    assert(!post(request(XIAOTAI_UI_CALL_MIC_TOGGLE,answered)));
    WAIT(!v.microphone_muted && !shared_view().call_mic_muted);
    automatic_close=true;
    action(APP_UI_ACT_HANGUP);
    WAIT(v.session==APP_UI_IDLE && xiaotai_lease_idle());
    /* RTC success alone must not clear the setup timer or mark the call
     * as connected. A late ready after teardown cannot revive it. */
    hold_media=true;
    ring("setup-timeout",true);
    WAIT(v.incoming);
    action(APP_UI_ACT_ACCEPT);
    WAIT(starts==3 && v.session==APP_UI_WECHAT && !v.connected && v.media_generation);
    uint32_t timed_out=v.media_generation;
    WAIT(shared_view().call.cloud_connected);
    call=shared_view().call;
    assert(call.state==XIAOTAI_UI_CALL_CONNECTING && call.ringing &&
           call.cloud_connected && !call.media_ready);
    WAIT(v.session==APP_UI_IDLE && ends==3 && xiaotai_lease_idle());
    assert(close_generation==timed_out && !strcmp(v.error,"接听超时"));
    assert(shared_view().call.generation==call.generation &&
           shared_view().call.end_reason==XIAOTAI_UI_ANSWER_TIMEOUT);
    puts("UI v3: binding, snapshots, handover deadline, late events and ready barrier passed");
    hold_media=false;
    link_event((XtLinkEvent){.type=XT_LE_READY,.generation=timed_out,.audio=true});
    xiaotai_delay_ms(60);
    xiaotai_ui_companion_read(&(AppUiRead){.state=&v});
    assert(!v.connected && v.session==APP_UI_IDLE && starts==3);
    deny_ai=true;
    uint32_t previous_open=open_generation;
    command("ai",true);
    WAIT(v.session==APP_UI_IDLE && ends==4 && xiaotai_lease_idle());
    assert(!unmute && open_generation==previous_open);
    deny_ai=false;
    hold_media=true;
    command("ai",true);
    WAIT(v.session==APP_UI_AI && open_generation==v.media_generation && starts==5);
    assert(!v.connected && !unmute && deferred==v.media_generation && !ai_starts);
    action(APP_UI_ACT_HANGUP);
    WAIT(v.session==APP_UI_IDLE && ends==5 && xiaotai_lease_idle());
    assert(!unmute && !ai_starts);
    command("ai",true);
    WAIT(v.session==APP_UI_AI && deferred==v.media_generation && starts==6);
    /* Reproduce the cold media handoff, longer than the packet lifetime. */
    xiaotai_delay_ms(3600);
    xiaotai_ui_companion_read(&(AppUiRead){.state=&v});
    assert(v.session==APP_UI_AI && !v.connected && !unmute && !ai_starts);
    hold_media=false;
    media_phase=XT_STREAM_READY;
    WAIT(v.connected && unmute && ai_starts==1);
    action(APP_UI_ACT_HANGUP);
    WAIT(v.session==APP_UI_IDLE && ends==6 && xiaotai_lease_idle());
    assert(!unmute && ai_starts==1);
    puts("session: 3.6 s cold start overlaps dialing and starts AI exactly once when ready");
    puts("session: denied access and cancelled AI setup release audio without publishing");
    /* READY and END arrive in a single owner pass, before media_ready().
     * Even a one-packet greeting must keep the lease through its DAC tail. */
    brief_reply=true;
    command("ai",true);
    WAIT(drain_pending || ends>6);
    WAIT(v.connected || ends>6);
    assert(drain_pending && ends==6 && v.connected && v.session==APP_UI_AI);
    brief_reply=false;
    drain_pending=false;
    WAIT(v.session==APP_UI_IDLE && ends==7 && xiaotai_lease_idle());
    puts("session: same-batch ready and end wait for the audio tail before releasing");
    /* A local cut during that tail must not reopen the ended session. */
    brief_reply=true;
    command("ai",true);
    WAIT(drain_pending && v.connected && v.session==APP_UI_AI);
    action(APP_UI_ACT_AI_INTERRUPT);
    WAIT(v.session==APP_UI_IDLE && !unmute && xiaotai_lease_idle());
    brief_reply=false;
    drain_pending=false;
    puts("session: a local cut during terminal drain releases the session");
    /* Late lookups cannot outlive AI. A current, unique match still needs
     * a receipt from the matching SDK send before it can initiate a call. */
    dial_fixture=true;
    search_mode=3;
    command("ai",true);
    WAIT(v.session==APP_UI_AI && v.connected);
    tool.generation=v.media_generation;
    tool.round=0; /* A new session has no prior interrupts. */
    strcpy(tool.wire.request,"held");
    link_event(tool);
    WAIT(held_serial!=0);
    action(APP_UI_ACT_HANGUP);
    WAIT(v.session==APP_UI_IDLE && xiaotai_lease_idle());
    command("ai",true);
    WAIT(v.session==APP_UI_AI && v.connected);
    cloud((XtCloudEvent){.type=XT_C_CONTACTS,.serial=held_serial,.count=1,
        .people={{.id="late",.online=true}}});
    search_mode=2;
    tool.generation=v.media_generation;
    strcpy(tool.wire.request,"valid");
    link_event(tool);
    WAIT(accepted==2);
    assert(declined==2 && !tool_calls && v.session==APP_UI_AI);
    sent.generation=v.media_generation;
    strcpy(sent.wire.request,"valid");
    link_event(sent);
    link_event(sent);
    xiaotai_delay_ms(60);
    assert(!tool_calls);
    WAIT(tool_calls==1 && v.session==APP_UI_IDLE && xiaotai_lease_idle());
    assert(accepted==2 && searches==5);
    dial_fixture=false;
    /* A failed page entry stays idle beyond the old 5 s retry timer.
     * An explicit refresh can recover, and presence is still required. */
    assert(!assignment_reads);
    fail_assignment=true;
    xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_ROOM_PAGE,.value=1});
    WAIT(assignment_reads==1 && !v.room.known && v.room.error_code==-ETIMEDOUT);
    xiaotai_delay_ms(5250);
    assert(assignment_reads==1 && !presence_joins);
    action(APP_UI_ACT_ROOM_REFRESH);
    WAIT(v.session==APP_UI_ROOM && v.connected && v.room.assigned && presence_joins);
    assert(assignment_reads==2);
    assert(!unmute);
    action(APP_UI_ACT_PTT_START);
    WAIT(v.room.talking && unmute);
    action(APP_UI_ACT_PTT_STOP);
    WAIT(!v.room.talking && !unmute);
    /* The stop signal must invalidate even starts still behind a full batch. */
    for (unsigned i=0;i<12;++i) action(APP_UI_ACT_BRIGHTNESS);
    action(APP_UI_ACT_PTT_START);
    action(APP_UI_ACT_PTT_STOP);
    xiaotai_delay_ms(180);
    xiaotai_ui_companion_read(&(AppUiRead){.state=&v});
    assert(!v.room.talking && !unmute);
    action(APP_UI_ACT_PTT_START);
    WAIT(v.room.talking && unmute);
    WAIT(!v.room.talking && !unmute);
    ring("d",false);
    WAIT(v.incoming);
    WAIT(!v.incoming && v.session==APP_UI_ROOM && v.connected);
    assert(rejected==3);
    cloud((XtCloudEvent){.type=XT_C_ROOM_CLOSED,.room="r7",.version=6});
    xiaotai_delay_ms(100);
    xiaotai_ui_companion_read(&(AppUiRead){.state=&v});
    assert(v.room.assigned && v.connected);
    cloud((XtCloudEvent){.type=XT_C_ROOM_CLOSED,.room="other",.version=8});
    xiaotai_delay_ms(100);
    xiaotai_ui_companion_read(&(AppUiRead){.state=&v});
    assert(v.room.known && v.room.assigned && v.connected && assignment_reads==2);
    cloud((XtCloudEvent){.type=XT_C_ROOM_CLOSED,.room="r7",.version=8});
    WAIT(!v.room.assigned && v.session==APP_UI_IDLE);
    xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_ROOM_PAGE,.value=0});
    WAIT(!v.room.foreground);
    assert(assignment_reads==2);
    uint32_t last_assignment=v.room.action_generation;
    assignment_version=9;
    cloud((XtCloudEvent){.type=XT_C_ROOM_CHANGE,.version=9});
    WAIT(v.room.known && v.room.action_generation!=last_assignment && assignment_reads==3);
    cloud((XtCloudEvent){.type=XT_C_ROOM_CHANGE,.version=9});
    xiaotai_delay_ms(80);
    assert(assignment_reads==3 && !v.room.assigned && !v.room.foreground);
    /* A new page visit must recheck even a previously known assignment. */
    xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_ROOM_PAGE,.value=1});
    WAIT(v.room.foreground && assignment_reads==4 && v.room.known);
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_ROOM_CREATE,
        .room_generation=v.room.action_generation,.secret="012"}));
    WAIT(v.room.error_code==-EINVAL);
    assert(!open_requests);
    assert(!post(request(XIAOTAI_UI_ROOM_CREATE_OPEN,0)));
    WAIT(open_requests==1 && v.room.error_code==-EACCES && !v.room.pending);
    uint64_t previous_error=v.room.revision;
    xiaotai_ui_request_t open_invite=request(XIAOTAI_UI_ROOM_JOIN_INVITE,0);
    strcpy(open_invite.invite.code,"000123");
    assert(!post(open_invite));
    /* The second refusal has the same code. Don't use the asynchronous
     * fixture's request count together with a previous screen's error. */
    WAIT(open_requests==2 && v.room.revision>previous_error && v.room.error_code==-EACCES && !v.room.pending);
    /* A successful response for another room must not get a microphone,
     * a connection or a create fallback. Keep the leading zeros. */
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_ROOM_JOIN,
        .room_generation=v.room.action_generation,.text="000123"}));
    WAIT(open_requests==3 && !v.room.pending && (v.room.assigned || !v.room.known));
    assert(!v.room.known && v.room.error_code==-ESTALE && v.session==APP_UI_IDLE);
    assignment_version=10;
    action(APP_UI_ACT_ROOM_REFRESH);
    WAIT(assignment_reads==5 && v.room.known && !v.room.assigned);
    xiaotai_ui_request_t invite=request(XIAOTAI_UI_ROOM_JOIN_INVITE,0);
    strcpy(invite.invite.code,"000123");
    strcpy(invite.invite.password,"0123");
    assert(!post(invite));
    xiaotai_identity_wipe(&invite,sizeof(invite));
    WAIT(v.room.connected && !strcmp(v.room.code,"000123"));
    xiaotai_ui_room_password_t password={.digits="9999"};
    uint64_t invited=shared_view().room.generation;
    assert(xiaotai_ui_room_password_local(invited,&password)==XIAOTAI_ERR_NOT_FOUND);
    assert(!memcmp(&password,&(xiaotai_ui_room_password_t){0},sizeof(password)));
    assert(!post(request(XIAOTAI_UI_ROOM_TALK,invited)));
    WAIT(v.room.talking);
    assert(!post(request(XIAOTAI_UI_ROOM_LISTEN,invited)));
    WAIT(!v.room.talking);
    assert(!post(request(XIAOTAI_UI_ROOM_LEAVE,invited)));
    WAIT(!v.room.assigned && !v.room.pending && v.session==APP_UI_IDLE);
    xiaotai_ui_request_t create=request(XIAOTAI_UI_ROOM_CREATE_PROTECTED,0);
    strcpy(create.invite.password,"0123");
    assert(!post(create));
    xiaotai_identity_wipe(&create,sizeof(create));
    WAIT(v.room.connected && !strcmp(v.room.code,"007123"));
    uint64_t created=shared_view().room.generation;
    assert(created!=invited && post(request(XIAOTAI_UI_ROOM_LEAVE,invited))==XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_ui_room_password_local(created,&password) && !strcmp(password.digits,"0123"));
    xiaotai_identity_wipe(&password,sizeof(password));
    /* PTT must be silent after accepting a call. While the room page is
     * still open, a new lease may be acquired only once the call has ended. */
    {
        uint32_t old_room=v.media_generation;
        action(APP_UI_ACT_PTT_START);
        WAIT(v.room.talking && unmute);
        ring("room-to-wx",true);
        WAIT(v.incoming);
        xiaotai_ui_session_t underneath=shared_view().room;
        assert(v.room.connected && underneath.state==XIAOTAI_UI_SESSION_ACTIVE && underneath.generation==old_room);
        action(APP_UI_ACT_ACCEPT);
        WAIT(!v.incoming && v.connected && v.session==APP_UI_WECHAT);
        assert(v.media_generation!=old_room && close_generation==old_room &&
               !v.room.talking && !v.room.connected && v.room.assigned);
        assert(post(request(XIAOTAI_UI_ROOM_TALK,created))==XIAOTAI_ERR_INVALID_STATE);
        action(APP_UI_ACT_HANGUP);
        WAIT(v.room.connected && v.session==APP_UI_ROOM);
        assert(!v.room.talking && !unmute && v.media_generation!=old_room);
        assert(post(request(XIAOTAI_UI_ROOM_TALK,created))==XIAOTAI_ERR_INVALID_STATE);
        created=shared_view().room.generation;
        puts("handover: incoming call during PTT, retained membership and listen-only re-entry passed");
    }
    assert(!post(request(XIAOTAI_UI_ROOM_LEAVE,created)));
    WAIT(!v.room.assigned && v.session==APP_UI_IDLE);
    assert(xiaotai_ui_room_password_local(created,&password)==XIAOTAI_ERR_INVALID_STATE);
    puts("UI v3: matched invite, PTT, leave, local-only creator password and stale room passed");
    xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_ROOM_PAGE,.value=0});
    WAIT(!v.room.foreground);
    static AppRecognitionSnapshot sense;
    VisionMonitorSnapshot image;
    AppVisionAlarmSnapshot alarm;
    xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_VISION,.value=1});
    WAIT((xiaotai_ui_companion_read(&(AppUiRead){.vision=&image}),image.state==VISION_ACTIVE));
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_SOUND,.value=1}));
    WAIT(!xiaotai_ui_companion_read(&(AppUiRead){.recognition=&sense}) && sense.enabled && sense.state==APP_RECOGNITION_LISTENING);
    assert(analysis_calls);
    /* Temporary contention while publishing status does not revoke the
     * microphone lease. A stale listener must still suspend after the bound. */
    hold_snapshot=true;
    WAIT(skipped_snapshot>=3);
    WAIT(!xiaotai_ui_companion_read(&(AppUiRead){.recognition=&sense}));
    assert(sense.state==APP_RECOGNITION_LISTENING);
    WAIT(!xiaotai_ui_companion_read(&(AppUiRead){.recognition=&sense}) && sense.state==APP_RECOGNITION_SUSPENDED);
    hold_snapshot=false;
    WAIT(!xiaotai_ui_companion_read(&(AppUiRead){.recognition=&sense}) && sense.state==APP_RECOGNITION_LISTENING);
    assert((held_resources()&(XIAOTAI_RESOURCE_CAMERA|XIAOTAI_RESOURCE_AUDIO_IN))==
        (XIAOTAI_RESOURCE_CAMERA|XIAOTAI_RESOURCE_AUDIO_IN));
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_ALARM_ARM,
        .text="wx-friend",.contact_owner_epoch=v.contact_owner_epoch}));
    WAIT((xiaotai_ui_companion_read(&(AppUiRead){.alarm=&alarm}),alarm.armed));
    xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_VISION_LEAVE});
    ring("overlay",true);
    WAIT(v.incoming);
    fake_incident=true;
    WAIT((xiaotai_ui_companion_read(&(AppUiRead){.alarm=&alarm}),alarm.status==VISION_ALARM_BUSY));
    action(APP_UI_ACT_ACCEPT);
    WAIT(v.session==APP_UI_WECHAT && v.connected);
    assert(!xiaotai_ui_companion_read(&(AppUiRead){.recognition=&sense}) && sense.state==APP_RECOGNITION_SUSPENDED);
    action(APP_UI_ACT_HANGUP);
    WAIT(v.session==APP_UI_IDLE);
    xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_ALARM_DISARM});
    xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_VISION,.value=0});
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_SOUND,.value=0}));
    WAIT(xiaotai_lease_idle());
    test_call_handover();
    /* A DHCP change can follow a short disconnect within a single owner tick.
     * Coalescing the mailbox must still retire grants from the previous link. */
    uint32_t old_epoch=atomic_load(&epoch);
    xt_terminal_network(2,"02:00:00:00:00:01");
    WAIT(v.live.online && v.bound && atomic_load(&epoch)!=old_epoch && v.contact_count==1);
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_SOUND,.value=1}));
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_SPEECH,.value=1}));
    WAIT(!xiaotai_ui_companion_read(&(AppUiRead){.recognition=&sense}) && sense.requested_enabled && sense.speech_enabled);
    cloud((XtCloudEvent){.type=XT_C_UNBIND,.epoch=old_epoch});
    xt_terminal_network(2,"02:00:00:00:00:01");
    xiaotai_delay_ms(100);
    xiaotai_ui_companion_read(&(AppUiRead){.state=&v});
    assert(v.bound && v.live.online && xiaotai_identity_matches("id","key"));
    assert(assignment_reads==5);
    device_fixture=true;
    action(APP_UI_ACT_CONTACTS_REFRESH);
    WAIT(v.contact_count==2 && !v.contacts_loading);
    uint64_t book=shared_view().contacts_generation;
    uint16_t found=19;
    xiaotai_ui_device_id_t id={.text="device-a"};
    assert(xiaotai_ui_find_device(book,&id,&found)==XIAOTAI_ERR_NOT_FOUND && found==19);
    strcpy(id.text,"wx-friend");
    assert(xiaotai_ui_find_device(book,&id,&found)==XIAOTAI_ERR_NOT_FOUND && found==19);
    memset(&id,'X',sizeof(id));
    assert(xiaotai_ui_find_device(book,&id,&found)==XIAOTAI_ERR_INVALID_ARG && found==19);
    strcpy(id.text,"Device-A");
    assert(!xiaotai_ui_find_device(book,&id,&found) && !found);
    xiaotai_ui_contact_t row={0};
    assert(!xiaotai_ui_contact(book,found,&row) && !strcmp(row.name,"Kitchen") && row.online_known && row.online);
    assert(xiaotai_ui_contact(book,1,&row)==XIAOTAI_ERR_NOT_FOUND && !strcmp(row.name,"Kitchen"));
    action(APP_UI_ACT_CONTACTS_REFRESH);
    WAIT(shared_view().contacts_generation!=book && !v.contacts_loading);
    assert(xiaotai_ui_contact(book,found,&row)==XIAOTAI_ERR_INVALID_STATE && !strcmp(row.name,"Kitchen"));
    assert(post(request(XIAOTAI_UI_VIDEO_DIAL,book))==XIAOTAI_ERR_INVALID_STATE && !direct_calls);
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_SOUND,.value=0}));
    WAIT(xiaotai_lease_idle());
    command("call 0 video",true);
    WAIT(direct_calls==1 && v.session==APP_UI_IDLE && xiaotai_lease_idle());
    /* This media profile runs the microphone and reference/playout path
     * together. Verify a new lease rather than hiding a call resource leak. */
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_SOUND,.value=1}));
    assert(!xiaotai_ui_companion_post(&(AppUiRequest){.action=APP_UI_ACT_SPEECH,.value=1}));
    WAIT(held_resources()==(XIAOTAI_RESOURCE_AUDIO_IN|XIAOTAI_RESOURCE_AUDIO_OUT) &&
         !xiaotai_ui_companion_read(&(AppUiRead){.recognition=&sense}) && sense.state==APP_RECOGNITION_LISTENING && sense.speech_enabled);
    device_fixture=false;
    puts("UI v3: device-only exact ID, generation replacement and current video dial passed");
    assert(!xiaotai_ui_companion_read(&(AppUiRead){.recognition=&sense}) && sense.requested_enabled && sense.speech_enabled);
    cloud((XtCloudEvent){.type=XT_C_UNBIND});
    WAIT(!v.bound && !v.live.online && v.phase==APP_UI_BINDING);
    WAIT(!xiaotai_ui_companion_read(&(AppUiRead){.recognition=&sense}) && !sense.requested_enabled && !sense.speech_enabled);
    assert(!sense.enabled && xiaotai_lease_idle());
    assert(!xiaotai_identity_matches("id","key"));
    xt_terminal_request_stop();
    WAIT(xt_terminal_idle());
    xiaotai_framework_reset();
    const unsigned before_flush=flushes;
    xt_terminal_release();
    assert(flushes==before_flush+1);
    xiaotai_queue_deinit(&link_q);
    xiaotai_queue_deinit(&cloud_q);
    puts("room: explicit entry, manual retry, MQTT version fences and presence passed");
    puts("session: auth, filtered calls, late results, incoming overlay, reject, accept, close ack, mute, PTT and version fences passed");
}
