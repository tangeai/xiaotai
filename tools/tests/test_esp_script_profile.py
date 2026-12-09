"""Check production S3 scoped scheduler accounting around owner switches."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

COMPONENT = Path(__file__).resolve().parents[2] / "platforms/esp-idf/components/starter_product"


class ScriptProfileTest(unittest.TestCase):
    def test_scope_rollover_and_same_owner_reselection(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "freertos").mkdir()
            headers = {
                "esp_attr.h": "#define DRAM_ATTR\n#define IRAM_ATTR\n",
                "esp_cpu.h": "#include <stdint.h>\nunsigned esp_cpu_get_core_id(void);\nuint32_t esp_cpu_get_cycle_count(void);\n",
                "esp_timer.h": "#include <stdint.h>\nint64_t esp_timer_get_time(void);\n",
                "freertos/FreeRTOS.h": (
                    "#pragma once\n#include <stdbool.h>\n#include <stddef.h>\n"
                    "#define CONFIG_IDF_TARGET_ESP32S3 1\n#define CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ 240\n"
                    "#define portNUM_PROCESSORS 2\n"
                    "typedef unsigned UBaseType_t;\ntypedef int BaseType_t;\n"
                    "bool xPortInIsrContext(void);\n"
                    "#define portSET_INTERRUPT_MASK_FROM_ISR() 0U\n"
                    "#define portCLEAR_INTERRUPT_MASK_FROM_ISR(mask) ((void)(mask))\n"
                ),
                "freertos/task.h": "#pragma once\ntypedef void *TaskHandle_t;\nTaskHandle_t xTaskGetCurrentTaskHandle(void);\nTaskHandle_t xTaskGetHandle(const char *name);\n",
            }
            for filename, contents in headers.items():
                (root / filename).write_text(contents)
            driver = root / "test.c"
            driver.write_text(r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "starter_script_profile.h"

static unsigned core=1;
static uint64_t now;
static int vm, other, dynamic;
static TaskHandle_t next;
TaskHandle_t volatile pxCurrentTCBs[portNUM_PROCESSORS];
unsigned esp_cpu_get_core_id(void) {return core;}
uint32_t esp_cpu_get_cycle_count(void) {return 0;}
int64_t esp_timer_get_time(void) {return now;}
bool xPortInIsrContext(void) {return true;}
TaskHandle_t xTaskGetCurrentTaskHandle(void) {return pxCurrentTCBs[core];}
TaskHandle_t xTaskGetHandle(const char *name) {return !strcmp(name,"board_audio_tx")?&other:0;}
void __real_vTaskSwitchContext(void) {now+=3; pxCurrentTCBs[core]=next;}
BaseType_t __real_xTaskIncrementTick(void) {now+=7; return 0;}
BaseType_t __real_xTaskIncrementTickOtherCores(void) {return 0;}
void __wrap_vTaskSwitchContext(void);
BaseType_t __wrap_xTaskIncrementTick(void);

int main(void)
{
    /* The scope straddles the 32-bit microsecond clock wrap. */
    now=UINT32_MAX-500;
    pxCurrentTCBs[1]=&vm;
    assert(starter_script_profile_begin());
    starter_script_profile_trace_prime();
    starter_script_profile_trace_start();
    now+=1000;
    next=&other;
    __wrap_vTaskSwitchContext();
    now+=122000;
    next=&vm;
    __wrap_vTaskSwitchContext();
    now+=2000;
    __wrap_xTaskIncrementTick();
    assert(starter_script_profile_us(0)==3000);
    starter_script_profile_report_t sample=starter_script_profile_report();
    assert(sample.residency_us==3007 && sample.tick_us==7 &&
           sample.offcore_us==122006 && sample.switch_boundaries==1);

    /* Same-owner reselection counts the scheduler boundary and its cost,
       without manufacturing an extended interval away from the owner. */
    next=&vm;
    __wrap_vTaskSwitchContext();
    assert(starter_script_profile_us(0)==3000);
    sample=starter_script_profile_report();
    assert(sample.offcore_us==122009 && sample.switch_boundaries==2);

    starter_script_switch_trace_t trace=starter_script_profile_trace_snapshot();
    assert(trace.count==1 && trace.span[0].at_us==1003 && trace.span[0].span_us==122000);
    assert(trace.span[0].handle==(uintptr_t)&other && !strcmp(starter_script_profile_task_label(trace.span[0].handle),"board_audio_tx"));
    assert(!trace.overflow && !trace.overflow_us);
    starter_script_profile_end();
    assert(starter_script_profile_begin());
    starter_script_profile_trace_start();
    now+=50;
    assert(starter_script_profile_us(0)==50);
    sample=starter_script_profile_report();
    assert(!sample.offcore_us && !sample.switch_boundaries && !sample.tick_us);
    for (unsigned i=0;i<STARTER_SCRIPT_SWITCH_SLOTS+2;++i) {
        next=&dynamic;
        __wrap_vTaskSwitchContext();
        now+=i==STARTER_SCRIPT_SWITCH_SLOTS+1?122000:8;
        next=&vm;
        __wrap_vTaskSwitchContext();
    }
    trace=starter_script_profile_trace_snapshot();
    assert(trace.core==1 && trace.count==STARTER_SCRIPT_SWITCH_SLOTS && trace.overflow==2 && trace.overflow_us==122008);
    assert(trace.longest.span_us==122000 && trace.longest.handle==(uintptr_t)&dynamic);
    assert(!strcmp(starter_script_profile_task_label(trace.span[0].handle),"unknown"));
    starter_script_profile_end();

    /* Concurrent two-worker attribution across cores (Core 1 stalled while Core 0 runs). */
    int vm2, vm3;
    core=1;
    pxCurrentTCBs[1]=&vm;
    assert(starter_script_profile_begin());
    assert(!starter_script_profile_begin()); /* same task cannot double-begin */
    starter_script_profile_trace_start();
    now+=400;
    next=&other;
    __wrap_vTaskSwitchContext(); /* vm switched out on Core 1 */

    core=0;
    pxCurrentTCBs[0]=&vm2;
    assert(starter_script_profile_begin()); /* second worker acquires slot 1 independently */
    starter_script_profile_trace_start();
    now+=1500;
    assert(starter_script_profile_us(0)==1500);
    sample=starter_script_profile_report();
    assert(sample.residency_us==1500 && sample.offcore_us==0 && sample.switch_boundaries==0);
    trace=starter_script_profile_trace_snapshot();
    assert(trace.core==0 && trace.count==0);

    /* Third worker exceeds STARTER_SCRIPT_PROFILE_SLOTS and gets UINT64_MAX. */
    next=&vm3;
    __wrap_vTaskSwitchContext();
    assert(!starter_script_profile_begin());
    assert(starter_script_profile_us(0)==UINT64_MAX);
    starter_script_profile_end(); /* non-owner cannot release vm or vm2 */
    now+=200;
    next=&vm2;
    __wrap_vTaskSwitchContext();
    now+=500;
    assert(starter_script_profile_us(0)==2000);
    sample=starter_script_profile_report();
    assert(sample.residency_us==2000 && sample.offcore_us==206 && sample.switch_boundaries==1);
    starter_script_profile_end();

    /* Same-core concurrency: vm still stalled on Core 1, vm2 runs on Core 1. */
    core=1;
    next=&vm2;
    __wrap_vTaskSwitchContext();
    assert(starter_script_profile_begin());
    now+=900;
    assert(starter_script_profile_us(0)==900);
    starter_script_profile_end();

    /* Original vm resumes on Core 1 and sees only its own residency and offcore time. */
    next=&vm;
    __wrap_vTaskSwitchContext();
    now+=600;
    assert(starter_script_profile_us(0)==1000);
    sample=starter_script_profile_report();
    assert(sample.residency_us==1000 && sample.switch_boundaries==1 && sample.offcore_us>=3100);
    trace=starter_script_profile_trace_snapshot();
    assert(trace.core==1 && trace.count>=2);
    starter_script_profile_end();
    return 0;
}
''')
            out = root / "profile"
            subprocess.run([
                *shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-O2",
                "-I", str(root), "-I", str(COMPONENT / "include"),
                str(COMPONENT / "src/starter_script_profile.c"), str(driver), "-o", str(out),
            ], check=True)
            subprocess.run([out], check=True)


if __name__ == "__main__":
    unittest.main()
