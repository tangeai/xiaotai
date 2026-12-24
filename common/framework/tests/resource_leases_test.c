// SPDX-License-Identifier: MIT
#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/kv.h"
#include <assert.h>
#include <stdio.h>

static uint32_t mic,camera,speaker;
static int revocations;
static xiaotai_signal_t done;

static void revoked(uint32_t id,xiaotai_revoke_t reason,void *ctx)
{
    (void)ctx;
    assert(xiaotai_on_owner() && xiaotai_activity_active());
    assert((id==mic || id==camera) && reason==XIAOTAI_REVOKE_PREEMPTED);
    assert(xiaotai_activity_generation(id)!=0);
    ++revocations; /* deliberately return before the worker releases hardware */
}
static const xiaotai_activity_t priority={.name="priority",.resources=XIAOTAI_RESOURCE_AUDIO_IN |
    XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_LINK,.generation=30};
static void check(void *ctx)
{
    (void)ctx;
    assert(xiaotai_activity_forced_releases()==1);
    assert(!xiaotai_activity_generation(camera));
    assert(xiaotai_activity_generation(speaker)==21);
    uint32_t active=0;
    /* A forced logical revoke is not proof that the device finished closing. */
    assert(xiaotai_activity_begin(&priority,&active)==XIAOTAI_ERR_BUSY && !active);
    assert(xiaotai_activity_resize(speaker,XIAOTAI_RESOURCE_CAMERA)==XIAOTAI_ERR_BUSY);
    xiaotai_activity_set_generation(camera,99);
    assert(!xiaotai_activity_generation(camera) && revocations==2);
    const xiaotai_activity_t display={.name="display",.resources=XIAOTAI_RESOURCE_SCREEN};
    uint32_t independent=0;
    assert(!xiaotai_activity_begin(&display,&independent));
    xiaotai_activity_end(independent);
    xiaotai_activity_end(camera); /* The original worker confirms the physical close. */
    assert(!xiaotai_activity_begin(&priority,&active));
    assert(xiaotai_activity_resources()==(priority.resources|XIAOTAI_RESOURCE_AUDIO_OUT));
    xiaotai_activity_end(camera); /* Repeated stale ACK cannot release the successor. */
    assert(xiaotai_activity_generation(active)==30 && xiaotai_activity_forced_releases()==1);
    xiaotai_activity_end(speaker);
    assert(xiaotai_activity_resources()==priority.resources);
    assert(!xiaotai_activity_resize(active,XIAOTAI_RESOURCE_LINK));
    assert(xiaotai_activity_resources()==XIAOTAI_RESOURCE_LINK);
    xiaotai_activity_end(active);
    assert(!xiaotai_activity_active() && !xiaotai_activity_current(NULL));
    xiaotai_signal_give(&done);
}
static void begin(void *ctx)
{
    (void)ctx;
    const xiaotai_activity_t a={.name="capture",.resources=XIAOTAI_RESOURCE_AUDIO_IN,.revoked=revoked,.generation=10};
    const xiaotai_activity_t b={.name="image",.resources=XIAOTAI_RESOURCE_CAMERA,.revoked=revoked,.generation=11};
    const xiaotai_activity_t c={.name="output",.resources=XIAOTAI_RESOURCE_AUDIO_OUT,.generation=20};
    assert(!xiaotai_activity_begin(&a,&mic));
    assert(!xiaotai_activity_begin(&b,&camera));
    assert(!xiaotai_activity_begin(&c,&speaker));
    assert(mic && speaker && camera && mic!=speaker && mic!=camera);
    assert(xiaotai_activity_resize(mic,a.resources|b.resources)==XIAOTAI_ERR_BUSY);
    xiaotai_activity_set_generation(speaker,21);
    uint32_t pending=0;
    assert(xiaotai_activity_begin(&priority,&pending)==XIAOTAI_ERR_BUSY);
    assert(!pending && revocations==2);
    assert(xiaotai_activity_begin(&priority,&pending)==XIAOTAI_ERR_BUSY && revocations==2);
    xiaotai_activity_end(mic);
    assert(xiaotai_activity_active() && xiaotai_activity_generation(camera)==11);
    uint32_t timer;
    assert(!xiaotai_timer_start(250,check,NULL,&timer));
}
int main(void)
{
    static const xiaotai_priority_t priorities[]={{"priority",100},{0}};
    assert(!xiaotai_signal_init(&done));
    assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){.owner_stack_bytes=512*1024,
        .queue_depth=32,.priorities=priorities}));
    assert(!xiaotai_run(begin,NULL));
    assert(xiaotai_signal_take(&done,5000));
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&done);
    puts("leases: disjoint, async preemption, generation, timeout, independent release passed");
}
