// SPDX-License-Identifier: MIT
/* The capture monitor may own the ISP before a microphone activity starts.
 * The last owner alone can return SYS and the OEM process. */
#include "../rv1106/media_lease.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
#include <stdio.h>

static int active, opens, restores, starts[2], stops[2], fail = -1;
static int waiting;
static int acquire(enum xt_media_user user)
{
    if (waiting) {
        assert(active);
        if (user==XT_NV12 && fail==4) return -EINPROGRESS;
        waiting=0;
        return 0;
    }
    assert(!active);
    if (fail == 2) return -EBUSY;
    ++opens;
    active = 1;
    if (user==XT_NV12 && fail==4) { waiting=1; return -EINPROGRESS; }
    assert(user == XT_PCM || user == XT_NV12);
    return 0;
}
static int start(enum xt_media_user user)
{
    assert(active && starts[user] == stops[user]);
    ++starts[user];
    return fail == (int)user ? -EIO : 0;
}
static void stop(enum xt_media_user user)
{
    assert(active && starts[user] == 1 + stops[user]);
    ++stops[user];
}
static int restore(void)
{
    assert(active && starts[0] == stops[0] && starts[1] == stops[1]);
    waiting=0;
    ++restores;
    active = 0;
    return fail == 3 ? -EIO : 0;
}
int main(void)
{
    xt_media_lease_t lease = {.acquire = acquire, .start = start, .stop = stop, .restore = restore};
    for (int first = 0; first < 2; ++first) {
        for (int last = 0; last < 2; ++last) {
            int n = opens;
            assert(xt_media_enter(&lease, first) == 0);
            assert(xt_media_enter(&lease, 1-first) == 0);
            assert(xt_media_enter(&lease, XT_PCM) == -EBUSY);
            assert(xt_media_enter(&lease, XT_NV12) == 0); /* next frame */
            assert(opens == n+1 && active && restores == n);
            assert(xt_media_leave(&lease, 1-last) == 0);
            assert(xt_media_leave(&lease, 1-last) == 0);
            assert(starts[last] == stops[last]+1 && active && restores == n);
            fail = 1-last;
            assert(xt_media_enter(&lease, 1-last) == -EIO);
            assert(starts[last] == stops[last]+1 && active && restores == n);
            fail = -1;
            assert(xt_media_leave(&lease, last) == 0);
            assert(!active && opens == restores);
        }
    }
    /* An asynchronous OEM handoff owns a lock before a single frame
     * is available. Cancellation must return that lock exactly once. */
    for (unsigned stage=0;stage<3;++stage) {
        int n=opens;
        fail=4;
        assert(xt_media_enter(&lease,XT_NV12)==-EAGAIN);
        assert(xt_media_enter(&lease,XT_NV12)==-EAGAIN);
        assert(opens==n+1 && restores==n && active && waiting && !lease.users);
        assert(!xt_media_leave(&lease,XT_PCM) && waiting);
        fail=-1;
        if (stage==1) {
            assert(!xt_media_enter(&lease,XT_NV12) && !waiting);
        } else if (stage==2) {
            assert(!xt_media_enter(&lease,XT_PCM) && !waiting);
        }
        assert(!xt_media_leave(&lease,XT_NV12));
        assert(!xt_media_leave(&lease,XT_NV12));
        if (stage==2) {
            assert(active && restores==n);
            assert(!xt_media_leave(&lease,XT_PCM));
        }
        assert(!active && !waiting && opens==n+1 && restores==opens && !lease.users);
    }
    puts("media lease: pending cancellation, retry and audio takeover passed");
    fail = 2;
    assert(xt_media_enter(&lease, XT_NV12) == -EBUSY);
    assert(!active && opens == restores);
    fail = XT_NV12;
    assert(xt_media_enter(&lease, XT_NV12) == -EIO);
    assert(!active && opens == restores);
    fail = 3;
    assert(xt_media_enter(&lease, XT_PCM) == 0);
    assert(xt_media_leave(&lease, XT_PCM) == -EIO);
    assert(!active && opens == restores && !lease.users);
    puts("media lease: independent PCM/NV12, partial startup and OEM restoration passed");
}
