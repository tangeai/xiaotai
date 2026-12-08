#include "xiaotai_script_engine.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>

#define TAG "script-fixture"
#define ESP_LOGW(tag, ...) ((void)(tag))

enum { SCRIPT_LOADER_ACTIVE, SCRIPT_FRAME_READY, SCRIPT_FRAME_QUEUED };
enum { ESP_OK, ESP_ERR_INVALID_STATE };
typedef int esp_err_t;
typedef script_frame_scope_t starter_aquarium_script_scope_t;
typedef lua_app_frame_t app_frame_t;
typedef struct {
    script_frame_scope_t scope;
    lua_app_input_t input;
    bool render_only,has_touch;
    script_host_touch_t touch;
    uint64_t queued,deadline;
    unsigned cpu_remaining;
    int32_t words[4];
} script_frame_job_t;
static script_frame_job_t s_frame_job;
static script_host_input_queue_t s_touch_queue;
static unsigned s_wall_drops,s_checkpoint_visual_misses,s_front,s_steps,s_wall_streak;
static unsigned s_route,s_script_entry=4,s_frame_sequence=10,s_max_step_us;
static const struct { uint32_t generation; } s_cached[]={{6}};
static struct { lua_app_result_t result; script_frame_scope_t scope; script_frame_timing_t timing; } s_frame_result;
static struct { unsigned publish_max_us; } s_frame_profile;
static script_checkpoint_pending_t s_checkpoint_input;
static lua_app_checkpoint_t s_checkpoint_proposal,s_checkpoint_scene={.version=1,.words={90}};
static lua_app_input_t s_input;
static app_frame_t s_frames[2],s_prepared_frame;
static int32_t s_words[4]={1,90,0,0};
static bool s_script_paused,s_has_frame=true;
static atomic_uint s_loader;
static uint64_t s_next_send_us;
enum { SCRIPT_SEND_US=200000 };
static const struct { char id[6]; } s_program={{'a','q','u','a','r','m'}};
static lua_app_request_t s_last_consent;
static uint32_t s_dispatched_invite;
static const unsigned session=7;
static uint64_t clock_age=1000;
static unsigned stopped,saved,offered,invalidated;
static uint64_t now_us(void *unused) { (void)unused;return clock_age; }
static struct status { uint32_t session_generation; } starter_runtime_status_snapshot(void)
{
    return (struct status){session};
}
static bool frame_scope_current(void) { return true; }
static bool frame_layout_current(void) { return true; }
static bool frame_effects_current(void) { return clock_age<s_frame_job.deadline; }
static void checkpoint(uint64_t now,bool leaving) { (void)now;(void)leaving;++saved; }
static void invalidate_frame_diff(const app_frame_t *old,const app_frame_t *next)
{
    assert(old!=next);
    ++invalidated;
}
static void sample_complete_frame(uint64_t now) { (void)now; }
static void report_ready_switches(bool failed) { (void)failed; }
static void trace_frame_stage(const char *reason,unsigned stage) { (void)reason;(void)stage; }
static void trace_steady_cost(bool failed) { (void)failed; }
static void notify_steady_worker(void) { atomic_store(&s_loader,SCRIPT_FRAME_QUEUED); }
static bool stop_steady_frame(const char *reason) { (void)reason;++stopped;return false; }
static bool hold_steady_frame(const char *reason)
{
    if (++s_wall_streak>SCRIPT_FRAME_HOLD_LIMIT) return stop_steady_frame(reason);
    atomic_store(&s_loader,SCRIPT_LOADER_ACTIVE);
    return true;
}
static esp_err_t offer(const char id[6],int32_t message,starter_aquarium_script_scope_t scope,uint64_t deadline)
{
    (void)id;(void)message;(void)scope;(void)deadline;assert(false);return ESP_OK;
}
static esp_err_t control_until(const lua_app_request_t *request,starter_aquarium_script_scope_t scope,uint64_t deadline)
{
    assert(request->ticket==22 && scope.sequence==s_frame_sequence && clock_age<deadline);
    ++offered;
    return ESP_OK;
}
static const struct {
    esp_err_t (*offer)(const char *,int32_t,starter_aquarium_script_scope_t,uint64_t);
    esp_err_t (*control_until)(const lua_app_request_t *,starter_aquarium_script_scope_t,uint64_t);
} channel={offer,control_until},*s_channel=&channel;

static uint32_t s_checkpoint_first_sequence=1;
#include "ui-production.inc"

int main(void)
{
    script_host_touch_t touch={.kind=SCRIPT_TOUCH_UP,.id=2,.x=150,.y=75,.click=true};
    assert(script_host_push_touch(&s_touch_queue,touch));
    s_frame_job=(script_frame_job_t){.scope={10,4,6,7},.queued=900,.deadline=150900,.has_touch=true,.touch=touch,
        .input={.intent=LUA_APP_UNMUTE,.authorized=true,.session=7,.consent=7}};
    s_input=s_frame_job.input;
    s_frame_result.scope=s_frame_job.scope;
    assert(script_checkpoint_offer(&s_checkpoint_input,s_frame_job.scope,&s_input,s_frame_job.deadline));
    s_frame_result.result=LUA_APP_EXPIRED;
    clock_age=s_frame_job.deadline+1;
    assert(receive_checkpoint_frame(clock_age));
    assert(s_touch_queue.count==1 && s_input.intent && !offered && !saved && !s_steps);
    assert(s_checkpoint_scene.words[0]==90);
    cancel_expired_checkpoint_input(clock_age);
    assert(!s_touch_queue.count && !s_input.intent && !offered && !saved);
    assert(script_checkpoint_retire(&s_checkpoint_input,clock_age));
    assert(script_host_push_touch(&s_touch_queue,touch));
    s_input=s_frame_job.input; /* A distinct gesture after the cancellation. */

    ++s_frame_sequence;
    ++s_frame_job.scope.sequence;
    s_frame_result.scope=s_frame_job.scope;
    s_frame_job.queued=clock_age;
    s_frame_job.deadline=clock_age+SCRIPT_PUBLISH_US;
    assert(script_checkpoint_offer(&s_checkpoint_input,s_frame_job.scope,&s_input,s_frame_job.deadline));
    s_frame_result.result=LUA_APP_OK;
    s_frame_result.timing.has_cpu=true;
    s_frame_result.timing.cpu_us=1165;
    s_checkpoint_proposal=(lua_app_checkpoint_t){.version=1,.words={91}};
    s_prepared_frame=(app_frame_t){.state={2,91,0,0},.request={LUA_APP_UNMUTE,7,22}};
    assert(receive_checkpoint_frame(clock_age));
    assert(!s_touch_queue.count && !s_input.intent && offered==1 && saved==1 && !s_steps);
    assert(s_input.receipt_status==SCRIPT_HOST_SUBMITTED);
    assert(s_checkpoint_scene.words[0]==91 && s_frame_job.cpu_remaining==4835);
    assert(s_frame_job.render_only && atomic_load(&s_loader)==SCRIPT_FRAME_QUEUED);

    s_prepared_frame=(app_frame_t){.count=1};
    assert(receive_checkpoint_frame(++clock_age));
    assert(s_steps==1 && invalidated==1 && offered==1 && saved==1);
    assert(s_checkpoint_input.phase==SCRIPT_CHECKPOINT_AWAITING_RECEIPT);
    assert(!script_checkpoint_receipt(&s_checkpoint_input,(script_frame_scope_t){11,3,6,7},
                                      SCRIPT_CHECKPOINT_RTC,22,true));
    s_checkpoint_first_sequence=12; /* The old frame is canceled by suspend/remount. */
    assert(receive_checkpoint_frame(++clock_age));
    assert(s_steps==1 && offered==1 && invalidated==1 && !stopped);
    puts("production UI receive: late business explicitly cancels input, valid commit consumes once, stale render cannot publish");
}
