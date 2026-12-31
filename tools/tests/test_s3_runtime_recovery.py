"""Exercise dual-core enumeration and simultaneous TiRTC worker exits."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from test_s3_product_regressions import ROOT, function, run_c

JOIN_OPTIONS = {
    "-Wl,-u,__wrap_SA_platInit",
    "-Wl,--wrap=SA_platInit",
    "-Wl,--wrap=SA_ThreadCloseHandle",
}


class Recovery(unittest.TestCase):
    def test_join_package_matrix(self):
        entries = json.loads((ROOT / "net/rtc/sources.json").read_text())["components"]
        packages = {entry["id"]: entry for entry in entries}
        for chip in ("esp32s3", "esp32p4", "esp32s31", "esp32c3", "esp32c6"):
            package = chip + "-idf6.1"
            for version in ("2.6.3", "2.6.4"):
                with self.subTest(package=package, version=version):
                    enabled = chip in ("esp32s3", "esp32p4", "esp32s31") and version == "2.6.3"
                    self.check_join_config(dict(packages[package], version=version), enabled)
        self.check_join_config(None, False)

    def check_join_config(self, entry, enabled):
        # Exercise the real app selector and component, without downloading IDF or the SDK.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            app = root / "firmware/esp-idf/app"
            rtc = root / "net/rtc/tirtc"
            (app / "generated").mkdir(parents=True)
            (rtc / "esp").mkdir(parents=True)
            for path in (app / "CMakeLists.txt", app.parent / "xiaotai_components.cmake",
                         rtc / "CMakeLists.txt", rtc / "esp/thread_join.c"):
                shutil.copy(ROOT / path.relative_to(root), path)
            (app / "generated/xiaotai_3_0.cmake").touch()
            (app / "empty.c").touch()
            (root / "tools/cmake").mkdir(parents=True)
            (root / "tools/cmake/project.cmake").write_text(r'''
set(ESP_PLATFORM ON)
set(COMPONENT_LIB probe)
add_library(probe STATIC empty.c)
function(idf_component_register)
endfunction()
function(add_prebuilt_library)
endfunction()
foreach(dir IN LISTS XIAOTAI_COMPONENT_DIRS)
    include("${dir}/CMakeLists.txt")
endforeach()
get_target_property(src probe SOURCES)
get_target_property(opts probe INTERFACE_LINK_OPTIONS)
file(WRITE "${CMAKE_BINARY_DIR}/result" "${src}\n${opts}")
''')
            args = ["cmake", "-S", app, "-B", root / "build", f"-DXIAOTAI_ROOT={root}"]
            if entry:
                (root / "payload").touch()
                entry["files"] = {"payload": {"sha256": hashlib.sha256(b"").hexdigest()}}
                (rtc.parent / "sources.json").write_text(json.dumps({"components": [entry]}))
                args.extend([f"-DXIAOTAI_TIRTC_DIR={root}", f"-DXIAOTAI_BOARD_TARGET={entry['chip']}",
                             f"-DIDF_TARGET={entry['chip']}", "-DIDF_VERSION_MAJOR=6",
                             "-DIDF_VERSION_MINOR=1", "-DIDF_VERSION_PATCH=1",
                             f"-DCONFIG_FREERTOS_HZ={entry['abi']['freertos_hz']}",
                             f"-DCONFIG_LIBC_{entry['libc'].upper()}=ON"])
            subprocess.run(args, check=True, stdout=subprocess.DEVNULL,
                           env=dict(os.environ, IDF_PATH=tmp, XIAOTAI_TIRTC_DIR=""))
            src, opts = (root / "build/result").read_text().splitlines()
            self.assertEqual("esp/thread_join.c" in src, enabled)
            self.assertEqual(JOIN_OPTIONS.intersection(opts.split(";")), JOIN_OPTIONS if enabled else set())

    @unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("cc"),
                         "GNU ld --wrap and sem_init integration test requires Linux and cc")
    def test_join_across_linked_objects(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            headers = root / "freertos"
            headers.mkdir()
            (headers / "queue.h").touch()
            (headers / "task.h").touch()
            (headers / "FreeRTOS.h").write_text(r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#define pdTRUE 1
#define portMAX_DELAY 0xffffffff
#define configASSERT assert
typedef int StaticTask_t, StaticQueue_t;
typedef unsigned char StackType_t;
typedef void *QueueHandle_t, *TaskHandle_t;
void *xQueueCreateStatic(int, int, uint8_t *, StaticQueue_t *);
void *xTaskCreateStatic(void (*)(void *), const char *, int, void *, int, StackType_t *, StaticTask_t *);
int xQueueSend(void *, void *, unsigned);
int xQueueReceive(void *, void *, unsigned);
''')
            (root / "platform.c").write_text(r'''
#include "freertos/FreeRTOS.h"
#include <pthread.h>
#include <semaphore.h>
int initialized, freed[2];
sem_t waiting, exited[2];
static void *pending[2];
static int sent, received;
static void (*worker)(void *);
void SA_platInit(void) { initialized++; }
void SA_ThreadCloseHandle(void *h) { assert(0); }
void SA_ThreadWaitUntilTerminate(void *h) {
    int id = *(int *)h;
    assert(id == received - 1 && !freed[id]);
    if (id == 0) sem_post(&waiting);
    assert(sem_wait(&exited[id]) == 0);
    freed[id]++;
}
void *xQueueCreateStatic(int n, int bytes, uint8_t *data, StaticQueue_t *q) { return q; }
void *xTaskCreateStatic(void (*fn)(void *), const char *name, int len, void *arg,
                        int prio, StackType_t *stack, StaticTask_t *task) {
    assert(!worker);
    worker = fn;
    return task;
}
int xQueueSend(void *q, void *h, unsigned wait) {
    assert(q && sent < 2);
    pending[sent++] = *(void **)h;
    return pdTRUE;
}
int xQueueReceive(void *q, void *h, unsigned wait) {
    if (received == 2) pthread_exit(NULL);
    assert(received < sent);
    *(void **)h = pending[received++];
    return pdTRUE;
}
void *run_worker(void *arg) { worker(arg); return NULL; }
''')
            (root / "caller.c").write_text(r'''
#include <assert.h>
#include <pthread.h>
#include <semaphore.h>
extern void SA_platInit(void), SA_ThreadCloseHandle(void *);
extern void *run_worker(void *);
extern int initialized, freed[2];
extern sem_t waiting, exited[2];
int main(void) {
    int a = 0, b = 1;
    pthread_t thread;
    assert(sem_init(&waiting, 0, 0) == 0);
    assert(sem_init(&exited[a], 0, 0) == 0);
    assert(sem_init(&exited[b], 0, 0) == 0);
    SA_platInit();
    SA_ThreadCloseHandle(&a);
    SA_ThreadCloseHandle(&b);
    assert(pthread_create(&thread, NULL, run_worker, NULL) == 0);
    assert(sem_wait(&waiting) == 0);
    SA_platInit();
    sem_post(&exited[b]);
    assert(initialized == 1 && !freed[a] && !freed[b]);
    sem_post(&exited[a]);
    assert(pthread_join(thread, NULL) == 0);
    assert(freed[a] == 1 && freed[b] == 1);
}
''')
            subprocess.run(["cc", "-pthread", "-I.", "caller.c", "platform.c",
                            ROOT / "net/rtc/tirtc/esp/thread_join.c", *sorted(JOIN_OPTIONS),
                            "-o", "join"], cwd=root, check=True)
            subprocess.run([root / "join"], timeout=5, check=True)

    def test_task_walk_excludes_peer_and_bounds_invalid_cursor(self):
        source = (ROOT / "port/esp-idf/diag.c").read_text()
        run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#define configNUMBER_OF_CORES 2
#define portSTACK_GROWTH -1
#define TASK_LIST_SLACK 4U
#define XIAOTAI_ERR_NO_MEM -4
#define xiaotai_mem_calloc(kind,n,size) calloc(n,size)
#define xiaotai_mem_free free
#define CONFIG_ESP_IPC_ISR_ENABLE 1
#define ESP_OK 0
#define XIAOTAI_OK 0
#define XIAOTAI_FAIL -1
#define XIAOTAI_ERR_INVALID_ARG -2
#define XIAOTAI_ERR_BUSY -3
#define XIAOTAI_CORE_ANY -1
#define tskNO_AFFINITY -1
#define pdTRUE 1
typedef int xiaotai_err_t, BaseType_t;
typedef unsigned char StackType_t;
typedef void *TaskHandle_t;
typedef struct { TaskHandle_t pxTaskHandle; unsigned index; } TaskIterator_t;
typedef struct { StackType_t *pxEndOfStack; } TaskSnapshot_t;
typedef struct { char name[16]; unsigned stack_min_free,stack_bytes,priority; int core; } xiaotai_task_info_t;
static int busy, locked, calls, cycle, releases, retire;
static StackType_t stacks[2][8192];
static int esp_ipc_isr_stall_other_cpu_safe(void){assert(!locked);if(busy){busy--;return -1;}locked=1;return 0;}
static void esp_ipc_isr_release_other_cpu(void){assert(locked);locked=0;releases++;}
static void vTaskDelay(int ticks){assert(ticks==1 && !locked);}
static void vTaskSuspendAll(void){}
static int xTaskResumeAll(void){return 1;}
static unsigned uxTaskGetNumberOfTasks(void){return 2;}
static int xTaskGetNext(TaskIterator_t *it){
 assert(locked && ++calls<500);
 if (cycle){ assert(calls<6);it->pxTaskHandle=NULL;return 1; }
 if (retire && releases && !it->index) ++it->index;
 if(it->index==2)return -1;
 it->pxTaskHandle=stacks[it->index++];
 return 1;
}
#define pcTaskGetName(h) "worker"
#define uxTaskGetStackHighWaterMark(h) 7001
static StackType_t *xTaskGetStackStart(TaskHandle_t h){
 assert(locked && !(retire && releases && h==stacks[0]));return h;
}
#define vTaskGetSnapshot(h,s) ((s)->pxEndOfStack=(StackType_t *)(h)+8191,1)
#define uxTaskPriorityGet(h) 3
#define xTaskGetCoreID(h) 1
''' + "".join(function(source, name) for name in (
            "task_pause", "task_handles", "task_sample", "dual_task_list", "xiaotai_task_list")) + r'''
int main(void){
 memset(stacks,0xa5,sizeof stacks);stacks[0][7001]=0;stacks[1][123]=0;
 size_t count=9; xiaotai_task_info_t task;
 assert(xiaotai_task_list(&task,1,&count)==0 && count==2 && !locked);
 assert(!strcmp(task.name,"worker") && task.stack_min_free==7001);
 assert(releases>=7); /* Long watermarks must not stall DMA for a whole stack. */
 retire=1;calls=releases=0;
 xiaotai_task_info_t pair[2];
 assert(xiaotai_task_list(pair,2,&count)==0 && count==1 && !locked);
 assert(pair[0].stack_min_free==123);
 retire=0;
 busy=3; calls=0;
 assert(xiaotai_task_list(NULL,0,&count)==0 && count==2 && !locked);
 busy=100; calls=0;
 assert(xiaotai_task_list(NULL,0,&count)==XIAOTAI_ERR_BUSY && !count && !calls && !locked);
 busy=0; cycle=1;
 assert(xiaotai_task_list(NULL,0,&count)==XIAOTAI_FAIL && !count && !locked);
}
''')

    def test_usb_false_disconnect_does_not_split_a_reply(self):
        source = (ROOT / "port/esp-idf/console.c").read_text()
        run_c(r'''
#include <assert.h>
#include <string.h>
#include "console_internal.h"
#define CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG 1
#define CONFIG_IDF_TARGET_ESP32S3 1
#define CONFIG_FREERTOS_HZ 1000
#define CONFIG_LIBC_PICOLIBC 1
#define CONFIG_XIAOTAI_PORT_USB_MONITOR_FIX 1
typedef unsigned TickType_t;
static unsigned probes, glitch, delays, sent;
static bool offline;
static bool usb_serial_jtag_is_connected(void){return !offline && ++probes!=glitch;}
static void vTaskDelay(unsigned ticks){assert(ticks==2);assert(++delays<=3);}
static unsigned ticks(unsigned ms){return ms;}
static int usb_serial_jtag_write_bytes(const char *data,size_t size,unsigned timeout){
 assert(!offline && timeout==500 && size==4 && !memcmp(data,"OK\r\n",4));
 sent++;
 return (int)size;
}
static int usb_serial_jtag_wait_tx_done(unsigned timeout){return 0;}
int64_t xiaotai_time_us(void){return 0;}
void console_io_lock(void){}
void console_io_unlock(void){}
int console_io_open(size_t n){return 0;}
/* Line-buffered SDK writes the prefix and the rest in separate calls. */
static int pending=1;
#define fflush(stream) (pending=0)
size_t console_io_read(char *p,size_t n,uint32_t ms){return 0;}
''' + function(source,"console_io_connected") + function(source,"console_io_flush") + function(source,"console_io_write") + r'''
int main(void){
 assert(xiaotai_console_open(NULL)==0);
 assert(!xiaotai_console_write("OK\n",3) && !delays);
 assert(pending); /* No partial log prefix on the wire before OK. */
 glitch=probes+1;
 assert(!xiaotai_console_write("OK\n",3) && delays==1);
 glitch=probes+2;
 assert(!xiaotai_console_write("OK\n",3) && delays==2);
 offline=true;
 assert(xiaotai_console_write("OK\n",3)==XIAOTAI_FAIL && sent==3);
 offline=false;
 xiaotai_console_stats_t stats;
 xiaotai_console_stats(&stats);
 assert(stats.tx_dropped==4 && !stats.tx_timeouts && stats.tx_bytes==12);
}
''', include_dirs=[ROOT/"port/include", ROOT/"port/common"],
      sources=[ROOT/"port/common/console_text.c"])

    def test_concurrent_close_defers_reclamation_until_exit(self):
        src = ROOT / "net/rtc/tirtc/esp/thread_join.c"
        body = src.read_text()
        run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <setjmp.h>
#include <stddef.h>
#define pdTRUE 1
#define portMAX_DELAY 0xffffffff
#define configASSERT(x) assert(x)
typedef int StaticTask_t,StaticQueue_t;
typedef unsigned char StackType_t;
typedef void *QueueHandle_t, *TaskHandle_t;
static int init, n, consumed, done[2], freed[2];
static void *pending[2];
static void (*worker)(void *);
static jmp_buf end;
static void __real_SA_platInit(void){init++;}
static void SA_ThreadWaitUntilTerminate(void *h){
 int id=*(int*)h; assert(done[id] && !freed[id]);freed[id]++;
}
static void *xQueueCreateStatic(int len,int bytes,uint8_t *data,StaticQueue_t *q){
 assert(len>=2 && bytes==sizeof(void*) && data);return q;
}
static void *xTaskCreateStatic(void (*fn)(void*),const char *name,int len,void *arg,int prio,StackType_t *stack,StaticTask_t *t){
 assert(stack && !worker);worker=fn;return t;
}
static int xQueueSend(void *q,void *h,unsigned wait){assert(q && n<2);pending[n++]=*(void**)h;return 1;}
static int xQueueReceive(void *q,void *h,unsigned wait){
 if(consumed==2)longjmp(end,1);
 *(void**)h=pending[consumed++];return 1;
}
''' + '\n'.join(line for line in body.splitlines() if not line.startswith("#include")) + r'''
int main(void){
 int a=0,b=1;
 __wrap_SA_platInit();__wrap_SA_platInit();
 __wrap_SA_ThreadCloseHandle(&a);__wrap_SA_ThreadCloseHandle(&b);
 assert(!freed[0] && !freed[1] && worker && init==1);
 done[1]=done[0]=1;
 if(!setjmp(end)) worker(NULL);
 assert(freed[0]==1 && freed[1]==1);
}
''')

if __name__ == "__main__":
    unittest.main()
