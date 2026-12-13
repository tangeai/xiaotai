/* Compile the ESP touch adapter with real LVGL and deterministic runtime snapshots. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include "xiaotai_lv_panel.h"

#include "xiaotai_lv_font.h"
typedef enum {
    ACTION_AI=1, ACTION_CONTACTS, ACTION_ROOM, ACTION_AQUARIUM, ACTION_SETTINGS,
    ACTION_DIAGNOSTICS, ACTION_DEBUG, ACTION_MENU, ACTION_HOME
} product_action_t;
#define CONFIG_STARTER_AQUARIUM 1
enum { PAGE_DEBUG=1 };
static int s_page=PAGE_DEBUG, last;
static int64_t tick=1000000;
static int64_t esp_timer_get_time(void) { return tick; }
static void note_interaction(void) {}
static void on_action(lv_event_t *e) { last=(int)(uintptr_t)lv_event_get_user_data(e); }
static const lv_font_t *product_ui_font(void) { return &XIAOTAI_PRODUCT_FONT; }
static void make_header_back_button(lv_obj_t *o, int action) {(void)o; (void)action;}
static void render_header(lv_obj_t *o,const char *title) {(void)o; (void)title;}
typedef struct { uint32_t at_ms; char label[16]; int value; } starter_diagnostic_event_t;
typedef struct { unsigned count; starter_diagnostic_event_t events[8]; } starter_runtime_diagnostics_t;
static void starter_runtime_diagnostics(starter_runtime_diagnostics_t *events)
{
    *events=(starter_runtime_diagnostics_t){.count=1,.events={{900,"online",1}}};
}
#include "starter_panel.inc"

static bool pending;
bool starter_console_panel_send(const char *line)
{
    assert(!strcmp(line,"status"));
    pending=true;
    return true;
}
bool starter_console_panel_read(char *out, size_t size)
{
    if (!pending) return false;
    snprintf(out,size,"MQTT 1 RTC 1");
    pending=false;
    return true;
}
static void flush(lv_disp_drv_t *driver,const lv_area_t *a,lv_color_t *pixels)
{
    (void)a;(void)pixels;
    lv_disp_flush_ready(driver);
}
static void tap(xt_control_t control)
{
    assert(lv_event_send(s_panel.buttons[control],LV_EVENT_CLICKED,NULL)==LV_RES_OK);
}
int main(void)
{
    lv_init();
    static lv_color_t pixels[320*24];
    lv_disp_draw_buf_t buffer;
    lv_disp_drv_t driver;
    lv_disp_draw_buf_init(&buffer,pixels,NULL,320*24);
    lv_disp_drv_init(&driver);
    driver.hor_res=320;
    driver.ver_res=240;
    driver.draw_buf=&buffer;
    driver.flush_cb=flush;
    lv_disp_t *display=lv_disp_drv_register(&driver);
    assert(display);
    lv_obj_t *root=lv_scr_act();
    render_menu(root);
    tap(XT_PLAY);
    assert(last==ACTION_AQUARIUM);
    tap(XT_DEBUG);
    assert(last==ACTION_DEBUG);
    lv_obj_clean(root);
    render_debug(root);
    lv_refr_now(display);
    assert(strstr(lv_label_get_text(s_panel.lines[4]),"online"));
    tap(XT_EDIT);
    assert(!lv_obj_has_flag(panel_state.keys,LV_OBJ_FLAG_HIDDEN));
    const unsigned keys[]={21,14,20,14,16,21,41}; /* s t a t u s OK */
    for (unsigned i=0; i<sizeof(keys)/sizeof(*keys); ++i) {
        lv_btnmatrix_set_selected_btn(panel_state.keys,keys[i]);
        lv_event_send(panel_state.keys,LV_EVENT_VALUE_CHANGED,NULL);
    }
    assert(lv_obj_has_flag(panel_state.keys,LV_OBJ_FLAG_HIDDEN));
    tap(XT_SEND);
    assert(!panel_state.line[0] && strstr(lv_label_get_text(s_panel.reply[0]),"MQTT 1"));
    tap(XT_PAUSE);
    assert(panel_state.paused);
    tap(XT_CLEAR);
    assert(!panel_state.paused && !*lv_label_get_text(s_panel.lines[4]));
    tap(XT_EXIT);
    assert(last==ACTION_MENU);
    lv_disp_remove(display);
    return 0;
}
