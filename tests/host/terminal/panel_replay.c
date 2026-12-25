// SPDX-License-Identifier: MIT
/* Exercise real LVGL input, render, page switching and the public intent API.
 * No framebuffer, identity store, network access or cloud credentials. */
#include "xiaotai/ui_memory.h"
#include "companion_ui.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/ui_details.h"
#include "ui_fonts.h"
#include "lvgl.h"
#include "ui_caption.h"
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static unsigned long long now;
static uint32_t screen[720][720];
static int x,y,press;
static unsigned draws,actions;
static AppUiSnapshot view;
static AppUiRequest last;
static AppWakewordSnapshot voice = {.error = -ENOTSUP};
static unsigned voice_actions;

int xiaotai_live_render_owner(void) { return 1; }
uint64_t xiaotai_live_millis(void) { return now; }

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

int xiaotai_ui_companion_read(const AppUiRead *q)
{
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
    last=(AppUiRequest){0};
    switch (q->action) {
    case XIAOTAI_UI_AI_START:
        assert(!q->generation);
        last.action=APP_UI_ACT_AI_START;
        break;
    case XIAOTAI_UI_BIND_CONFIRM: case XIAOTAI_UI_BIND_CANCEL:
        assert(q->generation==421);
        last.action=q->action==XIAOTAI_UI_BIND_CONFIRM?APP_UI_ACT_BIND_CONFIRM:APP_UI_ACT_BIND_DECLINE;
        last.action_scope.ticket_generation=view.binding_ticket;
        break;
    case XIAOTAI_UI_ANSWER: case XIAOTAI_UI_REJECT: case XIAOTAI_UI_HANGUP:
        assert(q->generation==view.live.call.generation);
        last.action=q->action==XIAOTAI_UI_ANSWER?APP_UI_ACT_ACCEPT:
                    q->action==XIAOTAI_UI_REJECT?APP_UI_ACT_REJECT:APP_UI_ACT_HANGUP;
        last.action_scope.ticket_generation=q->generation;
        break;
    case XIAOTAI_UI_CONTACTS_REFRESH:
        assert(!q->generation);
        last.action=APP_UI_ACT_CONTACTS_REFRESH;
        break;
    case XIAOTAI_UI_WECHAT_VIDEO_DIAL:
        assert(q->generation==601 && q->value==4);
        last.action=APP_UI_ACT_WXCALL;
        last.video=1;
        last.index=q->value;
        last.contact_owner_epoch=view.contact_owner_epoch;
        strcpy(last.text,view.contacts[1].id);
        break;
    case XIAOTAI_UI_ROOM_CREATE_OPEN:
    case XIAOTAI_UI_ROOM_JOIN_INVITE:
        assert(!q->generation && !q->muted && !q->value);
        last.action=q->action==XIAOTAI_UI_ROOM_CREATE_OPEN?APP_UI_ACT_ROOM_CREATE:APP_UI_ACT_ROOM_JOIN;
        last.room_generation=view.room.action_generation;
        strcpy(last.text,q->invite.code);
        strcpy(last.secret,q->invite.password);
        break;
    case XIAOTAI_UI_DIAL:
        assert(q->generation==601 && q->value==2);
        last.action=APP_UI_ACT_CALL;
        last.index=q->value;
        last.contact_owner_epoch=view.contact_owner_epoch;
        strcpy(last.text,view.contacts[0].id);
        break;
    default: assert(0);
    }
    ++actions;
    return XIAOTAI_OK;
}
int xiaotai_ui_network_known(const char *s,AppWifiSecurity w) { (void)s; (void)w; return 0; }
int xiaotai_ui_companion_post(const AppUiRequest *r)
{
    if (r->action==APP_UI_ACT_WAKEWORD) {
        assert(voice.error != -ENOTSUP && (unsigned)r->value < 4);
        ++voice_actions;
        voice.requested = r->value != 0;
        voice.sensitivity = r->value;
    } else if (r->action!=APP_UI_ACT_RECOGNITION_PAGE && r->action!=APP_UI_ACT_ROOM_PAGE) {
        last=*r;
        ++actions;
    }
    return 0;
}
int app_video_copy_latest(void *data,size_t n,uint64_t after,AppVideoFrameInfo *out)
{
    (void)data; (void)n; (void)after; (void)out;
    return -EAGAIN;
}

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
static void tap(int a,int b,AppUiAction expected,unsigned ticket)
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
    tap(350,310,APP_UI_ACT_AI_START,0);
    view.live.contacts_generation=601;
    view.contact_owner_epoch=81;
    view.contact_count=2;
    view.contacts[0]=(AppUiContact){.id="device",.name="客厅",.index=2,.online=true};
    view.contacts[1]=(AppUiContact){.id="wx-id",.name="妈妈",.index=4,.online=true,.wechat=true};
    ++view.live.revision;
    pump(20);
    navigate(650,660);
    tap(510,174,APP_UI_ACT_CONTACTS_REFRESH,0);
    capture("contacts.bgra");
    navigate(215,224);
    tap(180,572,APP_UI_ACT_CALL,0);
    assert(last.contact_owner_epoch==81 && !last.video && last.index==2 && !strcmp(last.text,"device"));
    navigate(55,35);
    navigate(215,324);
    tap(500,579,APP_UI_ACT_WXCALL,0);
    assert(last.contact_owner_epoch==81 && last.video && last.index==4 && !strcmp(last.text,"wx-id"));
    navigate(55,35);
    navigate(55,35);
    navigate(55,35);
}
static void enter_room_code(void)
{
    navigate(220,660); navigate(220,660); navigate(220,660);
    navigate(82,470); navigate(220,470); navigate(364,470);
}
static void room_forms(void)
{
    unsigned before=actions;
    navigate(340,580); /* join */
    enter_room_code();
    capture("join-room.bgra");
    tap(340,342,APP_UI_ACT_ROOM_JOIN,0);
    assert(!last.secret[0] && !strcmp(last.text,"000123") && last.room_generation==91);
    navigate(340,580);
    enter_room_code();
    navigate(120,245); /* password */
    navigate(220,660);
    navigate(340,342); /* incomplete passcode must not create an open room */
    assert(actions==before+1);
    navigate(82,470); navigate(220,470); navigate(364,470);
    tap(340,342,APP_UI_ACT_ROOM_JOIN,0);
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
    assert(lv_font_get_glyph_bitmap(a.resolved_font,0x6b38));
    assert(lv_font_get_glyph_bitmap(b.resolved_font,0x8bf6));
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
    assert(!lv_disp_get_default());
}

int main(void)
{
    view=(AppUiSnapshot){.phase=APP_UI_BINDING,.settings.brightness_percent=75,.live.volume_percent=50,.live.revision=1};
    strcpy(view.live.binding.code,"000000");
    view.binding_expires=(uint64_t)time(NULL)+180;
    assert(!start_panel());
    capture("bind.bgra");
    tap(160,630,APP_UI_ACT_RECONNECT,0);
    view.live.binding.code[0]=0;
    view.binding_expires=0;
    view.live.binding.generation=421;
    view.binding_ticket=27;
    ++view.live.revision;
    capture("confirm.bgra");
    tap(530,630,APP_UI_ACT_BIND_CONFIRM,27);
    tap(160,630,APP_UI_ACT_BIND_DECLINE,27);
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
    voice_settings();
    const char *peers[]={"妈妈","客厅","爸爸","书房"};
    view.session=APP_UI_WECHAT;
    view.incoming=1;
    view.incoming_count=4;
    for (int i=0;i<4;++i) {
        AppRinging *r=&view.ringing[i];
        r->wechat=!(i%2);
        r->video=i/2;
        strcpy(r->peer,peers[i]);
        r->scope=(XtActionScope){.runtime_epoch=5,.ticket_generation=11u+(unsigned)i,.pending=1};
    }
    view.action_scope=view.ringing[0].scope;
    view.live.call.generation=view.action_scope.ticket_generation;
    ++view.live.revision;
    capture("incoming.bgra");
    tap(610,318,APP_UI_ACT_ACCEPT,12);
    tap(450,614,APP_UI_ACT_REJECT,14);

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
    tap(150,620,APP_UI_ACT_REJECT,11);

    view.incoming=0;
    view.incoming_count=0;
    view.answering=1;
    view.action_scope=(XtActionScope){.runtime_epoch=5,.ticket_generation=11,.pending=2};
    ++view.live.revision;
    capture("answering.bgra");
    before=actions;
    navigate(470,605);
    assert(actions==before);
    tap(650,672,APP_UI_ACT_HANGUP,11);
    view.answering=0;
    view.connected=1;
    view.action_scope=(XtActionScope){.runtime_epoch=5,.media_generation=45,.generation=50};
    view.media_generation=45;
    ++view.live.revision;
    capture("active.bgra");
    view.connected=0; view.session=APP_UI_IDLE;
    ++view.live.revision;
    pump(24);
    app_ui_stop();
    assert(!lv_disp_get_default());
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
            navigate(340,470);  /* create */
            capture("open-room.bgra");
            tap(340,342,APP_UI_ACT_ROOM_CREATE,0);
            assert(!last.secret[0] && last.room_generation==91);
            room_forms();
        }
        app_ui_stop();
        assert(!lv_disp_get_default());
    }
    captions();
    puts("LVGL: binding, home, swipe, dial, wake controls, open and locked rooms, calls, captions and 4 UI lifecycles passed");
    return 0;
}
