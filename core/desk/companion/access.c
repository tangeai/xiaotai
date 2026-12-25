// SPDX-License-Identifier: MIT
/* Identity transitions, re-entry and contact ownership all run on one
 * framework task. A successful grant is acknowledged only after KV commit. */
#include "internal.h"
#include "live_binding.h"

static atomic_bool completed;
static atomic_int storage_result;
static void stored(int rc,void *ctx)
{
    (void)ctx;
    atomic_store(&storage_result,rc);
    atomic_store(&completed,true);
}
int queue_cloud(XtCloudJob *q)
{
    q->epoch=terminal.auth.epoch;
    if (!q->serial) q->serial=serial();
    return xt_cloud_submit(q);
}
static void clear_contacts(void)
{
    Access *a=&terminal.auth;
    memset(a->book,0,sizeof(a->book));
    memset(a->counts,0,sizeof(a->counts));
    memset(a->book_serial,0,sizeof(a->book_serial));
    memset(a->loaded,0,sizeof(a->loaded));
    a->book_generation=0;
    memset(terminal.view.contacts,0,sizeof(terminal.view.contacts));
    terminal.view.contact_count=terminal.view.contacts_loading=0;
    terminal.view.contact_owner_epoch=serial();
    mark();
}
static void publish_contacts(void)
{
    Access *a=&terminal.auth;
    AppUiSnapshot *v=&terminal.view;
    a->book_generation=(a->loaded[0] || a->loaded[1])?serial():0;
    v->contact_count=0;
    memset(v->contacts,0,sizeof(v->contacts));
    for (unsigned k=0;k<2;++k) {
        unsigned limit=APP_UI_CONTACTS_MAX;
        if (!k && a->counts[1]) limit-=a->counts[1]>24?24:a->counts[1];
        for (unsigned i=0;i<a->counts[k] && (unsigned)v->contact_count<limit;++i) {
            const XtPerson *p=&a->book[k][i];
            AppUiContact *item=&v->contacts[v->contact_count++];
            item->wechat=k;
            item->index=(int)i;
            item->online=p->online;
            COPY(item->id,p->id);
            COPY(item->name,p->name);
        }
    }
    v->contacts_loading=a->book_serial[0] || a->book_serial[1];
    monitor_refresh_contacts();
    mark();
}
const XtPerson *find_contact(const char *id,bool wx)
{
    const Access *a=&terminal.auth;
    if (!id || !*id || !a->loaded[wx]) return NULL;
    for (unsigned i=0;i<a->counts[wx];++i)
        if (!strcmp(id,a->book[wx][i].id)) return &a->book[wx][i];
    return NULL;
}
static void refresh_contacts(unsigned first)
{
    Access *a=&terminal.auth;
    if (!terminal.view.live.online || a->reset) return;
    for (unsigned k=first;k<2;++k) {
        if (a->book_serial[k]) continue;
        XtCloudJob q={.op=k?XT_C_WX_CONTACTS:XT_C_CONTACTS};
        if (!queue_cloud(&q)) a->book_serial[k]=q.serial;
        else notice(NULL,"联系人同步繁忙");
    }
    terminal.view.contacts_loading=a->book_serial[0] || a->book_serial[1];
    mark();
}
void contacts_refresh(void) { refresh_contacts(0); }
void contacts_refresh_wechat(void) { refresh_contacts(1); }
static void sync_state(void)
{
    Access *a=&terminal.auth;
    AppUiSnapshot *v=&terminal.view;
    if (a->reset || !a->transport || !a->broker || !a->authenticated || a->temporary || v->live.online) return;
    a->connect_deadline=0;
    v->live.online=v->bound=true;
    a->save_failed=false;
    v->phase=APP_UI_ONLINE;
    v->live.binding.code[0]=0;
    v->binding_expires=0;
    if (!terminal.session.generation) notice("设备已在线",NULL);
    else mark();
    XtCloudJob q={.op=XT_C_RECOVER};
    if (!queue_cloud(&q)) a->recover=q.serial;
    (void)queue_cloud(&(XtCloudJob){.op=XT_C_PROFILE});
    contacts_refresh();
    monitor_notice();
}
void access_reset(bool unbind,const char *reason)
{
    Access *a=&terminal.auth;
    if (unbind) {
        a->unbind=true;
        a->want_erase=true;
        a->delivery=XIAOTAI_UI_DELIVERY_NOT_SENT;
        a->binding_generation=0;
        a->save_failed=false;
        preferences_revoke_consent();
    }
    if (a->reset) return;
    a->reset=true;
    approval_cancel();
    terminal.view.binding_ticket=0;
    a->grant=(xiaotai_cloud_service_grant_ref){0};
    a->renew=a->connect_deadline=0;
    a->retry=terminal.now+(reason && *reason?5000:0);
    a->auth_serial=0;
    a->recover=0;
    terminal.view.live.online=false;
    terminal.view.phase=reason && *reason ? APP_UI_ERROR : APP_UI_CONNECTING;
    terminal.view.live.binding.code[0]=0;
    terminal.view.binding_expires=0;
    session_clear_invitations(true);
    session_cancel_pending();
    session_end(false,NULL);
    monitor_reset();
    if (unbind) clear_contacts();
    notice("正在重新连接",reason);
}
static void finish_reset(void)
{
    Access *a=&terminal.auth;
    if (terminal.session.generation || a->storage || monitor_busy() || !xiaotai_lease_idle()) return;
    if (!a->barrier) {
        uint32_t epoch=serial();
        XtLinkJob job={.op=XT_LINK_LOGOUT,.epoch=epoch};
        if (xt_link_submit(&job)) return;
        a->epoch=epoch;
        a->barrier=epoch;
    }
    if (queue_cloud(&(XtCloudJob){.op=XT_C_LOGOUT})) return;
    a->authenticated=a->transport=a->temporary=a->broker=a->reporting=false;
    a->barrier=0;
    room_reset();
    clear_contacts();
    a->reset=false;
    if (!a->available) {
        terminal.view.phase=APP_UI_OFFLINE;
        notice("请连接 WiFi",NULL);
    }
}
static void authenticate(void)
{
    Access *a=&terminal.auth;
    xiaotai_identity_state_t state=xiaotai_identity_state();
    if (state==XIAOTAI_IDENTITY_UNREADABLE || state==XIAOTAI_IDENTITY_INCOMPLETE) {
        if (!a->storage && terminal.now>=a->retry) {
            terminal.view.phase=APP_UI_ERROR;
            notice("正在读取设备身份","身份记录异常，已保留原记录");
            atomic_store(&completed,false);
            a->storage=!xiaotai_identity_reload(stored,NULL);
            a->retry=terminal.now+15000;
        }
        return;
    }
    if (!xiaotai_clock_synced()) {
        terminal.view.phase=APP_UI_TIME_SYNC;
        notice("等待网络校准时间",NULL);
        a->retry=terminal.now+1000;
        return;
    }
    a->epoch=serial();
    bool has=state==XIAOTAI_IDENTITY_VALID;
    XtCloudJob q={.op=has && !a->reporting?XT_C_LOGIN:XT_C_BIND};
    if (q.op==XT_C_BIND) {
        a->binding_generation=a->epoch;
        a->delivery=XIAOTAI_UI_DELIVERY_NOT_SENT;
        a->save_failed=false;
    }
    COPY(q.fingerprint,a->fingerprint);
    if (has) {
        xiaotai_identity_t id;
        if (xiaotai_identity_get(&id)) { a->retry=terminal.now+1000; return; }
        COPY(q.device,id.device_id);
        COPY(q.key,id.device_key);
        xiaotai_identity_wipe(&id,sizeof(id));
    }
    int rc=queue_cloud(&q);
    xiaotai_identity_wipe(q.key,sizeof(q.key));
    if (rc) { a->retry=terminal.now+1000; return; }
    a->auth_serial=q.serial;
    a->connect_deadline=terminal.now+25000;
    terminal.view.phase=APP_UI_CONNECTING;
    notice("正在连接小钛服务",NULL);
}
static void finish_grant(bool decline);

static void grant(const XtCloudEvent *e)
{
    Access *a=&terminal.auth;
    if (!a->temporary || !a->broker || a->storage || a->reset || a->stopping ||
        a->bind_blocked || terminal.view.binding_ticket) return;
    a->grant=e->grant;
    /* The waiting code cannot be reused or redisplayed after a grant. */
    xiaotai_identity_wipe(terminal.view.live.binding.code,sizeof(terminal.view.live.binding.code));
    terminal.view.binding_expires=0;
    if (!XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM) {
        finish_grant(false);
        return;
    }
    terminal.view.binding_ticket=serial();
    notice("请确认是本人操作",NULL);
}

void access_decision(const AppUiRequest *q)
{
    Access *a=&terminal.auth;
    uint32_t ticket=terminal.view.binding_ticket;
    if (!ticket || ticket!=q->action_scope.ticket_generation || a->reset || a->stopping ||
        !a->temporary || !a->broker || a->storage || a->bind_blocked) return;
    if (q->action!=APP_UI_ACT_BIND_CONFIRM && q->action!=APP_UI_ACT_BIND_DECLINE) return;
    terminal.view.binding_ticket=0;
    finish_grant(q->action==APP_UI_ACT_BIND_DECLINE);
}

static void finish_grant(bool decline)
{
    Access *a=&terminal.auth;
    if (decline || (a->renew && terminal.now>=a->renew)) {
        access_reset(false,NULL);
        return;
    }
    if (xiaotai_identity_state()==XIAOTAI_IDENTITY_ABSENT) preferences_revoke_consent();
    terminal.view.live.binding.code[0]=0;
    terminal.view.binding_expires=0;
    if (approval_start(a->epoch,a->grant)) {
        access_reset(false,"无法验证授权");
        return;
    }
    a->storage=a->saving=true;
    notice("正在保存绑定信息",NULL);
}
static void storage_complete(void)
{
    Access *a=&terminal.auth;
    if (a->saving) { approval_poll(); return; }
    if (!a->storage || !atomic_exchange(&completed,false)) return;
    int rc=atomic_load(&storage_result);
    a->storage=false;
    if (a->unbind) {
        if (!rc && xiaotai_identity_state()==XIAOTAI_IDENTITY_ABSENT) {
            a->unbind=a->want_erase=false;
            terminal.view.bound=0;
            a->retry=terminal.now;
            notice("设备已解绑",NULL);
        } else {
            a->want_erase=true;
            a->retry=terminal.now+5000;
            notice("正在解绑","清除设备身份失败，稍后重试");
        }
    }
}
static void login_result(const XtCloudEvent *e)
{
    Access *a=&terminal.auth;
    if (e->serial!=a->auth_serial) return;
    a->auth_serial=0;
    if (e->error) {
        if (e->type==XT_C_LOGIN && e->status==410 && e->code==6006) {
            preferences_revoke_consent();
            a->reporting=true;
            a->retry=terminal.now;
            a->connect_deadline=0;
            terminal.view.bound=0;
            return;
        }
        access_reset(false,e->code==40901?"原绑定码仍在有效期内":"身份验证失败，请检查网络");
        return;
    }
    a->authenticated=true;
    a->temporary=e->type==XT_C_BIND;
    a->reporting=false;
    uint64_t now=(uint64_t)xiaotai_clock_unix_ms()/1000;
    uint64_t ttl=e->expires>now?e->expires-now:1;
    if (a->temporary && e->lease_seconds) ttl=e->lease_seconds;
    if (!a->temporary) ttl=ttl>310?ttl-300:ttl>10?ttl-5:1;
    if (ttl>86400) ttl=86400;
    a->renew=terminal.now+(int64_t)ttl*1000;
    if (a->temporary) {
        COPY(terminal.view.live.binding.code,e->binding);
        terminal.view.binding_expires=(int64_t)e->expires;
        terminal.view.phase=APP_UI_BINDING;
        terminal.view.bound=false;
        notice("请在小程序中输入绑定码",NULL);
        return;
    }
    XtLinkJob j={.op=XT_LINK_LOGIN,.epoch=a->epoch,.access=e->access.ref};
    int rc=xt_link_submit(&j);
    if (rc) access_reset(false,"实时服务启动失败");
}
void handle_cloud(const XtCloudEvent *e)
{
    Access *a=&terminal.auth;
    if (e->epoch!=a->epoch || a->reset || a->stopping) return;
    if (e->bind_error==XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH) {
        a->bind_blocked=true;
        access_reset(false,"授权身份不一致，已保留原记录");
        return;
    }
    switch (e->type) {
    case XT_C_LOGIN: case XT_C_BIND: login_result(e); break;
    case XT_C_GRANT: grant(e); break;
    case XT_C_UNBIND: access_reset(true,NULL); break;
    case XT_C_ONLINE:
        a->broker=true;
        if (a->temporary) a->connect_deadline=0;
        sync_state();
        break;
    case XT_C_OFFLINE:
        if (a->temporary) { access_reset(false,"绑定连接中断"); break; }
        a->broker=false;
        terminal.room.need_refresh=false;
        a->connect_deadline=terminal.now+17000;
        terminal.view.live.online=false;
        terminal.view.phase=a->temporary?APP_UI_BINDING:APP_UI_CONNECTING;
        notice("连接中断，正在重连",NULL);
        break;
    case XT_C_FAULT: access_reset(false,"通知通道异常"); break;
    case XT_C_CONTACTS: case XT_C_WX_CONTACTS: {
        unsigned k=e->type==XT_C_WX_CONTACTS;
        if (!e->serial) return;
        if (a->book_serial[k]!=e->serial) {
            conversation_contacts(e);
            return;
        }
        a->book_serial[k]=0;
        a->loaded[k]=!e->error && e->count<=XT_C_MAX_PEOPLE;
        a->counts[k]=a->loaded[k]?e->count:0;
        if (a->loaded[k]) memcpy(a->book[k],e->people,e->count*sizeof(XtPerson));
        else notice(NULL,"联系人同步失败");
        publish_contacts();
        break;
    }
    case XT_C_PROFILE: if (e->error) notice(NULL,"设备媒体能力上报失败"); break;
    case XT_C_LOGOUT: break;
    case XT_C_RECOGNITION: monitor_notice(); break;
    case XT_C_REFRESH: contacts_refresh(); break;
    case XT_C_ROOM_CLOSED: case XT_C_ROOM_CHANGE: case XT_C_ASSIGNMENT:
    case XT_C_JOIN: case XT_C_CREATE: case XT_C_LEAVE: case XT_C_PRESENCE:
        room_cloud(e);
        break;
    default: session_cloud(e); break;
    }
    if (e->status==401 && !a->temporary) access_reset(false,"授权已失效，正在重新连接");
}
void handle_link(const XtLinkEvent *e)
{
    Access *a=&terminal.auth;
    if (e->epoch!=a->epoch) return;
    if (e->type==XT_LE_ONLINE) {
        if (!a->reset) { a->transport=true; sync_state(); }
    } else if (e->type==XT_LE_OFFLINE) {
        a->transport=false;
        session_transport_gone();
        if (e->error && !a->reset) access_reset(false,"实时连接已重置");
    } else if (e->type==XT_LE_FAILED && !e->generation) access_reset(false,"实时服务异常");
    else if (e->type==XT_LE_SERVICE_ERROR) notice(NULL,"未能向对方确认拒接");
    else session_link(e);
}
void access_tick(void)
{
    Access *a=&terminal.auth;
    storage_complete();
    if (a->reset) { finish_reset(); return; }
    if (a->storage) return;
    if (a->want_erase) {
        if (terminal.now>=a->retry && xiaotai_lease_idle()) {
            atomic_store(&completed,false);
            if (!xiaotai_identity_erase(stored,NULL)) { a->storage=true; a->want_erase=false; }
            else a->retry=terminal.now+1000;
        }
        return;
    }
    if (a->stopping || a->bind_blocked || !a->available) return;
    if (a->connect_deadline && terminal.now>=a->connect_deadline) {
        access_reset(false,"连接超时"); return;
    }
    if (a->renew && terminal.now>=a->renew && !terminal.session.generation && !terminal.count) {
        access_reset(false,NULL); return;
    }
    if (!a->authenticated && !a->auth_serial && terminal.now>=a->retry) authenticate();
}
