#include "liot_os.h"
#include "air_port.h"
#include "xt_system.h"
extern void *xQueueCreateMutex(uint8_t);
extern void *xQueueCreateCountingSemaphore(unsigned,unsigned);
extern void *xQueueGenericCreate(unsigned,unsigned,uint8_t);
extern int xQueueGenericReceive(void *,void *,uint32_t,int);
extern int xQueueGenericSend(void *,const void *,uint32_t,int);
extern unsigned uxQueueMessagesWaiting(void *);
extern void vQueueDelete(void *);
extern void *xTaskGetCurrentTaskHandle(void);
extern void vTaskDelay(uint32_t);
extern int xTaskCreate(void (*)(void *),const char *,uint16_t,void *,unsigned,void **);
extern void vTaskDelete(void *);
extern void vTaskPrioritySet(void *,unsigned);
extern unsigned uxTaskPriorityGet(void *);
uint32_t liot_rtos_get_running_time(void){return xt->now_ms();}
void liot_rtos_task_sleep_ms(uint32_t ms){vTaskDelay(ms?ms:1u);}
void liot_rtos_task_sleep_s(uint32_t sec){liot_rtos_task_sleep_ms(sec*1000u);}
static unsigned prio(unsigned p){return p<20u?p+4u:23u;}
int liot_rtos_task_create(void **out,uint32_t stack,uint8_t p,const char *name,void (*fn)(void *),void *arg,...){
    if(!out||!fn||!name||stack<512u||stack>240u*1024u)return -1;
    if(stack<4096)stack=4096;
    /* xTaskCreate takes StackType_t words. All HM stack requests are bytes. */
    int rc=xTaskCreate(fn,name,(uint16_t)((stack+3u)/4u),arg,prio(p),out);
    if(rc!=1){*out=NULL;xt->report("live.os.task.fail",rc);return -1;}
    return 0;
}
int liot_rtos_task_change_priority(void *t,uint8_t p,uint8_t *previous){
    unsigned before=uxTaskPriorityGet(t);
    if(previous)*previous=before>4?before-4:0;
    vTaskPrioritySet(t,prio(p));return 0;
}
int liot_rtos_task_get_current_ref(void **t){if(!t)return -1;*t=xTaskGetCurrentTaskHandle();return 0;}
int liot_rtos_task_delete(void *t){vTaskDelete(t);return 0;}
int liot_rtos_semaphore_create(void **s,uint32_t count){
    if(!s)return -1;
    *s=xQueueCreateCountingSemaphore(count>1?count:1,count);
    return *s?0:-1;
}
int liot_rtos_semaphore_wait(void *s,uint32_t ms){return s&&xQueueGenericReceive(s,NULL,ms,0)==1?0:-1;}
int liot_rtos_semaphore_release(void *s){return s&&xQueueGenericSend(s,NULL,0,0)==1?0:LIOT_OSI_SEMA_IS_FULL;}
int liot_rtos_semaphore_get_cnt(void *s,uint32_t *n){if(!s||!n)return -1;*n=uxQueueMessagesWaiting(s);return 0;}
int liot_rtos_semaphore_delete(void *s){if(!s)return -1;vQueueDelete(s);return 0;}
int liot_rtos_mutex_create(void **m){if(!m)return -1;*m=xQueueCreateMutex(1);return *m?0:-1;}
int liot_rtos_mutex_lock(void *m,uint32_t ms){return liot_rtos_semaphore_wait(m,ms);}
int liot_rtos_mutex_unlock(void *m){return liot_rtos_semaphore_release(m);}
int liot_rtos_mutex_delete(void *m){return liot_rtos_semaphore_delete(m);}
typedef struct {void *queue;uint32_t bytes;} mailbox;
int liot_rtos_queue_create(void **out,uint32_t bytes,uint32_t count){
    if(!out||!bytes||!count||bytes>1048576u/count)return -1;
    *out=NULL;
    mailbox *m=malloc(sizeof(*m));if(!m)return -1;
    m->queue=xQueueGenericCreate(count,bytes,0);
    if(!m->queue){free(m);return -1;}
    m->bytes=bytes;*out=m;return 0;
}
int liot_rtos_queue_release(void *q,uint32_t len,const void *p,uint32_t ms){
    mailbox *m=q;
    return m&&p&&len==m->bytes&&xQueueGenericSend(m->queue,p,ms,0)==1?0:-1;
}
int liot_rtos_queue_wait(void *q,void *p,uint32_t len,uint32_t ms){
    mailbox *m=q;
    return m&&p&&len>=m->bytes&&xQueueGenericReceive(m->queue,p,ms,0)==1?0:-1;
}
int liot_rtos_queue_delete(void *q){
    mailbox *m=q;if(!m)return -1;
    vQueueDelete(m->queue);free(m);return 0;
}
uint32_t liot_xPortGetFreeHeapSize(void){xt_counters_t c;xt->counters(&c);return c.heap_psram_free;}
uint32_t liot_xPortGetMaximumFreeBlockSize(void){return xt_heap_max();}
uint32_t liot_xPortGetTotalHeapSize(void){xt_load_t l;xt->video->load(&l);return l.psram_total;}
uint32_t liot_xPortGetMinimumEverFreeHeapSize(void){xt_load_t l;xt->video->load(&l);return l.psram_total-l.psram_peak;}
uint32_t liot_true_rand(void){uint32_t r=0;xt_entropy(&r,sizeof(r));return r;}
