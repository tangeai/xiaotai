// SPDX-License-Identifier: MIT
/* Recycling a native thread's TLS or a detached task's storage must not
 * turn a delayed notification into a wakeup of its replacement. */
#include "xiaotai/port/os.h"
#include "xiaotai/port/worker.h"
#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <sys/resource.h>

typedef struct {
    xiaotai_task_t current, prior;
    atomic_bool done;
} Test;

static void borrowed(void *arg)
{
    Test *test=arg;
    assert(!xiaotai_task_borrow_current(&test->current));
    assert(xiaotai_task_is_current(&test->current));
    assert(!xiaotai_task_is_current(&test->prior));
    xiaotai_task_notify(&test->prior);
    assert(!xiaotai_task_wait_notify(0));
    xiaotai_task_notify(&test->current);
    assert(xiaotai_task_wait_notify(0));
}

static void managed(void *arg)
{
    Test *test=arg;
    assert(xiaotai_task_is_current(&test->current));
    assert(!xiaotai_task_is_current(&test->prior));
    /* Even without CAP_SYS_NICE a storage task should yield to its caller. */
    assert(getpriority(PRIO_PROCESS,0)>=8);
    unsigned saved=0;
    assert(!xiaotai_task_set_current_priority(2,&saved) && saved==1);
    assert(!xiaotai_task_set_current_priority(saved,&saved) && saved==2);
    assert(xiaotai_task_wait_notify(3000));
    atomic_store(&test->done,true);
    xiaotai_task_exit();
}

typedef struct {
    xt_worker_priority_t level;
    int nice;
} Schedule;

static void observe(void *arg)
{
    Schedule *schedule=arg;
    unsigned previous=0;
    assert(!xiaotai_task_set_current_priority(schedule->level,&previous));
    assert(previous==(unsigned)schedule->level);
    errno=0;
    schedule->nice=getpriority(PRIO_PROCESS,0);
    assert(!errno);
}

static void scheduling(void)
{
    Schedule levels[]={{XT_WORKER_BACKGROUND,0},{XT_WORKER_NORMAL,0},
                       {XT_WORKER_HIGH,0},{XT_WORKER_HIGHEST,0}};
    int parent=getpriority(PRIO_PROCESS,0);
    xt_worker_t *worker=NULL;
    assert(xt_worker_start(&worker,observe,levels,384*1024,(xt_worker_priority_t)99)==-EINVAL);
    assert(!worker);
    for (size_t i=0;i<sizeof(levels)/sizeof(levels[0]);++i) {
        assert(!xt_worker_start(&worker,observe,&levels[i],384*1024,levels[i].level));
        xt_worker_join(&worker);
        assert(getpriority(PRIO_PROCESS,0)==parent);
    }
    assert(levels[0].nice>=8);
    assert(levels[1].nice==0 || levels[1].nice==parent);
    assert(levels[2].nice==-3 || levels[2].nice==parent);
    assert(levels[3].nice==-6 || levels[3].nice==parent);
    printf("scheduling: parent=%d background=%d normal=%d high=%d highest=%d\n",
           parent,levels[0].nice,levels[1].nice,levels[2].nice,levels[3].nice);
}

int main(void)
{
    scheduling();
    Test test={0};
    for (unsigned i=0;i<64;++i) {
        xt_worker_t *worker=NULL;
        assert(!xt_worker_start(&worker,borrowed,&test,384*1024,XT_WORKER_NORMAL));
        xt_worker_join(&worker);
        test.prior=test.current;
    }
    const xiaotai_task_config_t cfg={.name="lifetime",.entry=managed,.priority=1,.stack_bytes=384*1024,.arg=&test};
    for (unsigned i=0;i<128;++i) {
        atomic_store(&test.done,false);
        assert(!xiaotai_task_create(&cfg,&test.current));
        xiaotai_task_notify(&test.current);
        int64_t end=xiaotai_time_us()+3000000;
        while (!atomic_load(&test.done)) {
            assert(xiaotai_time_us()<end);
            xiaotai_delay_ms(1);
        }
        test.prior=test.current;
        /* The receiver may already be tearing down. */
        for (int n=0;n<6;++n) xiaotai_task_notify(&test.prior);
    }
    puts("tasks: borrowed and managed handles survive reuse without stale delivery");
    return 0;
}
