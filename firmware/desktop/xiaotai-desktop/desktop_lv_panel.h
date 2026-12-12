#pragma once
#include "xiaotai_lv_panel.h"

#include "xiaotai_lv_font.h"
static xt_panel_t shared_panel;
static lv_disp_t *panel_display;
static SDL_Texture *panel_texture;
static bool panel_debug, panel_clock;
#include "desktop_lv_scene.h"
static lv_obj_t *panel_time, *panel_date;
static lv_color_t panel_pixels[320 * 240];

static void panel_flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    (void)area;
    (void)pixels;
    lv_disp_flush_ready(driver);
}

static void panel_close(void)
{
    if (panel_texture) SDL_DestroyTexture(panel_texture);
    panel_texture = NULL;
    if (panel_display) lv_disp_remove(panel_display);
    panel_display = NULL;
    shared_panel = (xt_panel_t){0};
}

static void panel_bind(lv_obj_t *button, const xt_button_t *spec)
{
    /* SDL routes the same logical rectangles through the existing press/release guard. */
    (void)button;
    (void)spec;
}

typedef enum {
    ACTION_VOLUME_DOWN, ACTION_VOLUME_UP, ACTION_MIC_SENSITIVITY_DOWN, ACTION_MIC_SENSITIVITY_UP,
    ACTION_SPEAKER_MUTE, ACTION_MIC_MUTE, ACTION_SLEEP, ACTION_ACK_VOICE, SETTINGS_COUNT
} product_action_t;
static lv_obj_t *setting_buttons[SETTINGS_COUNT];

static lv_obj_t *make_button(lv_obj_t *root, const char *text, int x, int y, int w, int h,
                             product_action_t action)
{
    xt_button_t spec={x,y,w,h,XT_SETTINGS,text};
    xt_button(&shared_panel,root,&spec);
    return setting_buttons[action]=shared_panel.buttons[XT_SETTINGS];
}

static lv_obj_t *make_settings_stepper(lv_obj_t *root, const char *text, int y,
                                        product_action_t down, product_action_t up)
{
    make_button(root,"-",8,y,42,38,down);
    lv_obj_t *label=xt_label(&shared_panel,root,72,y+5,176,text,0xFFFFFF);
    lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);
    make_button(root,"+",270,y,42,38,up);
    return label;
}

static void set_button_text(lv_obj_t *button, const char *text)
{
    xt_text(lv_obj_get_child(button,0),text);
}

#include "xiaotai_lv_settings.h"
static xt_settings_t setting_controls;

static void panel_settings_update(ui_state_t *ui, const desktop_preferences_t *prefs)
{
    static const ui_action_t intent[SETTINGS_COUNT]={
        ACT_VOL_DOWN,ACT_VOL_UP,ACT_SENS_DOWN,ACT_SENS_UP,ACT_TOGGLE_SPEAKER,
        ACT_TOGGLE_MIC,ACT_CYCLE_SLEEP,ACT_TOGGLE_ACK_VOICE
    };
    const bool enabled[SETTINGS_COUNT]={
        prefs->volume>DESKTOP_VOLUME_MIN, prefs->volume<DESKTOP_VOLUME_MAX,
        prefs->mic_sensitivity>DESKTOP_MIC_SENS_MIN, prefs->mic_sensitivity<DESKTOP_MIC_SENS_MAX,
        true,true,true,true
    };
    xt_settings_update(setting_controls,prefs->volume,prefs->mic_sensitivity,prefs->speaker_muted,
                       prefs->mic_muted,desktop_preferences_sleep_label(prefs->auto_sleep_index),
                       prefs->response_tone);
    lv_obj_update_layout(lv_scr_act());
    for (unsigned i=0; i<SETTINGS_COUNT; ++i) {
        lv_obj_t *obj=setting_buttons[i];
        register_hit(ui, lv_obj_get_x(obj),lv_obj_get_y(obj),lv_obj_get_width(obj),
                     lv_obj_get_height(obj),intent[i],enabled[i]);
        if (enabled[i]) lv_obj_clear_state(obj,LV_STATE_DISABLED);
        else lv_obj_add_state(obj,LV_STATE_DISABLED);
    }
}

static bool panel_begin(SDL_Renderer *renderer)
{
    static lv_disp_draw_buf_t buffer;
    static lv_disp_drv_t driver;
    if (!panel_display) {
        if (!lv_is_initialized()) lv_init();
        lv_disp_draw_buf_init(&buffer, panel_pixels, NULL, 320 * 240);
        lv_disp_drv_init(&driver);
        driver.hor_res = 320;
        driver.ver_res = 240;
        driver.draw_buf = &buffer;
        driver.full_refresh = 1;
        driver.flush_cb = panel_flush;
        panel_display = lv_disp_drv_register(&driver);
        if (!panel_display) return SDL_SetError("LVGL display unavailable");
        panel_texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, 320, 240);
        if (!panel_texture) return false;
        SDL_SetTextureScaleMode(panel_texture, SDL_SCALEMODE_LINEAR);
    }
    lv_obj_t *root=lv_scr_act();
    lv_obj_clean(root);
    lv_obj_set_style_bg_color(root,lv_color_hex(COL_BG),0);
    lv_obj_set_style_pad_all(root,0,0);
    lv_obj_clear_flag(root,LV_OBJ_FLAG_SCROLLABLE);
    shared_panel=(xt_panel_t){.font=&XIAOTAI_PRODUCT_FONT,.bind=panel_bind};
    panel_time=panel_date=NULL;
    layer_count=0;
    scene_clear_assets();
    return true;
}

static bool panel_draw(SDL_Renderer *renderer, ui_state_t *ui, const desktop_ui_gate_input_t *gate, const desktop_preferences_t *prefs)
{
    (void)renderer;
    desktop_console_t *c = &ui->console;
    lv_obj_t *root = lv_disp_get_scr_act(panel_display);
    const bool clock_page = !c->open && ui->page == PAGE_HOME_CLOCK;
    const bool settings = !c->open && ui->page == PAGE_SETTINGS;
    {
        panel_debug=c->open;
        panel_clock=clock_page;
        if (panel_debug) {
            lv_obj_clean(root);
            scene_clear_assets();
        }
        if (settings) setting_controls = xt_settings_create(root);
        else if (panel_clock) xt_clock(root,shared_panel.font,&panel_time,&panel_date);
        else if (panel_debug) xt_build_debug(&shared_panel, root, true);
        else xt_build_menu(&shared_panel, root, true);
    }
    if (clock_page) {
        time_t current = desktop_clock_now();
        struct tm lt = {0};
#if defined(_WIN32)
        localtime_s(&lt, &current);
#else
        localtime_r(&current, &lt);
#endif
        char value[32];
        strftime(value,sizeof(value),"%H:%M",&lt);
        xt_text(panel_time,value);
        strftime(value,sizeof(value),"%Y-%m-%d",&lt);
        xt_text(panel_date,value);
    }
    static const ui_action_t actions[XT_CONTROLS] = {
        [XT_AI]=ACT_MENU_AI, [XT_CONTACTS]=ACT_MENU_CONTACTS, [XT_ROOM]=ACT_MENU_ROOM,
        [XT_PLAY]=ACT_MENU_AQUARIUM, [XT_SETTINGS]=ACT_MENU_SETTINGS, [XT_DIAG]=ACT_MENU_DIAGNOSTICS,
        [XT_DEBUG]=ACT_DEBUG, [XT_EXIT]=ACT_DEBUG, [XT_COPY]=ACT_DEBUG_COPY, [XT_FOLDER]=ACT_DEBUG_FOLDER,
        [XT_HELP]=ACT_DEBUG_HELP, [XT_STATUS]=ACT_DEBUG_STATUS, [XT_SEND]=ACT_DEBUG_SEND,
        [XT_CLEAR]=ACT_DEBUG_CLEAR, [XT_PAUSE]=ACT_DEBUG_PAUSE
    };
    const xt_button_t *items = panel_debug ? xt_debug : xt_menu;
    const size_t count = settings || clock_page ? 0 : panel_debug ? SDL_arraysize(xt_debug) : SDL_arraysize(xt_menu);
    const desktop_ai_gate_t ai = desktop_ui_ai_gate(gate);
    for (size_t i=0; i<count; ++i) {
        const xt_button_t *b = &items[i];
        lv_obj_t *button = shared_panel.buttons[b->id];
        if (!button) continue;
        const bool enabled = b->id == XT_AI ? desktop_ui_ai_button_enabled(ai) :
                             b->id != XT_ROOM || gate->network_enabled;
        int pad=panel_debug ? XT_DEBUG_PAD : XT_MENU_PAD;
        register_hit(ui,b->x-pad,b->y-pad,b->w+2*pad,b->h+2*pad,actions[b->id],enabled);
        if (!enabled) lv_obj_add_state(button, LV_STATE_DISABLED);
        else lv_obj_clear_state(button, LV_STATE_DISABLED);
        if (ui->pressed && ui->down_action == actions[b->id]) lv_obj_add_state(button, LV_STATE_PRESSED);
        else lv_obj_clear_state(button, LV_STATE_PRESSED);
    }
    if (settings) panel_settings_update(ui,prefs);
    else if (panel_debug) {
        const char *logs[5];
        for (unsigned i=0; i<5; ++i)
            logs[i] = c->paused ? c->frozen[i] : console_recent(c, c->offset+i);
        xt_update(&shared_panel, logs, c->reply, c->line, c->paused, c->offset != 0);
    } else if (!clock_page) xt_text(lv_obj_get_child(shared_panel.buttons[XT_AI],0), ai == DESKTOP_AI_ACTIVE ? "AI 聊天中" : "AI 聊天");
    return true;
}

static bool panel_present(SDL_Renderer *renderer,ui_state_t *ui)
{
    lv_obj_t *root=lv_scr_act();
    if (!scene_assets()) return false;
    static Uint64 last_tick;
    Uint64 now = SDL_GetTicks();
    lv_tick_inc((uint32_t)SDL_min(now-last_tick,100));
    last_tick = now;
    lv_timer_handler();
    lv_obj_invalidate(root);
    lv_refr_now(panel_display);
    SDL_FRect dst={0,0,320*ui->scale,240*ui->scale};
    SDL_SetTextureScaleMode(panel_texture,ui->page==PAGE_AQUARIUM && !ui->console.open ?
                            SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
    return SDL_UpdateTexture(panel_texture,NULL,panel_pixels,320*sizeof(lv_color_t)) &&
           SDL_RenderTexture(renderer,panel_texture,NULL,&dst);
}
