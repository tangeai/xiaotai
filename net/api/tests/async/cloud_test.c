// SPDX-License-Identifier: MIT
#include "cloud_jobs.h"
#include "xiaotai/api_call.h"
#include "terminal_net.h"
#include "xiaotai/port/worker.h"
#include "access_store.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/analysis_service.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static XtCloudEvent event;
static XtCloudJob job;
static void expect(XtCloudOp type)
{
    int64_t end=xiaotai_time_us()+14000000;
    while (!xt_cloud_next(&event)) {
        assert(xiaotai_time_us()<end);
        xiaotai_delay_ms(10);
    }
    if (event.type!=type || event.error) fprintf(stderr,"event %d expected %d error %d code %d\n",
                                                event.type,type,event.error,event.code);
    assert(event.type==type && !event.error && event.epoch==job.epoch);
}
static void execute(XtCloudOp op)
{
    job.op=op;
    ++job.serial;
    assert(!xt_cloud_submit(&job));
    expect(op);
    assert(job.serial==event.serial);
}
static XtAnalysisEvent *analysis(XtAnalysisJob q)
{
    q.epoch=job.epoch;
    q.serial=++job.serial;
    assert(!xt_analysis_submit(&q));
    assert(xt_analysis_submit(&q));
    int64_t limit=xiaotai_time_us()+14000000;
    XtAnalysisEvent *e;
    while (!(e=xt_analysis_next())) {
        assert(xiaotai_time_us()<limit);
        xiaotai_delay_ms(10);
    }
    if (e->error) fprintf(stderr,"analysis op %u error %d HTTP %d code %d %s\n",
        (unsigned)e->op,e->error,e->status,e->code,e->message);
    assert(!e->error && e->epoch==q.epoch && e->serial==q.serial);
    return e;
}
static void sound(void)
{
    XtAnalysisEvent *e=analysis((XtAnalysisJob){.op=XT_ANALYSIS_CONFIG});
    assert(e->config.effective_enabled && e->config.revision==3 && e->config.cap_samples==320000);
    xt_analysis_release(e);
    static int16_t samples[32000];
    samples[123]=4321;
    e=analysis((XtAnalysisJob){.op=XT_ANALYSIS_SUBMIT,.data=samples,.bytes=sizeof(samples),
        .revision=3,.request="request-42"});
    assert(e->task.status_revision==1 && !e->task.terminal);
    xt_analysis_release(e);
    e=analysis((XtAnalysisJob){.op=XT_ANALYSIS_STATUS,.request="request-42"});
    assert(e->task.status_revision==2 && e->task.terminal && e->task.result_count==1);
    assert(e->task.results[0].speech_ready && !strcmp(e->task.results[0].summary,"quiet"));
    xt_analysis_release(e);
    e=analysis((XtAnalysisJob){.op=XT_ANALYSIS_SPEECH,.request="request-42",.item="i1"});
    assert(e->length==8 && !memcmp(e->audio,"rawbytes",8));
    xt_analysis_release(e);
    assert(xt_analysis_submit(&(XtAnalysisJob){.op=XT_ANALYSIS_STATUS,.epoch=job.epoch,.serial=5,
        .request="../bad"}));
}
/* Wait for the loopback server to hold this specific request. Polling a
 * mutating API here can acquire the change gate before the worker starts. */
static void wait_for_request(const char *marker)
{
    int64_t until=xiaotai_time_us()+3000000;
    FILE *f;
    while (!(f=fopen(marker,"rb"))) {
        assert(xiaotai_time_us()<until);
        xiaotai_delay_ms(5);
    }
    fclose(f);
}
static void reject_worker(void *s)
{
    assert(!test_call_reject(s,"slow"));
}
static void direct(const char *url,const char *marker)
{
    XtService *s=NULL;
    xiaotai_cloud_service_session_options opts={.bind_budget_ms=10000,.cleanup_margin_ms=100,.http_ms=5000};
    assert(strlen(url)<sizeof(opts.builtin_url));
    strcpy(opts.builtin_url,url);
    assert(!xt_service_session_create(&opts,&s));
    assert(test_call_reject(s,"r2")==XIAOTAI_ERR_INVALID_STATE);
    xiaotai_cloud_service_login_fields fields={.identity={"test-device","fixture-key"},
        .fingerprint="02:00:00:00:00:01"};
    assert(!xt_service_session_login(s,&fields,5000));
    xiaotai_cloud_service_profile_fields p={.version="1.2.3-rc.92",.chip="测试",.board="a\"b",.hw_rev="R1"};
    assert(!test_profile(s,&p));
    strcpy(p.version,"1.2.3-dev");
    assert(!test_profile(s,&p));
    strcpy(p.version,"1.2.3-rc.01");
    assert(test_profile(s,&p)==XIAOTAI_ERR_INVALID_ARG);
    strcpy(p.version,"1.2.3");
    strcpy(p.chip,"\xED\xA0\x80");
    assert(test_profile(s,&p)==XIAOTAI_ERR_INVALID_ARG);
    memset(p.chip,'q',sizeof(p.chip));
    assert(test_profile(s,&p)==XIAOTAI_ERR_INVALID_SIZE);
    assert(test_room_join(s,"1234a6","0042")==XIAOTAI_ERR_INVALID_ARG);
    assert(test_room_join(s,"1234567","0042")==XIAOTAI_ERR_INVALID_SIZE);
    assert(test_room_create(s,"777")==XIAOTAI_ERR_INVALID_ARG);
    assert(test_room_join(s,"000123","12a4")==XIAOTAI_ERR_INVALID_ARG);
    char body[128];
    size_t n=0;
    xiaotai_api_call_t call={.op=XIAOTAI_API_CALL_CREATE,.password=""};
    /* The blocking service still requires a password by default. */
    assert(xiaotai_api_call_encode(&call,body,sizeof(body),&n)==XIAOTAI_ERR_INVALID_ARG && !n);
    call.password=NULL;
    assert(xiaotai_api_call_encode(&call,body,sizeof(body),&n)==XIAOTAI_ERR_INVALID_ARG && !n);
    assert(!test_room_create(s,"0042"));
    assert(!test_room_join(s,"123456","0042"));
    xiaotai_cloud_service_link current={.session_id="11111111111111111111111111111111"};
    assert(!test_room_assignment(s,&current.room));
    assert(current.room.assigned && !strcmp(current.room.id,"r1") && current.room.version==3 &&
        !strcmp(current.room.code,"123456"));
    xiaotai_cloud_service_access access={.heartbeat_s=88};
    current.session_id[31]='G';
    assert(test_room_connect(s,&current,&access)==XIAOTAI_ERR_INVALID_ARG);
    assert(!access.ref.opaque[0] && !access.heartbeat_s);
    current.session_id[31]='1';
    assert(!test_room_connect(s,&current,&access));
    assert(access.ref.opaque[1] && access.heartbeat_s==1);
    assert(!test_room_presence(s,&current,XIAOTAI_CLOUD_SERVICE_JOINED));
    xiaotai_delay_ms(1600);
    assert(!test_room_presence(s,&current,XIAOTAI_CLOUD_SERVICE_LEFT));
    XtTransportSecret auth;
    assert(xt_access_take(0,access.ref,XT_W_ROOM,"r1",&auth));
    assert(!test_room_leave(s,&current.room));
    char room[64]="old";
    assert(test_call_request(s,"d2",false,room,2)==XIAOTAI_ERR_INVALID_SIZE);
    assert(!room[0]);
    char long_peer[66];
    memset(long_peer,'x',65);
    long_peer[65]=0;
    assert(test_call_info(s,long_peer,"r2",&access)==XIAOTAI_ERR_INVALID_SIZE);
    assert(!access.ref.opaque[0] && !access.heartbeat_s);
    assert(!test_call_request(s,"d2",false,room,sizeof(room)));
    assert(!strcmp(room,"r2"));
    assert(!test_call_info(s,"d2",room,&access) && !access.heartbeat_s);
    assert(access.ref.opaque[1]);
    assert(!test_call_hangup(s,room));
    assert(xt_access_take(0,access.ref,XT_W_CALL,"r2",&auth));

    xt_worker_t *worker=NULL;
    assert(!xt_worker_start(&worker,reject_worker,s,512*1024,XT_WORKER_NORMAL));
    wait_for_request(marker);
    assert(xt_service_online_stop(s)==XIAOTAI_ERR_BUSY);
    assert(test_call_reject(s,"r2")==XIAOTAI_ERR_BUSY);
    assert(xt_service_session_login(s,&fields,5000)==XIAOTAI_ERR_BUSY);
    assert(xt_service_bind_close(s)==XIAOTAI_ERR_BUSY);
    assert(!test_call_cancel(s,"r2")); /* releases the slow, parallel reply */
    xt_worker_join(&worker);
    assert(!test_call_reject(s,"r2"));
    assert(!xt_service_session_destroy(&s) && !s);
}
int main(int argc,char **argv)
{
    assert(argc==4);
    const char *daemon="system";
    assert(!xiaotai_clock_init(&(xiaotai_clock_config_t){.servers=&daemon,.server_count=1,.trust_kept_time=true}));
    assert(xiaotai_clock_synced());
    XtCloudConfig c={.discovery_url=argv[1],.chip="fixture",.board="mock",.version="1.2.3"};
    assert(!xt_cloud_start(&c));
    job.epoch=1;
    strcpy(job.fingerprint,"02:00:00:00:00:01");
    execute(XT_C_BIND);
    assert(!strcmp(event.binding,"654321"));
    expect(XT_C_ONLINE);
    expect(XT_C_GRANT);
    xiaotai_cloud_service_identity copy={0};
    XtGrantLease lease={.epoch=job.epoch,.ref=event.grant};
    XtGrantLease stale=lease;
    ++stale.epoch;
    assert(xt_cloud_grant_take(&stale)==XIAOTAI_ERR_INVALID_STATE);
    int64_t end=xiaotai_time_us()+500000;
    int taken;
    while ((taken=xt_cloud_grant_take(&lease))==XIAOTAI_ERR_BUSY && xiaotai_time_us()<end)
        xiaotai_delay_ms(2);
    assert(!taken && xt_cloud_grant_take(&lease)==XIAOTAI_ERR_INVALID_STATE);
    xiaotai_cloud_service_bind_reason reason;
    assert(!xt_cloud_grant_check(&lease,&reason) && !reason);
    assert(xt_cloud_grant_read(&stale,&copy)==XIAOTAI_ERR_INVALID_STATE && !copy.device_id[0]);
    assert(!xt_cloud_grant_read(&lease,&copy));
    assert(!strcmp(copy.device_id,"test-device") && !strcmp(copy.device_key,"fixture-key"));
    strcpy(job.device,copy.device_id);
    strcpy(job.key,copy.device_key);
    xt_service_identity_clear(&copy);
    assert(!xt_cloud_grant_deliver(&lease,NULL,5000,&event.delivery,&reason));
    assert(event.delivery==XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED && !reason);
    assert(xt_cloud_grant_deliver(&lease,NULL,5000,&event.delivery,&reason)==XIAOTAI_ERR_INVALID_STATE);
    xt_cloud_grant_return(&lease);
    assert(xt_cloud_grant_read(&lease,&copy)==XIAOTAI_ERR_INVALID_STATE && !copy.device_key[0]);
    assert(xt_cloud_grant_take(&lease)==XIAOTAI_ERR_INVALID_STATE);
    ++job.epoch;
    execute(XT_C_LOGIN);
    XtTransportSecret auth;
    assert(!xt_access_take(job.epoch,event.access.ref,XT_W_NONE,"",&auth));
    assert(!strncmp(auth.endpoint,"https://",8) && !strcmp(auth.identity.device_id,"test-device"));
    xt_secret_clear(&auth);
    expect(XT_C_ONLINE);
    sound();
    execute(XT_C_PROFILE);
    execute(XT_C_CONTACTS);
    assert(event.count==16);
    strcpy(job.contact_query,"Kitchen");
    execute(XT_C_CONTACTS);
    assert(event.count==1 && !strcmp(event.people[0].id,"d2") && event.people[0].online);
    strcpy(job.contact_query,"nobody");
    execute(XT_C_WX_CONTACTS);
    assert(!event.count);
    job.contact_query[0]=0;
    execute(XT_C_WX_CONTACTS);
    assert(event.count==1);
    job.person=event.people[0];
    execute(XT_C_DIAL_WX);
    assert(!strcmp(event.invite.call,"pending-1"));
    job.video=true;
    execute(XT_C_DIAL_WX);
    assert(!strcmp(event.invite.call,"pending-video"));
    job.video=false;
    execute(XT_C_AI);
    assert(!xt_access_take(job.epoch,event.access.ref,XT_W_AI,"",&auth));
    assert(!strcmp(auth.peer,"peer") && auth.token[0]);
    xt_secret_clear(&auth);
    /* Open rooms use an explicit empty string. Preserve leading zeroes. */
    execute(XT_C_CREATE);
    strcpy(job.code,"000123");
    execute(XT_C_JOIN);
    execute(XT_C_ASSIGNMENT);
    assert(event.assigned && event.version==3);
    strcpy(job.room,event.room);
    job.version=3;
    strcpy(job.session,"22222222222222222222222222222222");
    execute(XT_C_ROOM_TOKEN);
    assert(!xt_access_take(job.epoch,event.access.ref,XT_W_ROOM,job.room,&auth));
    assert(auth.token[0]);
    xt_secret_clear(&auth);
    job.presence=XIAOTAI_CLOUD_SERVICE_JOINED;
    execute(XT_C_PRESENCE);
    expect(XT_C_PRESENCE); /* renewal by the service, without a second submission */
    assert(event.serial==job.serial);
    job.presence=XIAOTAI_CLOUD_SERVICE_LEFT;
    execute(XT_C_PRESENCE);
    execute(XT_C_LEAVE);
    assert(event.version==4 && !event.assigned);
    strcpy(job.person.id,"d2");
    execute(XT_C_CALL);
    assert(!strcmp(event.room,"r2"));
    strcpy(job.room,event.room);
    execute(XT_C_ANSWER);
    assert(!xt_access_take(job.epoch,event.access.ref,XT_W_CALL,job.room,&auth));
    assert(auth.token[0]);
    xt_secret_clear(&auth);
    execute(XT_C_HANGUP);
    /* A held ordinary HTTP job must not hold up a simultaneous decline. */
    XtCloudJob slow={.op=XT_C_CALL,.epoch=job.epoch,.serial=++job.serial,.person={.id="hold"}};
    XtCloudJob decline={.op=XT_C_REJECT,.epoch=job.epoch,.serial=++job.serial,.room="wake"};
    assert(!xt_cloud_submit(&slow));
    wait_for_request(argv[2]);
    assert(!xt_cloud_submit(&decline));
    bool dialed=false,declined=false;
    int64_t deadline=xiaotai_time_us()+4000000;
    while (!dialed || !declined) {
        if (xt_cloud_next(&event)) {
            assert(!event.error && event.epoch==job.epoch);
            if (event.serial==slow.serial) {
                assert(event.type==XT_C_CALL && !strcmp(event.room,"r2"));
                dialed=true;
            } else {
                assert(event.serial==decline.serial && event.type==XT_C_REJECT);
                declined=true;
            }
        }
        assert(xiaotai_time_us()<deadline);
        xiaotai_delay_ms(5);
    }
    execute(XT_C_RECOVER);
    assert(!event.invite.room[0]);
    ++job.epoch;
    execute(XT_C_LOGOUT);
    xt_cloud_stop();
    direct(argv[1],argv[3]);
    puts("cloud: discovery, binding, durable ACK, login, both contact channels, AI, call, room and recognition passed");
}
