// SPDX-License-Identifier: MIT
/* Exercise real LVGL input, render, page switching and the public intent API.
 * No framebuffer, identity store, network access or cloud credentials. */
#include "render_context.h"
#include "companion_ui.h"
#include "xiaotai/ui_contract.h"
#include "panel_state.h"
#include "ui_fonts.h"
#include "lvgl.h"
#include "ui_caption.h"
#include "ui_expression.h"
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static unsigned long long now;

/* Pin the calendar in this replay only, independent of machine time zone.
 * Gesture timers continue to advance through the synthetic monotonic clock. */
time_t __wrap_time(time_t *out)
{
    const time_t stamp = (time_t)1739369297 + (time_t)(now / 1000);
    if (out) *out = stamp;
    return stamp;
}
struct tm *__wrap_localtime_r(const time_t *stamp, struct tm *out)
{
    return gmtime_r(stamp, out);
}
static uint32_t screen[720][720];
static int x,y,press;
static unsigned draws,actions;
static AppUiSnapshot view;
static xiaotai_ui_ota_snapshot_t ota;
xiaotai_err_t xiaotai_ui_ota_snapshot(xiaotai_ui_ota_snapshot_t *out)
{
    assert(out->size==sizeof(*out) && out->version==XIAOTAI_UI_OTA_SNAPSHOT_VERSION);
    if(!ota.generation)return XIAOTAI_ERR_NOT_SUPPORTED;
    *out=ota;
    return XIAOTAI_OK;
}
enum { RETRY_CONNECTION = 100 };
typedef struct {
    unsigned action;
    int video,index;
    uint64_t contact_owner_epoch,room_generation;
    XtActionScope action_scope;
    char text[32],secret[8];
} Observed;
static Observed last;
static AppWakewordSnapshot voice = {.error = -ENOTSUP};
static unsigned voice_actions;
static uint64_t fresh_room;
static unsigned busy_release, room_entries, room_peeks;
static bool block_talk;

int panel_peek(xiaotai_ui_snapshot_t *snapshot)
{
    ++room_peeks;
    *snapshot=view.live;
    if (fresh_room) snapshot->room.generation=fresh_room;
    if (block_talk) snapshot->actions &= ~(UINT64_C(1)<<XIAOTAI_UI_ROOM_TALK);
    return 0;
}

uint64_t __wrap_ui_platform_millis(void) { return now; }

static int present(void *ctx, const xiaotai_ui_surface_rect_t *area,
                   const xiaotai_ui_surface_buffer_t *src)
{
    int left=area->x, top=area->y, w=area->width, h=area->height;
    assert(ctx == screen && w>0 && h>0 && left+w<=720 && top+h<=720);
    assert(src->pixel_format==XIAOTAI_UI_SURFACE_PIXEL_XRGB8888 &&
           src->width==w && src->height==h && src->stride_bytes==4u*w &&
           src->size_bytes==4u*w*h);
    for (int i=0;i<h;i++)
        memcpy(&screen[top+i][left],(const uint32_t *)src->pixels+i*w,(size_t)w*sizeof(uint32_t));
    ++draws;
    return 0;
}

static xiaotai_err_t poll_input(xiaotai_live_input_t *sample)
{
    *sample=(xiaotai_live_input_t){.x=x,.y=y,.down=press};
    return XIAOTAI_OK;
}

static int start_panel(void)
{
    const xiaotai_live_display_t input={.poll=poll_input};
    xiaotai_ui_surface_t surface={.version=XIAOTAI_UI_SURFACE_VERSION,.size=sizeof(surface),
        .width=720,.height=720,.strip_rows=40,.mode=XIAOTAI_UI_SURFACE_PARTIAL,
        .pixel_format=XIAOTAI_UI_SURFACE_PIXEL_XRGB8888,.flags=XIAOTAI_UI_SURFACE_HAS_TOUCH,
        .ops.present=present,.ctx=screen};
    return app_ui_start(&surface,&input);
}

xiaotai_err_t panel_contact_meta(uint64_t gen,uint16_t row,AppUiContactMeta *out)
{
    assert(gen==601 && row<2);
    *out=(AppUiContactMeta){.index=row?4:2,.wechat=row>0,.online=1,.token=row+1u};
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_contact(uint64_t gen,uint16_t index,xiaotai_ui_contact_t *out)
{
    assert(gen==601 && index==2);
    *out=(xiaotai_ui_contact_t){.name="客厅",.online_known=1,.online=1};
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_wechat_contact(uint64_t gen,uint16_t index,xiaotai_ui_wechat_contact_t *out)
{
    assert(gen==601 && index==4);
    *out=(xiaotai_ui_wechat_contact_t){.name="妈妈",.video_capable=1,.reserved={XIAOTAI_UI_CALL_VIDEO_RECVONLY}};
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_room_member(uint64_t rev,uint16_t index,xiaotai_ui_room_member_t *out)
{
    (void)rev; (void)index; (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}
xiaotai_err_t panel_room_member_meta(uint64_t rev,uint16_t index,AppUiMemberMeta *out)
{
    (void)rev; (void)index; (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}
int panel_recognition_result(uint64_t revision, unsigned index, AppRecognitionResult *out)
{
    (void)revision; (void)index; (void)out;
    return -ENOENT;
}
int panel_companion_read(const AppUiRead *q)
{
    if (q->video) return -EAGAIN;
    if (q->state) *q->state=view;
    if (q->alarm) *q->alarm=(AppVisionAlarmSnapshot){0};
    if (q->wake) *q->wake=voice;
    if (q->vision) *q->vision=(VisionMonitorSnapshot){0};
    if (q->recognition) *q->recognition=(AppRecognitionSnapshot){0};
    if (q->network) *q->network=(AppNetworkSnapshot){.has_ip=1,.current_ssid="Lab"};
    return 0;
}
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *q)
{
    assert(q && q->version==XIAOTAI_UI_CONTRACT_VERSION && q->size==sizeof(*q));
    last=(Observed){.action=q->action};
    switch (q->action) {
    case XIAOTAI_UI_AI_START:
        assert(!q->generation);
        break;
    case XIAOTAI_UI_BIND_CONFIRM: case XIAOTAI_UI_BIND_CANCEL:
        assert(q->generation==421);
        last.action_scope.ticket_generation=view.binding_ticket;
        break;
    case XIAOTAI_UI_ANSWER: case XIAOTAI_UI_REJECT: case XIAOTAI_UI_HANGUP:
        assert(q->generation==view.live.call.generation);
        last.action_scope.ticket_generation=q->generation;
        break;
    case XIAOTAI_UI_CONTACTS_REFRESH:
        assert(!q->generation);
        break;
    case XIAOTAI_UI_WECHAT_AUDIO_DIAL:
    case XIAOTAI_UI_WECHAT_VIDEO_DIAL:
        assert(q->generation==601 && q->value==4);
        last.video=q->action==XIAOTAI_UI_WECHAT_VIDEO_DIAL;
        last.index=q->value;
        last.contact_owner_epoch=view.contact_owner_epoch;
        strcpy(last.text,"wx-id");
        break;
    case XIAOTAI_UI_ROOM_JOIN_ASSIGNED:
        assert(!q->generation && !q->value && !q->muted);
        break;
    case XIAOTAI_UI_ROOM_TALK:
    case XIAOTAI_UI_ROOM_LISTEN:
    case XIAOTAI_UI_ROOM_DISCONNECT:
        last.room_generation=q->generation;
        if (q->action==XIAOTAI_UI_ROOM_LISTEN && busy_release) {
            --busy_release;
            return XIAOTAI_ERR_BUSY;
        }
        break;
    case XIAOTAI_UI_CALL_CAMERA_TOGGLE:
        assert(q->generation==view.live.call.generation);
        break;
    case XIAOTAI_UI_OTA_CONFIRM_INSTALL:
        assert(q->generation==ota.generation);
        break;
    case XIAOTAI_UI_ROOM_CREATE_PROTECTED:
    case XIAOTAI_UI_ROOM_CREATE_OPEN:
    case XIAOTAI_UI_ROOM_JOIN_INVITE:
        assert(!q->generation && !q->muted && !q->value);
        last.room_generation=view.room.action_generation;
        strcpy(last.text,q->invite.code);
        strcpy(last.secret,q->invite.password);
        break;
    case XIAOTAI_UI_DIAL:
        assert(q->generation==601 && q->value==2);
        last.index=q->value;
        last.contact_owner_epoch=view.contact_owner_epoch;
        strcpy(last.text,"device");
        break;
    default: assert(0);
    }
    ++actions;
    return XIAOTAI_OK;
}
int panel_network_known(const char *s,AppWifiSecurity w) { (void)s; (void)w; return 0; }
int panel_decide_other_ring(const XtActionScope *shown,bool answer)
{
    last=(Observed){.action=answer?XIAOTAI_UI_ANSWER:XIAOTAI_UI_REJECT,.action_scope=*shown};
    ++actions;
    return 0;
}
int panel_reconnect(void)
{
    last=(Observed){.action=RETRY_CONNECTION};
    ++actions;
    return 0;
}
int panel_replay_result(uint64_t revision,uint16_t row)
{ (void)revision; (void)row; ++actions; return 0; }
int panel_monitor(AppMonitorControl control,int value)
{
    if (control==UI_MONITOR_WAKEWORD) {
        assert(voice.error != -ENOTSUP && (unsigned)value < 4);
        ++voice_actions;
        voice.requested = value != 0;
        voice.sensitivity = value;
    } else if (control!=UI_MONITOR_RECOGNITION_PAGE) ++actions;
    return 0;
}
int panel_interrupt(const XtActionScope *scope) { (void)scope; ++actions; return 0; }
int panel_ai_camera(const XtActionScope *scope,bool active)
{ (void)scope; (void)active; ++actions; return 0; }
int panel_expression(const char *key,int variant) { (void)key; (void)variant; ++actions; return 0; }
int panel_room_page(bool visible) { if (visible) ++room_entries; return 0; }
int panel_release_ptt(void) { ++actions; return 0; }
int panel_change_assignment(uint64_t gen,const char *code,const xiaotai_ui_room_invite_t *invite)
{ (void)gen; (void)code; (void)invite; ++actions; return 0; }
int panel_provision(AppWifiOperation op,const char *ssid,AppWifiSecurity sec,bool option,const char *key,uint64_t shown)
{ (void)shown; (void)op; (void)ssid; (void)sec; (void)option; (void)key; ++actions; return 0; }
int panel_arm_alarm(int row,uint64_t epoch,uint64_t generation)
{ (void)row; (void)epoch; (void)generation; ++actions; return 0; }
static void pump(int steps)
{
    for (int i=0;i<steps;++i) {
        now+=20;
        assert(app_ui_tick()<=100);
    }
}
static void capture(const char *name)
{
    pump(18);
    assert(draws);
    unsigned different=0;
    for (int row=0;row<720;row++)
        for (int col=0;col<720;col++)
            different+=screen[row][col]!=screen[0][0];
    assert(different>1200);
    FILE *file=fopen(name,"wb");
    assert(file && fwrite(screen,sizeof(screen),1,file)==1 && !fclose(file));
}
static void navigate(int a,int b)
{
    x=a; y=b;
    press=1; pump(5);
    press=0; pump(10);
}
static void connected_room(uint64_t generation)
{
    view.room.phase=APP_UI_ROOM_CONNECTED;
    view.room.connected=view.connected=1;
    view.session=APP_UI_ROOM;
    view.room.action_generation=view.live.room.generation=generation;
    view.action_scope=(XtActionScope){.kind=APP_UI_ROOM,.generation=generation};
    view.live.room.state=XIAOTAI_UI_SESSION_ACTIVE;
    view.live.actions = (UINT64_C(1) << XIAOTAI_UI_ROOM_TALK) |
                        (UINT64_C(1) << XIAOTAI_UI_ROOM_LISTEN) |
                        (UINT64_C(1) << XIAOTAI_UI_ROOM_DISCONNECT);
    ++view.room.revision;
    ++view.live.revision;
    pump(18);
}

static void check_connect_button(bool disabled)
{
    lv_obj_t *screen_obj=lv_screen_active();
    uint32_t count=lv_obj_get_child_count_by_type(screen_obj,&lv_button_class);
    for (uint32_t i=0;i<count;++i) {
        lv_obj_t *button=lv_obj_get_child_by_type(screen_obj,i,&lv_button_class);
        lv_obj_t *label=lv_obj_get_child_by_type(button,0,&lv_label_class);
        if (!label || strcmp(lv_label_get_text(label),"连接房间")) continue;
        assert(lv_obj_is_visible(button) && lv_obj_has_state(button,LV_STATE_DISABLED)==disabled);
        return;
    }
    assert(0 && "missing reconnect button");
}

static void room_reconnect(void)
{
    view.room.known=view.room.foreground=view.room.assigned=1;
    strcpy(view.room.code,"123456");
    strcpy(view.live.room_code,view.room.code);
    connected_room(96);
    navigate(650,660);
    navigate(180,330);
    unsigned before=actions;
    navigate(60,40);
    assert(actions==before+1 && last.action==XIAOTAI_UI_ROOM_DISCONNECT && last.room_generation==96);

    /* The owner releases media but retains the assignment. A page entry
     * requests refresh via panel_room_page, never a join or a leave. */
    view.session=APP_UI_IDLE;
    view.action_scope=(XtActionScope){0};
    view.room.connected=view.connected=0;
    view.room.phase=APP_UI_ROOM_ASSIGNED;
    view.live.room.state=XIAOTAI_UI_SESSION_IDLE;
    view.live.actions=(UINT64_C(1)<<XIAOTAI_UI_ROOM_JOIN) | (UINT64_C(1)<<XIAOTAI_UI_ROOM_SYNC);
    ++view.room.revision;
    ++view.live.revision;
    pump(15);
    unsigned entries=room_entries;
    navigate(180,330);
    assert(room_entries==entries+1 && actions==before+1);
    check_connect_button(true);
    unsigned peeks=room_peeks;
    navigate(362,670);
    assert(actions==before+1 && room_peeks==peeks && "disabled reconnect handled input");

    view.live.actions|=UINT64_C(1)<<XIAOTAI_UI_ROOM_JOIN_ASSIGNED;
    ++view.live.revision;
    pump(15);
    check_connect_button(false);
    fresh_room=98;
    navigate(362,670);
    assert(room_peeks>peeks && actions==before+1 && "stale assignment reconnected");
    fresh_room=0;
    navigate(362,670);
    assert(actions==before+2 && last.action==XIAOTAI_UI_ROOM_JOIN_ASSIGNED);
    connected_room(97);
}

/* Hold the same physical spot while the network owner changes the room. */
static void room_hold(void)
{
    unsigned before = actions;
    x=362; y=670;
    fresh_room=98;
    press=1; pump(5);
    press=0; pump(5);
    assert(actions==before && "stale room opened microphone");
    fresh_room=97;
    block_talk=true;
    press=1; pump(5);
    press=0; pump(5);
    assert(actions==before && "revoked permission opened microphone");
    block_talk=false;
    press=1; pump(5);
    assert(actions==before+1 && last.action==XIAOTAI_UI_ROOM_TALK && last.room_generation==97);
    pump(22);
    assert(actions==before+1 && "holding cannot reopen the mic");
    busy_release=1;
    press=0; pump(17);
    assert(!busy_release && actions==before+2 && last.action==XIAOTAI_UI_ROOM_LISTEN && last.room_generation==97);
    press=1; pump(5);
    assert(actions==before+3 && last.action==XIAOTAI_UI_ROOM_TALK);
    fresh_room=98;
    press=0; pump(14);
    assert(actions==before+3 && "release leaked to a new room");
    fresh_room=0;
}

static void voice_settings(void)
{
    navigate(650,660);
    capture("menu.bgra");
    navigate(180,480);
    capture("settings.bgra");
    navigate(310,614);
    assert(!voice_actions);
    navigate(60,40);
    voice=(AppWakewordSnapshot){0};
    pump(14);
    navigate(180,480);
    navigate(310,614);
    assert(voice_actions==1 && voice.sensitivity==APP_WAKEWORD_SENSITIVITY_HIGH);
    navigate(410,614);
    assert(voice_actions==2 && voice.sensitivity==APP_WAKEWORD_SENSITIVITY_MEDIUM);
    navigate(510,614);
    assert(voice_actions==3 && voice.sensitivity==APP_WAKEWORD_SENSITIVITY_LOW);
    capture("wake.bgra");
    navigate(610,614);
    assert(voice_actions==4 && !voice.requested);
    navigate(60,40);
    navigate(60,40);
}
static void tap(int a,int b,unsigned expected,unsigned ticket)
{
    unsigned before=actions;
    x=a; y=b;
    press=1; pump(5);
    press=0; pump(5);
    assert(actions==before+1 && last.action==expected);
    if (ticket) assert(last.action_scope.ticket_generation==ticket);
}
static void drag(int x0,int y0,int dx,int dy,int ticks)
{
    x=x0; y=y0; press=1;
    pump(4);
    for (int i=1;i<=8;++i) {
        x=x0+dx*i/8;
        y=y0+dy*i/8;
        pump(ticks);
    }
    press=0;
    pump(16);
}
static void swipe_and_dial(void)
{
    unsigned before=actions;
    uint32_t active=screen[680][340],idle=screen[680][380];
    assert(active!=idle);
    /* Repeated positions between updates emulate stationary pointer reads. */
    for (int ticks=1;ticks<=3;++ticks) {
        drag(530,315,-370,0,ticks);
        assert(screen[680][340]==idle && screen[680][380]==active && actions==before);
        if (ticks==2) capture("clock.bgra");
        drag(160,315,370,0,ticks);
        assert(screen[680][340]==active && screen[680][380]==idle && actions==before);
    }
    drag(380,270,0,130,2);
    drag(380,315,-32,0,2);
    assert(actions==before && screen[680][340]==active);
    tap(350,310,XIAOTAI_UI_AI_START,0);
    view.live.actions=(UINT64_C(1)<<XIAOTAI_UI_WECHAT_AUDIO_DIAL) |
                      (UINT64_C(1)<<XIAOTAI_UI_WECHAT_VIDEO_DIAL);
    view.live.contacts_generation=601;
    view.contact_owner_epoch=81;
    view.contact_count=1;
    view.live.wechat_contacts_revision=view.live.contacts_generation;
    ++view.live.revision;
    pump(20);
    before=actions;
    navigate(650,560); /* sole device goes to detail even without a WeChat peer */
    navigate(500,579);
    assert(actions==before);
    navigate(55,35); navigate(55,35); navigate(55,35);
    view.contact_count=2;
    ++view.live.revision;
    pump(20);
    tap(650,560,XIAOTAI_UI_CONTACTS_REFRESH,0);
    capture("contacts.bgra");
    navigate(215,224);
    before=actions;
    navigate(500,579); /* No permitted device action. */
    assert(actions==before);
    view.live.actions|=UINT64_C(1)<<XIAOTAI_UI_DIAL;
    ++view.live.revision;
    pump(20);
    tap(500,579,XIAOTAI_UI_DIAL,0);
    assert(last.contact_owner_epoch==81 && !last.video && last.index==2 && !strcmp(last.text,"device"));
    navigate(55,35);
    navigate(215,324);
    tap(180,572,XIAOTAI_UI_WECHAT_AUDIO_DIAL,0);
    assert(last.contact_owner_epoch==81 && !last.video && last.index==4 && !strcmp(last.text,"wx-id"));
    tap(500,655,XIAOTAI_UI_WECHAT_VIDEO_DIAL,0);
    assert(last.contact_owner_epoch==81 && last.video && last.index==4 && !strcmp(last.text,"wx-id"));
    navigate(55,35);
    navigate(55,35);
    navigate(55,35);
}
static void enter_room_code(void)
{
    navigate(355,660); navigate(355,660); navigate(355,660);
    navigate(120,470); navigate(355,470); navigate(590,470);
}
static void room_forms(void)
{
    unsigned before=actions;
    navigate(340,580); /* join */
    enter_room_code();
    navigate(590,660); /* confirm room number */
    capture("join-room.bgra");
    tap(590,660,XIAOTAI_UI_ROOM_JOIN_INVITE,0);
    assert(!last.secret[0] && !strcmp(last.text,"000123") && last.room_generation==91);
    navigate(340,580);
    enter_room_code();
    navigate(590,660); /* password */
    navigate(355,660);
    navigate(590,660); /* incomplete passcode must not create an open room */
    assert(actions==before+1);
    navigate(120,470); navigate(355,470); navigate(590,470);
    tap(590,660,XIAOTAI_UI_ROOM_JOIN_INVITE,0);
    assert(!strcmp(last.text,"000123") && !strcmp(last.secret,"0123"));
}
static void captions(void)
{
    view=(AppUiSnapshot){.phase=APP_UI_ONLINE,.bound=1,.live.online=1,.session=APP_UI_AI,
        .connected=1,.ai_session_epoch=71,.live.ai_speaker=XIAOTAI_UI_SPEAKER_ASSISTANT,.live.revision=1000};
    strcpy(view.ai_text,"欸，我在呢。诶，你好呀！😊");
    assert(!start_panel());
    capture("caption.bgra");
    lv_font_glyph_dsc_t a,b;
    assert(lv_font_get_glyph_dsc(&ui_font_caption_28,&a,0x6b38,0) && !a.is_placeholder);
    assert(lv_font_get_glyph_dsc(&ui_font_caption_28,&b,0x8bf6,0) && !b.is_placeholder);
    assert(a.resolved_font==&ui_font_caption_28 && b.resolved_font==&ui_font_28);
    assert(a.box_w && a.box_h && b.box_w && b.box_h);
    lv_font_glyph_dsc_t *glyphs[] = {&a, &b};
    for (size_t i = 0; i < 2; ++i) {
        lv_font_glyph_dsc_t *g = glyphs[i];
        lv_draw_buf_t *buf = lv_draw_buf_create(g->box_w, g->box_h, LV_COLOR_FORMAT_A8, 0);
        assert(buf && buf->data);
        memset(buf->data, 0, buf->data_size);
        assert(lv_font_get_glyph_bitmap(g, buf));
        size_t ink = 0;
        for (size_t y = 0; y < g->box_h; ++y)
            for (size_t x = 0; x < g->box_w; ++x)
                ink += buf->data[y * buf->header.stride + x] != 0;
        assert(ink && ink < (size_t)g->box_w * g->box_h);
        lv_draw_buf_destroy(buf);
    }
    char text[128];
    ui_caption_format(text,sizeof(text),view.ai_text);
    assert(!strcmp(text,"欸，我在呢。诶，你好呀！[微笑]"));
    assert(!strcmp(view.ai_text,"欸，我在呢。诶，你好呀！😊"));
    ui_caption_format(text,sizeof(text),"喔～啰囧，啊！👍🏽\n🙂\ufe0f");
    assert(!strcmp(text,"喔～啰囧，啊！[赞]\n[微笑]"));
    ui_caption_format(text,sizeof(text),"a\U000323ab" "b");
    assert(!strcmp(text,"a[U+323AB]b"));
    ui_caption_format(text,5,"欸诶");
    assert(!strcmp(text,"欸"));
    ui_caption_format(text,sizeof(text),"\xe6" "a\xf0\x9f");
    assert(!strcmp(text,"…a……"));
    app_ui_stop();
    assert(!lv_display_get_default());
}

int main(void)
{
    view=(AppUiSnapshot){.phase=APP_UI_BINDING,.settings.brightness_percent=75,.live.volume_percent=50,.live.revision=1};
    strcpy(view.live.binding.code,"000000");
    view.binding_expires=(uint64_t)time(NULL)+180;
    assert(!start_panel());
    capture("bind.bgra");
    tap(160,630,RETRY_CONNECTION,0);
    view.live.binding.code[0]=0;
    view.binding_expires=0;
    view.live.binding.generation=421;
    view.binding_ticket=27;
    ++view.live.revision;
    capture("confirm.bgra");
    tap(530,630,XIAOTAI_UI_BIND_CONFIRM,27);
    tap(160,630,XIAOTAI_UI_BIND_CANCEL,27);
    /* A replacement grant cannot inherit a touch held over the previous one. */
    unsigned initial=actions;
    x=530; y=630; press=1; pump(5);
    view.binding_ticket=28; ++view.live.revision; pump(5);
    press=0; pump(5);
    assert(actions==initial);
    pump(16);
    x=530; y=630; press=1; pump(5);
    view.binding_ticket=29; ++view.live.revision; pump(19);
    press=0; pump(7);
    assert(actions==initial);
    view.binding_ticket=0;
    view.binding_saving=1; ++view.live.revision; pump(6);
    capture("saving.bgra");
    navigate(160,630);
    assert(actions==initial);
    view.binding_saving=0;
    view.bound=1; view.phase=APP_UI_CONNECTING; ++view.live.revision; pump(8);
    capture("saved.bgra");
    view.phase=APP_UI_ONLINE;
    view.bound=view.live.online=1;
    view.live.binding.code[0]=0;
    view.binding_expires=0;
    ++view.live.revision;
    capture("home.bgra");
    swipe_and_dial();
    assert(ui_expression_count()==21 && !strcmp(ui_expression_key_at(20),"confused"));
    view.settings.supported_mask=1U<<XIAOTAI_UI_SETTING_HOME_EMOTION;
    ++view.live.revision;
    navigate(650,660);
    navigate(500,330);
    unsigned preview=actions;
    navigate(340,402);
    assert(actions==preview);
    navigate(155,320);
    assert(actions==preview+1);
    ota=(xiaotai_ui_ota_snapshot_t){.generation=52,.revision=1,.stage=XIAOTAI_UI_OTA_AVAILABLE,
        .candidate_version="3.1",.current_version="3.0",.actions=UINT64_C(1)<<XIAOTAI_UI_OTA_CONFIRM_INSTALL};
    navigate(650,660);
    navigate(510,475);
    tap(355,514,XIAOTAI_UI_OTA_CONFIRM_INSTALL,0);
    ota.stage=XIAOTAI_UI_OTA_VERIFYING;
    ++ota.revision;
    pump(20);
    preview=actions;
    navigate(355,514);
    assert(actions==preview);
    navigate(55,35); navigate(55,35);
    voice_settings();
    const char *peers[]={"妈妈","客厅","爸爸","书房"};
    view.session=APP_UI_WECHAT;
    view.incoming=1;
    view.incoming_count=4;
    for (int i=0;i<4;++i) {
        AppRinging *r=&view.ringing[i];
        r->wechat=!(i%2);
        r->video=i/2;
        r->video_dir=i==2?XIAOTAI_UI_CALL_VIDEO_SENDONLY:i==3?XIAOTAI_UI_CALL_VIDEO_RECVONLY:0;
        strcpy(r->peer,peers[i]);
        r->scope=(XtActionScope){.runtime_epoch=5,.ticket_generation=11u+(unsigned)i,.pending=1};
    }
    view.action_scope=view.ringing[0].scope;
    view.live.call.generation=view.action_scope.ticket_generation;
    ++view.live.revision;
    capture("incoming.bgra");
    tap(610,318,XIAOTAI_UI_ANSWER,12);
    tap(450,614,XIAOTAI_UI_REJECT,14);

    /* The caller withdrew while the user was holding the old button. */
    unsigned before=actions;
    x=610; y=318; press=1; pump(4);
    view.ringing[1].scope.ticket_generation=88;
    ++view.live.revision;
    pump(16); press=0; pump(6);
    assert(actions==before || (actions==before+1 && last.action_scope.ticket_generation==12));
    view.incoming_count=1;
    strcpy(view.peer,peers[0]);
    ++view.live.revision;
    capture("single.bgra");
    tap(150,620,XIAOTAI_UI_REJECT,11);

    /* If the offer predates the first display frame the same answer
     * and reject controls must be reachable. Withdrawing it returns home. */
    app_ui_stop();
    assert(!start_panel());
    pump(14);
    tap(150,620,XIAOTAI_UI_REJECT,11);
    view.incoming=0;
    view.incoming_count=0;
    view.session=APP_UI_IDLE;
    ++view.live.revision;
    pump(14);
    before=actions;
    navigate(150,620);
    assert(before==actions);
    view.session=APP_UI_WECHAT;
    view.answering=1;
    view.action_scope=(XtActionScope){.runtime_epoch=5,.ticket_generation=11,.pending=2};
    ++view.live.revision;
    capture("answering.bgra");
    before=actions;
    navigate(470,605);
    assert(actions==before);
    tap(650,672,XIAOTAI_UI_HANGUP,11);
    view.answering=0;
    view.session=APP_UI_IDLE;
    ++view.live.revision;
    pump(6);
    navigate(650,672); /* The menu now sits under the old hangup button. */
    tap(350,310,XIAOTAI_UI_AI_START,0); /* Still on home; other positions work. */
    view.session=APP_UI_WECHAT;
    view.connected=1;
    view.live.call.video=1;
    view.live.call_video_dir=XIAOTAI_UI_CALL_VIDEO_SENDRECV;
    view.action_scope=(XtActionScope){.runtime_epoch=5,.media_generation=45,.generation=50};
    view.media_generation=45;
    ++view.live.revision;
    view.live.call.video_dir=XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    view.live.call_video_dir=XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    view.live.actions=UINT64_C(1)<<XIAOTAI_UI_CALL_CAMERA_TOGGLE;
    view.live.call.generation=50;
    capture("active.bgra");
    before=actions;
    navigate(110,650);
    assert(actions==before);
    view.live.call.video_dir=view.live.call_video_dir=XIAOTAI_UI_CALL_VIDEO_SENDRECV;
    view.live.actions=0;
    ++view.live.revision;
    pump(20);
    navigate(110,650);
    assert(actions==before);
    view.live.actions=UINT64_C(1)<<XIAOTAI_UI_CALL_CAMERA_TOGGLE;
    ++view.live.revision;
    pump(20);
    tap(110,650,XIAOTAI_UI_CALL_CAMERA_TOGGLE,0);
    view.live.call.video_dir=XIAOTAI_UI_CALL_VIDEO_NONE;
    app_ui_stop();
    view.session=APP_UI_CALL;
    view.live.call.video=0;
    view.live.call_video_dir=XIAOTAI_UI_CALL_VIDEO_NONE;
    view.live.call.generation=view.action_scope.generation;
    assert(!start_panel());
    pump(14);
    tap(480,646,XIAOTAI_UI_HANGUP,view.live.call.generation);
    view.connected=0; view.session=APP_UI_IDLE;
    ++view.live.revision;
    pump(24);
    app_ui_stop();
    assert(!lv_display_get_default());
    for (int i=0; i<2; ++i) {
        assert(!start_panel());
        pump(25);
        if (!i) {
            view.room.known=view.room.foreground=1;
            view.room.action_generation=91;
            ++view.room.revision;
            ++view.live.revision;
            pump(12);
            navigate(650,660);  /* menu */
            navigate(180,330);  /* rooms */
            tap(150,470,XIAOTAI_UI_ROOM_CREATE_OPEN,0);
            capture("open-room.bgra");

            assert(!last.secret[0] && last.room_generation==91);
            navigate(520,470);
            unsigned before=actions;
            navigate(355,660); navigate(590,660);
            assert(actions==before);
            navigate(120,470); navigate(355,470); navigate(590,470);
            tap(590,660,XIAOTAI_UI_ROOM_CREATE_PROTECTED,0);
            assert(!strcmp(last.secret,"0123") && !last.text[0]);
            room_forms();
        } else {
            room_reconnect();
            room_hold();
        }
        app_ui_stop();
        assert(!lv_display_get_default());
    }
    captions();
    puts("LVGL: binding, home, swipe, dial, wake controls, open and locked rooms, explicit reconnect, held PTT, calls, captions and 4 UI lifecycles passed");
    return 0;
}
