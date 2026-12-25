// SPDX-License-Identifier: MIT
#pragma once
/* Independent leases for the five XIAOTAI_RESOURCE_* bits in framework.h.
 * The owner serializes transitions. Other tasks post completion records to
 * the owner. No function here waits for a resource, runs teardown inline or
 * starts a session. A logical grant never replaces a physical readiness check. */
#include "xiaotai/framework.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_LEASE_ALL (XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | \
                           XIAOTAI_RESOURCE_LINK | XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_SCREEN)

/* The framework assigns a nonzero id, never reused during this boot, and
 * echoes the caller's nonzero session generation. Match BOTH on every use.
 * Neither field is a legacy activity id or a truncated activity generation. */
typedef struct {
    uint64_t id;
    uint64_t generation;
} xiaotai_lease_key_t;

typedef struct {
    const char *name;    /* nonempty priority table key, static storage */
    uint64_t generation;
    uint32_t resources;  /* nonempty subset of XIAOTAI_LEASE_ALL */
    bool may_preempt;    /* false: fail immediately on any conflict */
    int64_t deadline_us; /* absolute monotonic xiaotai_time_us() handoff deadline */
} xiaotai_lease_request_t;

/* A pending request reserves its entire mask but owns nothing. Once granted,
 * returning is a subset of held: stop using those bits and finish teardown.
 * Recovering bits are logically reclaimed but blocked for all new grants. */
typedef struct {
    uint32_t pending;
    uint32_t held;
    uint32_t returning;
    uint32_t recovering;
} xiaotai_lease_snapshot_t;

typedef enum {
    XIAOTAI_LEASE_GRANTED = 0,
    XIAOTAI_LEASE_RETURN_REQUESTED,
    XIAOTAI_LEASE_RETURNED,
    XIAOTAI_LEASE_CANCELED,
    XIAOTAI_LEASE_TIMED_OUT,
    XIAOTAI_LEASE_RECLAIMED,
    XIAOTAI_LEASE_RECOVERED,
} xiaotai_lease_change_t;

/* XIAOTAI_EVENT_LEASE_CHANGED v1.0.0, copied in event.data. The key belongs
 * to the affected request or holder, resources is the changed subset.
 * Notifications wake the owner to recheck its key and snapshot. They confer
 * no rights. Ignore stale events. On queue pressure the framework retains
 * pending notifications for nonblocking retry, including return requests.
 * A return request names the old key, never the incoming key. Grant and
 * cancellation name the requester. Events use the framework bus and must
 * be copied before the handler returns. Delivery never drives the deadline. */
typedef struct {
    xiaotai_lease_key_t key;
    uint32_t resources;
    xiaotai_lease_change_t change;
} xiaotai_lease_event_t;

/* [owner] All calls below except idle. INVALID_ARG for missing arguments,
 * zero key fields, empty or unknown masks. INVALID_STATE off owner, before
 * start, for retired or mismatched keys, or for an invalid transition.
 * On error clear any writable output and leave existing leases unchanged.
 * Error names omit XIAOTAI_ERR_.
 *
 * OK means accepted. Copy the request and issue a unique key. Disjoint
 * requests proceed independently. Grant all requested bits together, either
 * immediately or after every conflicting holder confirms return. Consult
 * snapshot before use. No partial grant or implicit resource acquisition.
 *
 * For each conflicting holder apply the product pair rule first, otherwise
 * require strictly higher priority. If preemption is disabled or any holder
 * refuses by policy, return BUSY without disturbing any holder. Also BUSY
 * on overlap with a reservation, a return in progress, recovery, a legacy
 * activity, or while quiescing/restarting. Reserve state and notification
 * capacity before any change (NO_MEM). Request return of just the conflicting
 * bits from each holder. Disjoint transfers keep independent deadlines.
 *
 * Reject an empty name, zero generation or nonpositive deadline (INVALID_ARG).
 * At now >= deadline_us, expiry wins over a grant. Return TIMEOUT for an
 * expired request at entry. For an accepted waiter retire it with TIMED_OUT.
 * Automatically reclaim still unconfirmed bits from each old holder, emit
 * RECLAIMED and record a diagnostic warning with key and mask. Keep those
 * bits in recovery. Only bits still owed to this transfer are affected.
 * A deadline never expires a successful grant. */
xiaotai_err_t xiaotai_lease_request(const xiaotai_lease_request_t *request,
                                    xiaotai_lease_key_t *out);

/* [owner] Cancel a pending reservation only. Already requested returns and
 * their deadlines stand. A grant that won the race must be returned. */
xiaotai_err_t xiaotai_lease_cancel(xiaotai_lease_key_t key);

/* [owner] After actual release, confirm any owned subset, voluntarily or
 * in response to RETURN_REQUESTED. Recovery requires a separate confirmation
 * by the owner after verifying safe reset or release for the reclaimed key.
 * A late return cannot clear recovery. Reject an entire mask containing any
 * wrong-state bit (including duplicate confirmations) with INVALID_STATE.
 * Unrelated bits keep their original key. After the last held or recovering
 * bit is cleared, retire the key. A retired key cannot be revived. */
xiaotai_err_t xiaotai_lease_confirm_return(xiaotai_lease_key_t key, uint32_t resources);
xiaotai_err_t xiaotai_lease_confirm_recovery(xiaotai_lease_key_t key, uint32_t resources);

/* [owner] Copy a consistent view of this key without changing ownership. */
xiaotai_err_t xiaotai_lease_snapshot(xiaotai_lease_key_t key, xiaotai_lease_snapshot_t *out);

/* [any, rt] Atomic observation only. True while running with no pending,
 * held, returning, recovering or legacy activity, including its cleanup.
 * No transient idle edge during handoff. Publish both idle transitions.
 *
 * Legacy calls keep their signatures and mutual policy. Check conflicts in
 * both directions, treating an empty or unknown legacy mask as all five
 * bits. A legacy begin conflicting with a lease returns BUSY. Legacy
 * current/activity events still describe only the legacy activity.
 * Quiesce closes admission, cancels waiters and requests every held bit back
 * with a bounded framework timeout, never extending an earlier deadline.
 * Apply the same recovery rules. Quiesce cannot report ready before idle. */
bool xiaotai_lease_idle(void);

#ifdef __cplusplus
}
#endif
