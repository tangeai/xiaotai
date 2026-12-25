// SPDX-License-Identifier: MIT
/* Owner only. The framework owns arbitration, deadlines and recovery.
 * Keep the complete key across ticks, including while a request is pending. */
#include "internal.h"

bool terminal_acquire(xiaotai_lease_key_t *key,const char *name,uint32_t generation,
                      uint32_t resources,bool preempt)
{
    if (!key->id) {
        const xiaotai_lease_request_t r={.name=name,.generation=generation,.resources=resources,
            .may_preempt=preempt,.deadline_us=xiaotai_time_us()+5000000};
        if (xiaotai_lease_request(&r,key)) return false;
    }
    xiaotai_lease_snapshot_t v;
    if (xiaotai_lease_snapshot(*key,&v)) {
        *key=(xiaotai_lease_key_t){0}; /* Retired waiter. */
        return false;
    }
    return key->generation==generation && (v.held&resources)==resources && !v.returning && !v.recovering;
}

bool terminal_return_requested(xiaotai_lease_key_t key)
{
    if (!key.id) return false;
    xiaotai_lease_snapshot_t v;
    return xiaotai_lease_snapshot(key,&v) || v.returning || v.recovering;
}

/* Only for an unused reservation or AFTER the device worker is idle.
 * An expiry can change held to recovering inside confirm_return. Recheck
 * the same key and confirm physical recovery separately in that case. */
bool terminal_release(xiaotai_lease_key_t *key,uint32_t mask)
{
    if (!key->id) return true;
    xiaotai_lease_snapshot_t v;
    if (!xiaotai_lease_snapshot(*key,&v)) {
        if (v.pending) (void)xiaotai_lease_cancel(*key);
        if (v.held&mask) (void)xiaotai_lease_confirm_return(*key,v.held&mask);
        if (!xiaotai_lease_snapshot(*key,&v)) {
            if (v.recovering&mask) (void)xiaotai_lease_confirm_recovery(*key,v.recovering&mask);
            if (!xiaotai_lease_snapshot(*key,&v))
                return !((v.pending|v.held|v.recovering)&mask);
        }
    }
    *key=(xiaotai_lease_key_t){0};
    return true;
}
