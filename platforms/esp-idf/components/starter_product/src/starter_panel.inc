#include "xiaotai_lv_panel.h"

/* Console is optional. The product component must still link without the REPL. */
extern bool starter_console_panel_send(const char *) __attribute__((weak));
extern bool starter_console_panel_read(char *, size_t) __attribute__((weak));

static xt_panel_t s_panel;
static struct {
    char line[96], reply[256], logs[5][80];
    unsigned offset;
    uint32_t cleared_at;
    bool paused, cleared;
    lv_obj_t *keys;
    int64_t due;
} panel_state;

static void panel_refresh(int64_t now)
{
    if (s_page != PAGE_DEBUG) return;
    if (starter_console_panel_read)
        starter_console_panel_read(panel_state.reply, sizeof(panel_state.reply));
    if (!panel_state.paused) {
        starter_runtime_diagnostics_t events;
        starter_runtime_diagnostics(&events);
        for (unsigned i=0; i<5; ++i) {
            char *row = panel_state.logs[i];
            *row = 0;
            unsigned age = i + panel_state.offset;
            if (age >= events.count) continue;
            const starter_diagnostic_event_t *e = &events.events[events.count-1-age];
            if (panel_state.cleared && (int32_t)(e->at_ms-panel_state.cleared_at)<=0) continue;
            snprintf(row,sizeof(panel_state.logs[i]),"%lu.%03lu %.28s %d",
                     (unsigned long)(e->at_ms/1000), (unsigned long)(e->at_ms%1000), e->label,e->value);
        }
    }
    const char *logs[5];
    for (unsigned i=0; i<5; ++i) logs[i]=panel_state.logs[i];
    xt_update(&s_panel,logs,panel_state.reply,panel_state.line,panel_state.paused,panel_state.offset!=0);
    panel_state.due=now+350;
}

static void panel_key(lv_event_t *event)
{
    lv_obj_t *matrix=lv_event_get_target(event);
    uint16_t id=lv_btnmatrix_get_selected_btn(matrix);
    if (id==LV_BTNMATRIX_BTN_NONE) return;
    const char *key=lv_btnmatrix_get_btn_text(matrix,id);
    if (!key) return;
    note_interaction();
    size_t n=strlen(panel_state.line);
    if (!strcmp(key,"OK")) lv_obj_add_flag(matrix,LV_OBJ_FLAG_HIDDEN);
    else if (!strcmp(key,"DEL")) {
        if (n) panel_state.line[n-1]=0;
    } else if (n+1<sizeof(panel_state.line)) {
        panel_state.line[n]=!strcmp(key,"SP") ? ' ' : *key;
        panel_state.line[n+1]=0;
    }
    panel_refresh(esp_timer_get_time()/1000);
}

static void panel_action(lv_event_t *event)
{
    xt_control_t key=(xt_control_t)(uintptr_t)lv_event_get_user_data(event);
    note_interaction();
    int64_t now=esp_timer_get_time()/1000;
    if (key==XT_EDIT) {
        lv_obj_clear_flag(panel_state.keys,LV_OBJ_FLAG_HIDDEN);
    } else if (key==XT_CLEAR) {
        panel_state.cleared=true;
        panel_state.cleared_at=(uint32_t)now;
        panel_state.offset=0;
        panel_state.paused=false;
        panel_state.reply[0]=0;
    } else if (key==XT_PAUSE || key==XT_OLDER || key==XT_NEWER) {
        panel_state.reply[0]=0;
        panel_state.paused=key==XT_PAUSE && !panel_state.paused;
        if (key!=XT_PAUSE) panel_state.offset=key==XT_OLDER ? 5 : 0;
    } else {
        const char *line=key==XT_HELP ? "help" : key==XT_STATUS ? "status" : panel_state.line;
        if (!*line) return;
        bool sent=starter_console_panel_send && starter_console_panel_send(line);
        snprintf(panel_state.reply,sizeof(panel_state.reply),"%s",sent ? "..." : "Console busy or unavailable");
        if (sent && key==XT_SEND) memset(panel_state.line,0,sizeof(panel_state.line));
    }
    panel_refresh(now);
}

static void panel_bind(lv_obj_t *button, const xt_button_t *spec)
{
    static const product_action_t actions[XT_CONTROLS]={
        [XT_AI]=ACTION_AI, [XT_CONTACTS]=ACTION_CONTACTS, [XT_ROOM]=ACTION_ROOM,
#ifdef CONFIG_STARTER_AQUARIUM
        [XT_PLAY]=ACTION_AQUARIUM,
#endif
        [XT_SETTINGS]=ACTION_SETTINGS, [XT_DIAG]=ACTION_DIAGNOSTICS,
        [XT_DEBUG]=ACTION_DEBUG, [XT_EXIT]=ACTION_MENU
    };
    product_action_t action=actions[spec->id];
    if (action) lv_obj_add_event_cb(button,on_action,LV_EVENT_CLICKED,(void *)(uintptr_t)action);
    else lv_obj_add_event_cb(button,panel_action,LV_EVENT_CLICKED,(void *)(uintptr_t)spec->id);
}

static void render_menu(lv_obj_t *screen)
{
    (void)make_header_back_button(screen,ACTION_HOME);
    render_header(screen,"功能菜单");
    s_panel=(xt_panel_t){.font=product_ui_font(),.bind=panel_bind};
#ifdef CONFIG_STARTER_AQUARIUM
    xt_build_menu(&s_panel,screen,true);
#else
    xt_build_menu(&s_panel,screen,false);
#endif
}

static void render_debug(lv_obj_t *screen)
{
    (void)make_header_back_button(screen,ACTION_MENU);
    render_header(screen,"调试信息");
    s_panel=(xt_panel_t){.font=product_ui_font(),.bind=panel_bind};
    memset(&panel_state,0,sizeof(panel_state));
    xt_build_debug(&s_panel,screen,false);
    static const char *map[]={
        "1","2","3","4","5","6","7","8","9","0","\n",
        "q","w","e","r","t","y","u","i","o","p","\n",
        "a","s","d","f","g","h","j","k","l","-","\n",
        "z","x","c","v","b","n","m","_","=","\n",
        "SP","DEL","OK",""
    };
    lv_obj_t *keys=lv_btnmatrix_create(screen);
    panel_state.keys=keys;
    lv_obj_set_pos(keys,2,35);
    lv_obj_set_size(keys,316,165);
    lv_obj_set_style_pad_all(keys,2,0);
    lv_obj_set_style_text_font(keys,&lv_font_montserrat_14,LV_PART_ITEMS);
    lv_btnmatrix_set_map(keys,map);
    lv_obj_add_event_cb(keys,panel_key,LV_EVENT_VALUE_CHANGED,NULL);
    lv_obj_add_flag(keys,LV_OBJ_FLAG_HIDDEN);
    panel_refresh(esp_timer_get_time()/1000);
}
