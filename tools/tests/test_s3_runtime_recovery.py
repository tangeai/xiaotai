"""Exercise dual-core enumeration and simultaneous TiRTC worker exits."""
import unittest
from test_s3_product_regressions import ROOT, function, run_c

class Recovery(unittest.TestCase):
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
