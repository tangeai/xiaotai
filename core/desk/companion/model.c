// SPDX-License-Identifier: MIT
#include "internal.h"

Terminal terminal;
typedef struct { bool ready; uint32_t generation; char fingerprint[18]; } Network;
static struct {
    xiaotai_mutex_t lock;
    xiaotai_queue_t network;
    UiPublication shared;
    AppVisionAlarmSnapshot alarm;
    uint32_t last_address;
    bool wx_loaded;
    uint64_t quick_owner;
    int64_t quick_after_ms;
    atomic_bool started,stopping,idle;
} model;

void notice(const char *status,const char *error)
{
    if (status) COPY(terminal.view.status,status);
    COPY(terminal.view.error,error);
    mark();
}
XtActionScope active_scope(void)
{
    const Session *s=&terminal.session;
    XtActionScope a={.runtime_epoch=terminal.auth.epoch,.generation=s->generation,
        .media_generation=s->generation,.kind=s->kind,.ticket_generation=s->ticket};
    COPY(a.session_id,s->room);
    return a;
}
XtActionScope ring_scope(unsigned i)
{
    const Ring *r=&terminal.rings[i];
    XtActionScope a={.runtime_epoch=terminal.auth.epoch,.generation=terminal.session.generation,
        .kind=r->invite.wx?APP_UI_WECHAT:APP_UI_CALL,.pending=1,.ticket_generation=r->ticket};
    COPY(a.session_id,r->invite.room);
    return a;
}
bool action_matches(const XtActionScope *scope)
{
    XtActionScope current=active_scope();
    return scope && !scope->pending && scope->runtime_epoch==current.runtime_epoch &&
        scope->generation==current.generation && scope->media_generation==current.media_generation &&
        scope->ticket_generation==current.ticket_generation && scope->kind==current.kind &&
        !strncmp(current.session_id,scope->session_id,sizeof(current.session_id));
}

/* Sample the connectivity worker's cache before taking the publication
 * lock. UI readers must never perform network I/O or nest these locks. */
static xiaotai_ui_network_view_t network_view(void)
{
    xiaotai_ui_network_view_t view={.signal_bars=XIAOTAI_UI_SIGNAL_DISCONNECTED};
    AppNetworkSnapshot net;
    if (provisioning_read(&net) || net.state!=APP_NETWORK_CONNECTED) return view;
    view.connected=1;
    view.has_ipv4=!!net.has_ip;
    view.signal_bars=0;
    COPY(view.ssid,net.current_ssid);
    if (view.has_ipv4) COPY(view.ipv4,net.ipv4);
    for (size_t i=0;i<net.ap_count && i<APP_WIFI_MAX_APS;++i) {
        const AppWifiAccessPoint *ap=&net.aps[i];
        if (ap->security!=net.current_security || strcmp(ap->ssid,net.current_ssid)) continue;
        int dbm=ap->signal_dbm;
        if (dbm<0 && dbm>=-127) {
            view.rssi_dbm=(int16_t)dbm;
            view.signal_bars=dbm>=-60?3:dbm>=-75?2:1;
        }
        break;
    }
    return view;
}
void model_publish(void)
{
    Terminal *t=&terminal;
    if (!t->dirty) return;
    xiaotai_ui_network_view_t net=network_view();
    if (!xiaotai_mutex_lock(&model.lock,0)) return;
    model.shared.network=net;
    ++t->view.live.revision;
    AppUiSnapshot *v=&model.shared.details;
    *v=t->view;
    v->action_scope=active_scope();
    v->incoming_count=t->count;
    v->binding_saving=t->auth.saving;
    v->answering=!t->count && (t->next.answer ||
        (t->session.answer && !t->session.closing && !t->session.active));
    for (unsigned i=0;i<t->count;++i) {
        const XtInvite *r=&t->rings[i].invite;
        v->ringing[i]=(AppRinging){.scope=ring_scope(i),.wechat=r->wx,.video=r->video};
        COPY(v->ringing[i].peer,r->name[0]?r->name:r->from);
    }
    /* Ringing is a projection. The underlying session, its transcript, its
       playback and all leases remain in place until an explicit answer. */
    if (t->count) {
        const AppRinging *r=&v->ringing[0];
        v->session=r->wechat?APP_UI_WECHAT:APP_UI_CALL;
        v->incoming=1;
        v->connected=0;
        v->media_generation=0;
        v->action_scope=r->scope;
        COPY(v->peer,r->peer);
        COPY(v->status,r->video?"视频来电":"语音来电");
        v->error[0]=0;
    }
    if (t->next.answer) {
        const Start *next=&t->next;
        v->session=next->kind;
        v->connected=0;
        v->media_generation=0;
        v->action_scope=(XtActionScope){.runtime_epoch=t->auth.epoch,.pending=2,
            .kind=next->kind,.ticket_generation=next->ticket};
        COPY(v->action_scope.session_id,next->invite.room);
        COPY(v->peer,next->invite.name[0]?next->invite.name:next->invite.from);
        COPY(v->status,"正在接听");
    }
    ui_publish(&model.shared);
    model.wx_loaded=t->auth.loaded[1];
    if (model.quick_owner!=v->contact_owner_epoch) {
        model.quick_owner=v->contact_owner_epoch;
        model.quick_after_ms=0;
    }
    model.alarm=t->alarm;
    t->dirty=false;
    xiaotai_mutex_unlock(&model.lock);
}
const AppUiSnapshot *model_try_read(const UiPublication **shared)
{
    if (!model_accepting() || !xiaotai_mutex_lock(&model.lock,0)) return NULL;
    *shared=&model.shared;
    return &model.shared.details;
}
void model_end_read(void)
{
    xiaotai_mutex_unlock(&model.lock);
}
int xiaotai_ui_companion_read(const AppUiRead *read)
{
    if (!read) return -EINVAL;
    int rc=0;
    if (read->state || read->alarm) {
        if (atomic_load(&model.started) && xiaotai_mutex_lock(&model.lock,XIAOTAI_WAIT_FOREVER)) {
            if (read->state) *read->state=model.shared.details;
            if (read->alarm) *read->alarm=model.alarm;
            xiaotai_mutex_unlock(&model.lock);
        } else {
            if (read->state) memset(read->state,0,sizeof(*read->state));
            if (read->alarm) memset(read->alarm,0,sizeof(*read->alarm));
            rc=-EAGAIN;
        }
    }
    if (read->vision || read->wake || read->recognition) {
        int result=monitor_read(read);
        if (!rc) rc=result;
    }
    if (read->network) {
        int result=provisioning_read(read->network);
        if (!rc) rc=result;
    }
    return rc;
}
bool model_accepting(void)
{
    return atomic_load(&model.started) && !atomic_load(&model.stopping);
}
int model_quick_wechat(uint64_t owner_epoch)
{
    if (!model_accepting() || !xiaotai_mutex_lock(&model.lock,0)) return -EAGAIN;
    const AppUiSnapshot *v=&model.shared.details;
    AppUiRequest q={.action=APP_UI_ACT_CONTACTS_REFRESH,.contact_owner_epoch=owner_epoch};
    int64_t now=xiaotai_time_us()/1000;
    int result;
    if (!v->live.online || !v->bound) result=-ENETDOWN;
    else if (owner_epoch!=v->contact_owner_epoch) result=-ESTALE;
    else if (v->session!=APP_UI_IDLE || v->incoming || now<model.quick_after_ms) result=-EBUSY;
    else result=model.wx_loaded?-ENOENT:-ENODATA;
    if (result==-ENOENT) {
        for (int i=0;i<v->contact_count;++i) if (v->contacts[i].wechat) {
            if (!v->contacts[i].id[0] || strlen(v->contacts[i].id)>=sizeof(q.text)) {
                result=-EINVAL;
                break;
            }
            q.action=APP_UI_ACT_WXCALL;
            q.index=v->contacts[i].index;
            q.video=1;
            COPY(q.text,v->contacts[i].id);
            result=0;
            break;
        }
    }
    /* Reserve the guard before releasing the snapshot. Never hold the
     * snapshot lock when entering the framework. Undo a failed enqueue. */
    bool post=!result || result==-ENODATA;
    int64_t until=now+1500;
    if (post) model.quick_after_ms=until;
    xiaotai_mutex_unlock(&model.lock);
    if (post && intents_quick(&q)) {
        if (xiaotai_mutex_lock(&model.lock,XIAOTAI_WAIT_FOREVER)) {
            if (model.quick_owner==owner_epoch && model.quick_after_ms==until)
                model.quick_after_ms=0;
            xiaotai_mutex_unlock(&model.lock);
        }
        return -EAGAIN;
    }
    return result;
}
void xt_terminal_network(uint32_t generation,const char *fingerprint)
{
    if (!atomic_load(&model.started)) return;
    Network n={.generation=generation,.ready=generation && fingerprint && strlen(fingerprint)==17};
    if (n.ready) COPY(n.fingerprint,fingerprint);
    xiaotai_queue_overwrite(&model.network,&n);
}
static void network(const Network *n)
{
    Access *a=&terminal.auth;
    bool changed=a->available && (!n->ready || model.last_address!=n->generation ||
                                   strcmp(n->fingerprint,a->fingerprint));
    model.last_address=n->ready?n->generation:0;
    a->available=n->ready;
    if (changed) access_reset(false,"网络已断开");
    if (n->ready) {
        COPY(a->fingerprint,n->fingerprint);
        a->retry=0;
    } else if (!a->reset) {
        terminal.view.phase=APP_UI_OFFLINE;
        notice("请连接 WiFi",NULL);
    }
}
void model_set_output(int percent,bool muted)
{
    if (percent<0 || percent>100) return;
    terminal.view.live.volume_percent=percent;
    terminal.output_muted=muted;
    xt_stream_volume(muted?0:percent);
    preferences_change();
}
void model_dispatch(const AppUiRequest *q)
{
    Terminal *t=&terminal;
    switch (q->action) {
    case APP_UI_ACT_WIFI_SCAN: case APP_UI_ACT_WIFI_CONNECT:
    case APP_UI_ACT_WIFI_SAVED: case APP_UI_ACT_WIFI_FORGET:
        provisioning_dispatch(q);
        break;
    case APP_UI_ACT_VOLUME:
        model_set_output(q->value,false);
        break;
    case APP_UI_ACT_BRIGHTNESS:
        if (q->value<5 || q->value>100) break;
        t->view.settings.brightness_percent=q->value;
        preferences_change();
        break;
    case APP_UI_ACT_EXPRESSION_SELECT:
        if (!q->text[0] || strlen(q->text)>=sizeof(t->view.expression_key) || q->value<0 || q->value>1) break;
        COPY(t->view.expression_key,q->text);
        t->view.expression_variant=q->value;
        preferences_change();
        break;
    case APP_UI_ACT_BIND_CONFIRM: case APP_UI_ACT_BIND_DECLINE:
        access_decision(q);
        break;
    case APP_UI_ACT_RECONNECT:
        t->auth.bind_blocked=false;
        access_reset(false,NULL);
        break;
    case APP_UI_ACT_CONTACTS_REFRESH: contacts_refresh(); break;
    case APP_UI_ACT_ROOM_CREATE: case APP_UI_ACT_ROOM_LEAVE: case APP_UI_ACT_ROOM_SWITCH:
    case APP_UI_ACT_ROOM_JOIN: case APP_UI_ACT_ROOM_REFRESH: case APP_UI_ACT_PTT_START:
    case APP_UI_ACT_PTT_STOP:
        room_action(q);
        break;
    default:
        if (q->action>=APP_UI_ACT_VISION) monitor_command(q);
        else session_action(q);
        break;
    }
    mark();
}
static void tick(void *ctx)
{
    (void)ctx;
    Terminal *t=&terminal;
    t->now=xiaotai_time_us()/1000;
    if (atomic_load(&model.stopping) && !t->auth.stopping) {
        t->auth.stopping=true;
        access_reset(false,NULL);
    }
    Network n;
    if (!t->auth.stopping && xiaotai_queue_receive(&model.network,&n,0)) network(&n);
    XtCloudEvent response;
    XtLinkEvent event;
    for (int i=0;i<5 && xt_cloud_next(&response);++i) handle_cloud(&response);
    for (int i=0;i<6 && xt_link_next(&event);++i) handle_link(&event);
    intents_poll();
    session_tick();
    access_tick();
    room_tick();
    if (t->permission_binding!=xiaotai_identity_generation()) preferences_revoke_consent();
    monitor_tick();
    preferences_tick();
    model_publish();
    if (t->auth.stopping && !t->auth.reset && !t->auth.storage &&
        !monitor_busy() && xiaotai_lease_idle() && !t->session.generation && xt_stream_phase()==XT_STREAM_IDLE) {
        atomic_store(&model.idle,true);
        return;
    }
    if (xiaotai_timer_start(10,tick,NULL,&t->timer)) {
        notice("调度异常","无法继续处理任务");
        model_publish();
        atomic_store(&model.stopping,true);
        (void)xiaotai_run(tick,NULL);
    }
}
static int initialize(void)
{
    xiaotai_identity_config_t identity={.layout=XIAOTAI_IDENTITY_LAYOUT_RECORD,.space="identity",
        .fingerprint=XIAOTAI_FINGERPRINT_UPPER_COLON};
    int rc=intents_register();
    if (!rc) rc=xiaotai_identity_configure(&identity);
    if (!rc) rc=xiaotai_engine_identity_init();
    if (!rc) rc=preferences_init();
    if (!rc) rc=monitor_init();
    if (rc) return rc;
    terminal.view.phase=APP_UI_OFFLINE;
    terminal.view.bound=xiaotai_identity_state()==XIAOTAI_IDENTITY_VALID;
    terminal.view.contact_owner_epoch=serial();
    notice("请连接 WiFi",NULL);
    model_publish();
    return 0;
}
static void start(void)
{
    atomic_store(&model.started,true);
    tick(NULL);
}
const xiaotai_module_t *xt_terminal_module(void)
{
    static const xiaotai_priority_t priorities[]={{"call",100},{"wechat",100},{"ai",70},{"ai-camera",70},
        {"room",50},{"view",20},{"listen",5},{"vision",5},{0}};
    static const xiaotai_module_t module={.name="terminal",.init=initialize,.start=start,.activities=priorities};
    return &module;
}
int xt_terminal_prepare(const XtTerminalConfig *config)
{
    if (!config || atomic_load(&model.started)) return -EINVAL;
    memset(&terminal,0,sizeof(terminal));
    model.quick_after_ms=0;
    model.quick_owner=0;
    terminal.config=*config;
    if (!terminal.config.ring_timeout_ms) terminal.config.ring_timeout_ms=30000;
    if (!terminal.config.answer_timeout_ms) terminal.config.answer_timeout_ms=30000;
    terminal.sequence=1;
    model.last_address=0;
    atomic_store(&model.stopping,false);
    atomic_store(&model.idle,false);
    int rc=xiaotai_mutex_init(&model.lock);
    if (rc) return rc;
    rc=xiaotai_queue_init(&model.network,1,sizeof(Network),XIAOTAI_MEM_BULK);
    if (!rc) return 0;
    xiaotai_mutex_deinit(&model.lock);
    return rc;
}
void xt_terminal_request_stop(void) { atomic_store(&model.stopping,true); }
bool xt_terminal_idle(void) { return atomic_load(&model.idle); }
void xt_terminal_release(void)
{
    atomic_store(&model.started,false);
    monitor_release();
    preferences_release();
    (void)xiaotai_storage_flush(3000);
    xiaotai_identity_reset();
    xiaotai_queue_deinit(&model.network);
    intents_release();
    xiaotai_mutex_deinit(&model.lock);
    xiaotai_identity_wipe(&model.shared,sizeof(model.shared));
    xiaotai_identity_wipe(&model.alarm,sizeof(model.alarm));
    xiaotai_identity_wipe(&terminal,sizeof(terminal));
}
