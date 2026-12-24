// SPDX-License-Identifier: MIT
/* The framework owner is the only place where a user can approve a grant.
 * Hand off the already received reference, never a cached identity. The
 * existing first_bind worker verifies the pair, holds durable storage for
 * each receipt and releases it before any retry. */
#include "internal.h"
#include "first_bind.h"
#include "first_identity.h"
#include "xiaotai/port/worker.h"

static struct {
    xt_worker_t *worker;
    XtGrantLease lease;
    atomic_bool cancel,saved,done;
    bool storage_failed;
    first_reason_t reason;
    first_delivery_t delivery;
} approval;

static bool current(const first_session_t *session,first_ref_t ref)
{
    return (const void *)session==&approval.lease && !atomic_load(&approval.cancel) &&
        ref.opaque[0]==approval.lease.ref.opaque[0] && ref.opaque[1]==approval.lease.ref.opaque[1];
}
/* first_bind rechecks the already delivered grant by asking for a second
 * receive. A valid, consumed reference must return INVALID_STATE. Map a
 * fault or a cancelled connection to failure, never to that sentinel. */
static int recheck(first_session_t *session,uint32_t ms,first_ref_t *unused,first_reason_t *why)
{
    (void)unused;
    if (!ms || !current(session,approval.lease.ref)) return XIAOTAI_FAIL;
    int rc=xt_cloud_grant_check(&approval.lease,why);
    if (rc==XIAOTAI_ERR_INVALID_STATE) return XIAOTAI_FAIL;
    return rc?rc:XIAOTAI_ERR_INVALID_STATE;
}
static int read_pair(first_session_t *session,first_ref_t ref,first_credentials_t *out)
{
    if (!current(session,ref)) return XIAOTAI_ERR_INVALID_STATE;
    return xt_cloud_grant_read(&approval.lease,out);
}
static int confirm(first_session_t *session,first_ref_t ref,uint32_t ms,
                   first_delivery_t *delivery,first_reason_t *reason)
{
    if (!current(session,ref)) return XIAOTAI_ERR_INVALID_STATE;
    return xt_cloud_grant_deliver(&approval.lease,NULL,ms,delivery,reason);
}
static int retry(first_session_t *session,first_ref_t ref,const first_credentials_t *expected,
                 xiaotai_cloud_service_save_state saved,uint32_t ms,
                 first_delivery_t *delivery,first_reason_t *reason)
{
    if (!current(session,ref) || saved!=XIAOTAI_CLOUD_SERVICE_SAVED || !expected)
        return XIAOTAI_ERR_INVALID_STATE;
    return xt_cloud_grant_deliver(&approval.lease,expected,ms,delivery,reason);
}
static void clear(first_credentials_t *id)
{
    xiaotai_identity_wipe(id,sizeof(*id));
}
static int install(const char *id,const char *key)
{
    if (atomic_load(&approval.cancel)) return XIAOTAI_ERR_INVALID_STATE;
    return first_identity_install(id,key);
}
static void save(void *unused)
{
    (void)unused;
    static const first_service_t service={.receive=recheck,.read=read_pair,.confirm=confirm,
        .retry=retry,.clear=clear};
    first_bind_t b={.service=&service,.install=install,.hold=first_identity_hold,
        .release=first_identity_release,.phase=FIRST_PENDING,.ref=approval.lease.ref,
        .session=(void *)&approval.lease};
    int rc;
    int64_t end=xiaotai_time_us()+100000;
    while ((rc=xt_cloud_grant_take(&approval.lease))==XIAOTAI_ERR_BUSY &&
           !atomic_load(&approval.cancel) && xiaotai_time_us()<end)
        xiaotai_delay_ms(2);
    if (!rc) {
        if (!first_bind_save(&b,true)) {
            atomic_store(&approval.saved,true);
            /* A failed receipt cannot undo a verified commit. Retry only
             * the receipt, at most once, never an installation or a login. */
            (void)first_bind_confirm(&b,3500);
            if (b.phase==FIRST_SENT && b.delivery==XIAOTAI_CLOUD_SERVICE_UNKNOWN &&
                !atomic_load(&approval.cancel)) (void)first_bind_retry(&b,3500);
        }
        xt_cloud_grant_return(&approval.lease);
    }
    approval.reason=b.reason;
    approval.delivery=b.delivery;
    approval.storage_failed=b.storage_failed;
    xiaotai_identity_wipe(&b,sizeof(b));
    atomic_store(&approval.done,true);
}
int approval_start(uint32_t epoch,first_ref_t ref)
{
    if (approval.worker) return -EBUSY;
    approval.lease=(XtGrantLease){.epoch=epoch,.ref=ref};
    atomic_store(&approval.cancel,false);
    atomic_store(&approval.saved,false);
    atomic_store(&approval.done,false);
    return xt_worker_start(&approval.worker,save,NULL,256*1024,XT_WORKER_BACKGROUND);
}
void approval_cancel(void)
{
    if (approval.worker) atomic_store(&approval.cancel,true);
}
void approval_poll(void)
{
    Access *a=&terminal.auth;
    if (!approval.worker) return;
    bool finished=atomic_load(&approval.done);
    bool saved=atomic_load(&approval.saved);
    if (saved && !a->unbind && !terminal.view.bound) {
        terminal.view.bound=1;
        mark();
    }
    if (!finished) return;
    xt_worker_join(&approval.worker);
    a->saving=a->storage=false;
    if (a->unbind || a->reset || a->epoch!=approval.lease.epoch) return;
    a->save_failed=approval.storage_failed;
    a->delivery=approval.delivery==XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED?
        XIAOTAI_UI_DELIVERY_CONFIRMED:approval.delivery==XIAOTAI_CLOUD_SERVICE_UNKNOWN?
        XIAOTAI_UI_DELIVERY_UNKNOWN:XIAOTAI_UI_DELIVERY_NOT_SENT;
    if (approval.reason==XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH) {
        a->bind_blocked=true;
        access_reset(false,"身份不一致，已保留原记录");
    } else if (!saved) access_reset(false,a->save_failed?"保存绑定信息失败":"授权已失效");
    else {
        access_reset(false,NULL);
        if (a->delivery!=XIAOTAI_UI_DELIVERY_CONFIRMED)
            notice("正在核对已存身份","绑定回执未确认");
    }
}
