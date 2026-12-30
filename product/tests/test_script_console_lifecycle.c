/* Host replay of production console, switch, upload and rollback functions.
 * The generation queue, flash slots and scheduler edges are modeled here. */
#include "xiaotai_script_engine.h"
#include "starter_script_profile.h"

#include <assert.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONFIG_STARTER_DUAL_SCRIPT_APP 1
#define CONFIG_STARTER_LUA_APP 1
#define CONFIG_STARTER_AQUARIUM 1
#define SCRIPT_NAMESPACE "scriptdual"
#define EXT_RAM_BSS_ATTR
#define APP_PACKAGE_MAX LUA_APP_PACKAGE_MAX
#define ESP_LOGI(tag, ...) ((void)0)
#define ESP_LOGE(tag, ...) ((void)0)
#define ESP_LOGW(tag, ...) ((void)0)

enum {
    ESP_OK, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_CRC,
    ESP_ERR_TIMEOUT, ESP_ERR_NVS_NOT_FOUND, ESP_ERR_NOT_SUPPORTED, ESP_ERR_NO_MEM, pdTRUE=1, NVS_READONLY=0, SHA2_256=0,
    SCRIPT_LOADER_IDLE=0, STARTER_RUNTIME_WAITING=0, XAP_ID_SIZE=6,
    XAP_SAVE_WORDS=LUA_APP_SAVE_WORDS, SCRIPT_SAVE_US=5000000,
};
typedef int esp_err_t;
typedef int nvs_handle_t;
typedef esp_err_t (*starter_script_save_seed_t)(const char *, int32_t *);
typedef enum { SCRIPT_LOCAL, SCRIPT_COMPANION, SCRIPT_ROUTES } starter_script_route_t;
typedef enum { PAGE_HOME, PAGE_AQUARIUM } product_page_t;
typedef enum { SCRIPT_UI_NATIVE, SCRIPT_UI_COMPANION, SCRIPT_UI_AQUARIUM, SCRIPT_UI_METRICS } script_ui_action_t;
typedef struct {
    int64_t submitted_us;
    uint32_t generation, page_epoch, session_generation;
    script_ui_action_t action;
} script_ui_request_t;
typedef struct { bool script; script_ui_request_t request; } product_ui_event_t;
typedef struct { int state; uint32_t session_generation; } starter_runtime_status_t;
typedef lua_app_package_t app_package_t;
typedef lua_app_input_t app_input_t;
typedef lua_app_frame_t app_frame_t;
typedef struct {int x1,y1,x2,y2;} lv_area_t;
typedef int lv_disp_t;
typedef product_page_t lv_obj_t;
typedef struct lv_timer_t {
    void (*callback)(struct lv_timer_t *);
    bool paused;
} lv_timer_t;
static lv_timer_t handoff_timer;
static lv_timer_t *lv_timer_create(void (*callback)(lv_timer_t *),unsigned period,void *data)
{
    assert(!data && period==10);
    handoff_timer=(lv_timer_t){.callback=callback};
    return &handoff_timer;
}
static void lv_timer_reset(lv_timer_t *timer) {assert(timer==&handoff_timer);}
static void lv_timer_resume(lv_timer_t *timer) {timer->paused=false;}
static void lv_timer_pause(lv_timer_t *timer) {timer->paused=true;}

typedef struct {
    bool (*receive)(const char *,int32_t *);
    void (*send)(const char *,int32_t);
    esp_err_t (*control)(const lua_app_request_t *);
    void (*session)(lua_app_input_t *);
    bool (*current)(const lua_app_input_t *);
} starter_script_channel_t;
typedef struct { script_engine_t engine; } active_app_t;
typedef struct {
    uint32_t generation;
    uint16_t size;
    uint8_t digest[32], bytes[APP_PACKAGE_MAX];
} script_record_t;
typedef struct { char id[XAP_ID_SIZE]; int32_t words[XAP_SAVE_WORDS]; } script_save_t;

static const char *const package_keys[SCRIPT_ROUTES][2]={
    {"local0","local1"}, {"companion0","companion1"}
};
static script_record_t s_cached[SCRIPT_ROUTES], s_upload, fixture[3], slots[2];
static const uint8_t *aquarium_default_start,*aquarium_default_end;
static char rom_source[LUA_APP_SOURCE_MAX];
static size_t rom_source_size;
static uint8_t generic_bytes[APP_PACKAGE_MAX+1];
static lua_app_package_t generic_program;
static size_t generic_size;
static uint8_t generic_digest[32];
static script_load_stats_t s_last_load;
static bool decode_hex(const char *text,uint8_t *bytes,size_t size);
enum { SCRIPT_DETAIL_SPARSE, SCRIPT_DETAIL_ALL, SCRIPT_DETAIL_OFF };
static atomic_uint s_frame_detail;
static size_t slot_size[2];
static uint32_t s_max_generation[SCRIPT_ROUTES];
static unsigned s_slot[SCRIPT_ROUTES], queued, writes, boots;
static bool s_ready=true, s_upload_open, s_rollback_upload;
static bool s_active_rom_entry, s_companion_enabled, busy, s_has_frame, s_loading;
static bool s_visual_deferred_last;
static uint32_t s_rejected_generation[SCRIPT_ROUTES];
static app_package_t s_program;
static active_app_t s_vm;
static uint32_t s_steps, s_failures, s_max_step_us, s_max_attempt_us, s_wall_drops, s_wall_streak;
static struct {uint32_t samples, missing, cpu_max_us, draw_max_us, frame_max_us;
    uint32_t queue_max_us,ready_max_us,receive_max_us,publish_max_us,above_target,detail_frames;
    uint32_t binding_max_us,gc_max_us,template_max_us,template_builds;
    uint32_t visual_deferrals;
    size_t memory,peak;} s_frame_profile;
static void release_canvas(void);
static atomic_uint s_loader;
static starter_script_route_t s_upload_route, s_route=SCRIPT_COMPANION;
static void *s_canvas,*s_voice_queue=&s_ready,*stack_top;
static void *s_script_task=&s_canvas,*s_loader_task=&s_loader;
static unsigned loader_notices,controls,sends,s_generation,scope_change_after;
static product_page_t s_page=PAGE_HOME;
static uint64_t clock_us;
static const script_load_stats_t *opening;
static unsigned compile_wall, compile_cpu, compile_offset;
static bool compile_delay_added;
static unsigned unpack_wall, unpack_calls;
bool fixture_real_unpack(const lua_app_package_t *package,char *dest,size_t size);
bool script_host_unpack(const lua_app_package_t *package,char *dest,size_t size)
{
    ++unpack_calls;
    const bool valid=fixture_real_unpack(package,dest,size);
    clock_us+=unpack_wall;
    return valid;
}
static uint64_t missing_probe(void *unused) {(void)unused;return SCRIPT_CPU_UNAVAILABLE;}
static int32_t words[LUA_APP_SAVE_WORDS];
static script_save_t s_saved[SCRIPT_ROUTES], stored_save;
static uint64_t s_next_save_us[SCRIPT_ROUTES];
typedef struct { unsigned char bytes[128]; size_t size; bool full; } queue_fixture_t;
static queue_fixture_t save_writes[SCRIPT_ROUTES],save_reads,save_replies;
static void *s_save_queue[SCRIPT_ROUTES]={&save_writes[0],&save_writes[1]}, *s_save_task=&stored_save;
typedef void *QueueHandle_t;
static unsigned saves,reads,save_notices;
static bool psram_stack,fail_read,fail_write,truncate_read,fail_package_write;
static bool esp_ptr_internal(const void *data) {return data==&s_upload;}
static bool esp_task_stack_is_sane_cache_disabled(void) {return !psram_stack;}
static const char *esp_err_to_name(esp_err_t code) {(void)code;return "fixture";}
static void xQueueOverwrite(void *handle,const void *value)
{
    queue_fixture_t *queue=handle;
    assert(queue->size && queue->size<=sizeof(queue->bytes));
    memcpy(queue->bytes,value,queue->size);
    queue->full=true;
}
static int xQueueReceive(void *handle,void *value,unsigned delay)
{
    queue_fixture_t *queue=handle;
    assert(!delay);
    if (!queue->full) return 0;
    memcpy(value,queue->bytes,queue->size);
    queue->full=false;
    return pdTRUE;
}
static int xQueueSendToFront(void *handle,const void *value,unsigned delay)
{
    queue_fixture_t *queue=handle;
    assert(!delay);
    if (queue->full) return 0;
    xQueueOverwrite(handle,value);
    return pdTRUE;
}
static void xTaskNotifyGive(void *task)
{
    if (task==s_loader_task) {++loader_notices;return;}
    assert(task==s_save_task);
    ++save_notices;
}
static _Alignas(16) uint8_t heap[LUA_APP_MEMORY_MAX];
static size_t rom_size;
static product_ui_event_t queue[2];
static int64_t esp_timer_get_time(void) {return (int64_t)clock_us;}
static void (*at_fixture_clock)(void);
static bool admission_masked;
typedef unsigned UBaseType_t;
static UBaseType_t portSET_INTERRUPT_MASK_FROM_ISR(void)
{
    assert(!admission_masked);
    admission_masked=true;
    return 0;
}
static void portCLEAR_INTERRUPT_MASK_FROM_ISR(UBaseType_t mask)
{
    assert(admission_masked && mask==0);
    admission_masked=false;
}
static uint64_t now_us(void *unused)
{
    (void)unused;
    if (at_fixture_clock) at_fixture_clock();
    if (opening && opening->phase==SCRIPT_LOAD_COMPILE && !opening->rom_source_reused && !compile_delay_added) {
        clock_us+=compile_wall;
        compile_delay_added=true;
    }
    return ++clock_us;
}

static uint64_t compile_probe(void *unused)
{
    (void)unused;
    return compile_offset+(compile_delay_added?compile_cpu:0);
}
static bool starter_product_script_ready(void) {return true;}
static starter_runtime_status_t starter_runtime_status_snapshot(void)
{
    if (scope_change_after && --scope_change_after==0) ++s_generation;
    return (starter_runtime_status_t){.state=STARTER_RUNTIME_WAITING,.session_generation=s_generation};
}
static int xQueueSend(void *handle,const product_ui_event_t *event,unsigned wait)
{
    assert(handle==s_voice_queue && !wait && event->script && queued<2);
    queue[queued++]=*event;
    return pdTRUE;
}
static void starter_script_companion_enabled(bool mode)
{
    assert(!busy);
    s_companion_enabled=mode;
    if (!mode) release_canvas();
}
static unsigned injected_work_wall,injected_work_cpu,cpu_probes;
static bool observe_empty_fixture;
static unsigned esp_cpu_get_core_id(void) {return 1;}
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
static unsigned esp_clk_cpu_freq(void) {return 240000000;}
esp_err_t starter_script_compare(const char *mode,unsigned seconds);
esp_err_t starter_script_compare_dump(unsigned offset);
#endif
static void (*before_worker_profile)(void);
static void (*before_first_worker_probe)(void);
static void (*in_worker_probe)(void);
static void (*after_worker_profile)(void);
void starter_script_profile_trace_prime(void) {}
void starter_script_profile_trace_start(void) {}
starter_script_switch_trace_t starter_script_profile_trace_snapshot(void)
    {return (starter_script_switch_trace_t){0};}
const char *starter_script_profile_task_label(uintptr_t handle)
    {(void)handle;return "unknown";}

bool starter_script_profile_begin(void)
{
    if (before_worker_profile) before_worker_profile();
    cpu_probes=0;
    return injected_work_wall!=0 || observe_empty_fixture;
}
uint64_t starter_script_profile_us(void *unused)
{
    (void)unused;
    if (!cpu_probes && before_first_worker_probe) before_first_worker_probe();
    if (in_worker_probe && cpu_probes) in_worker_probe();
    if (cpu_probes++) return injected_work_cpu;
    clock_us+=injected_work_wall;
    return 0;
}
starter_script_profile_report_t starter_script_profile_report(void)
    {return (starter_script_profile_report_t){.residency_us=injected_work_cpu};}
void starter_script_profile_end(void)
{
    if (after_worker_profile) after_worker_profile();
    injected_work_wall=injected_work_cpu=0;
}
static size_t app_used(active_app_t *app) {return script_engine_used(&app->engine);}
static unsigned app_peak(active_app_t *app) {return script_engine_peak(&app->engine);}
static void close_app(active_app_t *app) {script_engine_close(&app->engine);}
static bool service_package_trial(void);
static bool expire_trial,expire_running_trial;
static void vTaskDelay(unsigned ticks)
{
    assert(ticks==1 && !psram_stack);
    if (expire_trial) {
        clock_us+=600000;
        return;
    }
    psram_stack=true;
    assert(service_package_trial());
    psram_stack=false;
}
static lua_app_result_t open_app(active_app_t *app,const app_package_t *package)
{
    assert(psram_stack);
    if (expire_running_trial) clock_us+=600000;
    if (!package->builtin_bytecode && !app->engine.compile_cpu_us)
        app->engine.compile_cpu_us=SCRIPT_PACKAGE_COMPILE_US;
    if (compile_wall) {
        opening=&app->engine.load;
        compile_delay_added=false;
        app->engine.probe_cpu=compile_probe;
    }
    if (unpack_wall) app->engine.probe_cpu=missing_probe;
    lua_app_result_t status=script_engine_open(&app->engine,package,now_us,NULL,heap,stack_top);
    opening=NULL;
    if (unpack_wall) app->engine.probe_cpu=NULL;
    if (compile_wall) {
        if (compile_delay_added) compile_offset+=compile_cpu;
        compile_wall=compile_cpu=0;
        app->engine.probe_cpu=NULL;
    }
    return status;
}
static bool load_default_package(script_record_t *record) {*record=fixture[2];return true;}
static bool quarantined(const script_record_t *record) {(void)record;return false;}
static void esp_sha(int type,const uint8_t *data,size_t length,uint8_t *result)
{
    assert(type==SHA2_256);
    /* Exact-byte oracle from the Python SHA-256 of the source packages. */
    memset(result,0,32);
    if (length==rom_source_size && !memcmp(data,rom_source,length)) {
        assert(decode_hex(XIAOTAI_AQUARIUM_SOURCE_SHA256,result,32));
        return;
    }
    if (length==generic_size && !memcmp(data,generic_bytes,length)) {
        memcpy(result,generic_digest,32);
        return;
    }
    for (unsigned i=0;i<3;++i)
        if (length==fixture[i].size && !memcmp(data,fixture[i].bytes,length))
            memcpy(result,fixture[i].digest,32);
}
static unsigned slot_index(const char *key)
{
    assert(!strcmp(key,"companion0") || !strcmp(key,"companion1"));
    return key[9]-'0';
}
static esp_err_t nvs_open(const char *name,int access,nvs_handle_t *handle)
{
    assert(!psram_stack && "NVS access on the LVGL or VM PSRAM stack");
    assert(!strcmp(name,SCRIPT_NAMESPACE) && access==NVS_READONLY);
    *handle=1;
    return ESP_OK;
}
static void nvs_close(nvs_handle_t handle) {assert(handle==1);}
static esp_err_t nvs_find_key(nvs_handle_t handle,const char *key,void *type)
{
    assert(!"this fixture has no initial-save callback");
    return ESP_ERR_NVS_NOT_FOUND;
}
static bool config_store_write_begin(void) {return true;}
static void config_store_write_end(void) {}
static esp_err_t nvs_get_blob(nvs_handle_t handle,const char *key,void *out,size_t *size)
{
    assert(handle==1);
    if (!strcmp(key,"s_aquarm")) {
        ++reads;
        if (fail_read) return ESP_ERR_TIMEOUT;
        if (!stored_save.id[0]) return ESP_ERR_NVS_NOT_FOUND;
        assert(*size>=sizeof(stored_save));
        *size=sizeof(stored_save)-(truncate_read?1:0);
        memcpy(out,&stored_save,*size);
        return ESP_OK;
    }
    unsigned slot=slot_index(key);
    if (!slot_size[slot]) return ESP_ERR_NVS_NOT_FOUND;
    assert(*size>=slot_size[slot]);
    *size=slot_size[slot];
    memcpy(out,&slots[slot],*size);
    return ESP_OK;
}
bool starter_script_available(starter_script_route_t route);
static esp_err_t store(const char *key,const void *data,size_t size)
{
    assert(!psram_stack && "flash write on a PSRAM stack");
    if (!strcmp(key,"s_aquarm")) {
        assert(size==sizeof(stored_save));
        if (fail_write) return ESP_ERR_TIMEOUT;
        memcpy(&stored_save,data,size);
        ++saves;
        return ESP_OK;
    }
    assert(!starter_script_available(SCRIPT_COMPANION));
    if (fail_package_write) return ESP_ERR_TIMEOUT;
    unsigned slot=slot_index(key);
    assert(size<=sizeof(slots[slot]));
    memcpy(&slots[slot],data,size);
    slot_size[slot]=size;
    ++writes;
    return ESP_OK;
}
static int request_result(const char *name,esp_err_t result)
    {assert(!strcmp(name,"script-app"));return result;}
enum { SCRIPT_WALL_MISS_LIMIT=3 };
static lua_app_frame_t s_frames[2],s_prepared_frame;
static lua_app_input_t s_input;
static unsigned s_front,s_script_entry;
static atomic_bool s_exit_requested;
static uint32_t s_startup_touch_epoch;
static uint8_t aquarium_builtin_start[LUA_APP_SOURCE_MAX];
static const uint8_t *aquarium_builtin_end;
#include "script_startup_mailbox.inc"
static bool s_pause_pending,s_script_paused,s_script_fault,s_touch_overflow;
static uint64_t s_started_us,s_last_step_us,s_next_send_us;
static size_t s_worker_memory,s_worker_peak;
static script_host_pointer_t s_pointer;
static script_host_input_queue_t s_touch_queue;
static lua_app_request_t s_last_consent;
static uint32_t s_dispatched_invite,s_pending_approval;
static const starter_script_channel_t *s_channel;
enum {SCRIPT_LOADER_QUEUED=1,SCRIPT_LOADER_READY,SCRIPT_LOADER_ACTIVE,SCRIPT_FRAME_QUEUED,SCRIPT_FRAME_CLAIMED,SCRIPT_FRAME_RUNNING,SCRIPT_FRAME_REVOKED,SCRIPT_FRAME_READY,
      SCRIPT_LOADER_CANCELED,SCRIPT_MIN_UPDATE_US=30000,SCRIPT_SEND_US=80000};
#define s_words words
#include "script_steady_mailbox.inc"
typedef struct {
    uint32_t generation, audio_played, audio_dropped, audio_write_failed;
    uint32_t call_dma_gap_count, call_dma_gap_us;
} starter_media_status_t;
static starter_media_status_t media;
typedef struct { bool locked; } portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED {false}
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
static void portENTER_CRITICAL(portMUX_TYPE *mux) {assert(!mux->locked); mux->locked=true;}
static void portEXIT_CRITICAL(portMUX_TYPE *mux) {assert(mux->locked); mux->locked=false;}
static size_t heap_caps_get_free_size(unsigned caps) {return caps;}
static size_t heap_caps_get_largest_free_block(unsigned caps) {return caps;}
static size_t heap_caps_get_minimum_free_size(unsigned caps) {return caps;}
static uint32_t esp_random(void) {return boots;}
static char reply[2048];
static int capture(const char *format, ...)
{
    va_list args;
    va_start(args,format);
    const size_t size=strlen(reply);
    const int n=vsnprintf(reply+size,sizeof(reply)-size,format,args);
    va_end(args);
    assert(n>=0 && size+(size_t)n<sizeof(reply));
    return n;
}
#define printf capture
typedef struct starter_script_observation starter_script_observation_t;
starter_script_observation_t starter_script_observe(void);
void starter_script_print_observation(const starter_script_observation_t *sample);
static esp_err_t product_open_aquarium_ui(void);
static void render_page(void);

#include "script_console_production.inc"
#undef printf

static bool defer_worker_close;
static unsigned worker_closes;
static void close_worker_vm(void)
{
    assert(defer_worker_close && atomic_load(&s_loader)==SCRIPT_LOADER_CANCELED);
    ++worker_closes;
    close_app(&s_vm);
    atomic_store(&s_loader,SCRIPT_LOADER_IDLE);
}
static unsigned starter_runtime_take_script_key(void) {return 0;}
static void reject_package(unsigned route,lua_app_result_t reason)
{
    assert(reason==LUA_APP_CPU_TIME);
    s_rejected_generation[route]=s_cached[route].generation;
}
static void starter_script_detach(void)
{
    if (!defer_worker_close) {
        release_canvas();
        return;
    }
    s_canvas=NULL;
    s_has_frame=false;
    s_loading=false;
    s_channel=NULL;
    atomic_store(&s_loader,SCRIPT_LOADER_CANCELED);
    atomic_store(&s_package_owner,SCRIPT_PACKAGE_IDLE);
}
static void *xTaskGetCurrentTaskHandle(void) {return s_script_task;}
static lv_disp_t *lv_obj_get_disp(void *obj) {return obj;}
static unsigned lv_obj_get_width(void *obj) {(void)obj;return LUA_APP_WIDTH;}
static unsigned lv_obj_get_height(void *obj) {(void)obj;return LUA_APP_HEIGHT;}
static unsigned lv_disp_get_rotation(lv_disp_t *disp) {(void)disp;return 0;}
static unsigned lv_disp_get_physical_hor_res(lv_disp_t *disp) {(void)disp;return LUA_APP_WIDTH;}
static unsigned lv_disp_get_physical_ver_res(lv_disp_t *disp) {(void)disp;return LUA_APP_HEIGHT;}
static void lv_obj_invalidate(void *obj) {assert(obj==s_canvas);}
static void lv_obj_invalidate_area(void *obj,const lv_area_t *area) {(void)area;lv_obj_invalidate(obj);}
static void lv_obj_get_coords(void *obj,lv_area_t *area) {assert(obj==s_canvas);*area=(lv_area_t){0};}
static void _lv_area_join(lv_area_t *out,const lv_area_t *a,const lv_area_t *b)
{
    *out=(lv_area_t){a->x1<b->x1?a->x1:b->x1,a->y1<b->y1?a->y1:b->y1,
        a->x2>b->x2?a->x2:b->x2,a->y2>b->y2?a->y2:b->y2};
}
static bool _lv_area_intersect(lv_area_t *out,const lv_area_t *a,const lv_area_t *b)
{
    *out=(lv_area_t){a->x1>b->x1?a->x1:b->x1,a->y1>b->y1?a->y1:b->y1,
        a->x2<b->x2?a->x2:b->x2,a->y2<b->y2?a->y2:b->y2};
    return out->x1<=out->x2 && out->y1<=out->y2;
}
static bool same_shape(const lua_app_shape_t *a,const lua_app_shape_t *b)
    {return !memcmp(a,b,sizeof(*a));}
static lv_area_t shape_area(const lua_app_shape_t *shape,const lv_area_t *area)
    {(void)shape;return *area;}
static void sample_complete_frame(uint64_t now) {(void)now;}
static bool receive(const char *id,int32_t *value)
    {assert(!strncmp(id,"aquarm",6));*value=-1;return false;}
static void session(lua_app_input_t *input)
    {input->capabilities=SCRIPT_HOST_RTC;input->invite=s_pending_approval;}
static void send(const char *id,int32_t value) {(void)id;(void)value;++sends;}
static esp_err_t control(const lua_app_request_t *request)
{
    assert(request->action==LUA_APP_ACCEPT && request->handle==s_pending_approval);
    ++controls;
    s_pending_approval=0;
    return ESP_OK;
}
static const starter_script_channel_t channel={.receive=receive,.send=send,.control=control,.session=session};
bool starter_script_step(void);
#include "script_steady_production.inc"

#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
static void compare_window_fixture(void)
{
    assert(s_has_frame && s_canvas);
    assert(starter_script_compare("still",11)==ESP_ERR_INVALID_ARG);
    assert(starter_script_compare("still",1)==ESP_OK);
    assert(starter_script_compare("normal",1)==ESP_ERR_INVALID_STATE);
    assert(starter_script_compare_dump(0)==ESP_ERR_INVALID_STATE);
    assert(atomic_load(&s_loader)==SCRIPT_LOADER_ACTIVE);
    const unsigned front=s_front,steps=s_steps;
    clock_us=s_last_step_us+33000;
    queue_steady_frame(clock_us);
    assert(s_frame_job.comparison_mode==COMPARE_STILL);
    prepare_steady_frame();
    assert(receive_steady_frame() && s_front==front && s_steps==steps);
    assert(s_compare.count==1 && s_compare_frames[0].presentation==COMPARE_SUPPRESSED);
    clock_us=s_compare.until;
    compare_expire(clock_us);
    assert(starter_script_compare_dump(0)==ESP_OK);
    assert(!strcmp(s_compare.reason,"elapsed"));
    assert(starter_script_compare("normal",1)==ESP_OK);
    queue_steady_frame(clock_us);
    prepare_steady_frame();
    assert(receive_steady_frame() && s_front!=(front) && s_steps==steps+1);
    assert(s_compare.count==1 && s_compare_frames[0].presentation==COMPARE_SHOWN);
    assert(starter_script_compare("off",0)==ESP_OK);
    compare_expire(clock_us);
    assert(!strcmp(s_compare.reason,"off"));

    assert(starter_script_compare("empty",1)==ESP_OK);
    clock_us=s_last_step_us+33000;
    queue_steady_frame(clock_us);
    prepare_steady_frame();
    assert(receive_steady_frame() && s_compare_empty.language==SCRIPT_HOST_LUA);
    assert(s_compare_frames[0].empty_cpu_us==UINT32_MAX);
    observe_empty_fixture=true;
    clock_us=s_last_step_us+33000;
    queue_steady_frame(clock_us);
    prepare_steady_frame();
    observe_empty_fixture=false;
    assert(receive_steady_frame() && s_compare_frames[1].empty_cpu_us==0 &&
           s_compare_frames[1].presentation==COMPARE_SUPPRESSED);
    const unsigned old_controls=controls;
    s_pending_approval=987;
    assert(starter_script_consent(LUA_APP_ACCEPT,987));
    clock_us=s_last_step_us+33000;
    queue_steady_frame(clock_us);
    assert(!s_frame_job.comparison_mode && !strcmp(s_compare.reason,"interaction"));
    prepare_steady_frame();
    assert(s_prepared_frame.request.handle==987 && s_prepared_frame.request.ticket);
    assert(receive_steady_frame() && controls==old_controls+1 && !s_compare_empty.language);
}

static void replay_window_fixture(void)
{
    int32_t before[4];
    memcpy(before,s_words,sizeof(before));
    const unsigned steps=s_steps,front=s_front,stored=saves,sent=sends,accepted=controls;
    const unsigned n=sizeof(compare_replay_times)/sizeof(*compare_replay_times);
    uint32_t work[10];
    int32_t inputs[10][4];
    assert(n==10 && s_has_frame && atomic_load(&s_loader)==SCRIPT_LOADER_ACTIVE);
    for (unsigned pass=0;pass<2;++pass) {
        assert(starter_script_compare(pass?"replay-still":"replay-normal",10)==ESP_OK);
        for (unsigned i=0;i<n;++i) {
            clock_us=s_last_step_us+COMPARE_REPLAY_PERIOD_US;
            queue_steady_frame(clock_us);
            assert(s_frame_job.replay_index==i && s_frame_job.input.ms==compare_replay_times[i]);
            prepare_steady_frame();
            assert(s_frame_result.result==LUA_APP_OK);
            if (i==1) {
                s_prepared_frame.send=true;
                s_prepared_frame.request=(lua_app_request_t){.action=LUA_APP_ACCEPT,.handle=88,.ticket=99};
            }
            assert(receive_steady_frame());
            assert(s_steps==steps && s_front==front && !memcmp(before,s_words,sizeof(before)));
            assert(saves==stored && sends==sent && controls==accepted);
            const script_compare_frame_t *row=&s_compare_frames[i];
            assert(row->presentation==(pass && i?COMPARE_SUPPRESSED:COMPARE_SHOWN));
            if (!i) assert(!memcmp(row->saved,compare_replay_seed,sizeof(inputs[0])));
            assert(row->work);
            if (!pass) {
                work[i]=row->work;
                memcpy(inputs[i],row->saved,sizeof(inputs[i]));
            } else {
                assert(work[i]==row->work && !memcmp(inputs[i],row->saved,sizeof(inputs[i])));
            }
        }
        assert(!strcmp(s_compare.reason,"trajectory") && !s_compare_preview_visible);
        for (unsigned offset=0;offset<n;offset+=3)
            assert(starter_script_compare_dump(offset)==ESP_OK);
    }
    assert(starter_script_compare("replay-normal",10)==ESP_OK);
    clock_us=s_last_step_us+COMPARE_REPLAY_PERIOD_US;
    queue_steady_frame(clock_us);
    prepare_steady_frame();
    assert(receive_steady_frame() && s_compare_preview_visible);
    assert(starter_script_compare("off",0)==ESP_OK);
    compare_expire(clock_us);
    assert(!s_compare_preview_visible);
    clock_us=s_last_step_us+SCRIPT_MIN_UPDATE_US;
    queue_steady_frame(clock_us);
    prepare_steady_frame();
    assert(receive_steady_frame() && s_steps==steps+1 && !s_compare_replay.language);
}
#endif

static void release_canvas(void)
{
    if (s_has_frame) checkpoint(clock_us,true);
    if (s_canvas) close_app(&s_vm);
    s_canvas=NULL;
    s_has_frame=false;
    s_loading=false;
    s_channel=NULL;
    atomic_store(&s_loader,SCRIPT_LOADER_IDLE);
    atomic_store(&s_package_owner,SCRIPT_PACKAGE_IDLE);
}

static void render_page(void) {script_ui_note_page(s_page);}
static esp_err_t product_open_aquarium_ui(void)
{
    s_page=PAGE_AQUARIUM;
    render_page();
    return ESP_OK;
}

static void boot(void)
{
    ++boots;
    s_companion_enabled=true;
    release_canvas();
    memset(s_saved,0,sizeof(s_saved));
    s_save_owner=SCRIPT_ROUTES;
    save_reads.full=save_replies.full=false;
    memset(words,0,sizeof(words));
    s_script_observation=(script_observation_t){0};
    s_script_observation_boot=s_script_observation_seq=s_script_metrics_generation=0;
    atomic_store(&s_script_generation,0);
    atomic_store(&s_script_receipt,0);
    s_page=PAGE_HOME;
    render_page();
    memset(s_cached,0,sizeof(s_cached));
    memset(s_cold_reopen_generation,0,sizeof(s_cold_reopen_generation));
    memset(s_rejected_generation,0,sizeof(s_rejected_generation));
    memset(&s_compiled,0,sizeof(s_compiled));
    memset(s_slot,0,sizeof(s_slot));
    memset(s_max_generation,0,sizeof(s_max_generation));
    load_cached_package(1,SCRIPT_COMPANION);
    if (!s_cached[SCRIPT_COMPANION].generation) {
        s_cached[SCRIPT_COMPANION]=fixture[2];
        s_max_generation[SCRIPT_COMPANION]=1;
    }
    s_active_rom_entry=is_rom_package(&s_cached[SCRIPT_COMPANION]);
}

static void frame(unsigned engine,bool builtin,uint32_t generation)
{
    assert(s_companion_enabled && s_page==PAGE_AQUARIUM && s_active_rom_entry==builtin);
    script_record_t *record=&s_cached[SCRIPT_COMPANION];
    assert(starter_script_available(SCRIPT_COMPANION));
    assert(record->generation==generation && parse(&s_program,record->bytes,record->size));
    assert(s_program.engine==engine);
    psram_stack=true;
    assert(starter_script_attach(SCRIPT_COMPANION,&s_page,&channel));
    assert(s_loading && !s_has_frame);
    const bool replay_ready_handoff=engine==SCRIPT_HOST_LUA && builtin && boots==1;
    if (replay_ready_handoff) s_startup_limit_us=SCRIPT_PUBLISH_US;
    psram_stack=false;
    assert(service_script_saves());
    psram_stack=true;
    assert(!starter_script_step());
    assert(atomic_load(&s_loader)==SCRIPT_LOADER_QUEUED);
    assert(s_startup_input.words[1]==stored_save.words[1]);
    if (engine==SCRIPT_HOST_LUA && generation==2 && boots==1)
        assert(s_load_program.builtin_bytecode && "verified installation must not parse the source on first entry");
    int32_t old_age=words[1];
    const bool replay_cold=engine==SCRIPT_HOST_LUA && !builtin && generation==2 && boots==2;
    if (replay_cold) assert(!s_load_compiled && startup_wait_us()==SCRIPT_SOURCE_COLD_WAIT_US);
    if (engine==SCRIPT_HOST_LUA && generation==2 && boots==1)
        assert(s_load_compiled && startup_wait_us()==SCRIPT_LOAD_WAIT_US);
    s_vm.engine.deadline_us=s_started_us+startup_wait_us();
    if (replay_cold) {
        assert(stored_save.words[1]>0);
        s_load_program=generic_program;
        clock_us=s_started_us+139556;
        compile_wall=402544;
        compile_cpu=105607;
    }
    assert(open_startup_app()==LUA_APP_OK);
    if (replay_cold) {
        assert(s_vm.engine.load.us[SCRIPT_LOAD_COMPILE]>=402544);
        assert(s_vm.engine.load.cpu_us[SCRIPT_LOAD_COMPILE]==105607);
    }
    s_load_result=prepare_first_frame();
    assert(s_load_result==LUA_APP_OK && s_prepared_frame.count && !s_prepared_frame.request.ticket);
    if (replay_ready_handoff) clock_us=s_started_us+110000;
    s_load_done=clock_us;
    publish_startup();
    if (replay_cold) clock_us+=84000;
    if (replay_ready_handoff) {
        /* READY well before the deadline, but the normal page tick is
         * delayed until after it. The UI mailbox poll can still publish. */
        clock_us=s_started_us+120000;
        assert(handoff_timer.callback && !handoff_timer.paused);
        handoff_timer.callback(&handoff_timer);
        assert(handoff_timer.paused && s_has_frame);
        clock_us+=41000;
        puts("startup READY=110ms, mailbox poll=120ms, ordinary UI tick=161ms");
    }
    assert(starter_script_step() && s_steps==1 && s_frames[s_front].count);
    assert(!sends && !s_prepared_frame.request.action);
    s_next_save_us[SCRIPT_COMPANION]=clock_us+3000000;
    const unsigned starting_controls=controls;
    const bool recorded=engine==SCRIPT_HOST_LUA && generation==2 && boots==1;
    const unsigned approval_frame=recorded?32:12;
    unsigned expected_deferrals=0;
    static const unsigned captured_ms[]={110,149,287,324,441,481,596,716,751,859,916,1035,
                                         1072,1185,1223,1332,1446,1561,1678,1791,1825,1941,
                                         2055,2178,2293,2410,2521};
    for (unsigned i=1;i<60;++i) {
        const bool already_queued=atomic_load(&s_loader)==SCRIPT_FRAME_QUEUED;
        if (recorded && i<=sizeof(captured_ms)/sizeof(*captured_ms)) {
            assert(!already_queued);
            clock_us=s_started_us+(uint64_t)captured_ms[i-1]*1000;
        } else if (!already_queued && clock_us<s_last_step_us+33000) clock_us=s_last_step_us+33000;
        unsigned notifications=loader_notices;
        if (i==approval_frame) {
            s_pending_approval=42+controls;
            assert(starter_script_consent(LUA_APP_ACCEPT,s_pending_approval));
        }
        assert(starter_script_step() && atomic_load(&s_loader)==SCRIPT_FRAME_QUEUED);
        assert(starter_script_step() && loader_notices==notifications+(!already_queued));
        if (i==approval_frame) assert(starter_script_consent(LUA_APP_ACCEPT,s_pending_approval));
        if (i==8 && !recorded) clock_us+=17000;
        if (recorded && i==27) {
            clock_us=s_frame_job.queued+282;
            injected_work_wall=117481;
            injected_work_cpu=4525;
        } else if (recorded && i==28) {
            injected_work_wall=1;
            injected_work_cpu=2000;
        }
        if (i==approval_frame) {
            clock_us+=12463;
            injected_work_wall=56718;
            injected_work_cpu=3776;
        }
        prepare_steady_frame();
        assert(atomic_load(&s_loader)==SCRIPT_FRAME_READY && s_steps==i-expected_deferrals);
        const unsigned old_front=s_front;
        const bool defer=engine==SCRIPT_HOST_LUA && (i==approval_frame || (recorded && i==27));
        assert(s_prepared_frame.visual_deferred==defer);
        expected_deferrals+=defer;
        if (i==approval_frame) {
            assert(s_frame_result.result==LUA_APP_OK && s_frame_result.timing.cpu_us==3776);
            assert(s_prepared_frame.request.ticket && controls==starting_controls);
            clock_us=s_frame_job.queued+113321;
        }
        if (recorded && i==27) {
            assert(s_frame_job.scope.sequence==27 && s_frame_job.input.ms==2521);
            assert(s_frame_result.result==LUA_APP_OK && s_frame_result.timing.cpu_us==4525);
            assert(s_frame_result.started-s_frame_job.queued==283);
            assert(!s_frame_result.timing.sections.calls[SCRIPT_CPU_DRAW]);
            assert(!s_frame_result.timing.sections.samples[SCRIPT_CPU_DRAW]);
            clock_us=s_frame_job.queued+126172;
            assert(!handoff_timer.paused);
            handoff_timer.callback(&handoff_timer);
            assert(handoff_timer.paused && s_steps==i+1-expected_deferrals && controls==starting_controls);
        } else {
            if (recorded && i==28) {
                assert(s_worker_dispatch.near_detail);
                assert(s_frame_result.timing.sections.samples[SCRIPT_CPU_DRAW]>0);
            }
            assert(starter_script_step() && s_steps==i+1-expected_deferrals);
        }
        assert(s_frame_profile.visual_deferrals==expected_deferrals &&
               s_front==(defer?old_front:old_front^1U));
        if (i==approval_frame) assert(controls==starting_controls+1);
    }
    assert(words[1]>old_age && words[0]==0 && controls==starting_controls+1 && !sends);

    assert(atomic_load(&s_loader)==SCRIPT_LOADER_ACTIVE);
    s_worker_pressure=SCRIPT_PRESSURE_STREAK;
    clock_us=s_last_step_us+SCRIPT_MIN_UPDATE_US;
    const uint32_t sequence=s_frame_sequence;
    queue_steady_frame(clock_us);
    assert(atomic_load(&s_loader)==SCRIPT_LOADER_ACTIVE && s_frame_sequence==sequence);
    s_input.platform_event=SCRIPT_EVENT_CONTACTS;
    queue_steady_frame(clock_us);
    assert(atomic_load(&s_loader)==SCRIPT_FRAME_QUEUED && s_frame_sequence==sequence+1);
    assert(s_frame_job.input.platform_event==SCRIPT_EVENT_CONTACTS);
    prepare_steady_frame();
    assert(starter_script_step() && controls==starting_controls+1);
    s_worker_pressure=0;

    /* A worker that has not claimed a quiet input can miss twice without
     * publishing or invalidating the VM. A fresh completion clears the streak. */
    const unsigned entered=s_steps, previous_drops=s_wall_drops;
    for (unsigned i=0;i<SCRIPT_FRAME_HOLD_LIMIT;++i) {
        queue_steady_frame(clock_us);
        clock_us=s_frame_job.deadline;
        assert(starter_script_step() && atomic_load(&s_loader)==SCRIPT_LOADER_ACTIVE);
        prepare_steady_frame(); /* The stale wake cannot acquire the revoked input. */
        assert(s_steps==entered && s_wall_drops==previous_drops+i+1);
    }
    queue_steady_frame(clock_us);
    prepare_steady_frame();
    assert(starter_script_step() && s_steps==entered+1 && !s_wall_streak);
    if (recorded) {
        if (atomic_load(&s_loader)==SCRIPT_LOADER_ACTIVE) queue_steady_frame(clock_us);
        prepare_steady_frame();
        assert(s_frame_result.result==LUA_APP_OK);
        const unsigned steps=s_steps, before=saves;
        const unsigned published=s_frame_profile.publish_max_us;
        const int32_t age=words[1];
        clock_us=s_frame_job.deadline-SCRIPT_UI_COMMIT_RESERVE_US;
        handoff_timer.callback(&handoff_timer);
        assert(handoff_timer.paused && s_steps==steps && s_wall_streak==1 &&
               words[1]==age && saves==before && !sends);
        assert(s_frame_profile.publish_max_us==published &&
               s_frame_profile.receive_max_us>=SCRIPT_PUBLISH_US-SCRIPT_UI_COMMIT_RESERVE_US);
    }

#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
    if (generation==2 && boots==1) replay_window_fixture();
#endif
    if (generation==2 || (generation==3 && boots==2)) {
        s_pending_approval=99;
        assert(starter_script_consent(LUA_APP_ACCEPT,s_pending_approval));
        queue_steady_frame(clock_us);
        prepare_steady_frame();
        assert(s_prepared_frame.request.ticket && s_prepared_frame.request.handle==99);
        clock_us=s_frame_job.deadline-SCRIPT_UI_COMMIT_RESERVE_US+1;
        const unsigned committed=s_steps;
        const int32_t age=words[1];
        assert(!starter_script_step() && s_steps==committed && !s_canvas);
        assert(s_script_fault && controls==starting_controls+1 && !sends && words[1]==age);
        s_pending_approval=0;
    }
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
    const unsigned rollback_generation=3;
#else
    const unsigned rollback_generation=4;
#endif
    if (generation==rollback_generation && boots==3) {
        clock_us+=33000;
        s_pending_approval=100;
        assert(starter_script_consent(LUA_APP_ACCEPT,s_pending_approval));
        queue_steady_frame(clock_us);
        prepare_steady_frame();
        assert(s_prepared_frame.request.ticket && s_prepared_frame.request.handle==100);
        scope_change_after=2; /* The session changes between admission and final recheck. */
        const unsigned committed=s_steps,saved_before=saves;
        assert(!starter_script_step() && s_steps==committed && !s_canvas);
        assert(s_script_fault && controls==starting_controls+1 && !sends && saves==saved_before);
    }
    psram_stack=false;
    assert(service_script_saves());
    script_publish_observation(&media);
}

static void queue_test_source(void)
{
    psram_stack=true;
    assert(starter_script_attach(SCRIPT_COMPANION,&s_page,&channel));
    psram_stack=false;
    assert(service_script_saves());
    psram_stack=true;
    assert(!starter_script_step() && !s_load_compiled);
    s_vm.engine.deadline_us=s_started_us+startup_wait_us();
}

static bool fixture_canceled(void) {return true;}

static void replay_captured_unpack(void)
{
    const unsigned writes_before=writes,saves_before=saves,controls_before=controls,sends_before=sends;
    queue_test_source();
    assert(!s_load_program.builtin_bytecode && s_load_program.expanded_length && s_load_program.revision==5);
    clock_us=s_load_queued+150254;
    const uint32_t generation=s_load_key.generation;
    const unsigned calls=unpack_calls;
    assert(s_load_program.permissions==SCRIPT_HOST_RTC);
    lua_app_package_t different=s_load_program;
    different.permissions|=SCRIPT_HOST_VIDEO;
    assert(!match_packed_aquarium_rom(&different));
    different=s_load_program;
    --different.expanded_length;
    assert(!match_packed_aquarium_rom(&different));
    different=generic_program;
    assert(!match_packed_aquarium_rom(&different));
    unpack_wall=27623;
    const lua_app_result_t result=open_startup_app();
    if (result!=LUA_APP_OK)
        fprintf(stderr,"captured startup: result=%s phase=%u unpack=%" PRIu64 " cpu=%" PRIu64 "\n",
                lua_app_result_name(result),s_vm.engine.load.phase,
                s_vm.engine.load.us[SCRIPT_LOAD_UNPACK],s_vm.engine.load.cpu_us[SCRIPT_LOAD_UNPACK]);
    assert(result==LUA_APP_OK && s_vm.engine.load.rom_source_reused);
    assert(unpack_calls==calls && s_load_key.generation==generation && s_load_program.revision==5);
    assert(s_vm.engine.lua.permissions==SCRIPT_HOST_RTC && !s_compiled.size);
    unpack_wall=0;
    s_load_result=prepare_first_frame();
    assert(s_load_result==LUA_APP_OK && !s_prepared_frame.request.ticket && !s_prepared_frame.send);
    s_load_done=clock_us;
    publish_startup();
    clock_us+=53464;
    assert(starter_script_step() && s_has_frame && s_steps==1 && s_frames[s_front].count);
    release_canvas();
    psram_stack=false;
    assert(writes==writes_before && saves==saves_before && controls==controls_before && sends==sends_before);
    for (unsigned canceled=0;canceled<2;++canceled) {
        queue_test_source();
        if (canceled) s_vm.engine.is_canceled=fixture_canceled;
        else clock_us=s_vm.engine.deadline_us;
        assert(open_startup_app()==LUA_APP_EXPIRED && !s_vm.engine.language && !s_compiled.size);
        s_vm.engine.is_canceled=NULL;
        release_canvas();
        psram_stack=false;
    }
    assert(writes==writes_before && saves==saves_before && unpack_calls==calls);
    puts("captured 150254 us queue, 27623 us unpack and unavailable CPU bypassed only for trusted packed source");
}

static void reuse_cold_source(void)
{
    static const unsigned wall[]={418357,454000}, cpu[]={121662,123552};
    const unsigned saved_before=saves, written_before=writes;
    assert(!s_compiled.size && stored_save.words[1]>0);
    for (unsigned i=0;i<2;++i) {
        queue_test_source();
        assert(!s_load_program.builtin_bytecode && s_load_program.revision==5 && s_load_program.permissions==SCRIPT_HOST_RTC);
        /* Same text encoded as an uncompressed package still uses SHA. */
        s_load_program.source=rom_source;
        s_load_program.length=rom_source_size;
        s_load_program.expanded_length=0;
        compile_wall=wall[i];
        compile_cpu=cpu[i];
        assert(open_startup_app()==LUA_APP_OK && s_vm.engine.load.rom_source_reused);
        assert(!s_compiled.size && s_vm.engine.lua.permissions==SCRIPT_HOST_RTC);
        assert(s_vm.engine.load.cpu_us[SCRIPT_LOAD_COMPILE]<SCRIPT_LOAD_COMPILE_US);
        assert(prepare_first_frame()==LUA_APP_OK && !s_prepared_frame.request.ticket && !s_prepared_frame.send);
        release_canvas();
        psram_stack=false;
    }
    assert(saves==saved_before && writes==written_before);
    lua_app_package_t candidate=generic_program;
    candidate.source=rom_source;
    candidate.length=rom_source_size;
    candidate.expanded_length=0;
    candidate.permissions|=SCRIPT_HOST_VIDEO;
    assert(!resolve_aquarium_rom(&candidate) && !candidate.builtin_bytecode);
    puts("captured 121662/123552 us parser path bypassed on cold official source, metadata and saves preserved");
}

static void refuse_cold_overruns(void)
{
    assert(!s_compiled.size);
    const unsigned saved_before=saves, installed_before=writes;
    const script_save_t old_save=stored_save;
    for (unsigned wall=0;wall<2;++wall) {
        queue_test_source();
        s_load_program=generic_program;
        compile_wall=wall?SCRIPT_SOURCE_COLD_WAIT_US:402544;
        compile_cpu=wall?105607:SCRIPT_SOURCE_COLD_CPU_US+1;
        assert(open_startup_app()==(wall?LUA_APP_EXPIRED:LUA_APP_CPU_TIME));
        assert(!s_vm.engine.language && !s_has_frame && !s_compiled.size);
        release_canvas();
        psram_stack=false;
    }
    for (unsigned retry=0;retry<2;++retry) {
        queue_test_source();
        s_load_program=generic_program;
        compile_wall=retry?461000:418357;
        compile_cpu=retry?123552:121662;
        s_load_result=open_startup_app();
        assert(s_load_result==LUA_APP_CPU_TIME && !s_vm.engine.load.rom_source_reused);
        s_last_load=s_vm.engine.load;
        s_load_done=clock_us;
        publish_startup();
        assert(!starter_script_step());
        assert(starter_script_available(SCRIPT_COMPANION)==(retry==0));
        assert(!s_canvas && !s_has_frame);
        psram_stack=false;
    }
    s_rejected_generation[SCRIPT_COMPANION]=0;
    s_cold_reopen_generation[SCRIPT_COMPANION]=0;
    assert(writes==installed_before && saves==saved_before &&
           !memcmp(&stored_save,&old_save,sizeof(old_save)));
    puts("nonmatching cold source rejects CPU/deadline overrun and permits only one new page entry");
}

static void verify_generic_cold_startup(void)
{
    assert(!s_compiled.size && stored_save.words[1]>0);
    queue_test_source();
    assert(s_load_program.revision==6 && !s_load_program.builtin_bytecode);
    const uint32_t generation=s_startup_input.package;
    compile_wall=402544;
    compile_cpu=105607;
    assert(open_startup_app()==LUA_APP_OK && !s_vm.engine.load.rom_source_reused);
    assert(s_vm.engine.load.cpu_us[SCRIPT_LOAD_COMPILE]==105607);
    assert(s_compiled.size && s_compiled.key.generation==generation);
    s_load_result=prepare_first_frame();
    assert(s_load_result==LUA_APP_OK && !s_prepared_frame.request.ticket && !s_prepared_frame.send);
    s_load_done=clock_us;
    publish_startup();
    assert(starter_script_step() && s_has_frame && s_steps==1);
    release_canvas();
    psram_stack=false;
    puts("distinct USB source first frame survives reset with no retained bytecode");
}

static void inject_1450_before_vm(void)
{
    before_first_worker_probe=NULL;
    assert(atomic_load(&s_loader)==SCRIPT_FRAME_CLAIMED && !atomic_load(&s_frame_trace.entered));
    clock_us=script_frame_commit_deadline(s_frame_job.deadline);
    if (!starter_script_step())
        fprintf(stderr,"frame 1450: old UI stops an in-flight job before VM admission\n");
    assert(s_canvas && s_has_frame && atomic_load(&s_loader)==SCRIPT_FRAME_REVOKED);
    assert(s_frame_sequence==1450);
}

static void stall_1450_at_admission(void)
{
    if (!admission_masked) return;
    assert(atomic_load(&s_loader)==SCRIPT_FRAME_CLAIMED && !atomic_load(&s_frame_trace.entered));
    at_fixture_clock=NULL;
    clock_us=script_frame_commit_deadline(s_frame_job.deadline);
}

static void replay_1450_before_vm(bool stall_at_final_sample)
{
    s_pending_approval=0;
    s_compiled.size=0;
    queue_test_source();
    assert(open_startup_app()==LUA_APP_OK);
    assert(prepare_first_frame()==LUA_APP_OK);
    s_load_result=LUA_APP_OK;
    s_load_done=clock_us;
    publish_startup();
    assert(starter_script_step() && s_steps==1);
    const unsigned front=s_front, saves_before=saves, sends_before=sends, controls_before=controls;
    words[1]=694;
    const int32_t state_before=words[1];
    s_frame_sequence=1449;
    clock_us+=77906000;
    s_started_us=clock_us-77906000;
    queue_steady_frame(clock_us);
    assert(s_frame_job.scope.sequence==1450 && script_frame_input_is_quiet(&s_frame_job.input));
    assert(s_frame_job.input.ms==77906 && s_frame_job.words[1]==694);
    injected_work_wall=1;
    injected_work_cpu=500;
    if (stall_at_final_sample) at_fixture_clock=stall_1450_at_admission;
    else before_first_worker_probe=inject_1450_before_vm;
    prepare_steady_frame();
    assert(!at_fixture_clock && !before_first_worker_probe);
    assert(s_frame_result.skipped && atomic_load(&s_frame_trace.claimed) &&
           atomic_load(&s_frame_trace.released) && !atomic_load(&s_frame_trace.entered) &&
           !atomic_load(&s_frame_trace.returned));
    if (!stall_at_final_sample) assert(atomic_load(&s_frame_trace.cutoff));
    assert(starter_script_step() && s_front==front && s_steps==1 && s_vm.engine.language);
    assert(words[1]==state_before && saves==saves_before && sends==sends_before && controls==controls_before);
    release_canvas();
    psram_stack=false;
    puts("frame 1450 pre-VM expiry preserved committed state and never entered the VM");
}

static void inject_1649_lua_hook(void)
{
    if (atomic_load(&s_loader)!=SCRIPT_FRAME_RUNNING || s_vm.engine.lua.checks!=4) return;
    assert(atomic_load(&s_frame_trace.entered) && !atomic_load(&s_frame_trace.returned));
    at_fixture_clock=NULL;
    clock_us=s_frame_job.deadline;
}

static void ready_1649_hook_expiry(void)
{
    s_pending_approval=0;
    s_compiled.size=0;
    queue_test_source();
    assert(open_startup_app()==LUA_APP_OK && prepare_first_frame()==LUA_APP_OK);
    s_load_result=LUA_APP_OK;
    s_load_done=clock_us;
    publish_startup();
    assert(starter_script_step() && s_steps==1);
    const unsigned front=s_front, sends_before=sends, controls_before=controls, saves_before=saves;
    words[1]=1485;
    s_frame_sequence=1648;
    clock_us+=86649000;
    s_started_us=clock_us-86649000;
    queue_steady_frame(clock_us);
    assert(s_frame_job.scope.sequence==1649 && s_frame_job.input.ms==86649);
    assert(input_flags(&s_frame_job.input)==0);
    clock_us=s_frame_job.queued+27299;
    injected_work_wall=1;
    injected_work_cpu=3444;
    at_fixture_clock=inject_1649_lua_hook;
    prepare_steady_frame();
    assert(!at_fixture_clock && atomic_load(&s_loader)==SCRIPT_FRAME_READY);
    assert(s_frame_result.result==LUA_APP_EXPIRED && s_frame_result.timing.expiry==SCRIPT_EXPIRY_HOOK &&
           s_frame_result.timing.hook_expired_us>s_frame_job.deadline && s_frame_result.timing.cpu_us==3444);
    const script_frame_trace_sample_t trace=frame_trace_sample();
    assert(trace.claimed && trace.entered && trace.returned>trace.entered && trace.released>trace.returned);
    clock_us=s_frame_job.queued+159355;
    assert(!starter_script_step() && !s_canvas && s_script_fault);
    assert(s_frame_profile.queue_max_us==27300 && s_frame_profile.receive_max_us>=159356 &&
           s_frame_profile.ready_max_us>150000 && s_frame_profile.publish_max_us==0);
    assert(s_front==front && s_steps==1 && words[1]==1485 &&
           sends==sends_before && controls==controls_before && saves==saves_before);
    psram_stack=false;
    puts("frame 1649: fourth Lua hook expiry retains READY timestamps and discards all outputs");
}

static void stop_1450_after_vm(void)
{
    after_worker_profile=NULL;
    clock_us=s_frame_job.deadline;
    assert(atomic_load(&s_frame_trace.entered) && atomic_load(&s_frame_trace.returned));
    assert(s_prepared_frame.request.ticket && s_prepared_frame.request.handle==250);
    assert(!starter_script_step() && atomic_load(&s_loader)==SCRIPT_LOADER_CANCELED);
}

static void stop_1450_inside_vm(void)
{
    /* The synthetic clock's first read precedes admission. This probe must
     * occur inside the actual interpreter (before the return stamp). */
    if (!atomic_load(&s_frame_trace.entered) || atomic_load(&s_frame_trace.returned)) return;
    in_worker_probe=NULL;
    clock_us=s_frame_job.deadline;
    assert(!starter_script_step() && atomic_load(&s_loader)==SCRIPT_LOADER_CANCELED);
}

static void stop_1450_before_vm(void)
{
    before_worker_profile=NULL;
    clock_us=s_frame_job.deadline;
    assert(!starter_script_step() && atomic_load(&s_loader)==SCRIPT_LOADER_CANCELED);
}

static void run_1450_cancel_boundaries(void)
{
    for (unsigned phase=0;phase<3;++phase) {
        s_pending_approval=0;
        s_compiled.size=0;
        queue_test_source();
        assert(open_startup_app()==LUA_APP_OK && prepare_first_frame()==LUA_APP_OK);
        s_load_result=LUA_APP_OK;
        s_load_done=clock_us;
        publish_startup();
        assert(starter_script_step() && s_steps==1);
        const unsigned front=s_front, sends_before=sends, controls_before=controls, saves_before=saves;
        const int32_t age=words[1];
        s_frame_sequence=1449;
        clock_us+=33000;
        if (phase==0) s_pending_approval=250; /* Hidden from the compact log flags. */
        if (phase==2) {
            s_pending_approval=250;
            assert(starter_script_consent(LUA_APP_ACCEPT,s_pending_approval));
            s_input.x=120;
            s_input.y=80;
        }
        queue_steady_frame(clock_us);
        if (phase==0) {
            assert(input_flags(&s_frame_job.input)==0 && !script_frame_input_is_quiet(&s_frame_job.input));
            before_worker_profile=stop_1450_before_vm;
        } else {
            injected_work_wall=1;
            injected_work_cpu=500;
            if (phase==1) in_worker_probe=stop_1450_inside_vm;
            else after_worker_profile=stop_1450_after_vm;
        }
        const unsigned closed=worker_closes;
        defer_worker_close=true;
        prepare_steady_frame();
        defer_worker_close=false;
        assert(!before_worker_profile && !in_worker_probe && !after_worker_profile);
        assert(worker_closes==closed+1 && atomic_load(&s_loader)==SCRIPT_LOADER_IDLE);
        assert(!s_canvas && !s_has_frame && !s_vm.engine.language && s_script_fault);
        assert(atomic_load(&s_frame_trace.claimed) && atomic_load(&s_frame_trace.cutoff) &&
               atomic_load(&s_frame_trace.released));
        assert((atomic_load(&s_frame_trace.entered)!=0)==(phase!=0));
        assert(words[1]==age && s_front==front && s_steps==1 &&
               saves==saves_before && sends==sends_before && controls==controls_before);
        s_pending_approval=0;
        psram_stack=false;
    }
    puts("frame 1450 hidden approval, in-VM and returned-worker cancellation discard output and close once");
}

static void reject_damaged_slot(void)
{
    const unsigned current=s_slot[SCRIPT_COMPANION], older=current^1U;
    const script_record_t resident=s_cached[SCRIPT_COMPANION];
    const uint32_t maximum=s_max_generation[SCRIPT_COMPANION];
    const unsigned saved_before=saves, written_before=writes;
    assert(!psram_stack && resident.generation==4 && slot_size[older]);
    assert(slots[older].generation && slots[older].generation<resident.generation);
    slots[current].digest[0]^=1;
    s_cached[SCRIPT_COMPANION]=(script_record_t){0};
    s_max_generation[SCRIPT_COMPANION]=0;
    load_cached_package(1,SCRIPT_COMPANION);
    assert(s_slot[SCRIPT_COMPANION]==older && s_cached[SCRIPT_COMPANION].generation==slots[older].generation);
    assert(saves==saved_before && writes==written_before);
    slots[current].digest[0]^=1;
    s_cached[SCRIPT_COMPANION]=resident;
    s_slot[SCRIPT_COMPANION]=current;
    s_max_generation[SCRIPT_COMPANION]=maximum;
    puts("damaged installed Lua record rejected by production slot scan without a write");
}

static void save_faults(void)
{
    const script_save_t known=stored_save;
    const unsigned prior_saves=saves;
    for (unsigned fault=0;fault<7;++fault) {
        psram_stack=true;
        assert(starter_script_attach(SCRIPT_COMPANION,&s_page,&channel));
        if (fault==0 || fault==1) {
            fail_read=fault==0;
            truncate_read=fault==1;
        }
        if (fault==2) clock_us+=SCRIPT_LOAD_WAIT_US;
        if (fault==4) {
            assert(starter_script_install()==ESP_ERR_INVALID_STATE);
            assert(starter_script_rollback(SCRIPT_COMPANION)==ESP_ERR_INVALID_STATE);
        }
        psram_stack=false;
        assert(service_script_saves());
        fail_read=truncate_read=false;
        psram_stack=true;
        if (fault==3) ++s_generation; /* NVS succeeded but the session changed. */
        if (fault==4) {
            release_canvas();
            assert(starter_script_attach(SCRIPT_COMPANION,&s_page,&channel));
            assert(!starter_script_step() && atomic_load(&s_loader)==SCRIPT_LOADER_IDLE);
            release_canvas();
        } else if (fault==5) {
            clock_us+=SCRIPT_LOAD_WAIT_US; /* The valid answer arrived too late to display. */
        } else if (fault==6) {
            s_startup_limit_us=SCRIPT_PUBLISH_US;
            assert(!starter_script_step() && atomic_load(&s_loader)==SCRIPT_LOADER_QUEUED);
            clock_us=s_started_us+110000;
            s_load_done=clock_us;
            s_load_result=LUA_APP_OK;
            s_prepared_frame=(lua_app_frame_t){.count=1};
            publish_startup();
            clock_us=s_started_us+SCRIPT_PUBLISH_US;
            handoff_timer.callback(&handoff_timer);
            assert(handoff_timer.paused && !s_canvas && !s_has_frame && !s_steps);
        } else {
            assert(!starter_script_step() && !s_canvas);
        }
        if (fault==5) assert(!starter_script_step() && !s_canvas);
        psram_stack=false;
        assert(!memcmp(&stored_save,&known,sizeof(known)) && saves==prior_saves);
    }
    save_reads.full=save_replies.full=false;

    /* A missing key is a legitimate empty save, subject to the regular
       first-frame and checkpoint rules. Restore the fixture for the run. */
    stored_save=(script_save_t){0};
    s_save_owner=SCRIPT_ROUTES;
    psram_stack=true;
    assert(starter_script_attach(SCRIPT_COMPANION,&s_page,&channel));
    psram_stack=false;
    assert(service_script_saves());
    psram_stack=true;
    assert(!starter_script_step() && s_save_ready && !words[0] && !words[1]);
    release_canvas();
    psram_stack=false;
    stored_save=known;
    s_save_owner=SCRIPT_ROUTES;
}

static void reattach_pending(void)
{
    assert(s_has_frame && s_save_owner==SCRIPT_COMPANION);
    const unsigned already_read=reads;
    const int32_t committed=words[1];
    const int32_t on_disk=stored_save.words[1];
    assert(committed>on_disk);
    psram_stack=true;
    release_canvas();
    assert(save_writes[SCRIPT_COMPANION].full);
    assert(starter_script_attach(SCRIPT_COMPANION,&s_page,&channel));
    assert(!starter_script_step() && s_startup_input.words[1]==committed);
    assert(reads==already_read && stored_save.words[1]==on_disk);
    release_canvas();
    s_save_owner=SCRIPT_ROUTES;
    assert(starter_script_attach(SCRIPT_COMPANION,&s_page,&channel));
    psram_stack=false;
    fail_write=true;
    assert(!service_script_saves() && save_writes[SCRIPT_COMPANION].full);
    assert(reads==already_read && stored_save.words[1]==on_disk);
    psram_stack=true;
    assert(!starter_script_step() && !s_canvas);
    psram_stack=false;
    fail_write=false;
    assert(service_script_saves() && stored_save.words[1]==committed);
}

static void check_staged_upload(const char *digest)
{
    const unsigned before=writes;
    assert(s_upload_open && s_upload.size && s_upload_route==SCRIPT_COMPANION);
    assert(atomic_load(&s_loader)==SCRIPT_LOADER_IDLE);
    assert(atomic_load(&s_package_owner)==SCRIPT_PACKAGE_IDLE);
    atomic_store(&s_package_owner,SCRIPT_PACKAGE_DISPLAY);
    assert(starter_script_install()==ESP_ERR_INVALID_STATE);
    assert(s_upload_open && writes==before && atomic_load(&s_package_owner)==SCRIPT_PACKAGE_DISPLAY);
    atomic_store(&s_package_owner,SCRIPT_PACKAGE_IDLE);

    /* The display released the package but its loader has not finished closing. */
    atomic_store(&s_loader,SCRIPT_LOADER_CANCELED);
    assert(starter_script_install()==ESP_ERR_INVALID_STATE);
    assert(s_upload_open && writes==before && atomic_load(&s_package_owner)==SCRIPT_PACKAGE_IDLE);
    atomic_store(&s_loader,SCRIPT_LOADER_IDLE);

    assert(starter_script_begin(SCRIPT_ROUTES,digest)==ESP_ERR_INVALID_ARG);
    assert(starter_script_begin((starter_script_route_t)-1,digest)==ESP_ERR_INVALID_ARG);
    assert(starter_script_begin(SCRIPT_LOCAL,NULL)==ESP_ERR_INVALID_ARG);
    assert(starter_script_append(NULL,"00")==ESP_ERR_INVALID_ARG);
    assert(starter_script_append("0",NULL)==ESP_ERR_INVALID_ARG);
    uint8_t byte;
    assert(!decode_hex(NULL,&byte,1) && !decode_hex("00",NULL,1));
    assert(s_upload_open && s_upload_route==SCRIPT_COMPANION && writes==before);
}

static size_t read_bytes(const char *path,void *output,size_t capacity)
{
    FILE *file=fopen(path,"rb");
    assert(file);
    size_t size=fread(output,1,capacity,file);
    assert(size && size<capacity && !fclose(file));
    return size;
}

int main(int argc,char **argv)
{
    assert(argc==12);
    rom_source_size=read_bytes(argv[9],rom_source,sizeof(rom_source));
    generic_size=read_bytes(argv[10],generic_bytes,sizeof(generic_bytes));
    assert(decode_hex(argv[11],generic_digest,32));
    assert(script_host_parse(&generic_program,generic_bytes,generic_size));
    stack_top=__builtin_frame_address(0);
    for (unsigned i=0;i<2;++i) {
        fixture[i].generation=1;
        fixture[i].size=read_bytes(argv[1+i*2],fixture[i].bytes,sizeof(fixture[i].bytes));
        assert(decode_hex(argv[2+i*2],fixture[i].digest,32));
    }
    fixture[2].generation=1;
    fixture[2].size=read_bytes(argv[7],fixture[2].bytes,sizeof(fixture[2].bytes));
    assert(decode_hex(argv[8],fixture[2].digest,32));
    aquarium_default_start=fixture[2].bytes;
    aquarium_default_end=aquarium_default_start+fixture[2].size;
    rom_size=read_bytes(argv[5],aquarium_builtin_start,sizeof(aquarium_builtin_start));
    aquarium_builtin_end=aquarium_builtin_start+rom_size;
    for (unsigned route=0;route<SCRIPT_ROUTES;++route) save_writes[route].size=sizeof(script_save_t);
    save_reads.size=sizeof(script_save_request_t);
    save_replies.size=sizeof(script_save_reply_t);
    s_save_reads=&save_reads;
    s_save_replies=&save_replies;
    FILE *sequence=fopen(argv[6],"r");
    assert(sequence);
    const unsigned char nonempty[24]={'a','q','u','a','r','m',0,0,0,0,0,0,1,0,0,0};
    _Static_assert(sizeof(stored_save)==sizeof(nonempty),"serialized save format");
    memcpy(&stored_save,nonempty,sizeof(nonempty));
    boot();
    /* The captured cold entry only had 6.936 ms left when its worker
       started. A trusted boot save must be available before page entry. */
    const unsigned reads_before_prime=reads;
    prime_startup_save(stored_save.id);
    assert(reads==reads_before_prime+1 && s_save_owner==SCRIPT_COMPANION);
    psram_stack=true;
    assert(starter_script_attach(SCRIPT_COMPANION,&s_page,&channel));
    assert(atomic_load(&s_loader)==SCRIPT_LOADER_QUEUED && !save_reads.full);
    assert(s_startup_input.words[1]==stored_save.words[1]);
    release_canvas();
    psram_stack=false;
    s_save_owner=SCRIPT_ROUTES;
    char line[256];
    while (fgets(line,sizeof(line),sequence)) {
        char *context;
        char *args[5];
        int count=0;
        for (char *token=strtok_r(line," \r\n",&context);token;token=strtok_r(NULL," \r\n",&context)) {
            assert(count<5);
            args[count++]=token;
        }
        assert(count);
        if (!strcmp(args[0],"script-app")) {
            const bool install=count==2 && !strcmp(args[1],"install");
            const unsigned before=writes;
            if (install) check_staged_upload(argv[2]);
            assert(command_script_app(count,args)==ESP_OK);
            if (install) assert(!s_upload_open && writes==before+1);
        } else if (!strcmp(args[0],"expire-install") || !strcmp(args[0],"expire-running-install") ||
                   !strcmp(args[0],"fail-store-install")) {
            const unsigned before=writes;
            const uint32_t generation=s_cached[SCRIPT_COMPANION].generation;
            char *install[]={"script-app","install"};
            expire_trial=!strcmp(args[0],"expire-install");
            expire_running_trial=!strcmp(args[0],"expire-running-install");
            fail_package_write=!strcmp(args[0],"fail-store-install");
            assert(command_script_app(2,install)==ESP_ERR_TIMEOUT && writes==before);
            assert(s_cached[SCRIPT_COMPANION].generation==generation);
            assert(!service_package_trial());
            expire_trial=expire_running_trial=fail_package_write=false;
        } else if (!strcmp(args[0],"reject-corrupt-custom")) {
            const unsigned before=writes,saved_before=saves;
            const uint32_t generation=s_cached[SCRIPT_COMPANION].generation;
            char *install[]={"script-app","install"};
            assert(command_script_app(2,install)==ESP_ERR_INVALID_CRC);
            assert(!s_upload_open);
            assert(writes==before && saves==saved_before && s_cached[SCRIPT_COMPANION].generation==generation);
        } else if (!strcmp(args[0],"reject-damaged-slot")) {
            reject_damaged_slot();
        } else if (!strcmp(args[0],"reject-install")) {
            unsigned before=writes;
            char *install[]={"script-app","install"};
            assert(command_script_app(2,install)==ESP_ERR_NOT_SUPPORTED && writes==before);
        } else if (!strcmp(args[0],"lost-install")) {
            unsigned before=writes;
            char *install[]={"script-app","install"};
            assert(command_script_app(2,install)==ESP_OK && writes==before+1);
            /* The host sees no receipt. It can only re-observe and reboot. */
        } else if (!strcmp(args[0],"replay-captured-unpack")) {
            replay_captured_unpack();
        } else if (!strcmp(args[0],"reuse-cold-source")) {
            reuse_cold_source();
        } else if (!strcmp(args[0],"legacy-lua-replay-complete")) {
            assert(writes==2 && boots==3 && saves==5 && words[1]>=5);
        } else if (!strcmp(args[0],"generic-cold-source")) {
            verify_generic_cold_startup();
        } else if (!strcmp(args[0],"refuse-cold-overruns")) {
            refuse_cold_overruns();
        } else if (!strcmp(args[0],"check-compiled-cache")) {
            const script_record_t *record=&s_cached[SCRIPT_COMPANION];
            const size_t size=s_compiled.size;
            app_package_t program;
            assert(size && parse(&program,record->bytes,record->size));
            assert(select_compiled(&program,SCRIPT_COMPANION,record));
            assert(program.builtin_bytecode && program.source==s_compiled.bytes);
            assert(parse(&program,record->bytes,record->size) && !program.builtin_bytecode);
            assert(!select_compiled(&program,SCRIPT_LOCAL,record));
            script_record_t other=*record;
            ++other.generation;
            assert(!select_compiled(&program,SCRIPT_COMPANION,&other));
            other=*record;
            other.digest[3]^=1;
            assert(!select_compiled(&program,SCRIPT_COMPANION,&other));
            s_compiled.size=LUA_APP_COMPILED_MAX+1;
            assert(!select_compiled(&program,SCRIPT_COMPANION,record));
            s_compiled.size=size;
            s_compiled.bytes[5]^=1;
            assert(!select_compiled(&program,SCRIPT_COMPANION,record));
            s_compiled.bytes[5]^=1;
            s_compiled.bytes[size-1]^=1;
            assert(!select_compiled(&program,SCRIPT_COMPANION,record));
            s_compiled.bytes[size-1]^=1;
            assert(select_compiled(&program,SCRIPT_COMPANION,record));
        } else if (!strcmp(args[0],"save-faults")) {
            save_faults();
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
        } else if (!strcmp(args[0],"compare-window")) {
            compare_window_fixture();
#endif
        } else if (!strcmp(args[0],"reattach-pending")) {
            reattach_pending();
        } else if (!strcmp(args[0],"observe")) {
            char *status[]={"script-app","status"};
            reply[0]=0;
            assert(command_script_app(2,status)==ESP_OK);
            char expected[64];
            snprintf(expected,sizeof(expected),"script-observation sample=%s",args[1]);
            assert(strstr(reply,expected));
            assert((strstr(reply,"script-metrics ")!=NULL)==!strcmp(args[1],"ready"));
        } else if (!strcmp(args[0],"stale")) {
            busy=true;
            clock_us+=SCRIPT_OBSERVATION_STALE_US;
        } else if (!strcmp(args[0],"drain-empty")) {
            busy=false;
            script_publish_observation(&media);
        } else if (!strcmp(args[0],"aquarium-open")) {
            assert(script_ui_submit(SCRIPT_UI_AQUARIUM)==ESP_OK);
        } else if (!strcmp(args[0],"restart")) {
            assert(!s_companion_enabled && !s_canvas && !queued);
            boot();
        } else if (!strcmp(args[0],"busy")) {
            busy=true;
        } else if (!strcmp(args[0],"drain")) {
            assert(queued==1);
            if (busy) clock_us+=116273;
            busy=false;
            psram_stack=true;
            script_ui_apply_batch(&queue[0].request,1,false);
            psram_stack=false;
            assert((atomic_load(&s_script_receipt)&7U)==SCRIPT_UI_APPLIED);
            queued=0;
            assert(service_script_saves());
            script_publish_observation(&media);
        } else {
            assert(!strcmp(args[0],"frame") && count==4);
            frame(atoi(args[1]),atoi(args[2]),atoi(args[3]));
        }
    }
#ifdef XIAOTAI_SCRIPT_LUA_ONLY
    assert(!fclose(sequence) && writes==3 && boots==4 && saves==5 && words[1]>=5);
    replay_1450_before_vm(false);
    replay_1450_before_vm(true);
    run_1450_cancel_boundaries();
    ready_1649_hook_expiry();
    puts("Lua-only console replay: nonempty save, real Lua upload, MicroPython rejected before write, restart and rollback");
#else
    assert(!fclose(sequence) && writes==3 && boots==3 && saves==6 && words[1]>=5);
    puts("continuous console replay: nonempty save, read errors, stale/late entry, pending save, busy LVGL, ROM, USB Lua/Python, restart and rollback");
#endif
}
