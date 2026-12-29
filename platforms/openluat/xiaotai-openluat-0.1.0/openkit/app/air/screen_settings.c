/* Presentation preferences have their own record. Never rewrite the
 * HM audio slots, the account, camera consent or recording state. */
#include "screen_settings.h"
#include "air_port.h"
#include "liot_nv.h"
#include "liot_os.h"
#include "tirtc_runtime.h"
#include "tirtc_calls.h"
#include "tirtc_ai.h"
#include "tirtc_remote.h"
#include "tirtc_group.h"
#include "recorder/recorder.h"

#define PREF_FILE "air_display_v1.dat"
enum { SAVE_DELAY = 1200, RETRY_DELAY = 15000, FACE_COUNT = 23 };
typedef struct {
    uint8_t face, minutes;
} settings_t;
static settings_t selected = {0,5};
static uint32_t dirty_at, revision;
static bool dirty, failed;

static bool interval_ok(int32_t n)
{
    return n == 0 || n == 1 || n == 5 || n == 10 || n == 30;
}
static bool decode(const uint8_t r[8], settings_t *value)
{
    if (memcmp(r,"XTD\1",4) || r[4]>=FACE_COUNT || !interval_ok(r[5]) ||
        (r[6]^r[4])!=255 || (r[7]^r[5])!=255) return false;
    value->face=r[4];
    value->minutes=r[5];
    return true;
}
void air_screen_load(void)
{
    uint8_t raw[9];
    settings_t value={0,5};
    int n=liot_nvm_fread(PREF_FILE,raw,1,sizeof(raw));
    if (n==8) (void)decode(raw,&value);
    selected=value;
    dirty=failed=false;
    revision=0;
}
void air_screen_restore(tirtc_ui_state_t *out)
{
    if(!out)return;
    out->sleep_minutes=selected.minutes;
    out->expression_index=selected.face;
}
int air_screen_change(const tirtc_ui_action_t *a)
{
    if(!a)return -1;
    bool face=a->type==TIRTC_ACTION_SET_IDLE_EXPRESSION;
    if (face ? a->index>=FACE_COUNT :
        (a->type!=TIRTC_ACTION_SET_SLEEP_MINUTES || !interval_ok(a->value))) return -1;
    liot_rtos_enter_critical();
    uint8_t *dst=face?&selected.face:&selected.minutes;
    uint8_t value=face?a->index:(uint8_t)a->value;
    if (*dst!=value) {
        *dst=value;
        revision++;
        dirty=true;
        dirty_at=liot_rtos_get_running_time();
    }
    liot_rtos_exit_critical();
    return 0;
}

static bool in_use(void)
{
    if(tirtc_ai_has_session() || tirtc_calls_has_session() ||
       tirtc_remote_has_session() || tirtc_group_is_active())return true;
    rec_view_t current;
    rec_view(&current);
    return current.state!=REC_IDLE;
}
void air_screen_poll(uint32_t now)
{
    liot_rtos_enter_critical();
    bool save=dirty && (int32_t)(now-dirty_at)>=(failed?RETRY_DELAY:SAVE_DELAY);
    settings_t value=selected;
    uint32_t rev=revision;
    liot_rtos_exit_critical();
    if(!save || in_use())return;
    const uint8_t raw[8]={'X','T','D',1,value.face,value.minutes,
                          (uint8_t)~value.face,(uint8_t)~value.minutes};
    uint8_t check[9];
    /* The Air NVM adapter writes -> syncs -> closes -> renames a private
     * staging file. A racing UI change is left dirty for the next poll. */
    bool ok=liot_nvm_fwrite(PREF_FILE,raw,1,sizeof(raw))==8 &&
            liot_nvm_fread(PREF_FILE,check,1,sizeof(check))==8 &&
            !memcmp(check,raw,sizeof(raw));
    liot_rtos_enter_critical();
    bool notify=false;
    if (rev==revision) {
        notify=!ok && !failed;
        dirty=failed=!ok;
        dirty_at=now;
    }
    liot_rtos_exit_critical();
    if (notify) (void)tirtc_ui_notify("设置保存失败，稍后重试");
    xt->report("live.screen.save",ok?0:-1);
}
