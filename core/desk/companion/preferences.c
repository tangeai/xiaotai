// SPDX-License-Identifier: MIT
#include "internal.h"
#include "xiaotai/preferences.h"
#include "xiaotai/port/sys.h"

#define VALUE(id,lo,hi) {.setting=id,.space="terminal",.key=id,.storage=XIAOTAI_PREFERENCE_INT, \
    .int_type=XIAOTAI_KV_I32,.raw_min=lo,.raw_max=hi}
static const xiaotai_preference_binding_t bindings[]={
    VALUE("volume",0,100), VALUE("brightness",5,100), VALUE("variant",0,1),
    VALUE("monitor",0,1), VALUE("speech",0,1), VALUE("cooldown",30,120), VALUE("wake",0,3),
    {.setting="consent",.space="terminal",.key="consent",.storage=XIAOTAI_PREFERENCE_STRING},
    {.setting="expression",.space="terminal",.key="expression",.storage=XIAOTAI_PREFERENCE_STRING}
};
#undef VALUE
static int number(const char *key,int fallback)
{
    int32_t value=fallback;
    return xiaotai_preferences_load_int(key,fallback,&value)?fallback:(int)value;
}
/* A restored preferences file can belong to another binding, even on the
 * same device. Bind the exact opt-ins to the existing identity. Never store
 * a second copy of an id or key. A partial write fails closed on restart. */
static int consent_tag(bool monitor,bool speech,unsigned wake,char out[XIAOTAI_PREFERENCE_TEXT_MAX])
{
    _Static_assert(XIAOTAI_PREFERENCE_TEXT_MAX>2*XIAOTAI_SHA256_BYTES,"consent tag size");
    out[0]=0;
    if (!monitor && !speech && !wake) return 0;
    if (!monitor && !speech && xiaotai_identity_state()==XIAOTAI_IDENTITY_ABSENT) {
        /* Offline setup may retain the slider. No listener is allowed until
         * online, and a first binding always clears this unbound selection. */
        strcpy(out,"local");
        return 0;
    }
    xiaotai_identity_t owner={0};
    uint8_t tag[XIAOTAI_SHA256_BYTES]={0};
    char data[XIAOTAI_IDENTITY_DEVICE_ID_MAX+40];
    int rc=xiaotai_identity_get(&owner);
    if (!rc) {
        int n=snprintf(data,sizeof(data),"terminal-consent-v1|%d|%d|%u|%s",
                       monitor,speech,wake,owner.device_id);
        rc=n<0 || (size_t)n>=sizeof(data)?-EINVAL:
            xiaotai_hmac_sha256(owner.device_key,strlen(owner.device_key),data,(size_t)n,tag);
    }
    xiaotai_identity_wipe(&owner,sizeof(owner));
    xiaotai_identity_wipe(data,sizeof(data));
    if (!rc) {
        static const char hex[]="0123456789abcdef";
        for (unsigned i=0;i<sizeof(tag);++i) {
            out[2*i]=hex[tag[i]>>4];
            out[2*i+1]=hex[tag[i]&15];
        }
        out[2*sizeof(tag)]=0;
    }
    xiaotai_identity_wipe(tag,sizeof(tag));
    return rc;
}
static void load_consent(void)
{
    bool monitor=number("monitor",0)==1,speech=number("speech",0)==1;
    unsigned wake=(unsigned)number("wake",0);
    terminal.listen_requested=terminal.speech_enabled=false;
    terminal.wake_level=0;
    if ((!monitor && !speech && !wake) || wake>3) return;
    char saved[XIAOTAI_PREFERENCE_TEXT_MAX]={0},actual[XIAOTAI_PREFERENCE_TEXT_MAX]={0};
    if (!xiaotai_preferences_load_text("consent",saved,sizeof(saved)) &&
        !consent_tag(monitor,speech,wake,actual) && !strcmp(actual,saved)) {
        terminal.listen_requested=terminal.config.sound_monitor && monitor;
        terminal.speech_enabled=terminal.config.sound_monitor && speech;
        terminal.wake_level=terminal.config.wakeword?wake:0;
    }
    xiaotai_identity_wipe(saved,sizeof(saved));
    xiaotai_identity_wipe(actual,sizeof(actual));
}
void preferences_revoke_consent(void)
{
    terminal.permission_binding=xiaotai_identity_generation();
    if (!terminal.listen_requested && !terminal.speech_enabled && !terminal.wake_level) return;
    terminal.listen_requested=terminal.speech_enabled=false;
    terminal.wake_level=0;
    preferences_change();
}
int preferences_init(void)
{
    const xiaotai_preferences_config_t cfg={.bindings=bindings,
        .binding_count=sizeof(bindings)/sizeof(bindings[0]),.write_delay_ms=-1};
    int rc=xiaotai_preferences_configure(&cfg);
    if (rc) return rc;
    AppUiSnapshot *v=&terminal.view;
    v->live.volume_percent=number("volume",65);
    v->settings.brightness_percent=number("brightness",80);
    v->expression_variant=number("variant",0);
    terminal.permission_binding=xiaotai_identity_generation();
    load_consent();
    int cooldown=number("cooldown",60);
    terminal.cooldown=cooldown==30 || cooldown==120 ? (unsigned)cooldown:60;
    if (xiaotai_preferences_load_text("expression",v->expression_key,sizeof(v->expression_key)))
        COPY(v->expression_key,"neutral");
    xt_stream_volume(v->live.volume_percent);
    return 0;
}
void preferences_change(void)
{
    terminal.preferences_dirty=true;
    terminal.save_after=terminal.now+1000;
    mark();
}
void preferences_tick(void)
{
    Terminal *t=&terminal;
    /* A passive listener can hold a lease indefinitely. Its own revocation
     * must still be persisted. Defer all stores during actual sessions. */
    if (!t->preferences_dirty || t->count || t->next.kind || t->session.generation ||
        (!t->auth.stopping && t->now<t->save_after)) return;
    const AppUiSnapshot *v=&t->view;
    char tag[XIAOTAI_PREFERENCE_TEXT_MAX];
    int rc=consent_tag(t->listen_requested,t->speech_enabled,t->wake_level,tag);
    if (!rc) rc=xiaotai_preferences_store_int("volume",v->live.volume_percent);
    if (!rc) rc=xiaotai_preferences_store_int("brightness",v->settings.brightness_percent);
    if (!rc) rc=xiaotai_preferences_store_int("variant",v->expression_variant);
    if (!rc) rc=xiaotai_preferences_store_int("monitor",t->listen_requested);
    if (!rc) rc=xiaotai_preferences_store_int("speech",t->speech_enabled);
    if (!rc) rc=xiaotai_preferences_store_int("cooldown",(int)t->cooldown);
    if (!rc) rc=xiaotai_preferences_store_int("wake",(int)t->wake_level);
    if (!rc) rc=xiaotai_preferences_store_text("expression",v->expression_key);
    if (!rc) rc=xiaotai_preferences_store_text("consent",tag);
    xiaotai_identity_wipe(tag,sizeof(tag));
    if (rc) {
        notice(NULL,"设置暂未保存");
        t->save_after=t->now+4000;
    } else t->preferences_dirty=false;
}
void preferences_release(void)
{
    (void)xiaotai_preferences_flush(3000);
    xiaotai_preferences_reset();
}
