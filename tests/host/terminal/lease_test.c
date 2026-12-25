// SPDX-License-Identifier: MIT
/* Actual 3.0 owner, pending requests and expiry. No physical device needed. */
#include "../../../core/desk/companion/internal.h"
#include <assert.h>

static xiaotai_signal_t done;
static _Thread_local int64_t frozen;
int64_t __real_xiaotai_time_us(void);
int64_t __wrap_xiaotai_time_us(void) { return frozen?frozen:__real_xiaotai_time_us(); }

static void exercise(void *ctx)
{
    (void)ctx;
    const uint32_t camera=XIAOTAI_RESOURCE_CAMERA,mic=XIAOTAI_RESOURCE_AUDIO_IN;
    xiaotai_lease_key_t eye={0},ai={0},next={0};
    xiaotai_lease_snapshot_t v;
    frozen=xiaotai_time_us();
    assert(terminal_acquire(&eye,"vision",1,camera,false));
    assert(!terminal_acquire(&ai,"ai",2,camera|mic,true) && ai.id);
    assert(terminal_return_requested(eye));
    assert(terminal_release(&ai,XIAOTAI_LEASE_ALL) && !ai.id);
    assert(!xiaotai_lease_idle() && terminal_return_requested(eye));
    assert(terminal_release(&eye,camera) && xiaotai_lease_idle());

    assert(terminal_acquire(&eye,"vision",3,camera,false));
    assert(!terminal_acquire(&ai,"ai",4,camera|mic,true));
    xiaotai_lease_key_t request=ai;
    assert(terminal_release(&eye,camera));
    assert(terminal_acquire(&ai,"ai",4,camera|mic,true) && request.id==ai.id);
    assert(terminal_release(&ai,camera) && ai.id);
    assert(!xiaotai_lease_snapshot(ai,&v) && v.held==mic);
    assert(terminal_acquire(&eye,"vision",5,camera,false));
    assert(terminal_release(&ai,mic) && !ai.id);

    /* Timeout on the same owner turn as release. The old key must not
     * retire the next worker, or leave a recovery bit wedged forever. */
    xiaotai_lease_key_t retired=eye;
    assert(!terminal_acquire(&next,"ai",6,camera,true));
    frozen+=5000001;
    assert(terminal_release(&eye,camera) && !eye.id);
    assert(!terminal_acquire(&next,"ai",6,camera,true) && !next.id);
    assert(terminal_acquire(&next,"ai",7,camera,true));
    assert(terminal_release(&retired,camera));
    assert(!xiaotai_lease_snapshot(next,&v) && v.held==camera);
    assert(terminal_release(&next,camera) && xiaotai_lease_idle());
    frozen=0;
    xiaotai_signal_give(&done);
}
int main(void)
{
    static const xiaotai_priority_t priorities[]={{"ai",70},{"vision",5},{0}};
    assert(!xiaotai_signal_init(&done));
    assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){
        .priorities=priorities,.queue_depth=32,.owner_stack_bytes=128*1024}));
    assert(!xiaotai_run(exercise,NULL) && xiaotai_signal_take(&done,3000));
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&done);
    puts("terminal: reservation, cancel, handover, partial return, recovery and stale generation passed");
}
