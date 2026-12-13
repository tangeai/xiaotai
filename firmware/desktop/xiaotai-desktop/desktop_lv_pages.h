#pragma once
#include "xiaotai_verification_code.h"

/* The ESP and SDL adapters compile the same widget trees. Bind desktop
 * actions after layout, when visibility, disabled state and pads are final.
 * References are valid only during the current frame. */
static struct {
    lv_obj_t *button;
    ui_action_t action;
} page_hits[MAX_BUTTONS];
static unsigned page_hit_count;

static lv_obj_t *page_button(lv_obj_t *root, const char *text, int x, int y, int w, int h,
                             int action)
{
    lv_obj_t *b=xt_page_button(root,text,x,y,w,h,product_ui_font());
    lv_obj_set_ext_click_area(b,2);
    if (page_hit_count<MAX_BUTTONS) {
        page_hits[page_hit_count].button=b;
        page_hits[page_hit_count++].action=(ui_action_t)action;
    }
    return b;
}

static void page_enable(ui_action_t action,bool enabled)
{
    if (enabled) return;
    for (unsigned i=0;i<page_hit_count;++i)
        if (page_hits[i].action==action) lv_obj_add_state(page_hits[i].button,LV_STATE_DISABLED);
}

static void page_bind(ui_state_t *ui)
{
    if (!page_hit_count) return;
    lv_obj_update_layout(lv_scr_act());
    for (unsigned i=0;i<page_hit_count;++i) {
        lv_obj_t *b=page_hits[i].button;
        if (lv_obj_has_flag(b,LV_OBJ_FLAG_HIDDEN)) continue;
        lv_area_t area;
        lv_obj_get_click_area(b,&area);
        register_hit(ui,area.x1,area.y1,lv_area_get_width(&area),lv_area_get_height(&area),
                     page_hits[i].action,!lv_obj_has_state(b,LV_STATE_DISABLED));
    }
    page_hit_count=0;
}

typedef struct {lv_draw_ctx_t *draw; lv_area_t area; lv_draw_rect_dsc_t style;} binding_code_draw_t;
static char s_previous_verification_code[17];
#include "xiaotai_lv_pages/binding_code.inc"
#include "xiaotai_lv_pages/qr_bits.inc"

static void desktop_binding_panel(lv_obj_t *screen,const char *code,unsigned s_binding_displayed_seconds)
{
    SDL_strlcpy(s_previous_verification_code,code,sizeof(s_previous_verification_code));
#include "xiaotai_lv_pages/binding.inc"
    char countdown[96];
    lv_obj_t *s_binding_countdown_label;
#include "xiaotai_lv_pages/countdown.inc"
}

/* The logical display is compact, independently of window zoom. */
#define make_button page_button
enum {
    ACTION_CONTACT_BASE=ACT_CONTACT_ROW_BASE, ACTION_CONTACTS=ACT_MENU_CONTACTS,
    ACTION_CONTACTS_PREVIOUS=ACT_CONTACTS_PREV, ACTION_CONTACTS_NEXT=ACT_CONTACTS_NEXT,
    ACTION_VOICE_CALL=ACT_CONTACT_CALL_VOICE, ACTION_VIDEO_CALL=ACT_CONTACT_CALL_VIDEO,
    ACTION_ROOM_INPUT_SUBMIT=ACT_ROOM_OK, ACTION_ROOM_INPUT_DELETE=ACT_ROOM_DELETE,
    ACTION_ROOM_DIGIT_BASE=ACT_ROOM_DIGIT, ACTION_ROOM_CREATE=ACT_ROOM_OPEN,
    ACTION_ROOM_CREATE_PASSWORD=ACT_ROOM_PRIVATE, ACTION_ROOM_JOIN=ACT_ROOM_JOIN,
    ACTION_ROOM_LEAVE_CANCEL=ACT_ROOM_BACK, ACTION_ROOM_LEAVE_CONFIRM=ACT_ROOM_CONFIRM,
    ACTION_ROOM_LEAVE=ACT_ROOM_EXIT, ACTION_ROOM=ACT_ROOM_PTT,
    ACTION_ROOM_PREVIOUS=ACT_ROOM_PREV, ACTION_ROOM_NEXT=ACT_ROOM_NEXT,
    ACTION_NETWORK=ACT_OPEN_NETWORK, ACTION_FACTORY_RESET=ACT_RESET_OPEN,
    ACTION_FACTORY_RESET_CANCEL=ACT_RESET_CANCEL, ACTION_FACTORY_RESET_CONFIRM=ACT_RESET_CONFIRM,
    ACTION_DIAG_SYSTEM=ACT_DIAG_SYSTEM, ACTION_DIAG_AUDIO=ACT_DIAG_AUDIO, ACTION_DIAG_EVENTS=ACT_DIAG_EVENTS,
    ACTION_CALL_ACCEPT=ACT_CALL_ACCEPT, ACTION_CALL_REJECT=ACT_CALL_REJECT,
    ACTION_CALL_CAMERA=ACT_CAMERA_TOGGLE, ACTION_CALL_MUTE=ACT_AI_MIC_TOGGLE, ACTION_CALL_HANGUP=ACT_CALL_HANGUP,
    STARTER_CONTACT_WECHAT=XIAOTAI_CONTACT_VOIP
};

static void desktop_qr(lv_obj_t *screen)
{
    enum { QR_CANVAS_SIZE=136 };
    static lv_color_t s_qr_canvas_buffer[QR_CANVAS_SIZE*QR_CANVAS_SIZE];
#include "xiaotai_lv_pages/qr.inc"
#include "xiaotai_lv_pages/qr_caption.inc"
}

typedef struct { const char *name; int source; bool online; } starter_product_contact_t;
static starter_product_contact_t page_contact(const xiaotai_contact_t *entry)
{
    return (starter_product_contact_t){
        entry->name[0] ? entry->name : entry->type==XIAOTAI_CONTACT_VOIP ? "微信联系人" : entry->id,
        entry->type,entry->online
    };
}

static void desktop_contact_rows(lv_obj_t *screen,const xiaotai_contacts_t *list,
                                 unsigned s_contacts_page,unsigned page_count)
{
    struct {starter_product_contact_t contacts[XIAOTAI_CONTACTS_MAX];} product;
    unsigned first=s_contacts_page*CONTACTS_PER_PAGE;
    unsigned last=SDL_min(first+CONTACTS_PER_PAGE,list->count);
    for (unsigned i=first;i<last;++i) product.contacts[i]=page_contact(&list->entries[i]);
#include "xiaotai_lv_pages/contacts.inc"
}

static void desktop_detail(lv_obj_t *screen,const xiaotai_contact_t *entry,bool s_contact_video_visible)
{
    bool available=entry!=NULL;
    starter_product_contact_t current=available ? page_contact(entry) : (starter_product_contact_t){0};
    const starter_product_contact_t *contact=&current;
#include "xiaotai_lv_pages/detail.inc"
}

static void desktop_room_keys(lv_obj_t *screen,const char *s_room_input,bool code,bool join,bool ready)
{
    lv_obj_t *s_room_input_feedback_label;
#include "xiaotai_lv_pages/room_keys.inc"
    bool valid=code ? used==6 : used==4 || (join && !used);
    page_enable(ACT_ROOM_OK,ready && valid);
    page_enable(ACT_ROOM_DELETE,used>0);
    lv_label_set_text(s_room_input_feedback_label,join && !used ? XIAOTAI_UI_ROOM_PASSWORD_HINT :
                      valid ? "" : code ? "请输入 6 位房间号" : "请输入 4 位密码");
}

static void desktop_room_lobby(lv_obj_t *screen,bool ready)
{
#include "xiaotai_lv_pages/room_lobby.inc"
    page_enable(ACT_ROOM_JOIN,ready);
    page_enable(ACT_ROOM_OPEN,ready);
    page_enable(ACT_ROOM_PRIVATE,ready);
}

static void desktop_room_exit(lv_obj_t *screen,bool ready)
{
#include "xiaotai_lv_pages/room_exit.inc"
    page_enable(ACT_ROOM_CONFIRM,ready);
}

static void desktop_room_members(lv_obj_t *screen,ui_state_t *ui,const xiaotai_room_snapshot_t *room,
                                 const char *status,bool ready)
{
    lv_obj_t *s_room_code_label,*s_room_online_label,*s_room_status_label,*s_room_members_caption;
    lv_obj_t *s_room_member_labels[3],*s_room_member_status_labels[3],*s_room_page_label;
    lv_obj_t *s_room_previous_button,*s_room_next_button,*s_room_ptt_button;
#include "xiaotai_lv_pages/room_members.inc"
    const unsigned pages=room->participant_count ? (room->participant_count+2)/3 : 1;
    if (ui->member_page>=pages) ui->member_page=pages-1;
    lv_label_set_text_fmt(s_room_code_label,"房间号  %s",room->room_code);
    lv_label_set_text_fmt(s_room_online_label,"在线 %u 人",(unsigned)room->members);
    lv_label_set_text(s_room_status_label,status);
    for (unsigned row=0;row<3;++row) {
        unsigned i=ui->member_page*3+row;
        if (i>=room->participant_count) break;
        const xiaotai_room_participant_t *p=&room->participants[i];
        lv_label_set_text(s_room_member_labels[row],p->self?"我":p->name[0]?p->name:p->id);
        lv_label_set_text(s_room_member_status_labels[row],p->speaking?"发言中":"收听");
    }
    if (!room->participant_count) lv_label_set_text(s_room_member_labels[0],"等待成员同步");
    else if (room->members>room->participant_count)
        lv_label_set_text_fmt(s_room_members_caption,"房间成员  显示 %u/%u 人",
                              (unsigned)room->participant_count,(unsigned)room->members);
    set_object_visible(s_room_previous_button,pages>1);
    set_object_visible(s_room_next_button,pages>1);
    if (pages>1) lv_label_set_text_fmt(s_room_page_label,"%u / %u",(unsigned)ui->member_page+1,pages);
    page_enable(ACT_ROOM_PREV,ui->member_page>0);
    page_enable(ACT_ROOM_NEXT,ui->member_page+1<pages);
    page_enable(ACT_ROOM_EXIT,ready);
    page_enable(ACT_ROOM_PTT,room->joined);
    set_button_text(s_room_ptt_button,room->talking?"松开停止":room->joined?"按住说话":"正在连接…");
    if (ui->ptt_held) lv_obj_add_state(s_room_ptt_button,LV_STATE_PRESSED);
}

static void desktop_settings_links(lv_obj_t *screen)
{
#include "xiaotai_lv_pages/settings.inc"
}

static void desktop_reset_buttons(lv_obj_t *screen)
{
#include "xiaotai_lv_pages/reset.inc"
}

static void desktop_diagnostic_tabs(lv_obj_t *screen,unsigned tab)
{
    unsigned start=page_hit_count;
#include "xiaotai_lv_pages/diagnostics.inc"
    if (tab<3 && start+tab<page_hit_count) {
        lv_obj_t *active=page_hits[start+tab].button;
        lv_obj_set_style_border_color(active,lv_color_hex(COL_CYAN),0);
        lv_obj_set_style_border_width(active,2,0);
    }
}

static void desktop_network_details(lv_obj_t *screen,const char *details)
{
#include "xiaotai_lv_pages/network.inc"
}

static void desktop_call_result(lv_obj_t *screen,const char *s_call_result)
{
#include "xiaotai_lv_pages/result.inc"
}

static void desktop_call_controls(lv_obj_t *screen,const char *peer,const char *status,
                                  bool incoming,bool active,bool ending,bool video,bool muted,
                                  bool camera_pending,bool camera_on)
{
    lv_obj_t *s_call_peer_label,*s_call_status_label,*s_call_accept_button,*s_call_reject_button;
    lv_obj_t *s_call_mute_button,*s_call_hangup_button;
#include "xiaotai_lv_pages/call.inc"
    lv_label_set_text(s_call_peer_label,peer);
    lv_obj_set_width(s_call_status_label,292);
    lv_obj_set_x(s_call_status_label,14);
    lv_label_set_text(s_call_status_label,status);
    set_object_visible(s_call_accept_button,incoming && !ending);
    set_object_visible(s_call_reject_button,incoming && !ending);
    set_object_visible(s_call_mute_button,active && !incoming && !ending);
    set_object_visible(s_call_hangup_button,!ending && !incoming);
    if (muted) set_button_text(s_call_mute_button,"麦克风已关");
    if (video) {
        lv_obj_t *s_call_camera_button;
#include "xiaotai_lv_pages/camera.inc"
#include "xiaotai_lv_pages/video_bar.inc"
        set_button_text(s_call_camera_button,camera_pending ? "准备中" :
                        camera_on ? "摄像头已开" : "摄像头已关");
        page_enable(ACT_CAMERA_TOGGLE,!camera_pending);
    } else if (!active && !incoming) {
#include "xiaotai_lv_pages/cancel_call.inc"
    }
}
#undef make_button

static void desktop_diagnostic_body(ui_state_t *ui, const char *body)
{
    lv_obj_t *screen=lv_scr_act(), *s_diagnostics_panel, *s_diagnostics_label;
#define HOME_BACKGROUND_COLOR 0x07151C
#include "xiaotai_lv_pages/diagnostic_body.inc"
#undef HOME_BACKGROUND_COLOR
    /* Reserve the bottom row for host permissions and platform controls. */
    if (ui->diag_tab!=2) lv_obj_set_height(s_diagnostics_panel,116);
    lv_label_set_text(s_diagnostics_label,body);
    lv_obj_update_layout(s_diagnostics_panel);
    int limit=lv_obj_get_scroll_bottom(s_diagnostics_panel);
    ui->diag_offset=SDL_clamp(ui->diag_offset,0,SDL_max(0,limit));
    lv_obj_scroll_to_y(s_diagnostics_panel,ui->diag_offset,LV_ANIM_OFF);
}
