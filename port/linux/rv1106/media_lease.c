// SPDX-License-Identifier: MIT
#include "media_lease.h"
#include <errno.h>

int xt_media_enter(xt_media_lease_t *lease, enum xt_media_user user)
{
    if (!lease || (user != XT_PCM && user != XT_NV12)) return -EINVAL;
    unsigned bit = 1u << user;
    if (lease->users & bit) return user == XT_NV12 ? 0 : -EBUSY;
    if (!lease->users) {
        int rc = lease->acquire(user);
        if (rc == -EINPROGRESS && user == XT_NV12) {
            lease->pending = bit;
            return -EAGAIN;
        }
        /* All other results complete the acquisition or unwind it in the
         * backend. There is no outstanding provisional owner. */
        lease->pending = 0;
        if (rc) return rc;
    }
    int rc = lease->start(user);
    if (rc) {
        /* Even a partially configured pipeline must unwind. A parallel client
         * keeps the OEM lock and the shared system until its own close. */
        lease->stop(user);
        if (!lease->users) (void)lease->restore();
        return rc;
    }
    lease->users |= bit;
    return 0;
}

int xt_media_leave(xt_media_lease_t *lease, enum xt_media_user user)
{
    if (!lease || (user != XT_PCM && user != XT_NV12)) return -EINVAL;
    unsigned bit = 1u << user;
    if (lease->pending & bit) {
        lease->pending = 0;
        return lease->restore();
    }
    if (!(lease->users & bit)) return 0;
    lease->stop(user);
    lease->users &= ~bit;
    if (lease->users) return 0;
    if (user == XT_PCM && lease->handoff_pcm) return lease->handoff_pcm();
    return lease->restore();
}
