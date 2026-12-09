"""Execute downloaded package bytes through the firmware's public interpreter."""
from hashlib import sha256
import importlib.util
import os
import pty
import re
import select
import stat
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import tty
import unittest
from unittest.mock import patch
from test_s3_product_regressions import function, run_c

ROOT = Path(__file__).resolve().parents[2]
ESP = ROOT / "platforms/esp-idf/components"
sys.path.insert(0, str(ROOT / "tools"))
from script_app import USBConsole, build, console_commands, install_usb, verify


class ScriptAppTest(unittest.TestCase):

    def test_startup_cpu_accounting_excludes_preemption_and_tracks_migration(self):
        source = (ESP / "starter_product/src/starter_script_profile.c").read_text()
        state = source[source.index("typedef struct {"):
                       source.index("/* Published media/network/UI workers")]
        funcs = ("find_profile_slot", "trace_switch", "measure_kernel_tick",
                 "__wrap_xTaskIncrementTick", "__wrap_xTaskIncrementTickOtherCores",
                 "__wrap_vTaskSwitchContext", "starter_script_profile_begin",
                 "starter_script_profile_us", "starter_script_profile_report", "starter_script_profile_end")
        implementation = state + "\n" + "\n".join(function(source, name) for name in funcs)
        run_c(r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>
#define IRAM_ATTR
#define DRAM_ATTR
#define portNUM_PROCESSORS 2
#define CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ 240
enum { STARTER_SCRIPT_PROFILE_SLOTS=2, STARTER_SCRIPT_SWITCH_SLOTS=10 };
typedef int BaseType_t;
typedef struct {uint32_t residency_us,tick_us,probe_cycles,probe_reads,offcore_us,switch_boundaries;} starter_script_profile_report_t;
typedef struct {uint32_t at_us,span_us; uintptr_t handle;} starter_script_switch_span_t;
typedef struct {
    uint32_t window_us,overflow,overflow_us;
    unsigned core,count;
    starter_script_switch_span_t longest;
    starter_script_switch_span_t span[STARTER_SCRIPT_SWITCH_SLOTS];
} starter_script_switch_trace_t;
typedef void *TaskHandle_t;
typedef unsigned UBaseType_t;
static TaskHandle_t volatile pxCurrentTCBs[2];
static unsigned active_core,masked,tick_cost;
static bool in_isr;
static uint32_t cycle,probe_cycle_cost;
static uint32_t esp_cpu_get_cycle_count(void)
    {uint32_t value=cycle;cycle+=probe_cycle_cost;return value;}
static bool xPortInIsrContext(void) {return in_isr;}
static TaskHandle_t next_task;
static uint64_t tick;
static BaseType_t __real_xTaskIncrementTick(void) {tick+=tick_cost;return 1;}
static BaseType_t __real_xTaskIncrementTickOtherCores(void) {return __real_xTaskIncrementTick();}
static unsigned esp_cpu_get_core_id(void) {return active_core;}
static uint64_t esp_timer_get_time(void) {return tick;}
static TaskHandle_t xTaskGetCurrentTaskHandle(void) {return pxCurrentTCBs[active_core];}
static UBaseType_t portSET_INTERRUPT_MASK_FROM_ISR(void) {return masked++;}
static void portCLEAR_INTERRUPT_MASK_FROM_ISR(UBaseType_t previous) {masked=previous;}
static void __real_vTaskSwitchContext(void)
    {pxCurrentTCBs[active_core]=next_task;}
""" + implementation + r"""
static void replay_steady_clock(uint32_t wall,uint32_t residency,uint32_t probes,
                                uint32_t cycles,uint32_t cpu,unsigned uncounted)
{
    int loader,other;
    active_core=1;
    pxCurrentTCBs[1]=&loader;
    tick=2000000;
    const uint64_t start=tick;
    tick_cost=12;
    assert(starter_script_profile_begin());

    /* The measured CPU uses a phase delta. Choose a consistent modeled
     * starting stamp from the retained summary, not a reconstruction. */
    const uint32_t phase_start=residency-tick_cost-cycles/240-cpu;
    tick+=phase_start;
    probe_cycle_cost=cycles/probes;
    const uint64_t baseline=starter_script_profile_us(NULL);
    for (unsigned i=1;i<probes;++i) {
        ++tick;
        if (i+1==probes) probe_cycle_cost+=cycles%probes;
        assert(starter_script_profile_us(NULL)!=UINT64_MAX);
    }
    probe_cycle_cost=0;
    next_task=&other;
    __wrap_vTaskSwitchContext();
    tick+=wall-residency;
    next_task=&loader;
    __wrap_vTaskSwitchContext();
    in_isr=true;
    assert(__wrap_xTaskIncrementTickOtherCores()==1);
    /* Model a separate interrupt without a context switch. The production
     * profile has no wrapper for it, even when the true task CPU is lower. */
    tick+=uncounted;
    in_isr=false;
    assert(tick<=start+wall);
    tick=start+wall;
    assert(starter_script_profile_us(NULL)-baseline==cpu);
    const starter_script_profile_report_t r=starter_script_profile_report();
    assert(r.residency_us==residency && r.tick_us==tick_cost &&
           r.probe_reads==probes && r.probe_cycles==cycles &&
           r.offcore_us==wall-residency && r.switch_boundaries==1);
    assert((cpu-uncounted>6000)==(uncounted==0));
    starter_script_profile_end();
}

int main(void) {
    int other, loader;
    pxCurrentTCBs[0]=&loader;
    pxCurrentTCBs[1]=&other;
    tick=10;
    assert(starter_script_profile_us(NULL)==UINT64_MAX);
    assert(starter_script_profile_begin());
    assert(!starter_script_profile_begin());
    active_core=1;
    assert(starter_script_profile_us(NULL)==UINT64_MAX);
    starter_script_profile_end(); /* a non-owner cannot clear another task's active scope */
    assert(starter_script_profile_begin()); /* second worker acquires its own independent slot */
    assert(!starter_script_profile_begin());
    starter_script_profile_end();
    assert(starter_script_profile_us(NULL)==UINT64_MAX);
    active_core=0;
    tick=20;
    assert(starter_script_profile_us(NULL)==10);
    tick=30;
    next_task=&other;
    __wrap_vTaskSwitchContext();
    tick=80;
    next_task=&loader;
    __wrap_vTaskSwitchContext();
    tick=90;
    assert(starter_script_profile_us(NULL)==30);
    next_task=&other;
    __wrap_vTaskSwitchContext();
    active_core=1;
    tick=110;
    next_task=&loader;
    __wrap_vTaskSwitchContext();
    tick=125;
    assert(starter_script_profile_us(NULL)==45);
    next_task=&loader;
    __wrap_vTaskSwitchContext();
    tick=130;
    assert(starter_script_profile_us(NULL)==50);
    starter_script_profile_end();
    assert(starter_script_profile_us(NULL)==UINT64_MAX);
    tick=UINT32_MAX-3ULL;
    assert(starter_script_profile_begin());
    tick+=12;
    assert(starter_script_profile_us(NULL)==12);
    starter_script_profile_end();
    assert(!find_profile_slot(&loader) && !find_profile_slot(&other) && !masked);

    tick=100;
    assert(starter_script_profile_begin());
    tick=120;
    tick_cost=12;
    in_isr=true;
    assert(__wrap_xTaskIncrementTick()==1);
    in_isr=false;
    tick=150;
    probe_cycle_cost=480;
    assert(starter_script_profile_us(NULL)==38);
    tick=160;
    assert(starter_script_profile_us(NULL)==46);
    const starter_script_profile_report_t report=starter_script_profile_report();
    assert(report.residency_us==60 && report.tick_us==12 &&
           report.probe_cycles==480 && report.probe_reads==1);
    starter_script_profile_end();
    tick=200;
    assert(starter_script_profile_begin());
    assert(active_core==1); /* The ESP32-S3 worker is pinned to the secondary core. */
    in_isr=true;
    assert(__wrap_xTaskIncrementTickOtherCores()==1);
    in_isr=false;
    tick=230;
    assert(starter_script_profile_us(NULL)==18);
    assert(starter_script_profile_report().tick_us==12);
    starter_script_profile_end();

    /* Replay the measured 282.106 ms source phase with two CPU slices and
       known synthetic tick time. Residency and wall time must stay distinct. */
    tick=1000000;
    tick_cost=7;
    probe_cycle_cost=0;
    assert(starter_script_profile_begin());
    tick+=19000;
    next_task=&other;
    __wrap_vTaskSwitchContext();
    tick+=212986;
    next_task=&loader;
    __wrap_vTaskSwitchContext();
    in_isr=true;
    assert(__wrap_xTaskIncrementTickOtherCores()==1);
    in_isr=false;
    tick+=50113;
    assert(tick-1000000==282106);
    assert(starter_script_profile_us(NULL)==69113);
    assert(starter_script_profile_report().residency_us==69120);
    starter_script_profile_end();

    /* Same raw result admits both a true CPU excess and an untracked
     * IRQ large enough to push an otherwise conforming frame over 6 ms. */
    replay_steady_clock(57635,6648,7,39086,6088,0);
    replay_steady_clock(57635,6648,7,39086,6088,150);
    replay_steady_clock(62919,6353,5,35853,6046,0);
    replay_steady_clock(62919,6353,5,35853,6046,150);
    return 0;
}
""")

    def test_dual_startup_handoff_and_quarantine_scope(self):
        source = (ESP / "starter_product/src/starter_script_app.c").read_text()
        funcs = ("quarantined", "publish_worker_result", "publish_startup", "starter_script_detach", "sample_startup_input",
                 "select_rom_program", "startup_wait_us", "submit_startup", "finish_startup")
        implementation = "\n".join(function(source, name) for name in funcs)
        run_c(r'''
#include "xiaotai_script_host.h"
#include <assert.h>
#include <stdatomic.h>
#include <inttypes.h>
#include <string.h>
#define CONFIG_STARTER_DUAL_SCRIPT_APP 1
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define SCRIPT_HOST_PYTHON 2
#define SCRIPT_HOST_LUA 1
#define SCRIPT_COMPANION 1
static bool s_active_rom_entry;
static const uint8_t aquarium_builtin_start[8]={0};
static const uint8_t *aquarium_builtin_end=aquarium_builtin_start+sizeof(aquarium_builtin_start);
enum { SCRIPT_LOADER_IDLE, SCRIPT_LOADER_QUEUED, SCRIPT_LOADER_READY, SCRIPT_LOADER_CANCELED, SCRIPT_LOADER_ACTIVE };
typedef struct {char version[32];} description_t;
static description_t fw={"candidate-current"};
static description_t *esp_app_get_description(void) {return &fw;}
typedef struct {uint8_t digest[32]; uint32_t generation;} script_record_t;
static struct {char version[32];uint8_t digest[32];uint32_t generation;} s_quarantine;
typedef struct {int engine;} vm_t;
static vm_t s_vm;
static lua_app_package_t s_program,s_load_program;
static atomic_uint s_loader, s_package_owner,s_trial_state;
enum { SCRIPT_TRIAL_IDLE };
enum { SCRIPT_PACKAGE_IDLE };
typedef lua_app_input_t app_input_t;
typedef int lv_disp_t;
typedef struct {
    bool (*receive)(const char *,int32_t *);
    void (*session)(lua_app_input_t *);
    void (*control)(void);
} test_channel_t;
static const test_channel_t *s_channel;
static void *s_canvas,*s_script_task,*s_loader_task;
static bool s_loading,s_has_frame,s_startup_retried,s_load_retry,s_script_fault;
static atomic_bool s_exit_requested;
static size_t s_worker_memory,s_worker_peak;
static struct {size_t memory,peak;} s_frame_profile;
static unsigned s_route,s_steps,s_failures,s_front,draws,width=304,key;
static uint32_t s_script_entry,s_startup_touch_epoch;
static uint64_t tick,s_started_us,s_load_done,s_load_queued,s_load_submit_us,s_load_handoff_us,s_last_step_us;
static uint64_t s_startup_limit_us=300000;
static int32_t s_words[LUA_APP_SAVE_WORDS];
static lua_app_frame_t s_frames[2],s_prepared_frame;
static lua_app_input_t s_input;
static script_record_t s_cached[2]={{.generation=1},{.generation=2}};
static bool s_load_compiled;
static unsigned s_load_key;
static unsigned compiled_key(unsigned route,const script_record_t *record)
    {(void)route;return record->generation;}
static bool select_compiled(lua_app_package_t *program,unsigned route,const script_record_t *record)
    {(void)program;(void)route;(void)record;return false;}
static uint8_t s_slot[2];
static struct {unsigned phase;} s_last_load;
typedef struct {
    uint32_t session_generation;
    unsigned state;
} starter_runtime_status_t;
static starter_runtime_status_t runtime;
typedef struct {
    lua_app_input_t input;
    char names[8][32];
    int32_t words[LUA_APP_SAVE_WORDS];
    uint32_t entry, package, session, touch;
    unsigned runtime_state;
} script_startup_input_t;
static script_startup_input_t s_startup_input;
static starter_runtime_status_t starter_runtime_status_snapshot(void) {return runtime;}
static unsigned starter_runtime_take_script_key(void) {unsigned k=key;key=0;return k;}
static lv_disp_t *lv_obj_get_disp(void *obj) {return obj;}
static unsigned lv_obj_get_width(void *obj) {(void)obj;return width;}
static unsigned lv_obj_get_height(void *obj) {(void)obj;return 192;}
static unsigned lv_disp_get_rotation(void *obj) {(void)obj;return 0;}
static unsigned lv_disp_get_physical_hor_res(void *obj) {(void)obj;return 320;}
static unsigned lv_disp_get_physical_ver_res(void *obj) {(void)obj;return 240;}
static void lv_obj_invalidate(void *obj) {assert(obj==s_canvas);++draws;}
static lua_app_result_t s_load_result;
static unsigned queues,closes,rejected,checkpoints;
static uint64_t now_us(void *unused) {(void)unused;return tick;}
static void xTaskNotifyGive(void *unused)
    {(void)unused;if (atomic_load(&s_loader)==SCRIPT_LOADER_QUEUED) ++queues;}
static void checkpoint(uint64_t now,bool leaving) {(void)now;assert(leaving);++checkpoints;}
static void close_worker_vm(void) {
    atomic_store(&s_exit_requested,false);
    ++closes;
    atomic_store(&s_loader,SCRIPT_LOADER_IDLE);
}
static size_t app_used(vm_t *app) {(void)app;return 1;}
static size_t app_peak(vm_t *app) {(void)app;return 2;}
static void reject_package(unsigned r,lua_app_result_t value)
    {(void)r;assert(value==LUA_APP_MEMORY);++rejected;}
static bool allow_cold_reopen(lua_app_result_t result) {(void)result;return false;}
static bool finish_startup(void);
static bool startup_save_ready(void) {return true;}
static void attach(unsigned language) {
    s_startup_retried=false;
    ++s_script_entry;
    s_steps=0;
    s_canvas=&tick;
    s_program.engine=language;
    s_loading=true;
    s_started_us=tick;
}
''' + implementation + r'''
int main(void)
{
    script_record_t record={.generation=1,.digest={42}};
    s_quarantine.generation=1;
    strcpy(s_quarantine.version,"candidate-stale");
    memcpy(s_quarantine.digest,record.digest,32);
    assert(!quarantined(&record));
    strcpy(s_quarantine.version,fw.version);
    assert(quarantined(&record));
    record.digest[0]=43;
    assert(!quarantined(&record));

    /* A busy worker must not make the rendering tick wait or consume the VM. */
    tick=100;
    attach(1);
    assert(!finish_startup() && queues==1 && s_load_queued==100);
    assert(!finish_startup() && !closes);
    starter_script_detach();
    assert(atomic_load(&s_loader)==SCRIPT_LOADER_CANCELED && !closes && !checkpoints);
    attach(2);
    assert(!finish_startup() && queues==1);
    publish_startup(); /* stale result is discarded before accepting the swap */
    assert(closes==1 && atomic_load(&s_loader)==SCRIPT_LOADER_IDLE);
    assert(!finish_startup() && queues==2 && s_load_program.engine==2);

    s_load_result=LUA_APP_MEMORY;
    s_load_done=tick;
    publish_startup();
    assert(!finish_startup() && s_failures==1 && rejected==1 && !s_canvas);
    close_worker_vm();
    assert(closes==2 && !checkpoints);

    s_route=SCRIPT_COMPANION;
    s_active_rom_entry=true;
    attach(SCRIPT_HOST_LUA);
    s_program.permissions=5;
    assert(!finish_startup() && queues==3);
    assert(s_load_program.builtin_bytecode && s_load_program.permissions==5);
    tick+=startup_wait_us();
    assert(!finish_startup() && atomic_load(&s_loader)==SCRIPT_LOADER_CANCELED);
    s_active_rom_entry=false;
    publish_startup();
    assert(closes==3);

    attach(2);
    assert(!finish_startup() && queues==4);
    s_load_result=LUA_APP_OK;
    s_load_done=tick;
    publish_startup();
    tick+=20;
    s_prepared_frame.count=1;
    s_prepared_frame.state[0]=17;
    assert(finish_startup() && s_load_handoff_us==20);
    assert(s_steps==1 && s_has_frame && !s_loading && draws==1 &&
           s_input.lifecycle==SCRIPT_RESUME && s_words[0]==17 && checkpoints==0);
    starter_script_detach();
    assert(atomic_load(&s_exit_requested));
    close_worker_vm();
    assert(!s_canvas && closes==4 && checkpoints==1);

    attach(2);
    assert(!finish_startup() && queues==5);
    s_load_result=LUA_APP_OK;
    s_load_done=tick;
    publish_startup();
    tick+=startup_wait_us();
    assert(!finish_startup());
    close_worker_vm();
    assert(closes==5);

    attach(1);
    assert(!finish_startup() && queues==6);
    publish_startup();
    ++runtime.session_generation;
    assert(!finish_startup() && !s_canvas && draws==1);
    close_worker_vm();
    assert(closes==6);
    attach(1);
    assert(!finish_startup() && queues==7);
    publish_startup();
    ++s_cached[s_route].generation;
    assert(!finish_startup() && !s_canvas && draws==1);
    close_worker_vm();
    assert(closes==7);
    attach(1);
    assert(!finish_startup() && queues==8);
    publish_startup();
    ++s_script_entry;
    assert(!finish_startup() && !s_canvas && draws==1);
    close_worker_vm();
    assert(closes==8);

    attach(1);
    assert(!finish_startup() && queues==9);
    const uint64_t original_deadline=s_load_queued+SCRIPT_LOAD_WAIT_US;
    publish_startup();
    ++width;
    assert(!finish_startup() && queues==10 && draws==1 && s_startup_retried);
    assert(s_load_queued+SCRIPT_LOAD_WAIT_US==original_deadline && s_startup_input.input.width==width && s_load_retry);
    ++closes; /* A retry discards its previous VM on the worker. */
    publish_startup();
    ++s_startup_touch_epoch;
    assert(!finish_startup() && !s_canvas && queues==10);
    close_worker_vm();
    assert(closes==10);
    assert(checkpoints==1 && draws==1 && s_words[0]==17);

    attach(1);
    assert(!finish_startup() && queues==11);
    publish_startup();
    ++width;
    assert(!finish_startup() && queues==12);
    publish_startup();
    assert(finish_startup() && draws==2 && s_steps==1);
    return 0;
}
''',
              include_dirs=[ROOT / "product/include"], cflags=["-Wno-unused-variable"])

    def test_transient_script_budget_failures_do_not_persist_quarantine(self):
        source = (ESP / "starter_product/src/starter_script_app.c").read_text()
        run_c(r'''
#include "xiaotai_lua_app.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define SCRIPT_COMPANION 1
typedef unsigned starter_script_route_t;
static struct {char version[32];} fw={"candidate"};
static void *s_quarantine_queue,*s_save_task;
static unsigned writes,notifies;
static uint32_t s_rejected_generation[2];
typedef struct {uint8_t digest[32]; uint32_t generation;} script_record_t;
static const script_record_t s_cached[2]={[SCRIPT_COMPANION]={.digest={42},.generation=3}};
static struct {char version[32]; uint8_t digest[32]; uint32_t generation;} s_quarantine;
#define esp_app_get_description() (&fw)
static void xQueueOverwrite(void *queue,const void *value)
    {(void)queue;assert(value==&s_quarantine);++writes;}
static void xTaskNotifyGive(void *task) {(void)task;++notifies;}
''' + function(source, "reject_package") + r'''
int main(void) {
    reject_package(SCRIPT_COMPANION,LUA_APP_TIME);
    reject_package(SCRIPT_COMPANION,LUA_APP_CPU_TIME);
    reject_package(SCRIPT_COMPANION,LUA_APP_EXPIRED);
    reject_package(SCRIPT_COMPANION,LUA_APP_MEMORY);
    assert(s_rejected_generation[SCRIPT_COMPANION]==3 && !writes && !notifies);
    reject_package(SCRIPT_COMPANION,LUA_APP_INSTRUCTIONS);
    assert(writes==1 && notifies==1 && s_quarantine.generation==3 &&
           s_quarantine.digest[0]==42 && !strcmp(s_quarantine.version,fw.version));
    return 0;
}
''', include_dirs=[ROOT / "product/include"])

    def test_visit_waits_for_startup_or_uses_native_once(self):
        source = (ESP / "starter_product/src/starter_aquarium_ui.inc").read_text()
        run_c(r'''
#include <stdbool.h>
#include <stdint.h>
#include <assert.h>
typedef struct {unsigned phase;} aquarium_view_t;
enum { AQUARIUM_HOME, AQUARIUM_CONNECTING, LUA_APP_INVITE };
static struct {unsigned token; int64_t deadline; unsigned target;} s_script_visit;
static unsigned sends, offers;
static bool loading, ready;
static int64_t now;
static int64_t monotonic_ms(void) {return now;}
static bool starter_script_waiting(void) {return loading;}
static bool starter_script_consent(unsigned action,unsigned token) {
    assert(action==LUA_APP_INVITE && token==7);
    if (ready) ++offers;
    return ready;
}
static int starter_runtime_aquarium_visit_target(const unsigned *target) {
    assert(*target==42);
    ++sends;
    return 0;
}
''' + function(source, "aqua_dispatch_script_visit") + r'''
int main(void) {
    const aquarium_view_t home={AQUARIUM_HOME};
    s_script_visit.target=42;
    s_script_visit.deadline=1500;
    s_script_visit.token=7;
    loading=true;
    aqua_dispatch_script_visit(&home);
    assert(s_script_visit.token==7 && !sends && !offers);
    loading=false;
    aqua_dispatch_script_visit(&home);
    aqua_dispatch_script_visit(&home);
    assert(!s_script_visit.token && sends==1 && !offers);
    s_script_visit.token=7;
    ready=true;
    aqua_dispatch_script_visit(&home);
    assert(s_script_visit.token==7 && sends==1 && offers==1);
    now=1501;
    aqua_dispatch_script_visit(&home);
    assert(!s_script_visit.token && sends==1 && offers==1);
    return 0;
}
''')

    def test_product_metrics_use_task_context_and_identify_unavailable_cpu_time(self):
        source = (ESP / "starter_product/src/starter_product.c").read_text()
        metrics_start = source.index("enum { SCRIPT_METRIC_BUCKET_MS")
        metrics_end = source.index("\n#endif\n\nstatic void product_render_monitor", metrics_start)
        for runtime_stats in (0, 1):
            with self.subTest(runtime_stats=runtime_stats):
                run_c(r'''
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#define CONFIG_STARTER_SCRIPT_APP 1
#define configUSE_TRACE_FACILITY configGENERATE_RUN_TIME_STATS
#define CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER configGENERATE_RUN_TIME_STATS
#define configTICK_RATE_HZ 1000
#define ESP_OK 0
#define ESP_ERR_TIMEOUT 1
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define PRODUCT_UI_REFRESH_LOG_INTERVAL_US 5000000
#define LV_MIN(a,b) ((a) < (b) ? (a) : (b))
#define ESP_LOGD(tag, ...) do { if (false) printf(__VA_ARGS__); } while (0)
typedef int esp_err_t;
typedef void *TaskHandle_t;
typedef struct {uint32_t ulRunTimeCounter;} TaskStatus_t;
typedef struct {int unused;} lv_disp_drv_t;
typedef struct {
    uint32_t generation, audio_played, audio_dropped, audio_write_failed;
    uint32_t call_dma_gap_count, call_dma_gap_us;
} starter_media_status_t;
static starter_media_status_t media;
static int task;
static uint32_t runtime_us;
static int64_t clock_us = 100000;
static bool lock_ok = true, locked;
static char line[1024];
static unsigned samples;
static bool lvgl_port_lock(unsigned timeout) {assert(timeout == 100); return locked = lock_ok;}
static void lvgl_port_unlock(void) {assert(locked); locked = false;}
static int64_t esp_timer_get_time(void) {return clock_us;}
static starter_media_status_t starter_media_status(void) {assert(locked); return media;}
static TaskHandle_t xTaskGetCurrentTaskHandle(void) {return &task;}
enum {pdFALSE, eInvalid};
static void vTaskGetInfo(TaskHandle_t handle, TaskStatus_t *info, int stack, int state)
{
    assert(locked && handle == &task && stack == pdFALSE && state == eInvalid);
    info->ulRunTimeCounter = runtime_us;
    ++samples;
}
static size_t heap_caps_get_free_size(unsigned caps) {return caps * 100;}
static size_t heap_caps_get_largest_free_block(unsigned caps) {return caps * 50;}
static size_t heap_caps_get_minimum_free_size(unsigned caps) {return caps * 25;}
static void starter_script_status(void) {}
static int capture(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int result = vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    return result;
}
#define printf capture
static void (*s_previous_render_monitor)(lv_disp_drv_t *, uint32_t, uint32_t);
''' + source[metrics_start:metrics_end] + "\n" + function(source, "product_render_monitor") + r'''
int main(void)
{
    assert(starter_product_script_status(false) == ESP_OK);
    assert(strstr(line, "lvgl-cpu-us=na"));
    assert(starter_product_script_status(true) == ESP_OK);
    product_render_monitor(NULL, 8, 100);
    assert(starter_product_script_status(false) == ESP_OK);
    assert(strstr(line, "lvgl-cpu-us=na"));

    runtime_us = 10000;
    assert(starter_product_script_status(true) == ESP_OK);
    clock_us += 30000;
    product_render_monitor(NULL, 4, 80);
    clock_us += 30000;
    product_render_monitor(NULL, 7, 120);
    product_render_monitor(NULL, 15, 0);
    runtime_us += 345;
    media.audio_played = 2;
    assert(starter_product_script_status(false) == ESP_OK);
#if configGENERATE_RUN_TIME_STATS
    assert(strstr(line, "lvgl-cpu-us=345") && samples == 3);
#else
    assert(strstr(line, "lvgl-cpu-us=na") && samples == 0);
#endif
    assert(strstr(line, "frames=2 pixels=200"));
    assert(strstr(line, "render-wall-ms=11 render-wall-max-ms=7"));
    assert(strstr(line, "gap-p95-ms-floor=30") && strstr(line, "played=2"));
    clock_us += UINT64_C(1) << 32;
    assert(starter_product_script_status(false) == ESP_OK);
    assert(strstr(line, "lvgl-cpu-us=na"));
    lock_ok = false;
    assert(starter_product_script_status(false) == ESP_ERR_TIMEOUT);
}
''', cflags=[f"-DconfigGENERATE_RUN_TIME_STATS={runtime_stats}"])

    def test_wall_deadline_drops_one_frame_and_recovers_or_falls_back(self):
        source = (ESP / "starter_product/src/starter_script_app.c").read_text()
        run_c(r'''
#include "xiaotai_script_app.h"
#include <assert.h>
#include <stdint.h>
#define SCRIPT_WALL_MISS_LIMIT 3U
static uint32_t s_wall_streak, s_wall_drops, s_failures, s_max_attempt_us;
static unsigned reports, stopped;
static void log_step_budget(const char *action, const char *id, xap_step_result_t result,
                            const xap_step_stats_t *stats)
{
    (void)id;
    (void)result;
    assert(stats->wall_us);
    ++reports;
    if (action[0] == 's') ++stopped;
}
static xap_program_t s_program = {.id = "aquarm"};
''' + function(source, "record_step_result") + r'''
int main(void)
{
    xap_step_stats_t stats = {.wall_us = 5000};
    assert(record_step_result(XAP_STEP_WALL_BUDGET, &stats));
    assert(s_wall_drops == 1 && s_wall_streak == 1 && !s_failures);
    stats.wall_us = 800;
    assert(record_step_result(XAP_STEP_OK, &stats));
    assert(s_wall_streak == 0 && s_max_attempt_us == 5000 && reports == 1);
    stats.wall_us = 1500;
    assert(record_step_result(XAP_STEP_WALL_BUDGET, &stats));
    assert(record_step_result(XAP_STEP_WALL_BUDGET, &stats));
    assert(!record_step_result(XAP_STEP_WALL_BUDGET, &stats));
    assert(s_wall_drops == 4 && s_failures == 1 && stopped == 1);
    assert(record_step_result(XAP_STEP_OK, &stats));
    assert(!record_step_result(XAP_STEP_CPU_BUDGET, &stats));
    assert(!record_step_result(XAP_STEP_SHAPE_BUDGET, &stats));
    assert(s_wall_drops == 4 && s_failures == 3 && stopped == 3);
}
''', include_dirs=[ROOT / "product/include"])

    def test_cycle_display_switch_queues_while_lvgl_busy_and_respects_scope(self):
        source = (ESP / "starter_product/src/starter_script_page.inc").read_text()
        start = source.index("enum { SCRIPT_UI_WAIT_US")
        end = source.index("#else\nstatic void script_companion_async", start)
        implementation = source[start:end]
        run_c(r'''
#include <assert.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define CONFIG_STARTER_AQUARIUM 1
#define ESP_OK 0
#define ESP_ERR_TIMEOUT 1
#define ESP_ERR_INVALID_STATE 2
#define pdTRUE 1
#define ESP_LOGI(tag, ...) log_line(__VA_ARGS__)
#define ESP_LOGW(tag, ...) log_line(__VA_ARGS__)
typedef int esp_err_t;
typedef enum { PAGE_AQUARIUM, PAGE_CALL, PAGE_MENU } product_page_t;
typedef enum { SCRIPT_UI_NATIVE, SCRIPT_UI_COMPANION, SCRIPT_UI_AQUARIUM, SCRIPT_UI_METRICS } script_ui_action_t;
typedef struct {
    int64_t submitted_us;
    uint32_t generation, page_epoch, session_generation;
    script_ui_action_t action;
} script_ui_request_t;
typedef struct { bool script; script_ui_request_t request; } product_ui_event_t;
enum { STARTER_RUNTIME_WAITING, STARTER_RUNTIME_CALL_ACTIVE };
typedef struct { int state; uint32_t session_generation; } starter_runtime_status_t;
static starter_runtime_status_t runtime;
static product_page_t s_page=PAGE_AQUARIUM;
static void *s_voice_queue=&s_page;
static bool lock_busy=true, enabled, ready=true;
static int64_t clock_us;
static unsigned renders, queued;
static product_ui_event_t queue[2];
static char last[256];
static void log_line(const char *format, ...)
{
    va_list args;
    va_start(args,format);
    vsnprintf(last,sizeof(last),format,args);
    va_end(args);
}
static int64_t esp_timer_get_time(void) { return clock_us; }
static bool starter_product_script_ready(void) { return ready; }
static starter_runtime_status_t starter_runtime_status_snapshot(void) { return runtime; }
static int xQueueSend(void *q,const product_ui_event_t *event,unsigned ticks)
{
    assert(q==s_voice_queue && !ticks && event->script);
    if (queued==2) return 0;
    queue[queued++]=*event;
    return pdTRUE;
}
static void starter_script_companion_enabled(bool value)
{
    assert(!lock_busy);
    enabled=value;
}
static void script_reset_metrics(uint32_t generation) {assert(generation && !lock_busy);}
typedef int starter_media_status_t;
static void render_page(void);
''' + implementation + r'''
static void render_page(void)
{
    assert(!lock_busy);
    ++renders;
    script_ui_note_page(s_page);
}
static esp_err_t product_open_aquarium_ui(void)
{
    s_page=PAGE_AQUARIUM;
    render_page();
    return ESP_OK;
}
static void drain(bool blocked)
{
    script_ui_request_t batch[2];
    for (unsigned i=0;i<queued;++i) batch[i]=queue[i].request;
    script_ui_apply_batch(batch,queued,blocked);
    queued=0;
}
int main(void)
{
    script_ui_note_page(s_page);
    assert(starter_product_script_companion(true)==ESP_OK);
    assert(queued==1 && !renders && !enabled && strstr(last,"result=queued generation=1"));
    clock_us=116273;
    lock_busy=false;
    drain(false);
    assert(enabled && renders==1 && strstr(last,"result=applied generation=1 queue-wall-us=116273"));
    starter_product_script_switch_status();

    assert(starter_product_script_companion(false)==ESP_OK);
    assert(starter_product_script_companion(true)==ESP_OK);
    assert(starter_product_script_companion(false)==ESP_ERR_TIMEOUT);
    drain(false);
    assert(enabled && renders==2 && strstr(last,"result=applied generation=3"));

    assert(starter_product_script_companion(false)==ESP_OK);
    s_page=PAGE_MENU;
    render_page();
    s_page=PAGE_AQUARIUM;
    render_page();
    drain(false);
    assert(enabled && renders==4 && strstr(last,"result=cancelled generation=5"));

    assert(starter_product_script_companion(false)==ESP_OK);
    ++runtime.session_generation;
    drain(false);
    assert(enabled && strstr(last,"result=cancelled generation=6"));
    assert(starter_product_script_companion(false)==ESP_OK);
    drain(true);
    assert(enabled && strstr(last,"result=cancelled generation=7"));

    assert(starter_product_script_companion(false)==ESP_OK);
    clock_us+=SCRIPT_UI_WAIT_US;
    drain(false);
    assert(enabled && renders==4 && strstr(last,"result=timeout generation=8"));

    s_page=PAGE_MENU;
    render_page();
    assert(starter_product_script_companion(false)==ESP_OK);
    drain(false);
    assert(!enabled && renders==5);
    assert(script_ui_submit(SCRIPT_UI_AQUARIUM)==ESP_OK);
    drain(false);
    assert(s_page==PAGE_AQUARIUM && renders==6 && !enabled);
    ready=false;
    assert(starter_product_script_companion(true)==ESP_ERR_INVALID_STATE && !queued);
    assert(starter_product_script_companion(false)==ESP_OK);
    drain(false);
    assert(!enabled);
    assert(script_ui_submit(SCRIPT_UI_AQUARIUM)==ESP_OK);
    drain(false);
    assert(s_page==PAGE_AQUARIUM && !enabled);
}
''')

    def test_script_draw_skips_off_clip_shapes_and_preserves_rounded_geometry(self):
        source = (ESP / "starter_product/src/starter_script_app.c").read_text()
        run_c(r'''
#include "xiaotai_script_app.h"
typedef xap_shape_t app_shape_t;
typedef xap_frame_t app_frame_t;
#include <assert.h>
typedef struct { int x1, y1, x2, y2; } lv_area_t;
typedef struct { const lv_area_t *clip_area; } lv_draw_ctx_t;
typedef struct { int bg_opa, bg_color, radius; } lv_draw_rect_dsc_t;
typedef struct { void *target; lv_draw_ctx_t *draw; } lv_event_t;
enum { LV_OPA_COVER = 255, LV_RADIUS_CIRCLE = 999 };
static const lv_area_t clip = {10, 20, 14, 24};
static lv_draw_ctx_t draw = {&clip};
static int canvas;
static void *s_canvas = &canvas;
static bool s_has_frame;
static unsigned s_front, drawn;
static xap_frame_t s_frames[2];
static void *lv_event_get_target(lv_event_t *e) { return e->target; }
static lv_draw_ctx_t *lv_event_get_draw_ctx(lv_event_t *e) { return e->draw; }
static void lv_obj_get_coords(void *obj, lv_area_t *a)
{
    assert(obj == &canvas);
    *a = (lv_area_t){8, 18, 311, 209};
}
static void lv_draw_rect_dsc_init(lv_draw_rect_dsc_t *style) { *style = (lv_draw_rect_dsc_t){0}; }
static int lv_color_hex(uint32_t color) { return color; }
static bool _lv_area_is_on(const lv_area_t *a, const lv_area_t *b)
{
    return a->x1 <= b->x2 && a->x2 >= b->x1 && a->y1 <= b->y2 && a->y2 >= b->y1;
}
static void lv_draw_rect(lv_draw_ctx_t *ctx, const lv_draw_rect_dsc_t *style, const lv_area_t *area)
{
    assert(ctx == &draw && style->radius == LV_RADIUS_CIRCLE && style->bg_opa == LV_OPA_COVER);
    assert(area->x1 == 8 && area->y1 == 18 && area->x2 == 15 && area->y2 == 25);
    ++drawn;
}
''' + function(source, "shape_area") + function(source, "starter_script_draw") + r'''
int main(void)
{
    lv_event_t event = {&canvas, &draw};
    assert(!starter_script_draw(&event));
    s_has_frame = true;
    s_frames[0].count = 2;
    s_frames[0].scene[0] = (xap_shape_t){.x=80, .y=80, .w=9, .h=9};
    s_frames[0].scene[1] = (xap_shape_t){.w=8, .h=8, .rounded=true};
    assert(starter_script_draw(&event) && drawn == 1);
}
''', include_dirs=[ROOT / "product/include"])

    def test_local_console_can_start_an_app_before_rtc(self):
        source = (ESP / "starter_console/src/starter_console.c").read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#define CONFIG_STARTER_SCRIPT_APP 1
#define ESP_ERR_INVALID_STATE 1
static atomic_bool s_runtime_ready;
static bool ui_ready;
static unsigned opened;
static bool starter_product_script_ready(void) { return ui_ready; }
static bool xiaotai_console_recovery_command(const char *name) { return !strcmp(name, "version"); }
static int request_result(const char *name, int result)
{
    assert(!strcmp(name, "script-app") && result == ESP_ERR_INVALID_STATE);
    return 1;
}
static int command_script_app(int argc, char **argv)
{
    assert(argc == 2 && !strcmp(argv[1], "open-companion"));
    ++opened;
    return 0;
}
static int version(int argc, char **argv) { assert(argc == 1 && argv); return 0; }
static struct { const char *name; int (*function)(int, char **); } s_command_entries[] = {
    {"version", version}, {"call", version}
};
static size_t s_command_count = sizeof(s_command_entries) / sizeof(*s_command_entries);
''' + function(source, "dispatch_command") + r'''
int main(void)
{
    char *script[] = {"script-app", "open-companion"};
    char *call[] = {"call"};
    char *identity[] = {"version"};
    assert(dispatch_command(2, script) == 1 && !opened);
    ui_ready = true;
    assert(dispatch_command(2, script) == 0 && opened == 1);
    assert(dispatch_command(1, call) == 1 && dispatch_command(1, identity) == 0);
}
''')

    def test_offline_provisioning_preserves_explicitly_opened_app(self):
        source = (ESP / "starter_product/src/starter_product.c").read_text()
        guard_start = source.index("    bool local_app =")
        guard_end = source.index("    bool wifi_connected", guard_start)
        redirect_start = source.index("    if (!wifi_connected && wifi_manager_provisioning()")
        redirect_end = source.index("    s_previous_wifi_connected", redirect_start)
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#define CONFIG_STARTER_SCRIPT_APP 1
enum {PAGE_HOME_FACE, PAGE_NETWORK, PAGE_DIAGNOSTICS, PAGE_SCRIPT};
static unsigned s_page, renders;
static bool wifi_manager_provisioning(void) { return true; }
static void render_page(void) { ++renders; }
static void tick(void)
{
    const bool wifi_connected = false, session_idle = true, wifi_notice_visible = false;
''' + source[guard_start:guard_end] + source[redirect_start:redirect_end] + r'''
}
int main(void)
{
    s_page = PAGE_SCRIPT;
    tick();
    assert(s_page == PAGE_SCRIPT && renders == 0);
    s_page = PAGE_HOME_FACE;
    tick();
    assert(s_page == PAGE_NETWORK && renders == 1);
}
''')

    def test_call_audio_probe_counts_only_gap_beyond_dma_capacity(self):
        source = (ESP / "starter_media_s3/starter_media.c").read_text()
        run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#define AUDIO_I2S_DMA_DESC_NUM 6
#define AUDIO_I2S_DMA_FRAME_NUM 240
#define AUDIO_HW_SAMPLE_RATE_HZ 16000
static atomic_uint s_call_dma_gap_count, s_call_dma_gap_us;
static int64_t s_call_dma_until_us;
static uint32_t s_call_dma_generation;
static int64_t timestamp_us;
static int64_t esp_timer_get_time(void) { return timestamp_us; }
''' + function(source, "audio_call_write_probe") + r'''
int main(void)
{
    timestamp_us = 120000;
    audio_call_write_probe(1, 100000);
    timestamp_us = 200000;
    audio_call_write_probe(1, 180000);
    assert(!s_call_dma_gap_count);
    timestamp_us = 320000;
    audio_call_write_probe(1, 300000);
    assert(s_call_dma_gap_count == 1 && s_call_dma_gap_us == 10000);
    timestamp_us = 600000;
    audio_call_write_probe(2, 580000);
    assert(s_call_dma_gap_count == 1 && s_call_dma_gap_us == 10000);
}
''')

    def test_usb_transfer_requires_matching_build_and_replies(self):
        from hashlib import sha256
        import json

        data = build(json.loads((ROOT / "product/script_apps/aquarium.json").read_text()))
        digest = sha256(data).hexdigest()
        verify(data, digest)
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            verify(data, "0" * 64)

        version = "2.1.2+build.173"
        cases = ("accept", "dumb", "usb-reset", "wrong", "suffix", "stale", "log", "truncated", "bad-sha", "reject",
                 "short-version", "short-install", "lost-install", "nested-prompt", "stale-ack",
                 "watchdog-echo", "watchdog-corrupt")
        for case in cases:
            with self.subTest(case=case):
                self.exercise_usb_pty(case, version, data, digest)

    def test_e404_legacy_append_512_exact_pty_replay(self):
        import hashlib
        import json
        data = bytearray(build(json.loads((ROOT / "product/script_apps/aquarium.json").read_text())))
        data[12] = 255
        checksum = hashlib.sha256(data).hexdigest()
        self.exercise_usb_pty("legacy-512", "2.1.2+build.175", data, checksum)

    @unittest.skipUnless(importlib.util.find_spec("serial"), "install-usb CLI requires pyserial")
    def test_usb_cli_keeps_private_wire_capture(self):
        from hashlib import sha256
        import json

        data = build(json.loads((ROOT / "product/script_apps/blocks.json").read_text()))
        self.exercise_usb_pty("cli", "2.1.2+build.173", data, sha256(data).hexdigest())

    @unittest.skipUnless(importlib.util.find_spec("serial"), "install-usb CLI requires pyserial")
    def test_lua_package_uses_the_same_version_gated_cli(self):
        from hashlib import sha256
        from lua_app import pack
        for name, app_id in (("blocks", "blocks"), ("aquarium", "aquarm")):
            with self.subTest(name=name):
                data = pack(app_id, (ROOT / f"product/lua_apps/{name}.lua").read_bytes())
                self.exercise_usb_pty("cli", "2.1.2+build.226", data, sha256(data).hexdigest(),
                                      cli_script="lua_app.py")

    def test_dual_catalog_uses_one_version_and_route(self):
        from script_package import pack

        for engine, extension in (("lua", "lua"), ("python", "py")):
            with self.subTest(engine=engine):
                source = ROOT / f"product/{engine}_apps/aquarium.{extension}"
                data = pack(engine, "aquarm", 1, source.read_bytes(), 3)
                self.exercise_usb_pty("cli", "2.1.2+build.233", data, sha256(data).hexdigest(),
                                      cli_script="script_package.py")

    def exercise_usb_pty(self, case, version, data, digest, cli_script="script_app.py"):
        # A POSIX PTY tests actual byte delivery and preserves separate reads
        # when the device emulator sends one response in several writes.
        master, slave = pty.openpty()
        tty.setraw(slave)
        commands = []
        stopped = threading.Event()
        prompt = b"starter>  "

        def identity(value):
            return (f"Firmware: version={value} built=Dec  7 2026 11:26:58 "
                    "elf-sha256=a5191b76a\r\n").encode()

        def send(*chunks):
            for chunk in chunks:
                os.write(master, chunk)
                stopped.wait(.003)

        def device():
            pending = b""
            while not stopped.is_set():
                if not select.select([master], [], [], .05)[0]:
                    continue
                pending += os.read(master, 1024)
                while b"\r" in pending:
                    wire, pending = pending.split(b"\r", 1)
                    command = wire.lstrip(b"\x15\x7f")
                    commands.append(command)
                    if not command:
                        send(prompt, prompt)
                    elif command.startswith(b"xap-sync-"):
                        if case == "usb-reset" and len(commands) == 1:
                            send(b"ESP-ROM:esp32s3-20210327\r\n",
                                 b"rst:0x15 (USB_UART_CHIP_RESET),boot:0x2a (SPI_FAST_FLASH_BOOT)\r\n",
                                 b"I (3029) starter_main: UI ready\r\n", prompt)
                            continue
                        echo = prompt + command if case in ("dumb", "cli") else (
                            b"\rstarter>  " + command + b"\x1b[0K")
                        send(identity(version), prompt, b"Unrecognized command\r\n",
                             echo + b"\r\n",
                             b"I (7) wifi: background\r\n", b"Unrecognized command\r\n", prompt)
                    elif command == b"version":
                        echo = (prompt, b"ver", b"sion\r\n") if case in ("dumb", "cli") else (
                            b"\rstarter>  ver", b"\x1b[0K\rstarter>  version\x1b[0K\r\n")
                        send(identity(version), prompt, *echo, b"I (15) esp: log contains starter> \r\n")
                        if case == "stale":
                            send(b"TiRTC SDK: v2.6.3\r\n", prompt)
                        elif case == "log":
                            send(b"I (16) esp: " + identity(version), prompt)
                        elif case == "truncated":
                            send(identity(version).split(b" built=")[0] + b"\r\n", prompt)
                        elif case == "bad-sha":
                            send(identity(version).replace(b"a5191b76a", b"a51"), prompt)
                        else:
                            value = {"wrong": "2.1.2+build.164", "suffix": version + "0"}.get(case, version)
                            reply = identity(value)
                            send(reply[:4], reply[4:27], reply[27:], b"TiRTC SDK: v2.6.3\r\n", prompt)
                    elif command.startswith(b"script-app "):
                        if case == "legacy-512":
                            assert command.startswith(b"script-app append 512 ") and len(command) == 278
                            # The two raw CR/LF-delimited lines in the capture.
                            send(prompt, command[:220], prompt[:3], prompt[3:], command[220:],
                                 b"\r\nUnrecognized command\r\n", prompt)
                            continue
                        if command.startswith(b"script-app append 0 ") and case in ("watchdog-echo", "watchdog-corrupt"):
                            suffix = command[16:] if case == "watchdog-echo" else command[16:] + b"00"
                            send(prompt, command[:16],
                                 b"E (33760) task_wdt: Task watchdog got triggered. The following tasks/users did not reset the watchdog in time:\r\n",
                                 b"E (33760) task_wdt:  - IDLE0 (CPU 0)\r\n",
                                 b"E (33760) task_wdt: Print CPU 0 (current core) backtrace\r\n\r\n",
                                 b"Backtrace: 0x42133ADA:0x3FCA0710 0x42133F00:0x3FCA0730\r\n\r\n",
                                 suffix + b"\r\nscript-app requested\r\n", prompt)
                            continue
                        if command.startswith(b"script-app append 0 ") and case == "nested-prompt":
                            split = min(220, len(command) - 8)
                            send(prompt, command[:split], prompt[:4], prompt[4:], command[split:],
                                 b"\r\nUnrecognized command\r\n", prompt)
                            continue
                        if command.startswith(b"script-app append 0 ") and case == "stale-ack":
                            send(b"script-app requested\r\n", prompt)
                            continue
                        send(prompt, command[:13], command[13:] + b"\r\n", prompt,
                             b"I (18) esp: script-app requested\r\n")
                        if case == "reject" and command.startswith(b"script-app append"):
                            send(b"script-app rejected: ESP_ERR_INVALID_ARG\r\n", prompt)
                        elif case != "lost-install" or command != b"script-app install":
                            send(b"script-app requested\r\n", prompt)

        class Port:
            timeout = .025

            @property
            def in_waiting(self):
                return 0

            def write(self, wire):
                if ((case == "short-version" and wire.endswith(b"version\r")) or
                    (case == "short-install" and wire.endswith(b"script-app install\r"))):
                    return os.write(slave, wire[:-1])
                return os.write(slave, wire)

            def read(self, size):
                if select.select([slave], [], [], self.timeout)[0]:
                    return os.read(slave, size)
                return b""

        worker = threading.Thread(target=device)
        worker.start()
        try:
            if case == "legacy-512":
                command = next(c for c in console_commands(data, digest, "companion")
                               if c.startswith("script-app append 512 "))
                console = USBConsole(Port(), None, None)
                with patch("script_app.USB_REPLY_TIMEOUT", .35):
                    with self.assertRaisesRegex(ValueError, "append 512 interrupted: prompt inside"):
                        console.exchange(command.encode(), "append 512", re.compile(b"script-app requested"),
                                         echo=True, acknowledged=True)
            elif case == "cli":
                with tempfile.TemporaryDirectory() as directory:
                    package = Path(directory) / "blocks.xap"
                    package.write_bytes(data)
                    capture = Path(directory) / "trace"
                    cli = [sys.executable, str(ROOT / "tools" / cli_script), "install-usb",
                           str(package), digest, "--firmware", version,
                           "--port", os.ttyname(slave), "--capture-dir", str(capture)]
                    if cli_script != "script_package.py":
                        cli.extend(("--route", "companion"))
                    result = subprocess.run(cli, capture_output=True, text=True, timeout=5 + len(data) / 500)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(stat.S_IMODE(capture.stat().st_mode), 0o700)
                    rx, tx = capture / "rx.bin", capture / "tx.bin"
                    self.assertEqual(stat.S_IMODE(rx.stat().st_mode), 0o600)
                    self.assertEqual(stat.S_IMODE(tx.stat().st_mode), 0o600)
                    self.assertIn(identity(version), rx.read_bytes())
                    self.assertTrue(tx.read_bytes().endswith(b"script-app install\r"))
                    original = (rx.read_bytes(), tx.read_bytes())
                    result = subprocess.run(cli, capture_output=True, text=True, timeout=5 + len(data) / 500)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertEqual((rx.read_bytes(), tx.read_bytes()), original)
            elif case in ("accept", "dumb", "usb-reset", "watchdog-echo"):
                with patch("script_app.USB_REPLY_TIMEOUT", .35):
                    install_usb(Port(), data, digest, "companion", version)
            else:
                errors = {
                    "wrong": "does not match", "suffix": "does not match",
                    "stale": "version.*timed out", "log": "version.*timed out",
                    "truncated": "version.*timed out", "bad-sha": "version.*timed out",
                    "reject": "append.*INVALID_ARG",
                    "nested-prompt": "append 0.*interrupted",
                    "stale-ack": "append 0.*timed out",
                    "watchdog-corrupt": "append 0.*timed out",
                    "short-version": "short write.*version",
                    "short-install": "short write.*install", "lost-install": "install.*timed out",
                }
                with patch("script_app.USB_REPLY_TIMEOUT", .35):
                    with self.assertRaisesRegex((ValueError, TimeoutError), errors[case]):
                        install_usb(Port(), data, digest, "companion", version)
        finally:
            stopped.set()
            worker.join()
            os.close(master)
            os.close(slave)

        if case == "legacy-512":
            self.assertEqual(commands, [command.encode()])
            return
        if case == "usb-reset":
            markers = [command for command in commands if command.startswith(b"xap-sync-")]
            self.assertEqual(len(markers), 2)
            self.assertEqual(len(set(markers)), 2)
            self.assertEqual(commands.count(b"version"), 1)
        commands = [command for command in commands if command.startswith(b"script-app ")]
        self.assertTrue(all(len(command) + 1 <= 64 for command in commands
                            if command.startswith(b"script-app append ")))
        if case in ("wrong", "suffix", "stale", "log", "truncated", "bad-sha", "short-version"):
            self.assertEqual(commands, [])
        else:
            self.assertEqual(commands[0], f"script-app begin companion {digest}".encode())
            chunks = [command.split() for command in commands if command.startswith(b"script-app append ")]
            if case not in ("reject", "nested-prompt", "stale-ack", "watchdog-corrupt"):
                self.assertEqual([int(chunk[2]) for chunk in chunks], list(range(0, len(data), 20)))
                self.assertEqual(b"".join(bytes.fromhex(chunk[3].decode()) for chunk in chunks), data)
            if case in ("reject", "nested-prompt", "stale-ack", "watchdog-corrupt"):
                self.assertEqual(len(chunks), 1)
            self.assertEqual(commands.count(b"script-app install"), int(case in ("accept", "dumb", "usb-reset", "cli", "lost-install", "watchdog-echo")))

    def test_boot_chooses_newest_verified_package(self):
        source = (ESP / "starter_product/src/starter_script_app.c").read_text()
        declarations = source[source.index("typedef struct {", source.index("#define SCRIPT_PERIOD_MS")):
                              source.index("static const char *const TAG")]
        run_c(r'''
#include "xiaotai_script_app.h"
#include <assert.h>
#include <string.h>
#define ESP_OK 0
#define SHA2_256 2
#define APP_PACKAGE_MAX XAP_PACKAGE_MAX
typedef xap_program_t app_package_t;
typedef int nvs_handle_t;
typedef enum {SCRIPT_LOCAL, SCRIPT_COMPANION, SCRIPT_ROUTES} starter_script_route_t;
''' + declarations + r'''
static script_record_t s_cached[SCRIPT_ROUTES], s_upload, flash[2];
static uint8_t s_slot[SCRIPT_ROUTES];
static void esp_sha(int kind, const void *input, size_t size, uint8_t *output)
{
    assert(kind == SHA2_256);
    memset(output, 0, 32);
    for (size_t i = 0; i < size; ++i) output[i % 32] ^= ((const uint8_t *)input)[i];
}
static int nvs_get_blob(int handle, const char *name, void *target, size_t *size)
{
    assert(handle == 1);
    const script_record_t *record = &flash[name[strlen(name) - 1] == '1'];
    size_t length = offsetof(script_record_t, bytes) + record->size;
    assert(length <= *size);
    memcpy(target, record, length);
    *size = length;
    return ESP_OK;
}
''' + function(source, "parse") + function(source, "verify") + function(source, "load_cached_package") + r'''
int main(void)
{
    const uint8_t bytes[] = {'X','A','P','1','b','l','o','c','k','s',1,0, 1,0,0,0,1,0,0,0};
    for (unsigned i = 0; i < 2; ++i) {
        flash[i].generation = i + 1;
        flash[i].size = sizeof(bytes);
        memcpy(flash[i].bytes, bytes, sizeof(bytes));
        esp_sha(SHA2_256, bytes, sizeof(bytes), flash[i].digest);
    }
    flash[1].bytes[16] ^= 1;
    load_cached_package(1, SCRIPT_LOCAL);
    assert(s_cached[SCRIPT_LOCAL].generation == 1 && s_slot[SCRIPT_LOCAL] == 0);
    flash[1].bytes[16] ^= 1;
    load_cached_package(1, SCRIPT_LOCAL);
    assert(s_cached[SCRIPT_LOCAL].generation == 2 && s_slot[SCRIPT_LOCAL] == 1);
    memset(s_cached, 0, sizeof(s_cached));
    flash[0].bytes[0] = flash[1].bytes[0] = 0;
    load_cached_package(1, SCRIPT_LOCAL);
    assert(s_cached[SCRIPT_LOCAL].generation == 0);
    assert(!strcmp(state_keys[SCRIPT_LOCAL], "localstate"));
}
''', include_dirs=[ROOT / "product/include"], sources=[ROOT / "product/src/xiaotai_script_app.c"])

    def test_visit_channel_is_generation_scoped_and_nonblocking(self):
        channel = ESP / "starter_runtime/src/starter_aquarium_script_channel.inc"
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define AQUARIUM_ACTIVE 4
#define STARTER_TIRTC_CALL 1
#define STARTER_RUNTIME_CALL_ACTIVE 6
#define AQUA_SCRIPT_COMMAND 0x18001
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(p) do { assert(!(*(p))++); } while (0)
#define portEXIT_CRITICAL(p) do { assert((*(p))-- == 1); } while (0)
typedef int portMUX_TYPE;
static struct { int phase; bool linked, quitting; uint32_t generation; char peer[5], visit[5]; }
    s_aqua = {.linked = true, .generation = 7, .peer = "peer", .visit = "room"};
static const char *s_call_room_id = "room", *s_call_peer_id = "peer";
static int64_t clock = 1000;
static uint32_t s_connection_generation = 7;
static unsigned sent, buffered;
static uint8_t transmitted[14];
static int64_t now_ms(void) { return clock; }
static int session_state(void) { return STARTER_RUNTIME_CALL_ACTIVE; }
static int starter_tirtc_mode(void) { return STARTER_TIRTC_CALL; }
static unsigned starter_tirtc_send_buffer_used(void) { return buffered; }
static int starter_tirtc_send_command(uint32_t command, const void *packet, size_t size)
{
    assert(command == AQUA_SCRIPT_COMMAND && size == sizeof(transmitted));
    memcpy(transmitted, packet, size);
    ++sent;
    return 0;
}
''' + channel.read_text() + r'''
int main(void)
{
    int32_t value;
    const char *id = "aquarm";
    aqua_script_channel_tick(clock);
    starter_runtime_aquarium_script_write(7, id, 80);
    assert(!starter_runtime_aquarium_script_read(7, id, &value) && value == -1);
    s_aqua.phase = AQUARIUM_ACTIVE;
    aqua_script_channel_tick(clock);
    assert(!sent);
    starter_runtime_aquarium_script_write(7, id, 80);
    aqua_script_channel_tick(clock);
    assert(sent == 1);
    aqua_script_receive(6, transmitted, sizeof(transmitted));
    assert(starter_runtime_aquarium_script_read(7, id, &value) && value == -1);
    aqua_script_receive(7, transmitted, sizeof(transmitted));
    assert(starter_runtime_aquarium_script_read(7, "blocks", &value) && value == -1);
    assert(starter_runtime_aquarium_script_read(7, id, &value) && value == 80);
    starter_runtime_aquarium_script_write(7, id, 100);
    aqua_script_channel_tick(++clock);
    assert(sent == 1);
    clock += 200;
    buffered = 8193;
    aqua_script_channel_tick(clock);
    assert(sent == 1);
    clock += 1001;
    assert(starter_runtime_aquarium_script_read(7, id, &value) && value == -1);
    s_aqua.quitting = true;
    buffered = 0;
    starter_runtime_aquarium_script_write(7, id, 120);
    aqua_script_channel_tick(clock);
    assert(!starter_runtime_aquarium_script_read(7, id, &value) && sent == 1);
}
''')

    def test_package_lifecycle(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            for name in ("blocks", "aquarium"):
                subprocess.run([
                    sys.executable, ROOT / "tools/script_app.py", "build",
                    ROOT / f"product/script_apps/{name}.json", work / f"{name}.xap",
                ], check=True)
            program = work / "test"
            subprocess.run([
                os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined", "-I", ROOT / "product/include",
                ROOT / "product/src/xiaotai_script_app.c",
                ROOT / "product/tests/test_script_app.c", "-o", program,
            ], check=True)
            subprocess.run([program, work / "blocks.xap", work / "aquarium.xap"], check=True)


if __name__ == "__main__":
    unittest.main()
