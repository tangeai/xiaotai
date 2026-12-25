// SPDX-License-Identifier: MIT
/* Typed requests can carry a long contact id or a private credential. Keep
 * them outside the framework's small public arguments. An intent transfers
 * a single-use slot token, never an address or the password itself. */
#include "internal.h"

enum { SLOT_COUNT=24, ORDINARY=20, SLOT_MASK=31, BUSY=-1 };
typedef struct {
    atomic_int token;
    unsigned release;
    uint32_t binding;
    bool quick;
    UiStamp ui;
    AppUiRequest request;
} RequestSlot;
typedef struct { AppUiAction action; const char *name; bool urgent; } Descriptor;
static Descriptor catalog[]={
#define XT_ACTION(tag, name, urgent) {APP_UI_ACT_##tag,name,urgent},
    XT_FOR_EACH_ACTION(XT_ACTION)
#undef XT_ACTION
};
_Static_assert(sizeof(catalog)/sizeof(catalog[0])==APP_UI_ACTION_COUNT,"missing intent");
_Static_assert(APP_UI_ACTION_COUNT<=64 && SLOT_COUNT<=SLOT_MASK+1,"intent ticket format");
static RequestSlot slots[SLOT_COUNT];
static atomic_uint sequence,release;
static atomic_bool stop_talk;
static atomic_int visible;

static void discard(RequestSlot *s)
{
    xiaotai_identity_wipe(&s->request,sizeof(s->request));
    atomic_store(&s->token,0);
}
static xiaotai_err_t prepare(const xiaotai_args_t *args,xiaotai_intent_stamp_t *stamp,void *ctx)
{
    const Descriptor *d=ctx;
    int token=args->value;
    unsigned i=(unsigned)token&SLOT_MASK;
    if (token<=0 || i>=SLOT_COUNT || (((unsigned)token>>5)&63)!=d->action ||
        atomic_load(&slots[i].token)!=token) return XIAOTAI_ERR_INVALID_ARG;
    stamp->scope=i;
    stamp->revision=(uint32_t)token;
    return XIAOTAI_OK;
}
void intents_poll(void)
{
    int page=atomic_exchange(&visible,-1);
    if (page>=0) room_visible(page!=0);
    if (atomic_exchange(&stop_talk,false)) room_stop_speaking();
}
static void dispatch(const xiaotai_args_t *args,const xiaotai_intent_stamp_t *stamp,void *ctx)
{
    (void)args;
    const Descriptor *d=ctx;
    RequestSlot *s=&slots[stamp->scope];
    int token=(int)stamp->revision;
    if (!atomic_compare_exchange_strong(&s->token,&token,BUSY)) return;
    bool opt_in=s->request.value && (d->action==APP_UI_ACT_SOUND || d->action==APP_UI_ACT_SPEECH ||
                                     d->action==APP_UI_ACT_WAKEWORD);
    if (model_accepting() && d->action==s->request.action &&
        (!opt_in || s->binding==xiaotai_identity_generation())) {
        terminal.now=xiaotai_time_us()/1000;
        intents_poll();
        if (s->ui.action) {
            if (d->action!=APP_UI_ACT_PTT_START || s->release==atomic_load(&release))
                ui_dispatch(&s->request,&s->ui);
        } else if (s->quick) {
            /* A ring, link reset or another start can race the UI snapshot. */
            if (terminal.view.online && terminal.view.bound && !terminal.auth.reset &&
                s->binding==xiaotai_identity_generation() &&
                s->request.contact_owner_epoch==terminal.view.contact_owner_epoch &&
                !terminal.count && !terminal.next.kind && !terminal.session.generation) {
                if (d->action==APP_UI_ACT_CONTACTS_REFRESH) contacts_refresh_wechat();
                else if (d->action==APP_UI_ACT_WXCALL) model_dispatch(&s->request);
            }
        } else if (d->action!=APP_UI_ACT_PTT_STOP && d->action!=APP_UI_ACT_ROOM_PAGE &&
            (d->action!=APP_UI_ACT_PTT_START || s->release==atomic_load(&release)))
            model_dispatch(&s->request);
    }
    discard(s);
}
int intents_register(void)
{
    static const xiaotai_intent_prepared_t handler={.prepare=prepare,.dispatch=dispatch};
    atomic_store(&visible,-1);
    atomic_store(&stop_talk,false);
    for (size_t i=0;i<APP_UI_ACTION_COUNT;i++) {
        int rc=xiaotai_intent_handle_prepared(catalog[i].name,&handler,&catalog[i],XIAOTAI_INTENT_LOCAL);
        if (rc) return rc;
    }
    return 0;
}
static int submit(const AppUiRequest *q,bool quick,UiStamp ui)
{
    if (!q || (unsigned)q->action>=APP_UI_ACTION_COUNT || !memchr(q->text,0,sizeof(q->text)) ||
        !memchr(q->secret,0,sizeof(q->secret)) || !memchr(q->expected_room_code,0,sizeof(q->expected_room_code)) ||
        !memchr(q->action_scope.session_id,0,sizeof(q->action_scope.session_id))) return -EINVAL;
    if (!model_accepting()) return -EAGAIN;
    Descriptor *d=&catalog[q->action];
    bool coalesce=!ui.action && (d->action==APP_UI_ACT_PTT_STOP || d->action==APP_UI_ACT_ROOM_PAGE);
    /* A physical key release cannot be lost to a full queue. Also invalidate
     * all starts already waiting for their turn on the same owner. */
    if (!ui.action && d->action==APP_UI_ACT_PTT_STOP) {
        atomic_fetch_add(&release,1);
        atomic_store(&stop_talk,true);
    } else if (d->action==APP_UI_ACT_ROOM_PAGE) atomic_store(&visible,!!q->value);
    unsigned stop=atomic_load(&release);
    for (unsigned i=0;i<(d->urgent?SLOT_COUNT:ORDINARY);i++) {
        int empty=0;
        RequestSlot *s=&slots[i];
        if (!atomic_compare_exchange_strong(&s->token,&empty,BUSY)) continue;
        s->request=*q;
        s->quick=quick;
        s->ui=ui;
        s->release=stop;
        s->binding=xiaotai_identity_generation();
        unsigned serial=(atomic_fetch_add(&sequence,1)%0xfffffu)+1;
        int token=(int)((serial<<11)|((unsigned)d->action<<5)|i);
        atomic_store(&s->token,token);
        if (!xiaotai_intent_post(d->name,&(xiaotai_args_t){.value=token})) return 0;
        discard(s);
        break;
    }
    return coalesce?0:-EAGAIN;
}
int xiaotai_ui_companion_post(const AppUiRequest *q)
{
    if (!q) return -EINVAL;
    switch (q->action) {
    case APP_UI_ACT_QUICK_WECHAT: return model_quick_wechat(q->contact_owner_epoch);
    case APP_UI_ACT_EXIT: xt_terminal_request_stop(); return 0;
    case APP_UI_ACT_SOUND:
        if (q->value && !terminal.config.sound_monitor) return -ENOTSUP;
        break;
    case APP_UI_ACT_WAKEWORD:
        if ((unsigned)q->value>3) return -EINVAL;
        if (q->value && !terminal.config.wakeword) return -ENOTSUP;
        break;
    case APP_UI_ACT_COOLDOWN:
        if (q->value!=30 && q->value!=60 && q->value!=120) return -EINVAL;
        break;
    case APP_UI_ACT_ALARM_ARM:
        if (!q->text[0]) return -EINVAL;
        break;
    case APP_UI_ACT_WIFI_SCAN:
        if (!terminal.config.wifi) return -ENODEV;
        break;
    case APP_UI_ACT_WIFI_CONNECT: case APP_UI_ACT_WIFI_SAVED: case APP_UI_ACT_WIFI_FORGET:
        if (!terminal.config.wifi) return -ENODEV;
        if (!q->text[0] || strnlen(q->text,sizeof(q->text))>APP_WIFI_SSID_BYTES ||
            (unsigned)q->index>=APP_WIFI_UNSUPPORTED) return -EINVAL;
        break;
    default: break;
    }
    return submit(q,false,(UiStamp){0});
}
int intents_versioned(const AppUiRequest *q,UiStamp stamp)
{
    return submit(q,false,stamp);
}
int intents_quick(const AppUiRequest *q)
{
    return submit(q,true,(UiStamp){0});
}
void intents_release(void)
{
    /* The framework and all input sources have stopped. */
    for (size_t i=0;i<SLOT_COUNT;i++) discard(&slots[i]);
    provisioning_reset();
}
