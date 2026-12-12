#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <math.h>
#if !defined(_WIN32)
#include <signal.h>
#endif
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "aquarium_assets.h"
#include "desktop_prompts.h"
#include "desktop_devices.h"
#include "desktop_gfx.h"
#include "desktop_network.h"
#if XIAOTAI_DESKTOP_THING_CONNECT
#include "desktop_tirtc.h"
#endif
#if XIAOTAI_MAC_VIDEO
#include "desktop_video.h"
#endif
#include "desktop_console.h"
#include "desktop_clock.h"
#include "desktop_preferences.h"
#include "desktop_text.h"
#include "desktop_ui_logic.h"
#if XIAOTAI_DESKTOP_THING_CONNECT
#include "desktop_thing_identity.h"
#endif
#include "xiaotai_ai_feedback.h"
#include "xiaotai_binding_countdown.h"
#include "xiaotai_scene2d.h"
#include "xiaotai_script_engine.h"
#include "xiaotai_ui_copy.h"

/* Reference board: lckfb-esp32s3 (v2.1.6+build.180), 320x240 touch-full / compact.
 * Rendered at integer 2x logical window (640x480) with native Retina/HiDPI density. */
enum {
    LOGICAL_W = 320,
    LOGICAL_H = 240,
    WIN_W = 640,
    WIN_H = 480,
    AQ_LX = 8,
    AQ_LY = 39,
    AQ_LW = LUA_APP_WIDTH,   /* 304 */
    AQ_LH = LUA_APP_HEIGHT,  /* 192 */
    CONTACTS_PER_PAGE = 3,
    EMOJIS_PER_PAGE = 9,
    MAX_BUTTONS = 36,
    MAX_EVENTS = 8,
};

/* Exact starter_product.c color palette */
enum {
    COL_BG          = 0x07151C,
    COL_SURFACE     = 0x102832,
    COL_BTN         = 0x17313D,
    COL_BTN_HOVER   = 0x205064,
    COL_BTN_DIM     = 0x0E1E26,
    COL_CODE_PANEL  = 0x173B49,
    COL_HINT_BG     = 0x0A1F28,
    COL_HINT_BORDER = 0x326779,
    COL_CYAN        = 0x72DEF8,
    COL_HEADER      = 0xBFE9F3,
    COL_WHITE       = 0xFFFFFF,
    COL_SUBTITLE    = 0xEDFAFF,
    COL_MUTED       = 0x91B0BC,
    COL_DIM_TEXT    = 0x556D78,
    COL_ACCEPT      = 0x2D8A62,
    COL_DANGER      = 0xB64252,
    COL_GOLD        = 0xFFE066,
    COL_WIFI_ON     = 0x78F0CF,
    COL_WIFI_WAIT   = 0xFFD67A,
    COL_WIFI_OFF    = 0xF28A8A,
    COL_ONLINE_DOT  = 0x55D88A,
    COL_OFFLINE_DOT = 0x71808A,
};

typedef enum {
    PAGE_HOME_FACE = 0,
    PAGE_HOME_CLOCK,
    PAGE_AI_CHAT,
    PAGE_MENU,
    PAGE_ROOM,
    PAGE_CONTACTS,
    PAGE_CONTACT_DETAIL,
    PAGE_WECHAT_QR,
    PAGE_EMOJIS,
    PAGE_EMOJI_PREVIEW,
    PAGE_SETTINGS,
    PAGE_RESET_CONFIRM,
    PAGE_NETWORK,
    PAGE_DIAGNOSTICS,
    PAGE_BINDING,
    PAGE_AQUARIUM,
    PAGE_CALL,
    PAGE_CALL_RESULT,
} ui_page_t;

typedef enum {
    ACT_NONE = 0,
    ACT_HOME,
    ACT_HOME_TOGGLE_CLOCK,
    ACT_HOME_TAP_FACE,
    ACT_MENU,
    ACT_MENU_AI,
    ACT_MENU_CONTACTS,
    ACT_MENU_ROOM,
    ACT_MENU_EMOJIS,
    ACT_MENU_SETTINGS,
    ACT_MENU_DIAGNOSTICS,
    ACT_MENU_AQUARIUM,
    ACT_DEBUG, ACT_DEBUG_COPY, ACT_DEBUG_FOLDER, ACT_DEBUG_HELP, ACT_DEBUG_SEND, ACT_DEBUG_STATUS,
    ACT_WECHAT_QUICK,
    ACT_AI_START,
    ACT_AI_STOP,
    ACT_AI_BACK,
    ACT_AI_MIC_TOGGLE,
    ACT_BINDING_OPEN,
    ACT_BINDING_BACK,
    ACT_BINDING_CONFIRM,
    ACT_BINDING_RETRY,
    ACT_CONTACTS_PREV,
    ACT_CONTACTS_NEXT,
    ACT_CONTACTS_BACK,
    ACT_CONTACTS_REFRESH,
    ACT_CONTACT_CALL_VOICE,
    ACT_CONTACT_CALL_VIDEO,
    ACT_EMOJIS_PREV,
    ACT_EMOJIS_NEXT,
    ACT_EMOJI_APPLY,
    ACT_EMOJIS_BACK,
    ACT_VOL_DOWN,
    ACT_VOL_UP,
    ACT_SENS_DOWN,
    ACT_SENS_UP,
    ACT_TOGGLE_SPEAKER,
    ACT_TOGGLE_MIC,
    ACT_WATCH_TOGGLE, ACT_WATCH_STOP,
    ACT_SOUND_WAKE, ACT_CYCLE_SLEEP,
    ACT_TOGGLE_ACK_VOICE,
    ACT_OPEN_NETWORK,
    ACT_NETWORK_BACK,
    ACT_EDIT_ENDPOINT,
    ACT_RECONNECT_PLATFORM,
    ACT_RESET_OPEN,
    ACT_RESET_CANCEL,
    ACT_RESET_CONFIRM,
    ACT_PREFS_RETRY,
    ACT_DIAG_SYSTEM,
    ACT_DIAG_AUDIO,
    ACT_DIAG_EVENTS,
    ACT_DIAG_RESCAN,
    ACT_DIAG_MIC_PERM,
    ACT_AQUARIUM_BACK,
    ACT_AQUARIUM_AI,
    ACT_AQUARIUM_CONTACTS,
    ACT_CALL_ACCEPT,
    ACT_CALL_REJECT,
    ACT_CALL_HANGUP,
    ACT_ROOM_BACK, ACT_ROOM_OPEN, ACT_ROOM_PRIVATE, ACT_ROOM_JOIN,
    ACT_ROOM_DELETE, ACT_ROOM_OK, ACT_ROOM_EXIT, ACT_ROOM_CONFIRM, ACT_ROOM_PTT,
    ACT_ROOM_PREV, ACT_ROOM_NEXT, ACT_ROOM_DIGIT = 150,
    ACT_CONTACTS_EXIT = 170, ACT_ADD_WECHAT, ACT_AI_HINT, ACT_WECHAT_HINT, ACT_VIDEO_ROTATE, ACT_CAMERA_TOGGLE,
    ACT_CONTACT_ROW_BASE = 200,
    ACT_EMOJI_ITEM_BASE = 300,
} ui_action_t;

typedef struct {
    float x, y, w, h;
    ui_action_t action;
    bool enabled;
} ui_button_t;

typedef struct {
    Uint64 at_ms;
    char text[72];
} ui_event_t;

typedef struct {
    script_engine_t business, renderer;
    lua_app_checkpoint_t checkpoint;
    lua_app_frame_t frame;
    int32_t saved[LUA_APP_SAVE_WORDS];
    script_host_pointer_t pointer;
    script_host_input_queue_t touch;
    scene2d_fb_t canvas;
    uint16_t pixels[LUA_APP_WIDTH * LUA_APP_HEIGHT];
    char *save_path;
    unsigned held_frames;
    uint32_t visit_generation;
    uint8_t visit_role, visit_rx[14], visit_tx[14];
    bool visit_send;
    bool dirty;
} aquarium_t;

typedef struct {
    desktop_console_t console;
    ui_page_t page;
    ui_page_t return_page;
    ui_button_t buttons[MAX_BUTTONS];
    unsigned button_count;
    float mouse_lx, mouse_ly;
    float down_x, down_y;
    bool pressed, down_console;
    ui_page_t down_page;
    bool contacts_from_play, qr_from_contacts;
    ui_action_t down_action;
    unsigned video_angle;
    uint32_t video_generation, displayed_offer, displayed_call;
    bool mouse_inside;
    float vp_x, vp_y, scale;

    enum { ROOM_MAIN, ROOM_CODE, ROOM_PASSWORD, ROOM_CREATE, ROOM_EXIT } room_step;
    char room_input[7], room_code[7];
    unsigned member_page;
    bool ptt_held, room_visible, dial_error_seen;
    xiaotai_contact_t selected_contact;
    int contacts_page;
    int selected_contact_idx;
    int emojis_page;
    unsigned preview_emoji;
    int diag_tab; /* 0=资源, 1=音频, 2=事件 */

    bool editing_endpoint;
    char endpoint_draft[DESKTOP_ENDPOINT_MAX];
    char notice[160];
    Uint64 notice_until_ms;

    char sdk_path[1024];
    bool sdk_found;
    bool cli_platform_mode;

    /* Binding auto-show tracking: auto-open once per new code without trapping user */
    char last_auto_binding_code[7];
    bool binding_was_pending;

    /* AI session transcript & feedback tracking */
    xiaotai_ai_history_t ai_history;
    xiaotai_ai_end_reason_t seen_end_reason;
    xiaotai_ai_reject_t seen_reject;
    bool ai_started_from_aquarium;

    /* Call result banner */
    char call_result[96];
    Uint64 call_result_until_ms;
    bool was_in_call, call_was_wechat, call_was_active;

    /* Recent runtime events for Diagnostics -> 事件 */
    ui_event_t events[MAX_EVENTS];
    unsigned event_count;
    Uint64 start_ms;
    desktop_idle_t idle;
    Uint64 last_activity, sound_until, watch_hint_until;
    unsigned watch_denied_seen;
    bool allow_watch, sound_wake, monitoring, consume_release;
    SDL_AudioStream *prompt;
    Uint64 prompt_end;
} ui_state_t;

static uint64_t clock_us(void *context)
{
    (void)context;
    return SDL_GetTicksNS() / 1000;
}

static void log_ui_event(ui_state_t *ui, const char *text)
{
    if (!ui || !text || !*text) return;
    if (ui->event_count == MAX_EVENTS) {
        memmove(&ui->events[0], &ui->events[1], sizeof(ui->events[0]) * (MAX_EVENTS - 1));
        ui->event_count = MAX_EVENTS - 1;
    }
    ui_event_t *ev = &ui->events[ui->event_count++];
    ev->at_ms = SDL_GetTicks() - ui->start_ms;
    SDL_strlcpy(ev->text, text, sizeof(ev->text));
}

static void set_notice(ui_state_t *ui, const char *text, Uint64 duration_ms)
{
    if (!ui || !text) return;
    SDL_strlcpy(ui->notice, text, sizeof(ui->notice));
    ui->notice_until_ms = SDL_GetTicks() + duration_ms;
    log_ui_event(ui, text);
}

/* ── Embedded Lua Aquarium (shared checkpoint package) ───────────────────── */

static lua_app_result_t aquarium_open_role(script_engine_t *engine, lua_app_package_t package,
                                           lua_app_checkpoint_role_t role,
                                           const uint8_t *chunk, size_t size)
{
    package.source = (const char *)chunk;
    package.length = size;
    package.expanded_length = 0;
    package.builtin_bytecode = true;
    engine->checkpoint_role = role;
    return script_engine_open(engine, &package, clock_us, NULL, NULL, NULL);
}

static lua_app_result_t aquarium_ensure_role(script_engine_t *engine, lua_app_checkpoint_role_t role)
{
    if (engine->lua.vm) return LUA_APP_OK;
    script_engine_close(engine);
    lua_app_package_t package;
    if (!script_host_parse(&package, aquarium_package, sizeof(aquarium_package))) return LUA_APP_INVALID;
    return role == LUA_APP_CHECKPOINT_BUSINESS ?
        aquarium_open_role(engine, package, role, aquarium_business, sizeof(aquarium_business)) :
        aquarium_open_role(engine, package, role, aquarium_render, sizeof(aquarium_render));
}

static void aquarium_load_save(aquarium_t *aquarium)
{
    SDL_PathInfo info;
    if (!aquarium->save_path || !SDL_GetPathInfo(aquarium->save_path, &info) || info.size > 80) return;
    char *data = SDL_LoadFile(aquarium->save_path, NULL);
    if (!data) return;
    int32_t words[LUA_APP_SAVE_WORDS];
    const char *field = data;
    bool valid = true;
    for (unsigned i = 0; i < LUA_APP_SAVE_WORDS; ++i) {
        char *end = NULL;
        const long long value = SDL_strtoll(field, &end, 10);
        if (end == field || value < INT32_MIN || value > INT32_MAX ||
            (i + 1 < LUA_APP_SAVE_WORDS && !SDL_isspace((unsigned char)*end))) {
            valid = false;
            break;
        }
        words[i] = (int32_t)value;
        field = end;
    }
    while (SDL_isspace((unsigned char)*field)) ++field;
    if (valid && !*field && words[0] >= 0 && words[0] <= 60 &&
        words[1] >= 0 && words[1] <= 864000 && words[2] >= 0 && words[2] <= 3)
        SDL_memcpy(aquarium->saved, words, sizeof(words));
    SDL_free(data);
}

static void aquarium_open(aquarium_t *aquarium, bool persist, const char *test_profile)
{
    aquarium->checkpoint.version = LUA_APP_CHECKPOINT_VERSION;
    scene2d_fb_init(&aquarium->canvas, aquarium->pixels, NULL, LUA_APP_WIDTH, LUA_APP_HEIGHT, false);
    if (persist) {
        char *directory = test_profile ? SDL_strdup(test_profile) : SDL_GetPrefPath("Tange", "XiaoTai Desktop");
        if (directory && *directory) {
            const char last = directory[SDL_strlen(directory) - 1];
            SDL_asprintf(&aquarium->save_path, "%s%saquarium-save", directory,
                         last == '/' || last == '\\' ? "" : "/");
        }
        SDL_free(directory);
        aquarium_load_save(aquarium);
    }
}

static void aquarium_close(aquarium_t *aquarium)
{
    script_engine_close(&aquarium->renderer);
    script_engine_close(&aquarium->business);
    SDL_free(aquarium->save_path);
    aquarium->save_path = NULL;
}

static void aquarium_save(aquarium_t *aquarium)
{
    if (!aquarium->dirty || !aquarium->save_path) return;
    char *temporary = NULL;
    if (SDL_asprintf(&temporary, "%s.%08x.tmp", aquarium->save_path, SDL_rand_bits()) < 0) return;
    char data[80];
    const int size = SDL_snprintf(data, sizeof(data), "%d %d %d %d\n",
        aquarium->saved[0], aquarium->saved[1], aquarium->saved[2], aquarium->saved[3]);
    if (size > 0 && SDL_SaveFile(temporary, data, (size_t)size) &&
        SDL_RenamePath(temporary, aquarium->save_path)) {
        aquarium->dirty = false;
    } else {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Save aquarium: %s", SDL_GetError());
        SDL_RemovePath(temporary);
    }
    SDL_free(temporary);
}

static bool aquarium_tick(aquarium_t *aquarium, int32_t elapsed_ms,
                          const desktop_devices_t *devices)
{
    lua_app_input_t input = {
        .ms = elapsed_ms, .x = -1, .y = -1,
        .width = LUA_APP_WIDTH, .height = LUA_APP_HEIGHT,
        .physical_width = AQ_LW * 2, .physical_height = AQ_LH * 2,
        .capabilities = SCRIPT_HOST_EVENTS, .lifecycle = SCRIPT_RESUME,
    };
    if (devices->info[DESKTOP_MICROPHONE].status == DESKTOP_DEVICE_OPEN &&
        devices->info[DESKTOP_SPEAKER].status == DESKTOP_DEVICE_OPEN) {
        input.capabilities |= SCRIPT_HOST_AUDIO;
    }
    aquarium->visit_send = false;
    lua_app_package_t package = {0};
    if (aquarium->visit_role && aquarium->visit_generation &&
        script_host_parse(&package, aquarium_package, sizeof(aquarium_package)) && package.rtc) {
        input.generation = input.session = aquarium->visit_generation;
        input.standard_call_role = aquarium->visit_role;
        input.phase = 4;
        input.online = input.can_send = input.authorized = true;
        input.capabilities |= SCRIPT_HOST_RTC;
        input.has_remote = !memcmp(aquarium->visit_rx, "XAM1", 4) &&
                           !memcmp(aquarium->visit_rx + 4, package.id, 6);
        if (input.has_remote) {
            uint32_t word;
            memcpy(&word, aquarium->visit_rx + 10, sizeof(word));
            input.remote = (int32_t)SDL_Swap32LE(word);
        }
    }
    script_host_input_queue_t pending = aquarium->touch;
    script_host_touch_t event;
    if (script_host_take_touch(&pending, &event)) {
        input.gesture = event.kind;
        input.pointer_x = event.x;
        input.pointer_y = event.y;
        input.pointer = event.id;
        if (event.click) {
            input.x = event.x;
            input.y = event.y;
        }
    }
    lua_app_checkpoint_t proposal;
    lua_app_frame_t effects, frame;
    script_frame_timing_t timing;
    const uint64_t deadline = clock_us(NULL) + SCRIPT_PUBLISH_US;
    lua_app_result_t result = aquarium_ensure_role(&aquarium->business, LUA_APP_CHECKPOINT_BUSINESS);
    if (result == LUA_APP_OK)
        result = script_engine_checkpoint_step(&aquarium->business, &input,
            aquarium->saved, &aquarium->checkpoint, &proposal, &effects, deadline, &timing);
    if (result == LUA_APP_OK)
        result = aquarium_ensure_role(&aquarium->renderer, LUA_APP_CHECKPOINT_RENDER);
    if (result == LUA_APP_OK)
        result = script_engine_checkpoint_step(&aquarium->renderer, &input,
            effects.state, &proposal, NULL, &frame, deadline, &timing);
    if (result == LUA_APP_EXPIRED || result == LUA_APP_TIME || result == LUA_APP_CPU_TIME) {
        if (++aquarium->held_frames <= SCRIPT_FRAME_HOLD_LIMIT) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Holding aquarium frame: %s", lua_app_result_name(result));
            return true;
        }
    }
    if (result != LUA_APP_OK)
        return SDL_SetError("Aquarium frame: %s", lua_app_result_name(result));
    aquarium->held_frames = 0;
    if (input.can_send && effects.send) {
        uint32_t word = SDL_Swap32LE((uint32_t)effects.message);
        memcpy(aquarium->visit_tx, "XAM1", 4);
        memcpy(aquarium->visit_tx + 4, package.id, 6);
        memcpy(aquarium->visit_tx + 10, &word, sizeof(word));
        aquarium->visit_send = true;
    }
    aquarium->touch = pending;
    aquarium->checkpoint = proposal;
    aquarium->frame = frame;
    if (SDL_memcmp(aquarium->saved, effects.state, sizeof(aquarium->saved))) {
        SDL_memcpy(aquarium->saved, effects.state, sizeof(aquarium->saved));
        aquarium->dirty = true;
    }
    scene2d_fb_render_full(&aquarium->canvas, &aquarium->frame);
    return true;
}

static unsigned aquarium_canvas_pointer(aquarium_t *aquarium, unsigned gesture, float lx, float ly)
{
    const bool in_canvas = lx >= (float)AQ_LX && lx < (float)(AQ_LX + AQ_LW) &&
                           ly >= (float)AQ_LY && ly < (float)(AQ_LY + AQ_LH);
    const unsigned target = in_canvas ? 1U : 0U;
    const int canvas_x = (int)(lx - (float)AQ_LX);
    const int canvas_y = (int)(ly - (float)AQ_LY);
    const unsigned clicked = script_host_pointer(&aquarium->pointer, gesture, 1, canvas_x, canvas_y, target);
    if (in_canvas || gesture == SCRIPT_TOUCH_CANCEL)
        script_host_push_touch(&aquarium->touch, (script_host_touch_t){
            .kind = gesture, .id = 1, .x = canvas_x, .y = canvas_y, .click = clicked == 1,
        });
    return clicked;
}

/* ── Gate & Status Helpers ──────────────────────────────────────────────── */

static desktop_ui_gate_input_t make_gate_input(const desktop_devices_t *devices,
                                               const desktop_preferences_store_t *store,
                                               const desktop_network_view_t *net)
{
    desktop_ui_gate_input_t in = {0};
    in.network_enabled = (net != NULL);
    if (net) {
        in.binding = net->binding;
        in.mqtt_ready = net->mqtt_ready;
        in.sdk_missing = net->sdk_missing;
        in.network_error = (net->error != DESKTOP_BINDING_NO_ERROR);
        in.owner = net->owner;
        in.call_state = net->call;
    }
    if (store) in.mic_muted = store->current.mic_muted;
    if (devices) {
        in.mic_status = devices->info[DESKTOP_MICROPHONE].status;
        in.mic_count = devices->info[DESKTOP_MICROPHONE].count;
    }
    return in;
}

static const char *ai_phase_text(const desktop_network_view_t *net)
{
    if (!net) return "小钛在这儿";
    if (net->ai_draining) return "正在收尾…";
    if (net->call == XIAOTAI_STATE_AI_CONNECTING) return "正在连接 AI";
    switch (net->ai_phase) {
    case XIAOTAI_AI_UI_LISTENING: return "正在聆听";
    case XIAOTAI_AI_UI_THINKING: return "AI 正在思考";
    case XIAOTAI_AI_UI_SPEAKING: return "AI 回复中";
    }
    return "小钛在这儿";
}

static const char *device_status_zh(desktop_device_status_t st)
{
    switch (st) {
    case DESKTOP_DEVICE_MISSING: return "未检测到";
    case DESKTOP_DEVICE_DETECTED: return "就绪";
    case DESKTOP_DEVICE_PENDING: return "待授权";
    case DESKTOP_DEVICE_DENIED: return "已拒绝权限";
    case DESKTOP_DEVICE_STARTING: return "启动中";
    case DESKTOP_DEVICE_OPEN: return "使用中";
    case DESKTOP_DEVICE_FAILED: return "不可用";
    }
    return "未知";
}

/* ── S3 Widget Helpers ──────────────────────────────────────────────────── */

static bool is_hovered(const ui_state_t *ui, float x, float y, float w, float h)
{
    return ui->mouse_inside &&
           ui->mouse_lx >= x && ui->mouse_lx <= x + w &&
           ui->mouse_ly >= y && ui->mouse_ly <= y + h;
}

static void register_hit(ui_state_t *ui, float x, float y, float w, float h,
                         ui_action_t action, bool enabled)
{
    if (action != ACT_NONE && ui->button_count < MAX_BUTTONS) {
        ui->buttons[ui->button_count++] = (ui_button_t){
            .x = x, .y = y, .w = w, .h = h, .action = action, .enabled = enabled,
        };
    }
}

static ui_action_t hit_test(const ui_state_t *ui, float lx, float ly)
{
    for (unsigned i = ui->button_count; i > 0; --i) {
        const ui_button_t *b = &ui->buttons[i - 1];
        if (lx >= b->x && lx <= b->x + b->w && ly >= b->y && ly <= b->y + b->h) {
            if (b->enabled) return b->action;
            switch (b->action) {
            case ACT_MENU_AI:
            case ACT_HOME_TAP_FACE:
            case ACT_AI_START:
            case ACT_AQUARIUM_AI: return ACT_AI_HINT;
            case ACT_WECHAT_QUICK: return ACT_WECHAT_HINT;
            default: return ACT_NONE;
            }
        }
    }
    return ACT_NONE;
}

static ui_action_t pointer_action(ui_state_t *ui, bool down, float x, float y)
{
    const ui_action_t action = hit_test(ui, x, y);
    if (down) {
        ui->pressed = true;
        ui->down_x = x;
        ui->down_y = y;
        ui->down_page = ui->page;
        ui->down_console = ui->console.open;
        ui->down_action = action;
        return ACT_NONE;
    }
    if (!ui->pressed) return ACT_NONE;
    ui->pressed = false;
    if (ui->page != ui->down_page || ui->console.open != ui->down_console) return ACT_NONE;
    const float dx = fabsf(x - ui->down_x), dy = fabsf(y - ui->down_y);
    if (!ui->console.open && (ui->page == PAGE_HOME_FACE || ui->page == PAGE_HOME_CLOCK) &&
        dx >= 48 && dy <= 28) return ACT_HOME_TOGGLE_CLOCK;
    return action == ui->down_action && dx <= 16 && dy <= 16 ? action : ACT_NONE;
}

static void draw_s3_button(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                           float x, float y, float w, float h, float radius,
                           const char *label, float font_px,
                           uint32_t bg, uint32_t fg, uint32_t border, float border_w,
                           ui_action_t action, bool enabled)
{
    const bool hov = enabled && is_hovered(ui, x, y, w, h);
    uint32_t fill = !enabled ? COL_BTN_DIM : (hov && bg == COL_BTN ? COL_BTN_HOVER : bg);
    uint32_t tcol = !enabled ? COL_DIM_TEXT : fg;
    uint32_t bcol = !enabled ? 0x162933U : border;
    uint8_t ba = (border_w > 0.0f) ? 255 : (!enabled ? 180 : 0);
    desktop_gfx_rounded_rect(gfx, x, y, w, h, radius, fill, 255, bcol, ba,
                             border_w > 0.0f ? border_w : (!enabled ? 0.75f : 0.0f));
    if (label && *label) {
        desktop_text_draw(text, label, x + 3.0f, y, w - 6.0f, h, font_px,
                          tcol, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    }
    register_hit(ui, x, y, w, h, action, enabled);
}

static void draw_header(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                        const char *title, ui_action_t back_action,
                        const desktop_ui_gate_input_t *gate_in)
{
    float title_x = 14.0f;
    float title_w = 190.0f;
    if (back_action != ACT_NONE) {
        const bool hov = is_hovered(ui, 2.0f, 0.0f, 44.0f, 34.0f);
        if (hov) {
            desktop_gfx_rounded_rect(gfx, 4.0f, 2.0f, 36.0f, 30.0f, 15.0f,
                                     COL_BTN, 130, 0, 0, 0.0f);
        }
        desktop_gfx_chevron_left(gfx, 22.0f, 17.0f, COL_CYAN);
        register_hit(ui, 2.0f, 0.0f, 44.0f, 34.0f, back_action, true);
        title_x = 46.0f;
        title_w = 158.0f;
    } else if (title && strcmp(title, "小钛") == 0) {
        desktop_gfx_robot_mark(gfx, 14.0f, 7.0f);
        title_x = 40.0f;
        title_w = 164.0f;
    }

    if (title && *title) {
        desktop_text_draw(text, title, title_x, 6.0f, title_w, 22.0f, 14.0f,
                          COL_HEADER, 255, DESKTOP_TEXT_ALIGN_LEFT, true, false, false);
    }

    /* Real local clock HH:MM at exact S3 position (224, 8, 58) */
    time_t now_t = desktop_clock_now();
    struct tm lt;
    memset(&lt, 0, sizeof(lt));
#if defined(_WIN32)
    localtime_s(&lt, &now_t);
#else
    localtime_r(&now_t, &lt);
#endif
    char clock_buf[8];
    SDL_snprintf(clock_buf, sizeof(clock_buf), "%02d:%02d", lt.tm_hour, lt.tm_min);
    desktop_text_draw(text, clock_buf, 224.0f, 6.0f, 58.0f, 22.0f, 13.0f,
                      COL_MUTED, 255, DESKTOP_TEXT_ALIGN_RIGHT, true, false, false);

    /* Real Wi-Fi/service status icon at exact S3 position (292, 5, 22x24) */
    const desktop_wifi_indicator_t wifi = desktop_ui_wifi_indicator(gate_in);
    const uint32_t wifi_col = wifi == DESKTOP_WIFI_ONLINE ? COL_WIFI_ON :
                              wifi == DESKTOP_WIFI_CONNECTING ? COL_WIFI_WAIT : COL_WIFI_OFF;
    desktop_gfx_wifi_icon(gfx, 292.0f, 5.0f, wifi_col);
}

static uint32_t compute_dot_columns(const desktop_network_view_t *net,
                                    const desktop_preferences_store_t *store)
{
    if (!net || !store || store->current.speaker_muted || store->current.volume == 0) return 0U;
    if (net->owner != XIAOTAI_OWNER_AI || net->ai_phase != XIAOTAI_AI_UI_SPEAKING) return 0U;
    return net->ai_columns;

}

static void draw_notice_toast(const ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                              Uint64 now)
{
    if (!ui->notice[0] || now >= ui->notice_until_ms) return;
    const float y = ui->page == PAGE_CALL ? 120.0f : 206.0f;
    desktop_gfx_rounded_rect(gfx, 18.0f, y, 284.0f, 26.0f, 10.0f,
                             0x0C222C, 240, COL_CYAN, 200, 1.0f);
    desktop_text_draw(text, ui->notice, 24.0f, y, 272.0f, 26.0f, 11.5f,
                      COL_SUBTITLE, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
}

/* ── Individual S3 Pages ────────────────────────────────────────────────── */

static void draw_home(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                      const desktop_devices_t *devices,
                      const desktop_preferences_store_t *store,
                      const desktop_network_view_t *net,
                      const desktop_ui_gate_input_t *gate_in,
                      Uint64 now)
{
    draw_header(ui, gfx, text, "小钛", ACT_NONE, gate_in);

    const desktop_ai_gate_t ai_gate = desktop_ui_ai_gate(gate_in);
    const bool ai_active = (ai_gate == DESKTOP_AI_ACTIVE);
    const bool ai_ready = (ai_gate == DESKTOP_AI_READY);
    const bool wechat_ready = desktop_ui_wechat_quick_enabled(gate_in);
    const bool ambient = ui->monitoring && now < ui->sound_until;

    /* Center area: exact S3 (50, 38, 220x108) expressive face OR clock */
    if (ui->page == PAGE_HOME_CLOCK) {
        time_t now_t = desktop_clock_now();
        struct tm lt;
        memset(&lt, 0, sizeof(lt));
#if defined(_WIN32)
        localtime_s(&lt, &now_t);
#else
        localtime_r(&now_t, &lt);
#endif
        char tbuf[8], dbuf[16];
        SDL_snprintf(tbuf, sizeof(tbuf), "%02d:%02d", lt.tm_hour, lt.tm_min);
        SDL_snprintf(dbuf, sizeof(dbuf), "%04d-%02d-%02d",
                     lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
        desktop_text_draw(text, tbuf, 24.0f, 44.0f, 272.0f, 68.0f, 46.0f,
                          COL_WHITE, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, true);
        desktop_text_draw(text, dbuf, 85.0f, 114.0f, 150.0f, 22.0f, 13.0f,
                          COL_MUTED, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    } else {
        const bool default_ai = !ui->console.face_off && ai_active && net && !net->ai_emotion_tag_present;
        const char *emotion = desktop_ui_emoji_key(store->current.emoji_index);
        if (ambient) emotion="ambient";
        else if (ui->idle==DESKTOP_RELAXED) emotion="relaxed";
        else if (ui->idle==DESKTOP_DROWSY) emotion="sleepy";
        if (!ui->console.face_off && ai_active && net && net->ai_emotion_tag_present && net->ai_emotion[0]) {
            emotion = net->ai_emotion;
        }
        const xiaotai_ai_ui_phase_t phase = (ai_active && net) ? net->ai_phase : XIAOTAI_AI_UI_LISTENING;
        const uint32_t dot_cols = default_ai ? compute_dot_columns(net, store) : 0U;
        const uint8_t act_lvl = dot_cols ? 2U : 0U;
        desktop_expression_geometry_t geom = desktop_ui_expression_geometry(
            emotion, phase, act_lvl, default_ai);
        desktop_gfx_face(gfx, 50.0f, 38.0f, 220.0f, 108.0f, &geom, dot_cols, COL_BG);
    }

    /* Face tap zone (matches S3 on_home_tap, clear of right shortcuts) */
    register_hit(ui, 16.0f, 34.0f, 242.0f, 114.0f, ACT_HOME_TAP_FACE, ai_ready || ai_active);

    /* Primary status label (exact S3 x=45, y=150, w=230 -> centered at x=160) */
    const bool storage_err = (net && net->error == DESKTOP_BINDING_STORAGE);
    const char *state_text = ambient ? "听到一点声音…" :
        ui->idle==DESKTOP_RELAXED ? "发会儿呆…" : ui->idle==DESKTOP_DROWSY ? "...zzZ" : "小钛在这儿";
    if (ai_active && net) {
        state_text = ai_phase_text(net);
    } else if (net && net->owner==XIAOTAI_OWNER_STREAM) {
        state_text = "● 远程查看中";
#if XIAOTAI_DESKTOP_THING_CONNECT
    } else if (desktop_tirtc_restart_required()) {
        state_text = "音视频服务已停用";
#endif
    } else if (!store->current.endpoint[0]) {
        state_text = "服务地址需要更新";
    } else if (storage_err) {
        state_text = "本地凭据需重置";
    } else if (net && net->error == DESKTOP_BINDING_PROFILE) {
        state_text = "设备能力上报失败，正在重试";
    } else if (ai_gate == DESKTOP_AI_BLOCKED_CONNECTING) {
        state_text = "正在连接服务…";
    } else if (ai_gate == DESKTOP_AI_BLOCKED_UNBOUND) {
        state_text = "设备未绑定";
    } else if (ai_gate == DESKTOP_AI_BLOCKED_OFFLINE) {
        state_text = "网络未连接";
    } else if (ai_gate == DESKTOP_AI_BLOCKED_SDK_MISSING) {
        state_text = "缺少 TiRTC 语音库";
    } else if (ai_gate == DESKTOP_AI_BLOCKED_MIC_MUTED) {
        state_text = "麦克风已关闭";
    } else if (ai_gate == DESKTOP_AI_BLOCKED_MIC_PERMISSION) {
        state_text = "麦克风权限未授权";
    } else if (ai_gate == DESKTOP_AI_BLOCKED_MIC_MISSING) {
        state_text = "未检测到麦克风";
    }
    desktop_text_draw(text, state_text, 45.0f, 148.0f, 230.0f, 22.0f, 14.0f,
                      COL_HEADER, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);

    /* Subtitle / contextual hint area (exact S3 y=173..214, aligned on center x=160) */
    if (ai_active && net) {
        if (net->ai_view.caption[0]) {
            desktop_text_draw(text, net->ai_view.caption, 16.0f, 171.0f, 236.0f, 34.0f, 12.0f,
                              COL_SUBTITLE, 255, DESKTOP_TEXT_ALIGN_CENTER, false, true, false);
        }
        /* Clear local end button while AI is active on Home */
        draw_s3_button(ui, gfx, text, 14.0f, 206.0f, 78.0f, 24.0f, 12.0f,
                       "结束对话", 11.5f, COL_DANGER, COL_WHITE, 0, 0.0f,
                       ACT_AI_STOP, true);
#if XIAOTAI_DESKTOP_THING_CONNECT
    } else if (desktop_tirtc_restart_required()) {
        draw_s3_button(ui, gfx, text, 32, 175, 224, 28, 12, "音视频异常，请完全退出并重开",
                       12, COL_SURFACE, COL_GOLD, COL_HINT_BORDER, 1, ACT_OPEN_NETWORK, true);
#endif
    } else if (!store->current.endpoint[0]) {
        draw_s3_button(ui, gfx, text, 32, 175, 224, 28, 12, "旧地址已停用，点击修改服务地址",
                       12, COL_SURFACE, COL_GOLD, COL_HINT_BORDER, 1, ACT_OPEN_NETWORK, true);
    } else if (storage_err) {
        draw_s3_button(ui, gfx, text, 74.0f, 175.0f, 172.0f, 28.0f, 14.0f,
                       "重置本地凭据并重连", 12.0f, COL_SURFACE, COL_WIFI_WAIT,
                       COL_HINT_BORDER, 1.0f, ACT_RESET_OPEN, true);
    } else if (net && net->pairing_pending && net->binding==XIAOTAI_BINDING_ONLINE) {
        draw_s3_button(ui,gfx,text,64,175,192,28,14,"已上线 · 请核对手机绑定",12,
                       COL_SURFACE,COL_GOLD,COL_HINT_BORDER,1,ACT_BINDING_OPEN,true);
    } else if (ai_gate == DESKTOP_AI_BLOCKED_UNBOUND) {
        draw_s3_button(ui, gfx, text, 74.0f, 175.0f, 172.0f, 28.0f, 14.0f,
                       "查看绑定验证码", 12.0f, COL_SURFACE, COL_CYAN,
                       COL_HINT_BORDER, 1.0f, ACT_BINDING_OPEN, true);
    } else if (ai_gate == DESKTOP_AI_BLOCKED_MIC_PERMISSION) {
        draw_s3_button(ui, gfx, text, 74.0f, 175.0f, 172.0f, 28.0f, 14.0f,
                       "请求麦克风权限", 12.0f, COL_SURFACE, COL_WIFI_WAIT,
                       COL_HINT_BORDER, 1.0f, ACT_DIAG_MIC_PERM, true);
    } else if (ai_gate == DESKTOP_AI_BLOCKED_OFFLINE) {
        draw_s3_button(ui, gfx, text, 74.0f, 175.0f, 172.0f, 28.0f, 14.0f,
                       "检查网络信息", 12.0f, COL_BTN_DIM, COL_MUTED,
                       0x28404B, 1.0f, ACT_OPEN_NETWORK, true);
    } else if (!ui->allow_watch && SDL_GetTicks()<ui->watch_hint_until) {
        draw_s3_button(ui,gfx,text,64,175,192,28,14,"网页查看已关闭 · 去设置",12,
                       COL_SURFACE,COL_GOLD,COL_HINT_BORDER,1,ACT_OPEN_NETWORK,true);
    } else if (ai_ready) {
        /* Exact S3 subtle hint pill (only when AI is genuinely ready!) */
        desktop_gfx_rounded_rect(gfx, 64.0f, 175.0f, 192.0f, 28.0f, 14.0f,
                                 COL_HINT_BG, 255, COL_HINT_BORDER, 255, 1.0f);
        desktop_text_draw(text, "点击表情开始 AI 对讲", 68.0f, 175.0f, 184.0f, 28.0f, 12.0f,
                          0xDFF7FF, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
        register_hit(ui, 64.0f, 175.0f, 192.0f, 28.0f, ACT_HOME_TAP_FACE, true);
    } else {
        /* Factual muted blocked state (connecting / mic muted / no mic / sdk missing) */
        desktop_text_draw(text, desktop_ui_ai_gate_reason(ai_gate),
                          45.0f, 176.0f, 230.0f, 24.0f, 11.5f,
                          COL_DIM_TEXT, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    }

    /* Exact S3 bottom page indicator (128, 218, 66x22) */
    desktop_text_draw(text, ui->page == PAGE_HOME_FACE ? "●  ○" : "○  ●",
                      128.0f, 217.0f, 66.0f, 20.0f, 10.0f,
                      0x8A809F, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    register_hit(ui, 128.0f, 214.0f, 66.0f, 24.0f, ACT_HOME_TOGGLE_CLOCK, true);

    /* Exact S3 right-side floating shortcuts: WeChat Quick-Call (264,134) & Menu Dots (264,186) */
#if XIAOTAI_MAC_VIDEO
    if (wechat_ready && devices->info[DESKTOP_CAMERA].count > 0)
        desktop_text_draw(text, "视频", 264, 112, 48, 20, 11, COL_CYAN, 255,
                          DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
#endif
    const bool wx_hov = wechat_ready && is_hovered(ui, 264.0f, 134.0f, 48.0f, 48.0f);
    desktop_gfx_wechat_call_button(gfx, 264.0f, 134.0f, wechat_ready, wx_hov);
    register_hit(ui, 264.0f, 134.0f, 48.0f, 48.0f, ACT_WECHAT_QUICK, wechat_ready);

    const bool menu_hov = is_hovered(ui, 264.0f, 186.0f, 48.0f, 48.0f);
    desktop_gfx_menu_dots_button(gfx, 264.0f, 186.0f, menu_hov);
    register_hit(ui, 264.0f, 186.0f, 48.0f, 48.0f, ACT_MENU, true);

    (void)devices;
}

static void draw_menu(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                      const desktop_ui_gate_input_t *gate_in)
{
    /* Desktop adds a debug entry beside the aquarium. */
    draw_header(ui, gfx, text, "功能菜单", ACT_HOME, gate_in);

    const desktop_ai_gate_t ai_gate = desktop_ui_ai_gate(gate_in);
    const bool ai_enabled = desktop_ui_ai_button_enabled(ai_gate);

    draw_s3_button(ui, gfx, text, 18.0f, 42.0f, 132.0f, 42.0f, 12.0f,
                   ai_gate == DESKTOP_AI_ACTIVE ? "AI 聊天中" : "AI 聊天",
                   14.0f, ai_gate == DESKTOP_AI_ACTIVE ? COL_ACCEPT : COL_BTN,
                   COL_WHITE, ai_gate == DESKTOP_AI_ACTIVE ? COL_CYAN : 0,
                   ai_gate == DESKTOP_AI_ACTIVE ? 1.0f : 0.0f,
                   ACT_MENU_AI, ai_enabled);
    draw_s3_button(ui, gfx, text, 170.0f, 42.0f, 132.0f, 42.0f, 12.0f,
                   "通讯录", 14.0f, COL_BTN, COL_WHITE, 0, 0.0f,
                   ACT_MENU_CONTACTS, true);
    draw_s3_button(ui, gfx, text, 18.0f, 94.0f, 132.0f, 42.0f, 12.0f,
                   "多人对讲", 14.0f, COL_BTN, COL_WHITE, 0, 0.0f,
                   ACT_MENU_ROOM, gate_in->network_enabled);
    draw_s3_button(ui, gfx, text, 170.0f, 94.0f, 132.0f, 42.0f, 12.0f,
                   "玩一玩", 14.0f, COL_BTN, COL_WHITE, 0, 0.0f,
                   ACT_MENU_AQUARIUM, true);
    draw_s3_button(ui, gfx, text, 18.0f, 146.0f, 132.0f, 42.0f, 12.0f,
                   "设备设置", 14.0f, COL_BTN, COL_WHITE, 0, 0.0f,
                   ACT_MENU_SETTINGS, true);
    draw_s3_button(ui, gfx, text, 170.0f, 146.0f, 132.0f, 42.0f, 12.0f,
                   "运行状态", 14.0f, COL_BTN, COL_WHITE, 0, 0.0f,
                   ACT_MENU_DIAGNOSTICS, true);
    draw_s3_button(ui,gfx,text,18,195,284,34,12,"调试台   ·   指令与日志   F2",13,
                   COL_BTN,COL_CYAN,0,0,ACT_DEBUG,true);
}

static void draw_binding(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                         const desktop_network_view_t *net,
                         const desktop_ui_gate_input_t *gate_in)
{
    /* Exact starter_product.c render_binding() with shared xiaotai_ui_copy.h & verification_code */
    draw_header(ui, gfx, text, XIAOTAI_UI_BIND_TITLE, ACT_BINDING_BACK, gate_in);

    if (net && net->binding == XIAOTAI_BINDING_CONNECTING) {
        const char *status = net->error == DESKTOP_BINDING_PROFILE ?
            "设备能力上报失败，正在重试" : "正在连接服务…";
        desktop_text_draw(text, status, 8.0f, 108.0f, 304.0f, 28.0f, 15.0f,
                          COL_CYAN, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
        return;
    }
    if (net && net->binding == XIAOTAI_BINDING_WAITING_ACK) {
        desktop_text_draw(text, "等待平台确认绑定…", 8.0f, 108.0f, 304.0f, 28.0f, 15.0f,
                          COL_CYAN, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
        return;
    }

    if (net && net->binding==XIAOTAI_BINDING_ONLINE && net->pairing_pending) {
        desktop_text_draw(text,"设备已上线，请核对手机绑定结果",8,66,304,26,15,
                          COL_CYAN,255,DESKTOP_TEXT_ALIGN_CENTER,true,false,false);
        desktop_text_draw(text,"若手机提示超时，请重新获取验证码",8,98,304,22,12,
                          COL_WHITE,255,DESKTOP_TEXT_ALIGN_CENTER,true,false,false);
        draw_s3_button(ui,gfx,text,20,154,136,35,10,"手机已确认",13,COL_ACCEPT,COL_WHITE,0,0,
                       ACT_BINDING_CONFIRM,true);
        draw_s3_button(ui,gfx,text,164,154,136,35,10,"重新获取验证码",13,COL_BTN,COL_WHITE,0,0,
                       ACT_BINDING_RETRY,true);
        return;
    }
    const char *steps[3] = {
        XIAOTAI_UI_BIND_URL,
        XIAOTAI_UI_BIND_ACCOUNT,
        XIAOTAI_UI_BIND_ENTER,
    };
    for (int i = 0; i < 3; ++i) {
        desktop_text_draw(text, steps[i], 8.0f, 40.0f + (float)i * 22.0f, 304.0f, 20.0f, 12.5f,
                          i == 0 ? COL_CYAN : COL_WHITE, 255,
                          DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    }

    /* Exact S3 code panel (20, 112, 280x64) with generous inner padding around 6 digits */
    desktop_gfx_rounded_rect(gfx, 20.0f, 112.0f, 280.0f, 64.0f, 12.0f,
                             COL_CODE_PANEL, 255, 0, 0, 0.0f);
    const char *code = (net && net->code[0]) ? net->code : "------";
    desktop_gfx_verification_code(gfx, 28.0f, 119.0f, 264.0f, 50.0f, code, COL_GOLD);

    char countdown[96];
    const unsigned rem = net ? (unsigned)net->code_remaining : 0U;
    xiaotai_binding_countdown_text(countdown, sizeof(countdown), rem);
    desktop_text_draw(text, countdown, 8.0f, 182.0f, 304.0f, 20.0f, 13.0f,
                      COL_CYAN, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);

    if (net && (net->error != DESKTOP_BINDING_NO_ERROR || net->binding == XIAOTAI_BINDING_FAILED)) {
        draw_s3_button(ui, gfx, text, 96.0f, 206.0f, 128.0f, 28.0f, 10.0f,
                       "重新获取验证码", 12.0f, COL_BTN, COL_WHITE, 0, 0.0f,
                       ACT_BINDING_RETRY, true);
    } else {
        const char *footer = (net && net->code[0])
            ? "等待绑定，请在网页端输入上方 6 位验证码"
            : "正在向平台请求验证码，请稍候…";
        desktop_text_draw(text, footer, 8.0f, 208.0f, 304.0f, 20.0f, 11.5f,
                          0x8DA5B1, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    }
}

static void draw_ai_chat(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                         const desktop_preferences_store_t *store,
                         const desktop_network_view_t *net,
                         const desktop_ui_gate_input_t *gate_in,
                         Uint64 now)
{
    const desktop_ai_gate_t ai_gate = desktop_ui_ai_gate(gate_in);
    const bool ai_active = (ai_gate == DESKTOP_AI_ACTIVE);
    const bool ai_ready = (ai_gate == DESKTOP_AI_READY);

    const char *title = ai_active && net
        ? ai_phase_text(net)
        : (ui->ai_history.count ? "AI 会话已结束" : "AI 聊天");
    draw_header(ui, gfx, text, title, ACT_AI_BACK, gate_in);

    /* Compact live expression face (top of AI page) */
    const bool default_ai = ai_active && net && !net->ai_emotion_tag_present;
    const char *emotion = desktop_ui_emoji_key(store->current.emoji_index);
    if (ai_active && net && net->ai_emotion_tag_present && net->ai_emotion[0]) {
        emotion = net->ai_emotion;
    }
    const xiaotai_ai_ui_phase_t phase = (ai_active && net) ? net->ai_phase : XIAOTAI_AI_UI_LISTENING;
    const uint32_t dot_cols = default_ai ? compute_dot_columns(net, store) : 0U;
    desktop_expression_geometry_t geom = desktop_ui_expression_geometry(
        emotion, phase, dot_cols ? 2U : 0U, default_ai);
    desktop_gfx_face(gfx, 86.0f, 36.0f, 148.0f, 70.0f, &geom, dot_cols, COL_BG);

    /* Exact S3 transcript card (10, 110, 300x84, radius 10, bg 0x102832) */
    desktop_gfx_rounded_rect(gfx, 10.0f, 110.0f, 300.0f, 84.0f, 10.0f,
                             COL_SURFACE, 255, 0, 0, 0.0f);
    char display_buf[512];
    if (ui->ai_history.count) {
        desktop_ui_transcript(&ui->ai_history, display_buf, sizeof(display_buf));
    } else if (ai_active) {
        SDL_strlcpy(display_buf, "请说，我在听。", sizeof(display_buf));
    } else if (ai_ready) {
        SDL_strlcpy(display_buf, "点击下方「开始对话」发起 AI 语音对讲。", sizeof(display_buf));
    } else {
        SDL_strlcpy(display_buf, desktop_ui_ai_gate_reason(ai_gate), sizeof(display_buf));
    }
    desktop_text_draw(text, display_buf, 18.0f, 115.0f, 284.0f, 74.0f, 12.0f,
                      ai_active || ui->ai_history.count ? COL_WHITE : COL_MUTED, 255,
                      DESKTOP_TEXT_ALIGN_LEFT, false, true, false);

    /* Bottom controls: Start/Stop AI + Mic toggle */
    if (ai_active) {
        draw_s3_button(ui, gfx, text, 10.0f, 200.0f, 144.0f, 32.0f, 12.0f,
                       "结束对话", 13.0f, COL_DANGER, COL_WHITE, 0, 0.0f,
                       ACT_AI_STOP, true);
    } else {
        draw_s3_button(ui, gfx, text, 10.0f, 200.0f, 144.0f, 32.0f, 12.0f,
                       "开始对话", 13.0f, COL_ACCEPT, COL_WHITE, 0, 0.0f,
                       ACT_AI_START, ai_ready);
    }
    draw_s3_button(ui, gfx, text, 166.0f, 200.0f, 144.0f, 32.0f, 12.0f,
                   store->current.mic_muted ? "麦克风已关" : "麦克风已开",
                   13.0f, store->current.mic_muted ? COL_BTN_DIM : COL_BTN,
                   store->current.mic_muted ? COL_WIFI_WAIT : COL_WHITE,
                   0, 0.0f, ACT_AI_MIC_TOGGLE, true);
}

static void draw_contacts(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                          const desktop_network_view_t *net,
                          const desktop_ui_gate_input_t *gate_in)
{
    /* Exact starter_product.c render_contacts(): 3 items/page, source mark, online dot */
    draw_header(ui, gfx, text, "通讯录", ACT_CONTACTS_EXIT, gate_in);

    const bool online = net && net->binding == XIAOTAI_BINDING_ONLINE && net->mqtt_ready;
    const unsigned count = (net && net->contacts_loaded) ? (unsigned)net->contacts.count : 0U;
    const unsigned page_count = count == 0U ? 1U : (count + CONTACTS_PER_PAGE - 1U) / CONTACTS_PER_PAGE;
    if (ui->contacts_page >= (int)page_count) ui->contacts_page = (int)page_count - 1;
    if (ui->contacts_page < 0) ui->contacts_page = 0;

    if (!online) {
        const char *msg = (net && (net->binding == XIAOTAI_BINDING_WAITING_GRANT ||
                                   net->binding == XIAOTAI_BINDING_WAITING_ACK))
            ? "设备尚未绑定\n请先完成绑定后查看通讯录"
            : "服务未就绪\n连接小钛平台后将自动加载联系人";
        desktop_text_draw(text, msg, 24.0f, 70.0f, 272.0f, 56.0f, 13.0f,
                          0xABC0C9, 255, DESKTOP_TEXT_ALIGN_CENTER, true, true, false);
        draw_s3_button(ui, gfx, text, 90.0f, 140.0f, 140.0f, 34.0f, 12.0f,
                       "查看绑定引导", 13.0f, COL_BTN, COL_CYAN, 0, 0.0f,
                       ACT_BINDING_OPEN, net != NULL);
    } else if (net->contacts_loading && count == 0U) {
        desktop_text_draw(text, "正在加载联系人…", 24.0f, 84.0f, 272.0f, 28.0f, 13.5f,
                          COL_HEADER, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    } else if (net->contacts_error && count == 0U) {
        desktop_text_draw(text, "联系人加载失败，请重试", 24.0f, 76.0f, 272.0f, 28.0f, 13.5f,
                          COL_WIFI_OFF, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
        draw_s3_button(ui, gfx, text, 100.0f, 118.0f, 120.0f, 34.0f, 12.0f,
                       "重新加载", 13.0f, COL_BTN, COL_WHITE, 0, 0.0f,
                       ACT_CONTACTS_REFRESH, true);
    } else if (count == 0U) {
        desktop_text_draw(text, "暂无联系人\n绑定设备或完成微信授权后重新进入",
                          24.0f, 64.0f, 272.0f, 48.0f, 13.0f,
                          0xABC0C9, 255, DESKTOP_TEXT_ALIGN_CENTER, true, true, false);
        draw_s3_button(ui, gfx, text, 82.0f, 126.0f, 156.0f, 34.0f, 12.0f,
                       "添加微信联系人", 13.0f, COL_BTN, COL_CYAN, 0, 0.0f,
                       ACT_ADD_WECHAT, true);
    } else {
        const unsigned first = (unsigned)ui->contacts_page * CONTACTS_PER_PAGE;
        unsigned last = first + CONTACTS_PER_PAGE;
        if (last > count) last = count;
        for (unsigned i = first; i < last; ++i) {
            const xiaotai_contact_t *c = &net->contacts.entries[i];
            const float ry = 40.0f + (float)(i - first) * 43.0f;
            const bool hov = is_hovered(ui, 16.0f, ry, 288.0f, 37.0f);
            desktop_gfx_rounded_rect(gfx, 16.0f, ry, 288.0f, 37.0f, 12.0f,
                                     hov ? COL_BTN_HOVER : COL_BTN, 255, 0, 0, 0.0f);
            if (c->type == XIAOTAI_CONTACT_VOIP) {
                desktop_gfx_wechat_source_mark(gfx, 26.0f, ry + 8.5f);
            } else {
                desktop_gfx_robot_mark(gfx, 26.0f, ry + 8.5f);
                desktop_gfx_circle(gfx, 278.0f, ry + 18.5f, 4.0f,
                                   c->online ? COL_ONLINE_DOT : COL_OFFLINE_DOT,
                                   255, 0, 0, 0.0f);
            }
            desktop_text_draw(text, c->name[0] ? c->name : c->id,
                              56.0f, ry, 200.0f, 37.0f, 13.5f,
                              COL_WHITE, 255, DESKTOP_TEXT_ALIGN_LEFT, true, false, false);
            register_hit(ui, 16.0f, ry, 288.0f, 37.0f,
                         (ui_action_t)(ACT_CONTACT_ROW_BASE + (int)i), true);
        }
    }

    char page_str[16];
    SDL_snprintf(page_str, sizeof(page_str), "%d/%u", ui->contacts_page + 1, page_count);
    draw_s3_button(ui, gfx, text, 34.0f, 180.0f, 82.0f, 36.0f, 12.0f,
                   "上一页", 13.0f, COL_BTN, COL_WHITE, 0, 0.0f,
                   ACT_CONTACTS_PREV, ui->contacts_page > 0);
    desktop_text_draw(text, page_str, 130.0f, 180.0f, 60.0f, 36.0f, 13.0f,
                      COL_HEADER, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    draw_s3_button(ui, gfx, text, 204.0f, 180.0f, 82.0f, 36.0f, 12.0f,
                   "下一页", 13.0f, COL_BTN, COL_WHITE, 0, 0.0f,
                   ACT_CONTACTS_NEXT, (unsigned)(ui->contacts_page + 1) < page_count);
}

static void room_label(desktop_text_t *text, const char *label, float x, float y, float w, uint32_t color)
{
    desktop_text_draw(text, label, x, y, w, 22, 13, color, 255,
                      DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
}

static void room_button(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text, float x, float y,
                        float width, float height, const char *label, ui_action_t action, bool enabled)
{
    uint32_t fill = action == ACT_ROOM_CONFIRM ? COL_DANGER :
                    action == ACT_ROOM_PTT && ui->ptt_held ? COL_ACCEPT : COL_BTN;
    draw_s3_button(ui, gfx, text, x, y, width, height, 10, label, 13, fill, COL_WHITE, 0, 0, action, enabled);
}

static void draw_room(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                      const desktop_network_view_t *net, const desktop_ui_gate_input_t *gate)
{
    const xiaotai_room_snapshot_t empty = {0};
    const xiaotai_room_snapshot_t *room = net ? &net->room : &empty;
    const bool online = net && net->binding == XIAOTAI_BINDING_ONLINE && net->rtc_ready && net->mqtt_ready;
    const bool ready = online && !room->request_pending;
    if (room->assigned && ui->room_step != ROOM_EXIT) ui->room_step = ROOM_MAIN;
    if (!room->assigned && ui->room_step == ROOM_EXIT) ui->room_step = ROOM_MAIN;
    const bool code = ui->room_step == ROOM_CODE;
    const bool join = ui->room_step == ROOM_PASSWORD;
    const char *title = code ? "输入6位房间号" : join ? "输入房间密码" :
                        ui->room_step == ROOM_CREATE ? "设置4位密码" : "多人对讲";
    draw_header(ui, gfx, text, title, ACT_ROOM_BACK, gate);
    if (ui->room_step == ROOM_EXIT) {
        room_label(text, "确认退出房间？", 12, 56, 296, COL_WHITE);
        room_label(text, "退出后，本设备将离开此房间。", 12, 98, 296, COL_CYAN);
        room_label(text, "再次对讲需要重新加入。", 12, 122, 296, COL_CYAN);
        room_button(ui, gfx, text, 14, 182, 140, 42, "取消", ACT_ROOM_BACK, true);
        room_button(ui, gfx, text, 166, 182, 140, 42, "退出房间", ACT_ROOM_CONFIRM, ready);
    } else if (ui->room_step != ROOM_MAIN) {
        const size_t n = strlen(ui->room_input);
        char masked[8] = {0};
        memset(masked, '*', n);
        room_label(text, code ? ui->room_input : masked, 10, 34, 300, COL_GOLD);
        if (join) room_label(text, "无密码直接点击确定", 10, 54, 300, COL_CYAN);
        const bool valid = code ? n == 6 : n == 4 || (join && n == 0);
        static const char *keys[] = {"1","2","3","4","5","6","7","8","9","删除","0","确定"};
        for (int i = 0; i < 12; ++i) {
            ui_action_t action = i == 9 ? ACT_ROOM_DELETE : i == 11 ? ACT_ROOM_OK :
                                 (ui_action_t)(ACT_ROOM_DIGIT + (i == 10 ? 0 : i + 1));
            room_button(ui, gfx, text, 12 + 100 * (i % 3), 78 + 39 * (i / 3), 96, 35,
                        keys[i], action, i == 11 ? ready && valid : i != 9 || n);
        }
    } else if (!online) {
        room_label(text, "请先完成绑定并连接平台", 12, 90, 296, COL_CYAN);
    } else if (!room->assigned) {
        room_label(text, room->request_pending ? "正在获取房间信息…" :
                   net->room_error ? "房间请求失败，请核对后重试" : "创建房间或输入房间号加入",
                   12, 60, 296, COL_CYAN);
        room_button(ui, gfx, text, 14, 104, 140, 44, "无密码创建", ACT_ROOM_OPEN, ready);
        room_button(ui, gfx, text, 166, 104, 140, 44, "有密码创建", ACT_ROOM_PRIVATE, ready);
        room_button(ui, gfx, text, 14, 160, 292, 44, "加入房间", ACT_ROOM_JOIN, ready);
    } else {
        char line[128];
        const char *status = room->talking ? "发言中" : room->joined ? "收听中" :
                             !net->audio_available ? "音频不可用" : net->room_error ? "请重新进入" : "连接中";
        SDL_snprintf(line, sizeof(line), "房间号 %s   ·   %u 人在线   ·   %s", room->room_code, room->members, status);
        room_label(text, line, 4, 36, 312, COL_CYAN);
        const unsigned pages = room->participant_count ? ((unsigned)room->participant_count + 2) / 3 : 1;
        if (ui->member_page >= pages) ui->member_page = pages - 1;
        for (unsigned i = 0; i < 3; ++i) {
            unsigned index = ui->member_page * 3 + i;
            if (index >= room->participant_count) break;
            const xiaotai_room_participant_t *person = &room->participants[index];
            room_label(text, person->self ? "我" : person->name[0] ? person->name : person->id,
                       12, 63 + i * 26, 202, COL_WHITE);
            room_label(text, person->speaking ? "发言中" : "收听", 218, 63 + i * 26, 88,
                       person->speaking ? COL_WIFI_ON : COL_HEADER);
        }
        if (pages > 1) {
            room_button(ui, gfx, text, 14, 147, 75, 30, "上一页", ACT_ROOM_PREV, ui->member_page > 0);
            room_button(ui, gfx, text, 231, 147, 75, 30, "下一页", ACT_ROOM_NEXT, ui->member_page + 1 < pages);
        }
        if (room->participant_count < room->members)
            SDL_snprintf(line, sizeof(line), "%u/%u 显示 %u/%u 人", ui->member_page + 1, pages,
                         (unsigned)room->participant_count, room->members);
        else SDL_snprintf(line, sizeof(line), "%u / %u", ui->member_page + 1, pages);
        if (pages > 1 || room->participant_count < room->members)
            room_label(text, line, 90, 151, 140, COL_HEADER);
        room_button(ui, gfx, text, 14, 184, 140, 42, "退出房间", ACT_ROOM_EXIT, ready);
        room_button(ui, gfx, text, 166, 184, 140, 42, room->talking ? "松开停止" : "按住说话",
                    ACT_ROOM_PTT, room->joined);
    }
}

static const xiaotai_contact_t *selected_target(const ui_state_t *ui, const desktop_network_view_t *net)
{
    if (!net || !net->contacts_loaded || net->contacts_error || ui->selected_contact_idx < 0 ||
        (size_t)ui->selected_contact_idx >= net->contacts.count) return NULL;
    const xiaotai_contact_t *live = &net->contacts.entries[ui->selected_contact_idx];
    const xiaotai_contact_t *old = &ui->selected_contact;
    if (live->type != old->type || strcmp(live->id, old->id) || strcmp(live->app_id, old->app_id) ||
        strcmp(live->model_id, old->model_id)) return NULL;
    return live;
}

static bool can_call(const desktop_network_view_t *net, const xiaotai_contact_t *c)
{
    return c && net && net->binding == XIAOTAI_BINDING_ONLINE && net->mqtt_ready &&
           net->audio_available && net->rtc_ready && !net->offer_generation &&
           net->owner == XIAOTAI_OWNER_NONE && net->call == XIAOTAI_STATE_WAITING &&
           c->id[0] && (c->type == XIAOTAI_CONTACT_VOIP ? c->model_id[0] != 0 : c->online);
}

static void draw_contact_detail(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                                const desktop_network_view_t *net,
                                const desktop_ui_gate_input_t *gate_in, bool camera)
{
    (void)camera;
    draw_header(ui, gfx, text, "联系人详情", ACT_CONTACTS_BACK, gate_in);
    const xiaotai_contact_t *c = selected_target(ui, net);
    if (!c) {
        desktop_text_draw(text, "联系人已更新，请返回重试", 48.0f, 88.0f, 224.0f, 28.0f, 13.5f,
                          0xABC0C9, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
        return;
    }
    desktop_text_draw(text, c->name[0] ? c->name : c->id, 24.0f, 52.0f, 272.0f, 28.0f, 16.0f,
                      COL_WHITE, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, true);
    const char *src = c->type == XIAOTAI_CONTACT_VOIP
        ? "来源：微信"
        : (c->online ? "来源：智能设备 · 在线" : "来源：智能设备 · 离线");
    desktop_text_draw(text, src, 36.0f, 86.0f, 248.0f, 24.0f, 13.0f,
                      COL_CYAN, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    const bool callable = can_call(net, c);
    draw_s3_button(ui, gfx, text, 50.0f, 128.0f, 220.0f, 46.0f, 12.0f,
                   "语音通话", 14.0f, COL_BTN, COL_WHITE, 0, 0.0f,
                   ACT_CONTACT_CALL_VOICE, callable);
#if XIAOTAI_MAC_VIDEO
    if (camera && (c->type == XIAOTAI_CONTACT_VOIP || c->type == XIAOTAI_CONTACT_DEVICE))
        draw_s3_button(ui, gfx, text, 50, 182, 220, 44, 12,
                       "视频通话", 14, COL_ACCEPT, COL_WHITE, 0, 0,
                       ACT_CONTACT_CALL_VIDEO, callable);
#endif
}

static void draw_wechat_qr(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                           const desktop_ui_gate_input_t *gate_in)
{
    /* Exact starter_product.c render_wechat_qr() */
    draw_header(ui, gfx, text, "添加微信联系人", ui->qr_from_contacts ? ACT_CONTACTS_BACK : ACT_HOME, gate_in);
    desktop_gfx_rounded_rect(gfx, 90.0f, 36.0f, 140.0f, 140.0f, 8.0f,
                             COL_WHITE, 255, 0, 0, 0.0f);
    desktop_gfx_wechat_qr(gfx, 92.0f, 38.0f, 136.0f);
    desktop_text_draw(text, "微信扫一扫，使用小程序添加", 32.0f, 180.0f, 256.0f, 20.0f, 12.5f,
                      COL_HEADER, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    draw_s3_button(ui, gfx, text, 90.0f, 204.0f, 140.0f, 28.0f, 12.0f,
                   "选择联系人", 12.5f, COL_BTN, COL_WHITE, 0, 0.0f,
                   ACT_MENU_CONTACTS, true);
}

static void draw_emojis(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                        const desktop_preferences_store_t *store,
                        const desktop_ui_gate_input_t *gate_in)
{
    /* Exact S3 21-expression catalog in 3x3 paginated grid */
    draw_header(ui, gfx, text, "表情包 21", ACT_MENU, gate_in);
    const unsigned total = desktop_ui_emoji_count();
    const unsigned pages = (total + EMOJIS_PER_PAGE - 1U) / EMOJIS_PER_PAGE;
    if (ui->emojis_page >= (int)pages) ui->emojis_page = (int)pages - 1;
    if (ui->emojis_page < 0) ui->emojis_page = 0;

    const unsigned first = (unsigned)ui->emojis_page * EMOJIS_PER_PAGE;
    unsigned last = first + EMOJIS_PER_PAGE;
    if (last > total) last = total;

    desktop_gfx_rounded_rect(gfx, 10.0f, 38.0f, 300.0f, 146.0f, 10.0f,
                             COL_SURFACE, 255, 0, 0, 0.0f);
    for (unsigned i = first; i < last; ++i) {
        const unsigned idx = i - first;
        const unsigned col = idx % 3U;
        const unsigned row = idx / 3U;
        const bool selected = (i == store->current.emoji_index);
        draw_s3_button(ui, gfx, text,
                       16.0f + (float)col * 98.0f, 44.0f + (float)row * 46.0f,
                       92.0f, 40.0f, 10.0f,
                       desktop_ui_emoji_name(i), 13.5f, COL_BTN, COL_WHITE,
                       selected ? COL_CYAN : 0, selected ? 1.5f : 0.0f,
                       (ui_action_t)(ACT_EMOJI_ITEM_BASE + (int)i), true);
    }

    char pbuf[16];
    SDL_snprintf(pbuf, sizeof(pbuf), "%d/%u", ui->emojis_page + 1, pages);
    draw_s3_button(ui, gfx, text, 34.0f, 192.0f, 82.0f, 34.0f, 12.0f,
                   "上一页", 13.0f, COL_BTN, COL_WHITE, 0, 0.0f,
                   ACT_EMOJIS_PREV, ui->emojis_page > 0);
    desktop_text_draw(text, pbuf, 130.0f, 192.0f, 60.0f, 34.0f, 13.0f,
                      COL_HEADER, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    draw_s3_button(ui, gfx, text, 204.0f, 192.0f, 82.0f, 34.0f, 12.0f,
                   "下一页", 13.0f, COL_BTN, COL_WHITE, 0, 0.0f,
                   ACT_EMOJIS_NEXT, (unsigned)(ui->emojis_page + 1) < pages);
}

static void draw_emoji_preview(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                               const desktop_ui_gate_input_t *gate_in)
{
    draw_header(ui, gfx, text, desktop_ui_emoji_name(ui->preview_emoji), ACT_EMOJIS_BACK, gate_in);
    desktop_expression_geometry_t geom = desktop_ui_expression_geometry(
        desktop_ui_emoji_key(ui->preview_emoji), XIAOTAI_AI_UI_LISTENING, 1U, false);
    desktop_gfx_face(gfx, 50.0f, 46.0f, 220.0f, 108.0f, &geom, 0U, COL_BG);
    draw_s3_button(ui, gfx, text, 89.0f, 174.0f, 142.0f, 44.0f, 12.0f,
                   "应用到主页", 14.0f, COL_BTN, COL_WHITE, COL_CYAN, 1.0f,
                   ACT_EMOJI_APPLY, true);
}

static void draw_settings(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                          const desktop_preferences_store_t *store,
                          const desktop_ui_gate_input_t *gate_in)
{
    /* Exact PRODUCT_INTERACTION_PROFILES §6.2.2 & starter_product.c render_settings() */
    const bool save_failed = (store->save_status == DESKTOP_PREF_SAVE_FAILED);
    draw_header(ui, gfx, text, save_failed ? "" : "设备设置", ACT_MENU, gate_in);
    if (save_failed) {
        draw_s3_button(ui, gfx, text, 48.0f, 3.0f, 158.0f, 28.0f, 10.0f,
                       XIAOTAI_UI_SAVE_RETRY, 12.5f, COL_DANGER, COL_WHITE, 0, 0.0f,
                       ACT_PREFS_RETRY, true);
    }

    char buf[48];
    /* Row 1: Speaker volume 0..10 (bounded, endpoints dimmed) */
    draw_s3_button(ui, gfx, text, 8.0f, 40.0f, 42.0f, 38.0f, 12.0f, "-", 18.0f,
                   COL_BTN, COL_WHITE, 0, 0.0f, ACT_VOL_DOWN,
                   store->current.volume > DESKTOP_VOLUME_MIN);
    SDL_snprintf(buf, sizeof(buf), XIAOTAI_UI_VOLUME "  %u / 10", (unsigned)store->current.volume);
    desktop_text_draw(text, buf, 56.0f, 40.0f, 208.0f, 38.0f, 13.5f,
                      COL_WHITE, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    draw_s3_button(ui, gfx, text, 270.0f, 40.0f, 42.0f, 38.0f, 12.0f, "+", 18.0f,
                   COL_BTN, COL_WHITE, 0, 0.0f, ACT_VOL_UP,
                   store->current.volume < DESKTOP_VOLUME_MAX);

    /* Row 2: Mic sensitivity 1..5 (bounded, endpoints dimmed) */
    draw_s3_button(ui, gfx, text, 8.0f, 82.0f, 42.0f, 38.0f, 12.0f, "-", 18.0f,
                   COL_BTN, COL_WHITE, 0, 0.0f, ACT_SENS_DOWN,
                   store->current.mic_sensitivity > DESKTOP_MIC_SENS_MIN);
    SDL_snprintf(buf, sizeof(buf), XIAOTAI_UI_SENSITIVITY "  %u / 5",
                 (unsigned)store->current.mic_sensitivity);
    desktop_text_draw(text, buf, 56.0f, 82.0f, 208.0f, 38.0f, 13.5f,
                      COL_WHITE, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    draw_s3_button(ui, gfx, text, 270.0f, 82.0f, 42.0f, 38.0f, 12.0f, "+", 18.0f,
                   COL_BTN, COL_WHITE, 0, 0.0f, ACT_SENS_UP,
                   store->current.mic_sensitivity < DESKTOP_MIC_SENS_MAX);

    /* Row 3: Speaker & Microphone switches */
    SDL_snprintf(buf, sizeof(buf), "扬声器：%s",
                 store->current.speaker_muted ? "已关闭" : "已开启");
    draw_s3_button(ui, gfx, text, 8.0f, 124.0f, 148.0f, 30.0f, 10.0f, buf, 12.5f,
                   COL_BTN, store->current.speaker_muted ? COL_WIFI_WAIT : COL_WHITE,
                   0, 0.0f, ACT_TOGGLE_SPEAKER, true);

    SDL_snprintf(buf, sizeof(buf), "麦克风：%s",
                 store->current.mic_muted ? "已关闭" : "已开启");
    draw_s3_button(ui, gfx, text, 164.0f, 124.0f, 148.0f, 30.0f, 10.0f, buf, 12.5f,
                   COL_BTN, store->current.mic_muted ? COL_WIFI_WAIT : COL_WHITE,
                   0, 0.0f, ACT_TOGGLE_MIC, true);

    /* Row 4: Auto-sleep & Response voice */
    SDL_snprintf(buf, sizeof(buf), "自动息屏  %s",
                 desktop_preferences_sleep_label(store->current.auto_sleep_index));
    draw_s3_button(ui, gfx, text, 8.0f, 160.0f, 148.0f, 30.0f, 10.0f, buf, 12.5f,
                   COL_BTN, COL_WHITE, 0, 0.0f, ACT_CYCLE_SLEEP, true);

    SDL_snprintf(buf, sizeof(buf), "回应声：%s",
                 store->current.response_tone ? "男声" : "女声");
    draw_s3_button(ui, gfx, text, 164.0f, 160.0f, 148.0f, 30.0f, 10.0f, buf, 12.5f,
                   COL_BTN, COL_WHITE, 0, 0.0f, ACT_TOGGLE_ACK_VOICE, true);

    /* Row 5: Network info, local sound wake and reset */
    draw_s3_button(ui,gfx,text,110,196,100,30,10,ui->sound_wake?"声唤醒：开":"声唤醒：关",
                   11.5f,COL_BTN,ui->sound_wake?COL_GOLD:COL_WHITE,0,0,ACT_SOUND_WAKE,true);
    draw_s3_button(ui, gfx, text, 8.0f, 196.0f, 96.0f, 30.0f, 10.0f, "网络信息", 12.5f,
                   COL_BTN, COL_WHITE, 0, 0.0f, ACT_OPEN_NETWORK, true);
    draw_s3_button(ui, gfx, text, 216.0f, 196.0f, 96.0f, 30.0f, 10.0f, "重置设备", 12.5f,
                   COL_BTN, 0xFF9D9D, 0, 0.0f, ACT_RESET_OPEN, true);
}

static void draw_network(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                         const desktop_preferences_store_t *store,
                         const desktop_network_view_t *net,
                         const desktop_ui_gate_input_t *gate_in)
{
    draw_header(ui, gfx, text, "网络信息", ACT_NETWORK_BACK, gate_in);

    desktop_gfx_rounded_rect(gfx, 10.0f, 38.0f, 300.0f, 152.0f, 10.0f,
                             COL_SURFACE, 255, 0, 0, 0.0f);

    const char *dev_id = (net && net->device_id[0]) ? net->device_id : "未绑定";
    const char *api_str = (net && net->binding == XIAOTAI_BINDING_ONLINE) ? "已连接" :
                          (net && net->binding != XIAOTAI_BINDING_FAILED) ? "连接中" : "未连接";
    const char *mqtt_str = (net && net->mqtt_ready) ? "已连接" : "未连接";
    const char *sdk_str = ui->sdk_found ? "已找到 TiRTC 库" : "未找到 TiRTC 库";
#if XIAOTAI_DESKTOP_THING_CONNECT
    if (desktop_tirtc_restart_required()) sdk_str = "请完全退出并重开应用";
    else if (net && net->rtc_ready) sdk_str = "TiRTC 已就绪";
#endif

    char info[320];
    SDL_snprintf(info, sizeof(info),
                 "设备 ID   %s\n"
                 "服务状态  %s  /  MQTT %s\n"
                 "语音内核  %s",
                 dev_id, api_str, mqtt_str, sdk_str);
    desktop_text_draw(text, info, 18.0f, 44.0f, 284.0f, 70.0f, 12.0f,
                      COL_WHITE, 255, DESKTOP_TEXT_ALIGN_LEFT, false, true, false);

    /* Editable HTTPS service endpoint field */
    desktop_text_draw(text, ui->cli_platform_mode ? "服务地址（由 --platform 指定）" :
                      ui->editing_endpoint ? "服务地址（输入后回车保存，ESC 取消）" : "服务地址（点击可编辑）",
                      18.0f, 118.0f, 284.0f, 18.0f, 10.5f,
                      COL_MUTED, 255, DESKTOP_TEXT_ALIGN_LEFT, true, false, false);
    const char *ep = ui->editing_endpoint ? ui->endpoint_draft :
                     store->current.endpoint[0] ? store->current.endpoint : "地址需更新，请输入 HTTPS 基址";
    draw_s3_button(ui, gfx, text, 18.0f, 138.0f, 284.0f, 28.0f, 8.0f,
                   ep[0] ? ep : "https://...", 11.0f,
                   COL_BG, COL_CYAN, ui->editing_endpoint ? COL_GOLD : COL_HINT_BORDER,
                   1.0f, ACT_EDIT_ENDPOINT, !ui->cli_platform_mode);

#if XIAOTAI_MAC_VIDEO
    draw_s3_button(ui,gfx,text,18,168,284,24,8,
                   ui->allow_watch ? "关闭网页查看与对讲" : "本次允许网页访问摄像头和麦克风",
                   11.5f,COL_BTN,ui->allow_watch ? COL_GOLD : COL_WHITE,0,0,ACT_WATCH_TOGGLE,true);
#endif
    /* Bottom action buttons */
    draw_s3_button(ui, gfx, text, 10.0f, 198.0f, 144.0f, 32.0f, 10.0f,
                   "重新连接平台", 12.5f, COL_BTN, COL_WHITE, 0, 0.0f,
                   ACT_RECONNECT_PLATFORM, true);
    draw_s3_button(ui, gfx, text, 166.0f, 198.0f, 144.0f, 32.0f, 10.0f,
                   "绑定设备", 12.5f, COL_BTN, COL_CYAN, 0, 0.0f,
                   ACT_BINDING_OPEN, net != NULL);
}

static void draw_reset_confirm(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                               const desktop_ui_gate_input_t *gate_in)
{
    /* Exact starter_product.c render_factory_reset_confirmation() */
    draw_header(ui, gfx, text, "重置设备", ACT_RESET_CANCEL, gate_in);
    desktop_text_draw(text,
                      "将清除设备 ID、设备密钥和本机设置。\n应用本体与固件不会被清除。",
                      24.0f, 64.0f, 272.0f, 76.0f, 13.5f,
                      COL_WHITE, 255, DESKTOP_TEXT_ALIGN_CENTER, true, true, false);
    draw_s3_button(ui, gfx, text, 38.0f, 174.0f, 108.0f, 42.0f, 12.0f,
                   "取消", 14.0f, COL_BTN, COL_WHITE, 0, 0.0f, ACT_RESET_CANCEL, true);
    draw_s3_button(ui, gfx, text, 174.0f, 174.0f, 108.0f, 42.0f, 12.0f,
                   "确认重置", 14.0f, COL_DANGER, COL_WHITE, 0, 0.0f, ACT_RESET_CONFIRM, true);
}

static void draw_diagnostics(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                             const desktop_devices_t *devices,
                             const desktop_preferences_store_t *store,
                             const desktop_network_view_t *net,
                             const desktop_ui_gate_input_t *gate_in,
                             Uint64 now)
{
    /* Exact starter_product.c render_diagnostics(): 资源 / 音频 / 事件 */
    draw_header(ui, gfx, text, "运行状态", ACT_MENU, gate_in);

    draw_s3_button(ui, gfx, text, 14.0f, 40.0f, 90.0f, 30.0f, 10.0f, "资源", 13.0f,
                   COL_BTN, COL_WHITE, ui->diag_tab == 0 ? COL_CYAN : 0,
                   ui->diag_tab == 0 ? 1.5f : 0.0f, ACT_DIAG_SYSTEM, true);
    draw_s3_button(ui, gfx, text, 115.0f, 40.0f, 90.0f, 30.0f, 10.0f, "音频", 13.0f,
                   COL_BTN, COL_WHITE, ui->diag_tab == 1 ? COL_CYAN : 0,
                   ui->diag_tab == 1 ? 1.5f : 0.0f, ACT_DIAG_AUDIO, true);
    draw_s3_button(ui, gfx, text, 216.0f, 40.0f, 90.0f, 30.0f, 10.0f, "事件", 13.0f,
                   COL_BTN, COL_WHITE, ui->diag_tab == 2 ? COL_CYAN : 0,
                   ui->diag_tab == 2 ? 1.5f : 0.0f, ACT_DIAG_EVENTS, true);

    desktop_gfx_rounded_rect(gfx, 8.0f, 76.0f, 304.0f, 154.0f, 10.0f,
                             COL_SURFACE, 255, 0, 0, 0.0f);

    char body[640];
    body[0] = '\0';
    if (ui->diag_tab == 0) {
        const unsigned long uptime_s = (unsigned long)((now - ui->start_ms) / 1000U);
        const char *bind_str = !net ? "离线" :
            net->binding == XIAOTAI_BINDING_ONLINE ? "已绑定在线" :
            net->binding == XIAOTAI_BINDING_WAITING_GRANT ? "等待绑定码" :
            net->binding == XIAOTAI_BINDING_FAILED ? "连接失败" : "连接中";
        SDL_snprintf(body, sizeof(body),
                     "版本  XiaoTai Desktop 0.1.0\n"
                     "界面基线  lckfb-esp32s3 2.1.6+build.180\n"
                     "运行时间  %lu s\n"
                     "绑定状态  %s\n"
                     "MQTT  %s  /  TiRTC  %s\n"
                     "设备 ID  %s\n"
                     "服务地址  %s",
                     uptime_s, bind_str,
                     (net && net->mqtt_ready) ? "在线" : "离线",
                     net && net->rtc_ready ? "就绪" : ui->sdk_found ? "未就绪" : "未找到",
                     (net && net->device_id[0]) ? net->device_id : "未绑定",
                     store->current.endpoint);
        desktop_text_draw(text, body, 16.0f, 82.0f, 288.0f, 142.0f, 11.5f,
                          COL_WHITE, 255, DESKTOP_TEXT_ALIGN_LEFT, false, true, false);
    } else if (ui->diag_tab == 1) {
        const desktop_device_info_t *mic = &devices->info[DESKTOP_MICROPHONE];
        const desktop_device_info_t *spk = &devices->info[DESKTOP_SPEAKER];
        const desktop_device_info_t *cam = &devices->info[DESKTOP_CAMERA];
        SDL_snprintf(body, sizeof(body),
                     "麦克风  %s (%d) %s\n"
                     "扬声器  %s (%d) %s\n"
                     "摄像头  %s (%d)\n"
                     "音量 %u/10 (%s)  灵敏度 %u/5 (%s)\n"
                     "AI 帧数 TX %u / RX %u",
                     device_status_zh(mic->status), mic->count, mic->name[0] ? mic->name : "",
                     device_status_zh(spk->status), spk->count, spk->name[0] ? spk->name : "",
                     device_status_zh(cam->status), cam->count,
                     (unsigned)store->current.volume, store->current.speaker_muted ? "静音" : "开",
                     (unsigned)store->current.mic_sensitivity, store->current.mic_muted ? "闭麦" : "开",
                     net ? (unsigned)net->ai_tx_frames : 0U,
                     net ? (unsigned)net->ai_rx_frames : 0U);
        desktop_text_draw(text, body, 16.0f, 82.0f, 288.0f, 108.0f, 11.2f,
                          COL_WHITE, 255, DESKTOP_TEXT_ALIGN_LEFT, false, true, false);
        draw_s3_button(ui, gfx, text, 16.0f, 194.0f, 138.0f, 28.0f, 8.0f,
                       "刷新外设", 12.0f, COL_BTN, COL_WHITE, 0, 0.0f,
                       ACT_DIAG_RESCAN, true);
        draw_s3_button(ui, gfx, text, 166.0f, 194.0f, 138.0f, 28.0f, 8.0f,
                       "授权麦克风", 12.0f, COL_BTN, COL_CYAN, 0, 0.0f,
                       ACT_DIAG_MIC_PERM, true);
    } else {
        if (ui->event_count == 0U) {
            SDL_strlcpy(body, "暂无事件记录", sizeof(body));
        } else {
            size_t pos = 0;
            for (unsigned i = ui->event_count; i > 0 && pos < sizeof(body) - 1U; --i) {
                const ui_event_t *ev = &ui->events[i - 1];
                int n = SDL_snprintf(body + pos, sizeof(body) - pos, "%lu.%01lus  %s\n",
                                     (unsigned long)(ev->at_ms / 1000U),
                                     (unsigned long)((ev->at_ms % 1000U) / 100U),
                                     ev->text);
                if (n <= 0) break;
                pos += (size_t)n;
            }
        }
        desktop_text_draw(text, body, 16.0f, 82.0f, 288.0f, 142.0f, 11.2f,
                          COL_WHITE, 255, DESKTOP_TEXT_ALIGN_LEFT, false, true, false);
    }
}

static bool draw_aquarium(ui_state_t *ui, SDL_Renderer *renderer, SDL_Texture *texture,
                          desktop_gfx_t *gfx, desktop_text_t *text,
                          aquarium_t *aquarium,
                          const desktop_network_view_t *net,
                          const desktop_ui_gate_input_t *gate_in,
                          Uint64 now)
{
    /* Exact starter_aquarium_ui.inc render_aquarium():
     * 304x192 Lua aquarium at (8, 39), top translucent bar (0, 0, 320x39),
     * bottom 3-line rolling AI caption overlay (12, 178, 296x48). */
    if (!SDL_UpdateTexture(texture, NULL, aquarium->pixels, LUA_APP_WIDTH * sizeof(uint16_t)))
        return false;
    const float s = ui->scale;
    SDL_FRect dst = {
        floorf((float)AQ_LX * s), floorf((float)AQ_LY * s),
        floorf((float)AQ_LW * s), floorf((float)AQ_LH * s),
    };
    if (!SDL_RenderTexture(renderer, texture, NULL, &dst)) return false;

    /* Top bar (exact S3 AQUA_MENU_HEIGHT=39, bg 0x102732 90% alpha) */
    desktop_gfx_rounded_rect(gfx, 0.0f, 0.0f, 320.0f, 39.0f, 0.0f,
                             0x102732, 235, 0, 0, 0.0f);
    if (ui->page == PAGE_CALL && net && net->visit_role) {
        draw_s3_button(ui, gfx, text, 6, 5, 100, 28, 10,
                       gate_in->mic_muted ? "麦克风已关" : "麦克风已开",
                       13, COL_BTN, COL_WHITE, 0, 0, ACT_AI_MIC_TOGGLE, true);
        draw_s3_button(ui, gfx, text, 230, 5, 84, 28, 10, "挂断", 14,
                       COL_DANGER, COL_WHITE, 0, 0, ACT_CALL_HANGUP, true);
        return true;
    }
    const bool back_hov = is_hovered(ui, 2.0f, 0.0f, 46.0f, 39.0f);
    if (back_hov) {
        desktop_gfx_rounded_rect(gfx, 4.0f, 4.0f, 38.0f, 31.0f, 15.0f, COL_BTN, 150, 0, 0, 0.0f);
    }
    desktop_gfx_chevron_left(gfx, 22.0f, 19.5f, COL_CYAN);
    register_hit(ui, 2.0f, 0.0f, 46.0f, 39.0f, ACT_AQUARIUM_BACK, true);

    const desktop_ai_gate_t ai_gate = desktop_ui_ai_gate(gate_in);
    const bool ai_active = (ai_gate == DESKTOP_AI_ACTIVE);
    const bool ai_enabled = desktop_ui_ai_button_enabled(ai_gate);
    draw_s3_button(ui, gfx, text, 62.0f, 5.0f, 68.0f, 28.0f, 10.0f,
                   ai_active ? "结束" : "AI", 13.0f,
                   ai_active ? COL_DANGER : COL_BTN, COL_WHITE, 0, 0.0f,
                   ACT_AQUARIUM_AI, ai_enabled);
    if (!ai_active) {
        draw_s3_button(ui, gfx, text, 236.0f, 5.0f, 76.0f, 28.0f, 10.0f,
                       "通讯录", 12.5f, COL_BTN, COL_WHITE, 0, 0.0f,
                       ACT_AQUARIUM_CONTACTS, true);
    }

    /* Bottom 3-line AI caption overlay in aquarium (exact S3 s_aqua_caption_window) */
    const char *cap = NULL;
    if (ai_active && net) {
        if (net->ai_view.caption[0]) cap = net->ai_view.caption;
        else if (net->call == XIAOTAI_STATE_AI_CONNECTING) cap = "正在连接 AI…";
        else cap = ai_phase_text(net);
    } else if (ui->notice[0] && now < ui->notice_until_ms) {
        cap = ui->notice;
    }
    if (cap && *cap) {
        desktop_gfx_rounded_rect(gfx, 12.0f, 178.0f, 296.0f, 48.0f, 8.0f,
                                 0x071727, 210, 0, 0, 0.0f);
        desktop_text_draw(text, cap, 18.0f, 181.0f, 284.0f, 42.0f, 12.0f,
                          0xF2F7FB, 255, DESKTOP_TEXT_ALIGN_CENTER, true, true, false);
    }
    return true;
}

static void draw_call(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                      const desktop_preferences_store_t *store,
                      const desktop_network_view_t *net,
                      const desktop_ui_gate_input_t *gate_in)
{
    /* Exact starter_product.c render_call() */
    const bool incoming = net && (net->offer_generation != 0 ||
                                  net->call == XIAOTAI_STATE_CALL_INCOMING);
    const bool active = net && net->call == XIAOTAI_STATE_CALL_ACTIVE;
    const bool ending = net && net->call == XIAOTAI_STATE_CALL_ENDING;
    draw_header(ui, gfx, text, net && net->wechat ? (net->video ? "微信视频" : "微信语音") : (net && net->video ? "设备视频" : "设备语音"),
                ACT_NONE, gate_in);
    const char *peer = (net && net->caller[0]) ? net->caller : "未知联系人";
    desktop_text_draw(text, peer, 24.0f, 64.0f, 272.0f, 28.0f, 16.0f,
                      COL_WHITE, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, true);
    desktop_text_draw(text,
                      ending ? "正在结束通话…" : incoming ? (net->video ? "视频来电 · 接听将开启摄像头" : "语音来电") : (active ? (net->video ? "等待对方画面" : "语音通话中") : "正在建立通话…"),
                      60.0f, 102.0f, 200.0f, 24.0f, 13.5f,
                      COL_CYAN, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    if (ending) return;
    if (incoming) {
        draw_s3_button(ui, gfx, text, 35.0f, 164.0f, 110.0f, 50.0f, 12.0f,
                       "接听", 15.0f, COL_ACCEPT, COL_WHITE, 0, 0.0f, ACT_CALL_ACCEPT, true);
        draw_s3_button(ui, gfx, text, 175.0f, 164.0f, 110.0f, 50.0f, 12.0f,
                       "拒绝", 15.0f, COL_DANGER, COL_WHITE, 0, 0.0f, ACT_CALL_REJECT, true);
#if XIAOTAI_MAC_VIDEO
    } else if (active && net->video) {
        const desktop_camera_state_t camera = desktop_video_camera(net->call_generation);
        draw_s3_button(ui, gfx, text, 8, 165, 100, 54, 22,
                       store->current.mic_muted ? "麦克风已关" : "麦克风已开",
                       13, COL_BTN, COL_WHITE, 0, 0, ACT_AI_MIC_TOGGLE, true);
        draw_s3_button(ui, gfx, text, 114, 165, 106, 54, 22,
                       camera == DESKTOP_CAMERA_ON ? "摄像头已开" :
                       camera == DESKTOP_CAMERA_OFF ? "摄像头已关" : "摄像头准备中",
                       13, COL_BTN, COL_WHITE, 0, 0, ACT_CAMERA_TOGGLE, camera != DESKTOP_CAMERA_PENDING);
        draw_s3_button(ui, gfx, text, 226, 165, 86, 54, 22, "挂断", 14,
                       COL_DANGER, COL_WHITE, 0, 0, ACT_CALL_HANGUP, true);
#endif
    } else if (active) {
        draw_s3_button(ui, gfx, text, 48.0f, 162.0f, 116.0f, 56.0f, 28.0f,
                       store->current.mic_muted ? "麦克风已关" : "麦克风已开",
                       13.0f, COL_BTN, COL_WHITE, 0, 0.0f, ACT_AI_MIC_TOGGLE, true);
        draw_s3_button(ui, gfx, text, 180.0f, 162.0f, 92.0f, 56.0f, 28.0f,
                       "挂断", 14.0f, COL_DANGER, COL_WHITE, 0, 0.0f, ACT_CALL_HANGUP, true);
    } else {
        draw_s3_button(ui, gfx, text, 110.0f, 162.0f, 100.0f, 52.0f, 26.0f,
                       "取消", 14.0f, COL_DANGER, COL_WHITE, 0, 0.0f, ACT_CALL_HANGUP, true);
    }
}

static const char *wx_failure(int code)
{
    switch (code) {
    case -1: return "微信呼叫服务未响应";
    case -2: return "微信呼叫未返回有效编号";
    case 40000: return "微信呼叫参数未通过校验";
    case 40205: return "微信通话授权无效";
    case 40900: return "呼叫冲突，请稍后再试";
    case 50002: return "微信接口调用失败";
    case 50003: return "音视频服务调用失败";
    case 6006: return "设备已解绑";
    default: return "微信呼叫请求失败";
    }
}

static void draw_call_result(ui_state_t *ui, desktop_gfx_t *gfx, desktop_text_t *text,
                             const desktop_ui_gate_input_t *gate_in)
{
    draw_header(ui, gfx, text, "通话结果", ACT_HOME, gate_in);
    desktop_text_draw(text, ui->call_result[0] ? ui->call_result : "通话已结束",
                      24.0f, 88.0f, 272.0f, 28.0f, 15.0f,
                      COL_WHITE, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
    desktop_text_draw(text, "即将返回首页", 80.0f, 132.0f, 160.0f, 22.0f, 13.0f,
                      COL_CYAN, 255, DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
}

/* ── Main Render Dispatch ───────────────────────────────────────────────── */

static bool draw_app(ui_state_t *ui, SDL_Renderer *renderer, SDL_Texture *texture,
                     desktop_gfx_t *gfx, desktop_text_t *text,
                     aquarium_t *aquarium,
                     const desktop_devices_t *devices,
                     const desktop_preferences_store_t *store,
                     const desktop_network_view_t *net)
{
    int out_w = WIN_W, out_h = WIN_H;
    SDL_GetRenderOutputSize(renderer, &out_w, &out_h);
    const float sx = (float)out_w / (float)LOGICAL_W;
    const float sy = (float)out_h / (float)LOGICAL_H;
    const float scale = sx < sy ? sx : sy;
    ui->scale = scale > 0.5f ? scale : 2.0f;
    ui->vp_x = floorf(((float)out_w - (float)LOGICAL_W * ui->scale) * 0.5f);
    ui->vp_y = floorf(((float)out_h - (float)LOGICAL_H * ui->scale) * 0.5f);
    desktop_gfx_set_scale(gfx, ui->scale);
    desktop_text_set_scale(text, ui->scale);

    SDL_SetRenderViewport(renderer, NULL);
    desktop_gfx_fill_bg(gfx, COL_BG);

    SDL_Rect vp = {
        (int)ui->vp_x, (int)ui->vp_y,
        (int)lroundf((float)LOGICAL_W * ui->scale),
        (int)lroundf((float)LOGICAL_H * ui->scale),
    };
    SDL_SetRenderViewport(renderer, &vp);

    ui->button_count = 0;
    const Uint64 now = SDL_GetTicks();
    const desktop_ui_gate_input_t gate_in = make_gate_input(devices, store, net);

    switch (ui->page) {
    case PAGE_HOME_FACE:
    case PAGE_HOME_CLOCK:
        draw_home(ui, gfx, text, devices, store, net, &gate_in, now);
        break;
    case PAGE_MENU:
        draw_menu(ui, gfx, text, &gate_in);
        break;
    case PAGE_BINDING:
        draw_binding(ui, gfx, text, net, &gate_in);
        break;
    case PAGE_AI_CHAT:
        draw_ai_chat(ui, gfx, text, store, net, &gate_in, now);
        break;
    case PAGE_CONTACTS:
        draw_contacts(ui, gfx, text, net, &gate_in);
        break;
    case PAGE_ROOM:
        draw_room(ui, gfx, text, net, &gate_in);
        break;
    case PAGE_CONTACT_DETAIL:
        draw_contact_detail(ui, gfx, text, net, &gate_in, devices->info[DESKTOP_CAMERA].count > 0);
        break;
    case PAGE_WECHAT_QR:
        draw_wechat_qr(ui, gfx, text, &gate_in);
        break;
    case PAGE_EMOJIS:
        draw_emojis(ui, gfx, text, store, &gate_in);
        break;
    case PAGE_EMOJI_PREVIEW:
        draw_emoji_preview(ui, gfx, text, &gate_in);
        break;
    case PAGE_SETTINGS:
        draw_settings(ui, gfx, text, store, &gate_in);
        break;
    case PAGE_NETWORK:
        draw_network(ui, gfx, text, store, net, &gate_in);
        break;
    case PAGE_RESET_CONFIRM:
        draw_reset_confirm(ui, gfx, text, &gate_in);
        break;
    case PAGE_DIAGNOSTICS:
        draw_diagnostics(ui, gfx, text, devices, store, net, &gate_in, now);
        break;
    case PAGE_AQUARIUM:
        if (!draw_aquarium(ui, renderer, texture, gfx, text, aquarium, net, &gate_in, now))
            return false;
        break;
    case PAGE_CALL:
        if (net && (net->offer_generation != ui->displayed_offer || net->call_generation != ui->displayed_call)) {
            ui->pressed = false;
            ui->displayed_offer = net->offer_generation;
            ui->displayed_call = net->call_generation;
        }
        if (net && net->visit_role && ui->return_page == PAGE_AQUARIUM) {
            if (!draw_aquarium(ui, renderer, texture, gfx, text, aquarium, net, &gate_in, now))
                return false;
            break;
        }
        draw_call(ui, gfx, text, store, net, &gate_in);
#if XIAOTAI_MAC_VIDEO
        if (net && net->video && net->call == XIAOTAI_STATE_CALL_ACTIVE) {
            desktop_gfx_rounded_rect(gfx, 0, 30, 320, 129, 0, COL_BG, 255, 0, 0, 0);
            desktop_text_draw(text, "等待对方画面", 80, 80, 160, 24, 13, COL_MUTED, 255,
                              DESKTOP_TEXT_ALIGN_CENTER, true, false, false);
            if (ui->video_generation != net->call_generation) {
                ui->video_generation = net->call_generation;
                ui->video_angle = 0;
            }
            desktop_video_draw(renderer, ui->scale, net->call_generation, ui->video_angle);
            if (!net->wechat)
                draw_s3_button(ui, gfx, text, 266, 34, 48, 48, 12, "旋转", 12,
                               COL_BTN, COL_WHITE, 0, 0, ACT_VIDEO_ROTATE, true);
        }
#endif
        break;
    case PAGE_CALL_RESULT:
        draw_call_result(ui, gfx, text, &gate_in);
        break;
    }

    if (ui->page != PAGE_AQUARIUM) {
        draw_notice_toast(ui, gfx, text, now);
    }
#if XIAOTAI_MAC_VIDEO
    if (net && net->owner == XIAOTAI_OWNER_STREAM) {
        char status[80];
        SDL_snprintf(status,sizeof(status),"● 远程查看 %u 路 · 停止",net->watch_count);
        draw_s3_button(ui,gfx,text,74,2,172,25,8,status,12,
                       COL_DANGER,COL_WHITE,0,0,ACT_WATCH_STOP,true);
    }
#endif
    if (ui->console.open) {
        ui->button_count = 0;
        if (net && net->owner == XIAOTAI_OWNER_STREAM) register_hit(ui, 74, 2, 172, 25, ACT_WATCH_STOP, true);
        const desktop_console_t *c = &ui->console;
        desktop_gfx_rounded_rect(gfx,3,29,314,209,9,COL_BG,255,COL_CYAN,255,1);
        desktop_text_draw(text,c->offset ? "历史日志" : "实时日志",12,33,62,20,12,COL_CYAN,255,
                          DESKTOP_TEXT_ALIGN_LEFT,true,false,false);
        draw_s3_button(ui,gfx,text,77,33,55,21,6,"复制",11,COL_BTN,COL_WHITE,0,0,ACT_DEBUG_COPY,true);
        draw_s3_button(ui,gfx,text,137,33,92,21,6,"日志目录",11,COL_BTN,COL_WHITE,0,0,ACT_DEBUG_FOLDER,true);
        draw_s3_button(ui,gfx,text,234,33,75,21,6,"关闭 Esc",11,COL_BTN,COL_WHITE,0,0,ACT_DEBUG,true);
        for (unsigned row=0;row<5;row++) {
            const char *entry=console_recent(c,c->offset+row);
            if (!entry) break;
            desktop_text_draw(text,entry,12,113-row*14,296,14,10,row ? COL_MUTED : COL_WHITE,255,
                              DESKTOP_TEXT_ALIGN_LEFT,false,false,false);
        }
        /* Lay out the three reply lines explicitly. CoreText and GDI have different leading. */
        char reply[sizeof(c->reply)];
        SDL_strlcpy(reply,*c->reply ? c->reply : "输入设备指令或点帮助，滚轮查看历史日志",sizeof(reply));
        char *line=reply;
        for (int row=0;row<3 && line;row++) {
            char *next=strchr(line,'\n');
            if (next) *next++=0;
            desktop_text_draw(text,line,12,129+row*15,296,15,11,COL_WHITE,255,
                              DESKTOP_TEXT_ALIGN_LEFT,true,false,false);
            line=next;
        }
        draw_s3_button(ui,gfx,text,11,177,65,22,6,"帮助",11,COL_BTN,COL_CYAN,0,0,ACT_DEBUG_HELP,true);
        draw_s3_button(ui,gfx,text,81,177,65,22,6,"状态",11,COL_BTN,COL_CYAN,0,0,ACT_DEBUG_STATUS,true);
        desktop_text_draw(text,"设备指令 · Enter 发送",151,177,157,22,11,COL_MUTED,255,
                          DESKTOP_TEXT_ALIGN_RIGHT,false,false,false);
        desktop_gfx_rounded_rect(gfx,10,203,238,28,6,COL_SURFACE,255,0,0,0);
        char prompt[224];
        const char *start=c->line;
        if (strstr(start,"tirtc-set") || strstr(start,"wifi-set") || strstr(start,"room-join"))
            start="••••••";
        if (strlen(start)>30) {
            start+=strlen(start)-30;
            while ((*start & 0xc0)==0x80) ++start;
        }
        SDL_snprintf(prompt,sizeof(prompt),"> %s_",start);
        desktop_text_draw(text,prompt,15,203,228,28,12,COL_CYAN,255,DESKTOP_TEXT_ALIGN_LEFT,true,false,false);
        draw_s3_button(ui,gfx,text,253,203,56,28,6,"发送",12,COL_ACCEPT,COL_WHITE,0,0,ACT_DEBUG_SEND,true);
    }
    return SDL_RenderPresent(renderer);
}

/* ── Action Dispatcher ──────────────────────────────────────────────────── */

static void stop_diagnostic_audio(desktop_devices_t *devices)
{
    if (!devices) return;
    if (devices->requested[DESKTOP_MICROPHONE]) desktop_devices_toggle(devices, DESKTOP_MICROPHONE);
    if (devices->requested[DESKTOP_SPEAKER]) desktop_devices_toggle(devices, DESKTOP_SPEAKER);
}

static void trigger_ai_start(ui_state_t *ui, desktop_devices_t *devices,
                             const desktop_preferences_store_t *prefs,
                             desktop_network_t *network,
                             const desktop_network_view_t *net,
                             bool open_chat_page)
{
    const desktop_ui_gate_input_t gi = make_gate_input(devices, prefs, net);
    const desktop_ai_gate_t gate = desktop_ui_ai_gate(&gi);
    if (gate == DESKTOP_AI_ACTIVE) {
        if (open_chat_page) ui->page = PAGE_AI_CHAT;
        return;
    }
    if (gate != DESKTOP_AI_READY) {
        set_notice(ui, desktop_ui_ai_gate_reason(gate), 3200);
        return;
    }
#if XIAOTAI_DESKTOP_THING_CONNECT
    stop_diagnostic_audio(devices);
    ui->ai_history = (xiaotai_ai_history_t){0};
    ui->ai_started_from_aquarium = (ui->page == PAGE_AQUARIUM);
    desktop_network_action(network, DESKTOP_NETWORK_AI_START, 0);
    log_ui_event(ui, "发起 AI 语音对讲");
    if (open_chat_page) ui->page = PAGE_AI_CHAT;
#else
    (void)network;
    set_notice(ui, "当前构建未启用 Thing Connect 联网模块", 3200);
#endif
}

static void stop_prompt(ui_state_t *ui)
{
    if (ui->prompt) SDL_DestroyAudioStream(ui->prompt);
    ui->prompt=NULL;
}

static bool preview_prompt(ui_state_t *ui, bool male, unsigned volume)
{
    stop_prompt(ui);
    if (!volume) return true;
    SDL_IOStream *wav=SDL_IOFromConstMem(male ? ack_male : ack_female,
                                        male ? sizeof(ack_male) : sizeof(ack_female));
    SDL_AudioSpec spec;
    Uint8 *pcm=NULL;
    Uint32 bytes=0;
    if (!wav || !SDL_LoadWAV_IO(wav,true,&spec,&pcm,&bytes)) return false;
    if (spec.freq==8000 && spec.channels==1 && spec.format==SDL_AUDIO_S16LE && bytes && bytes<64000)
        ui->prompt=SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,&spec,NULL,NULL);
    bool ok=ui->prompt && SDL_SetAudioStreamGain(ui->prompt,volume/10.0f) &&
        SDL_PutAudioStreamData(ui->prompt,pcm,(int)bytes) && SDL_FlushAudioStream(ui->prompt) &&
        SDL_ResumeAudioStreamDevice(ui->prompt);
    SDL_free(pcm);
    if (!ok) stop_prompt(ui);
    ui->prompt_end=SDL_GetTicks()+bytes/16+200;
    return ok;
}

static void handle_action(ui_state_t *ui, ui_action_t action, SDL_Window *window,
                          desktop_devices_t *devices,
                          desktop_preferences_store_t *prefs,
                          desktop_network_t **connection,
                          const desktop_network_view_t *net)
{
    desktop_network_t *network = connection ? *connection : NULL;
    if (ui->editing_endpoint && action != ACT_EDIT_ENDPOINT) {
        ui->editing_endpoint = false;
        SDL_StopTextInput(window);
    }

    switch (action) {
    case ACT_NONE:
        break;
    case ACT_HOME:
        ui->page = PAGE_HOME_FACE;
        break;
    case ACT_HOME_TOGGLE_CLOCK:
        ui->page = (ui->page == PAGE_HOME_FACE) ? PAGE_HOME_CLOCK : PAGE_HOME_FACE;
        break;
    case ACT_HOME_TAP_FACE:
        if (net && net->owner == XIAOTAI_OWNER_AI) {
#if XIAOTAI_DESKTOP_THING_CONNECT
            if (network) desktop_network_action(network, DESKTOP_NETWORK_AI_STOP, 0);
#endif
        } else {
            trigger_ai_start(ui, devices, prefs, network, net, false);
        }
        break;
    case ACT_MENU:
        ui->page = PAGE_MENU;
        break;
    case ACT_MENU_AI:
        trigger_ai_start(ui, devices, prefs, network, net, true);
        break;
    case ACT_CONTACTS_EXIT:
        ui->page = ui->contacts_from_play ? PAGE_AQUARIUM : PAGE_MENU;
        break;
    case ACT_AQUARIUM_CONTACTS:
    case ACT_MENU_CONTACTS:
        if (ui->page != PAGE_WECHAT_QR || !ui->qr_from_contacts)
            ui->contacts_from_play = action == ACT_AQUARIUM_CONTACTS;
        ui->page = PAGE_CONTACTS;
        ui->contacts_page = 0;
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network && net && net->binding == XIAOTAI_BINDING_ONLINE) {
            desktop_network_action(network, DESKTOP_NETWORK_REFRESH_CONTACTS, 0);
        }
#endif
        break;
    case ACT_MENU_ROOM:
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (desktop_network_room(network, XIAOTAI_ROOM_ACTION_SYNC, NULL, NULL)) {
            stop_diagnostic_audio(devices);
            ui->page = PAGE_ROOM;
            ui->room_step = ROOM_MAIN;
            ui->member_page = 0;
            ui->room_visible = true;
        } else set_notice(ui, "请先连接平台并结束其他会话", 2400);
#endif
        break;
    case ACT_ROOM_BACK:
        if (ui->room_step == ROOM_MAIN) ui->page = PAGE_MENU;
        ui->room_step = ROOM_MAIN;
        memset(ui->room_input, 0, sizeof(ui->room_input));
        break;
    case ACT_ROOM_EXIT: ui->room_step = ROOM_EXIT; break;
    case ACT_ROOM_PREV: if (ui->member_page) --ui->member_page; break;
    case ACT_ROOM_NEXT: ++ui->member_page; break;
    case ACT_ROOM_JOIN:
    case ACT_ROOM_PRIVATE:
        ui->room_step = action == ACT_ROOM_JOIN ? ROOM_CODE : ROOM_CREATE;
        memset(ui->room_input, 0, sizeof(ui->room_input));
        break;
    case ACT_ROOM_DELETE: {
        const size_t n = strlen(ui->room_input);
        if (n) ui->room_input[n - 1] = 0;
        break;
    }
    case ACT_ROOM_OPEN:
    case ACT_ROOM_OK:
    case ACT_ROOM_CONFIRM: {
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (ui->room_step == ROOM_CODE) {
            if (strlen(ui->room_input) != 6) break;
            SDL_strlcpy(ui->room_code, ui->room_input, sizeof(ui->room_code));
            memset(ui->room_input, 0, sizeof(ui->room_input));
            ui->room_step = ROOM_PASSWORD;
            break;
        }
        if (ui->room_step == ROOM_PASSWORD && ui->room_input[0] && strlen(ui->room_input) != 4) break;
        if (ui->room_step == ROOM_CREATE && strlen(ui->room_input) != 4) break;
        const xiaotai_room_action_t intent = action == ACT_ROOM_CONFIRM ? XIAOTAI_ROOM_ACTION_LEAVE :
            ui->room_step == ROOM_PASSWORD ? XIAOTAI_ROOM_ACTION_JOIN : XIAOTAI_ROOM_ACTION_CREATE;
        if (desktop_network_room(network, intent, ui->room_code,
                                 action == ACT_ROOM_OK ? ui->room_input : NULL)) {
            ui->room_step = ROOM_MAIN;
            memset(ui->room_input, 0, sizeof(ui->room_input));
        } else set_notice(ui, "房间请求失败，请重试", 2400);
#endif
        break;
    }
    case ACT_ROOM_PTT:
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (prefs->current.mic_muted) set_notice(ui, "请先打开麦克风", 1800);
        else if (!ui->console.open && ui->page == PAGE_ROOM)
            ui->ptt_held = desktop_network_room(network, XIAOTAI_ROOM_ACTION_TALK_START, NULL, NULL);
#endif
        break;
    case ACT_MENU_EMOJIS:
        ui->page = PAGE_EMOJIS;
        ui->emojis_page = (int)(prefs->current.emoji_index / EMOJIS_PER_PAGE);
        break;
    case ACT_MENU_SETTINGS:
        ui->page = PAGE_SETTINGS;
        break;
    case ACT_MENU_DIAGNOSTICS:
        ui->page = PAGE_DIAGNOSTICS;
        break;
    case ACT_DEBUG:
        if (!ui->console.open) console_toggle(&ui->console,window);
        break;
    case ACT_MENU_AQUARIUM:
        ui->page = PAGE_AQUARIUM;
        log_ui_event(ui, "进入电子鱼缸");
        break;
    case ACT_AI_HINT: {
        const desktop_ui_gate_input_t gate = make_gate_input(devices, prefs, net);
        set_notice(ui, desktop_ui_ai_gate_reason(desktop_ui_ai_gate(&gate)), 2800);
        break;
    }
    case ACT_WECHAT_HINT:
        set_notice(ui, "服务未就绪，暂不可呼叫微信联系人", 2800);
        break;
    case ACT_ADD_WECHAT:
        ui->qr_from_contacts = true;
        ui->page = PAGE_WECHAT_QR;
        break;
    case ACT_WECHAT_QUICK: {
        ui->qr_from_contacts = false;
        const desktop_ui_gate_input_t gi = make_gate_input(devices, prefs, net);
        if (!desktop_ui_wechat_quick_enabled(&gi)) {
            if (net && (net->binding == XIAOTAI_BINDING_WAITING_GRANT ||
                        net->binding == XIAOTAI_BINDING_WAITING_ACK)) {
                ui->page = PAGE_BINDING;
            } else {
                set_notice(ui, "服务未就绪，暂不可呼叫微信联系人", 2800);
            }
            break;
        }
#if XIAOTAI_DESKTOP_THING_CONNECT
        xiaotai_contact_t first_wx;
        if (!net || !net->contacts_loaded || net->contacts_error) {
            desktop_network_action(network, DESKTOP_NETWORK_REFRESH_CONTACTS, 0);
            set_notice(ui, "正在刷新通讯录，请稍后重试", 2200);
        } else if (xiaotai_contacts_first_of_type(&net->contacts, XIAOTAI_CONTACT_VOIP, &first_wx) != XIAOTAI_CONTACT_MATCH_OK) {
            ui->page = PAGE_WECHAT_QR;
            log_ui_event(ui, "无微信联系人，显示扫码引导");
        } else {
            if (!can_call(net, &first_wx)) {
                set_notice(ui, "请检查音频设备、微信授权与连接", 2800);
                break;
            }
            stop_diagnostic_audio(devices);
#if XIAOTAI_MAC_VIDEO
            const bool video = devices->info[DESKTOP_CAMERA].count > 0;
            if (video && !desktop_video_permission(true)) {
                set_notice(ui, "视频呼叫需要摄像头权限，请授权后重试", 3000);
                break;
            }
            if (!desktop_network_dial_media(network, &first_wx, video))
#else
            if (!desktop_network_dial(network, &first_wx))
#endif
                set_notice(ui, "无法呼叫，请检查音频设备与微信授权", 2800);
        }
#else
        ui->page = PAGE_WECHAT_QR;
#endif
        break;
    }
    case ACT_AI_START:
        trigger_ai_start(ui, devices, prefs, network, net, true);
        break;
    case ACT_AI_STOP:
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network) {
            desktop_network_action(network, DESKTOP_NETWORK_AI_STOP, 0);
            log_ui_event(ui, "主动结束 AI 对讲");
        }
#endif
        break;
    case ACT_AI_BACK:
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network && net && net->owner == XIAOTAI_OWNER_AI) {
            desktop_network_action(network, DESKTOP_NETWORK_AI_STOP, 0);
        }
#endif
        ui->page = PAGE_MENU;
        break;
    case ACT_AI_MIC_TOGGLE:
        prefs->current.mic_muted = !prefs->current.mic_muted;
        (void)desktop_preferences_store_save(prefs);
        log_ui_event(ui, prefs->current.mic_muted ? "关闭麦克风" : "开启麦克风");
        break;
    case ACT_BINDING_OPEN:
        ui->return_page = (ui->page == PAGE_NETWORK) ? PAGE_NETWORK : PAGE_HOME_FACE;
        ui->page = PAGE_BINDING;
        break;
    case ACT_BINDING_BACK:
        ui->page = (ui->return_page == PAGE_NETWORK) ? PAGE_NETWORK : PAGE_HOME_FACE;
        break;
    case ACT_BINDING_CONFIRM:
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network) {
            desktop_network_pairing(network, DESKTOP_PAIRING_USER_CONFIRMED);
            log_ui_event(ui, "确认重新绑定");
        }
#endif
        break;
    case ACT_BINDING_RETRY:
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network) {
            desktop_network_pairing(network, DESKTOP_PAIRING_RETRY);
            log_ui_event(ui, "请求刷新绑定验证码");
        }
#endif
        break;
    case ACT_CONTACTS_PREV:
        if (ui->contacts_page > 0) --ui->contacts_page;
        break;
    case ACT_CONTACTS_NEXT:
        ++ui->contacts_page;
        break;
    case ACT_CONTACTS_BACK:
        ui->page = PAGE_CONTACTS;
        break;
    case ACT_CONTACTS_REFRESH:
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network) desktop_network_action(network, DESKTOP_NETWORK_REFRESH_CONTACTS, 0);
#endif
        break;
    case ACT_CONTACT_CALL_VIDEO:
        if (!can_call(net, selected_target(ui, net))) break;
#if XIAOTAI_MAC_VIDEO
        if (!desktop_video_permission(true)) {
            set_notice(ui, "请连接摄像头并授权后重试", 3000);
            break;
        }
        stop_diagnostic_audio(devices);
        if (!desktop_network_dial_media(network, selected_target(ui, net), true))
            set_notice(ui, "无法发起视频通话", 2800);
#endif
        break;
    case ACT_CONTACT_CALL_VOICE:
        if (!can_call(net, selected_target(ui, net))) break;
#if XIAOTAI_DESKTOP_THING_CONNECT
        stop_diagnostic_audio(devices);
        if (!desktop_network_dial(network, selected_target(ui, net)))
            set_notice(ui, "无法呼叫，请检查音频设备与联系人", 2800);
#endif
        break;
    case ACT_EMOJIS_PREV:
        if (ui->emojis_page > 0) --ui->emojis_page;
        break;
    case ACT_EMOJIS_NEXT:
        ++ui->emojis_page;
        break;
    case ACT_EMOJIS_BACK:
        ui->page = PAGE_EMOJIS;
        break;
    case ACT_EMOJI_APPLY:
        prefs->current.emoji_index = (uint8_t)ui->preview_emoji;
        (void)desktop_preferences_store_save(prefs);
        ui->page = PAGE_HOME_FACE;
        set_notice(ui, "已应用主页表情", 2000);
        break;
    case ACT_VOL_DOWN:
        if (desktop_preferences_step_volume(&prefs->current, -1))
            (void)desktop_preferences_store_save(prefs);
        break;
    case ACT_VOL_UP:
        if (desktop_preferences_step_volume(&prefs->current, 1))
            (void)desktop_preferences_store_save(prefs);
        break;
    case ACT_SENS_DOWN:
        if (desktop_preferences_step_mic_sensitivity(&prefs->current, -1))
            (void)desktop_preferences_store_save(prefs);
        break;
    case ACT_SENS_UP:
        if (desktop_preferences_step_mic_sensitivity(&prefs->current, 1))
            (void)desktop_preferences_store_save(prefs);
        break;
    case ACT_TOGGLE_SPEAKER:
        prefs->current.speaker_muted = !prefs->current.speaker_muted;
        (void)desktop_preferences_store_save(prefs);
        break;
    case ACT_TOGGLE_MIC:
        prefs->current.mic_muted = !prefs->current.mic_muted;
        (void)desktop_preferences_store_save(prefs);
        break;
    case ACT_SOUND_WAKE:
        if (ui->sound_wake) ui->sound_wake=false;
        else if (prefs->current.mic_muted) set_notice(ui,"请先开启麦克风",2200);
        else {
            ui->sound_wake=true;
            set_notice(ui,"首页将使用麦克风，仅本机检测音量",3200);
        }
        break;
    case ACT_CYCLE_SLEEP:
        prefs->current.auto_sleep_index =
            (uint8_t)((prefs->current.auto_sleep_index + 1U) % DESKTOP_SLEEP_COUNT);
        (void)desktop_preferences_store_save(prefs);
        break;
    case ACT_TOGGLE_ACK_VOICE:
        prefs->current.response_tone = !prefs->current.response_tone;
        if ((!net || (!net->offer_generation && net->owner==XIAOTAI_OWNER_NONE)) &&
            !preview_prompt(ui,prefs->current.response_tone,
                            prefs->current.speaker_muted ? 0 : prefs->current.volume))
            set_notice(ui,"无法试听，请检查扬声器",2500);
        (void)desktop_preferences_store_save(prefs);
        break;
    case ACT_PREFS_RETRY:
        if (desktop_preferences_store_save(prefs)) set_notice(ui, "设置已保存", 2000);
        break;
    case ACT_OPEN_NETWORK:
        ui->return_page = (ui->page == PAGE_SETTINGS) ? PAGE_SETTINGS : PAGE_HOME_FACE;
        ui->page = PAGE_NETWORK;
        break;
    case ACT_NETWORK_BACK:
        ui->page = (ui->return_page == PAGE_SETTINGS) ? PAGE_SETTINGS : PAGE_HOME_FACE;
        break;
    case ACT_WATCH_STOP:
        ui->allow_watch=false;
        break;
    case ACT_WATCH_TOGGLE:
#if XIAOTAI_MAC_VIDEO
        if (ui->allow_watch) ui->allow_watch=false;
        else if (!net || net->binding!=XIAOTAI_BINDING_ONLINE || !net->audio_available)
            set_notice(ui,"请先上线并检查音频设备",3000);
        else if (!desktop_video_permission(true))
            set_notice(ui,"请允许摄像头访问后重试",3000);
        else ui->allow_watch=true;
#endif
        break;
    case ACT_EDIT_ENDPOINT:
        if (ui->cli_platform_mode) break;
        ui->editing_endpoint = true;
        SDL_strlcpy(ui->endpoint_draft, prefs->current.endpoint, sizeof(ui->endpoint_draft));
        SDL_StartTextInput(window);
        break;
    case ACT_RECONNECT_PLATFORM:
        ui->allow_watch=false;
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (!ui->sdk_found) ui->sdk_found = desktop_network_find_sdk(ui->sdk_path, sizeof(ui->sdk_path));
        if (!ui->sdk_found) {
            set_notice(ui, "未找到 TiRTC v2.6.3 库，无法联网", 3500);
            break;
        }
        if (!desktop_preferences_endpoint_valid(prefs->current.endpoint)) {
            set_notice(ui, "服务地址须为有效的 https:// URL", 3500);
            break;
        }
        desktop_network_close(*connection);
        ui->last_auto_binding_code[0] = '\0';
        *connection = NULL;
        if (desktop_tirtc_restart_required()) {
            set_notice(ui, "请完全退出并重开应用", 6000);
            break;
        }
        *connection = desktop_network_open(prefs->current.endpoint, ui->sdk_path);
        ui->page = PAGE_HOME_FACE;
        set_notice(ui, *connection ? "正在重新连接小钛平台…" : "无法启动平台连接", 3000);
#else
        set_notice(ui, "当前构建未启用 Thing Connect", 3000);
#endif
        break;
    case ACT_RESET_OPEN:
        ui->page = PAGE_RESET_CONFIRM;
        break;
    case ACT_RESET_CANCEL:
        ui->page = PAGE_SETTINGS;
        break;
    case ACT_RESET_CONFIRM:
        ui->sound_wake=ui->allow_watch=false;
        if (desktop_preferences_store_begin_reset(prefs)) {
#if XIAOTAI_DESKTOP_THING_CONNECT
            desktop_network_close(*connection);
            *connection = NULL;
            const bool id_ok = desktop_identity_clear();
#else
            const bool id_ok = true;
#endif
            const bool pref_ok = id_ok && desktop_preferences_store_clear(prefs);
            desktop_preferences_store_end_reset(prefs);
            ui->last_auto_binding_code[0] = '\0';
            ui->ai_history = (xiaotai_ai_history_t){0};
            ui->page = PAGE_HOME_FACE;
            if (pref_ok) {
                set_notice(ui, "已重置设备设置与绑定凭据", 3500);
#if XIAOTAI_DESKTOP_THING_CONNECT
                if (ui->sdk_found) {
                    *connection = desktop_network_open(prefs->current.endpoint, ui->sdk_path);
                }
#endif
            } else {
                set_notice(ui, "重置失败，请重试", 3500);
            }
        }
        break;
    case ACT_DIAG_SYSTEM:
        ui->diag_tab = 0;
        break;
    case ACT_DIAG_AUDIO:
        ui->diag_tab = 1;
        break;
    case ACT_DIAG_EVENTS:
        ui->diag_tab = 2;
        break;
    case ACT_DIAG_RESCAN:
        desktop_devices_rescan(devices);
        set_notice(ui, "已重新扫描音视频外设", 2200);
        break;
    case ACT_DIAG_MIC_PERM:
        if (!devices->requested[DESKTOP_MICROPHONE]) desktop_devices_toggle(devices, DESKTOP_MICROPHONE);
        desktop_devices_update(devices);
        if (devices->requested[DESKTOP_MICROPHONE] &&
            devices->info[DESKTOP_MICROPHONE].status == DESKTOP_DEVICE_OPEN) {
            desktop_devices_toggle(devices, DESKTOP_MICROPHONE);
        }
        set_notice(ui,
                   devices->info[DESKTOP_MICROPHONE].status == DESKTOP_DEVICE_DENIED
                       ? "系统已拒绝麦克风权限，请在系统设置开启"
                       : "已检测/请求麦克风权限",
                   3200);
        break;
    case ACT_AQUARIUM_BACK:
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network && net && net->owner == XIAOTAI_OWNER_AI && ui->ai_started_from_aquarium) {
            desktop_network_action(network, DESKTOP_NETWORK_AI_STOP, 0);
            ui->ai_started_from_aquarium = false;
        }
#endif
        ui->page = PAGE_MENU;
        log_ui_event(ui, "退出电子鱼缸");
        break;
    case ACT_AQUARIUM_AI:
        if (net && net->owner == XIAOTAI_OWNER_AI) {
#if XIAOTAI_DESKTOP_THING_CONNECT
            if (network) desktop_network_action(network, DESKTOP_NETWORK_AI_STOP, 0);
#endif
        } else {
            trigger_ai_start(ui, devices, prefs, network, net, false);
        }
        break;
#if XIAOTAI_MAC_VIDEO
    case ACT_VIDEO_ROTATE:
        if (net && net->video && !net->wechat && net->call == XIAOTAI_STATE_CALL_ACTIVE &&
            net->call_generation == ui->video_generation) {
            char label[48];
            ui->video_angle = (ui->video_angle + 90) % 360;
            SDL_snprintf(label, sizeof(label), "已旋转 %u°", ui->video_angle);
            set_notice(ui, label, 1000);
        }
        break;
    case ACT_CAMERA_TOGGLE:
        if (net && net->video && net->call == XIAOTAI_STATE_CALL_ACTIVE &&
            net->call_generation == ui->video_generation) {
            const desktop_camera_state_t state = desktop_video_camera(net->call_generation);
            if (state != DESKTOP_CAMERA_PENDING &&
                !desktop_video_set_camera(net->call_generation, state == DESKTOP_CAMERA_OFF))
                set_notice(ui, "请检查摄像头与系统权限", 2400);
        }
        break;
#endif
    case ACT_CALL_ACCEPT:
#if XIAOTAI_MAC_VIDEO
        if (net && net->video && !desktop_video_permission(true)) {
            set_notice(ui, "请连接摄像头并授权后接听视频", 3000);
            break;
        }
#endif
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network && net && net->offer_generation) {
            stop_diagnostic_audio(devices);
            desktop_network_intent(network, DESKTOP_NETWORK_ACCEPT, net->offer_generation);
        }
#endif
        break;
    case ACT_CALL_REJECT:
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network && net && net->offer_generation)
            desktop_network_intent(network, DESKTOP_NETWORK_REJECT, net->offer_generation);
#endif
        break;
    case ACT_CALL_HANGUP:
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network && net && net->call_generation)
            desktop_network_intent(network, DESKTOP_NETWORK_HANGUP, net->call_generation);
#endif
        break;
    default:
        if (action >= ACT_ROOM_DIGIT && action < ACT_ROOM_DIGIT + 10) {
            const size_t n = strlen(ui->room_input);
            if (n < (ui->room_step == ROOM_CODE ? 6U : 4U)) {
                ui->room_input[n] = (char)('0' + action - ACT_ROOM_DIGIT);
                ui->room_input[n + 1] = 0;
            }
        } else if (action >= ACT_CONTACT_ROW_BASE && action < ACT_EMOJI_ITEM_BASE) {
            ui->selected_contact_idx = (int)action - (int)ACT_CONTACT_ROW_BASE;
            if (!net || (size_t)ui->selected_contact_idx >= net->contacts.count) break;
            ui->selected_contact = net->contacts.entries[ui->selected_contact_idx];
            ui->page = PAGE_CONTACT_DETAIL;
        } else if (action >= ACT_EMOJI_ITEM_BASE &&
                   (unsigned)(action - ACT_EMOJI_ITEM_BASE) < desktop_ui_emoji_count()) {
            ui->preview_emoji = (unsigned)(action - ACT_EMOJI_ITEM_BASE);
            ui->page = PAGE_EMOJI_PREVIEW;
        }
        break;
    }
}

/* ── Automated Smoke & Save Tests (Preserved from #85) ──────────────────── */

static void exceed_test_frame_budget(void)
{
    SDL_Delay(12);
}

static bool smoke_hold(aquarium_t *aquarium, script_engine_t *role, int32_t elapsed,
                       const desktop_devices_t *devices)
{
    const lua_app_checkpoint_t checkpoint = aquarium->checkpoint;
    const lua_app_frame_t frame = aquarium->frame;
    const script_host_input_queue_t touch = aquarium->touch;
    int32_t saved[LUA_APP_SAVE_WORDS];
    SDL_memcpy(saved, aquarium->saved, sizeof(saved));
    role->leave_vm = exceed_test_frame_budget;
    const bool ticked = aquarium_tick(aquarium, elapsed, devices);
    role->leave_vm = NULL;
    return (ticked && aquarium->held_frames == 1 && !role->lua.vm &&
            SDL_memcmp(&aquarium->checkpoint, &checkpoint, sizeof(checkpoint)) == 0 &&
            SDL_memcmp(&aquarium->frame, &frame, sizeof(frame)) == 0 &&
            SDL_memcmp(&aquarium->touch, &touch, sizeof(touch)) == 0 &&
            SDL_memcmp(aquarium->saved, saved, sizeof(saved)) == 0) ||
           SDL_SetError("Aquarium published a timed-out frame or lost its pending input");
}

static bool save_endpoint(ui_state_t *ui, desktop_preferences_store_t *prefs)
{
    const desktop_preferences_t old = prefs->current;
    if (!desktop_preferences_set_endpoint(&prefs->current, ui->endpoint_draft)) {
        set_notice(ui, "地址格式无效，须以 https:// 开头", 3200);
    } else if (!desktop_preferences_store_save(prefs)) {
        prefs->current = old;
        set_notice(ui, "保存失败，仍使用原服务地址", 3200);
    } else {
        set_notice(ui, "服务地址已保存，点击「重新连接平台」生效", 3200);
        return true;
    }
    return false;
}


static bool smoke_test(aquarium_t *aquarium, SDL_Renderer *renderer, SDL_Texture *texture,
                       desktop_gfx_t *gfx, desktop_text_t *text)
{
    const desktop_devices_t devices = {0};
    desktop_preferences_store_t store = {0};
    desktop_preferences_defaults(&store.current);
    ui_state_t ui = {.page = PAGE_AQUARIUM, .selected_contact_idx = -1, .scale = 2.0f};
    if (!aquarium_tick(aquarium, 0, &devices) || !aquarium->frame.count) return false;
    const int32_t original_palette = aquarium->saved[2], original_growth = aquarium->saved[0];
    aquarium_canvas_pointer(aquarium, SCRIPT_TOUCH_DOWN, (float)AQ_LX + 8.0f, (float)AQ_LY + 8.0f);
    aquarium_canvas_pointer(aquarium, SCRIPT_TOUCH_UP, (float)AQ_LX + 8.0f, (float)AQ_LY + 8.0f);
    if (!aquarium_tick(aquarium, 30, &devices) ||
        !smoke_hold(aquarium, &aquarium->business, 60, &devices) ||
        !aquarium_tick(aquarium, 90, &devices)) return false;
    if (!aquarium->business.lua.vm || aquarium->saved[2] != (original_palette + 1) % 4)
        return SDL_SetError("Aquarium did not recover and apply pointer input");
    aquarium_canvas_pointer(aquarium, SCRIPT_TOUCH_DOWN, (float)AQ_LX + 58.0f, (float)AQ_LY + 80.0f);
    aquarium_canvas_pointer(aquarium, SCRIPT_TOUCH_UP, (float)AQ_LX + 58.0f, (float)AQ_LY + 80.0f);
    if (!aquarium_tick(aquarium, 120, &devices) ||
        !smoke_hold(aquarium, &aquarium->renderer, 150, &devices)) return false;
    for (int ms = 180; ms <= 3600; ms += 30)
        if (!aquarium_tick(aquarium, ms, &devices)) return false;
    if (!aquarium->renderer.lua.vm || aquarium->saved[0] != original_growth + 1)
        return SDL_SetError("Aquarium did not recover and consume exactly one pellet");
    aquarium->visit_generation = 19;
    aquarium->visit_role = 1;
    if (!aquarium_tick(aquarium, 3800, &devices) || !aquarium->visit_send ||
        memcmp(aquarium->visit_tx, "XAM1", 4))
        return SDL_SetError("Aquarium appearance missing");
    memcpy(aquarium->visit_rx, aquarium->visit_tx, 14);
    if (!aquarium_tick(aquarium, 4000, &devices) || !aquarium->checkpoint.words[56])
        return SDL_SetError("Aquarium visitor missing");
    aquarium->visit_role = aquarium->visit_generation = 0;
    if (!aquarium_tick(aquarium, 4200, &devices) || aquarium->checkpoint.words[56] ||
        aquarium->visit_send || aquarium->saved[0] != original_growth + 1)
        return SDL_SetError("Aquarium visit did not end cleanly");
    SDL_Log("Aquarium retained both timed-out frames and consumed one pellet, saved growth=%d",
            aquarium->saved[0]);
    if (!draw_app(&ui, renderer, texture, gfx, text, aquarium, &devices, &store, NULL)) return false;
    ui.page = PAGE_HOME_FACE;
    return draw_app(&ui, renderer, texture, gfx, text, aquarium, &devices, &store, NULL);
}

static bool smoke_save(aquarium_t *aquarium, SDL_Renderer *renderer, SDL_Texture *texture,
                       desktop_gfx_t *gfx, desktop_text_t *text)
{
    char path[80];
    SDL_snprintf(path, sizeof(path), "aquarium-smoke-%llu.sav",
                 (unsigned long long)SDL_GetPerformanceCounter());
    SDL_PathInfo info;
    if (SDL_GetPathInfo(path, &info)) return SDL_SetError("Save test path is already in use");
    static const char original[] = "7 120 2 0\n";
    if (!SDL_SaveFile(path, original, sizeof(original) - 1)) return false;
    aquarium->save_path = SDL_strdup(path);
    aquarium_load_save(aquarium);
    bool success = aquarium->saved[0] == 7 && aquarium->saved[1] == 120 && aquarium->saved[2] == 2 &&
                   smoke_test(aquarium, renderer, texture, gfx, text);
    if (success) {
        char *path_before_failure = aquarium->save_path;
        SDL_asprintf(&aquarium->save_path, "%s/aquarium-save", path);
        aquarium_save(aquarium);
        success = aquarium->dirty;
        SDL_free(aquarium->save_path);
        aquarium->save_path = path_before_failure;
        aquarium_save(aquarium);
        success = success && !aquarium->dirty;
    }
    aquarium_close(aquarium);
    success = success && !aquarium->business.lua.vm && !aquarium->renderer.lua.vm;
    *aquarium = (aquarium_t){0};
    aquarium_open(aquarium, false, NULL);
    aquarium->save_path = SDL_strdup(path);
    aquarium_load_save(aquarium);
    success = success && aquarium->saved[0] == 8 && aquarium->saved[1] >= 120 && aquarium->saved[2] == 3;
    SDL_RemovePath(path);
    return success || SDL_SetError("Aquarium save did not persist across restart");
}

/* ── Window Event Loop ──────────────────────────────────────────────────── */

static bool window_to_logical(SDL_Window *window, SDL_Renderer *renderer,
                              const ui_state_t *ui, float wx, float wy,
                              float *lx, float *ly)
{
    int win_w = WIN_W, win_h = WIN_H, out_w = WIN_W, out_h = WIN_H;
    SDL_GetWindowSize(window, &win_w, &win_h);
    SDL_GetRenderOutputSize(renderer, &out_w, &out_h);
    if (win_w <= 0 || win_h <= 0 || ui->scale <= 0.1f) return false;
    const float px = wx * ((float)out_w / (float)win_w);
    const float py = wy * ((float)out_h / (float)win_h);
    *lx = (px - ui->vp_x) / ui->scale;
    *ly = (py - ui->vp_y) / ui->scale;
    return true;
}

#include "desktop_commands.h"
#include "tests/ui_replay.h"

static void console_command(ui_state_t *ui, SDL_Window *window, desktop_devices_t *devices,
                            desktop_preferences_store_t *prefs, desktop_network_t **connection,
                            const desktop_network_view_t *net)
{
    desktop_console_t *c = &ui->console;
    char *line = c->line;
    if (!strncmp(line, "ap_cmd ", 7)) line += 7;
    ui_action_t act = ACT_NONE;
    c->reply[0] = 0;
    const char *message = maintenance(ui, devices, prefs, connection, net, line, &act);
    if (!message && act == ACT_NONE) {
        if (!strcmp(line, "status"))
            SDL_snprintf(c->reply, sizeof(c->reply),
                         "online=%d mqtt=%d rtc=%d error=%d\nowner=%d state=%d gen=%u\naudio=%d ai_tx=%u ai_rx=%u",
                         net->binding == XIAOTAI_BINDING_ONLINE, net->mqtt_ready, net->rtc_ready, net->error,
                         net->owner, net->call, net->call_generation, net->audio_available, net->ai_tx_frames,
                         net->ai_rx_frames);
        else if (!strcmp(line, "ai-start"))
            act = ACT_AI_START;
        else if (!strcmp(line, "ai-stop") && net->owner == XIAOTAI_OWNER_AI)
            act = ACT_AI_STOP;
        else if (!strcmp(line, "call-answer") && net->offer_generation)
            act = ACT_CALL_ACCEPT;
        else if (!strcmp(line, "call-hangup") && net->offer_generation)
            act = ACT_CALL_REJECT;
        else if (!strcmp(line, "call-hangup") && net->call_generation &&
                 (net->owner == XIAOTAI_OWNER_DEVICE_CALL || net->owner == XIAOTAI_OWNER_WECHAT_VOIP))
            act = ACT_CALL_HANGUP;
#if XIAOTAI_DESKTOP_THING_CONNECT
        else if (!strcmp(line, "room-status")) {
            SDL_snprintf(c->reply, sizeof(c->reply),
                         "assigned=%d pending=%d connecting=%d\njoined=%d talking=%d members=%u",
                         net->room.assigned, net->room.request_pending, net->room.connecting, net->room.joined,
                         net->room.talking, net->room.members);
        } else {
            bool enter_room = false;
            message = console_network(line, *connection, net, &enter_room);
            if (enter_room) ui->page = PAGE_ROOM;
        }
#else
        else
            message = "此构建未启用联网";
#endif
    }
    if (act == ACT_AI_START) {
        const desktop_ui_gate_input_t gi = make_gate_input(devices, prefs, *connection ? net : NULL);
        const desktop_ai_gate_t gate = desktop_ui_ai_gate(&gi);
        if (gate != DESKTOP_AI_READY) {
            act = ACT_NONE;
            message = gate == DESKTOP_AI_ACTIVE ? "already active" : desktop_ui_ai_gate_reason(gate);
        }
    }
    if (act != ACT_NONE) {
        handle_action(ui, act, window, devices, prefs, connection, *connection ? net : NULL);
        message = "requested";
    }
    if (message && message != c->reply) SDL_strlcpy(c->reply, message, sizeof(c->reply));
    fprintf(stdout, "%s\n", c->reply);
    fflush(stdout);
    memset(c->line, 0, sizeof(c->line));
}

static bool run_window(aquarium_t *aquarium, SDL_Window *window, SDL_Renderer *renderer, SDL_Texture *texture,
                       desktop_gfx_t *gfx, desktop_text_t *text, bool startup_test,
                       desktop_preferences_store_t *prefs, desktop_network_t **connection, ui_state_t *ui)
{
    desktop_devices_t devices;
    desktop_devices_init(&devices);
    desktop_network_view_t network_view = {0};
    bool running = true, paused = false, success = true;
    const Uint64 start = SDL_GetTicks();
    ui->last_activity=ui->start_ms = start;
    Uint64 next_frame = start, next_save = start + 15000;
    desktop_console_t *console = &ui->console;
    if (!startup_test) console_init(console);
    log_ui_event(ui, "应用启动完成");

    while (running && !console->restart) {
        SDL_Event event;
        while (!console->restart && SDL_PollEvent(&event)) {
            desktop_devices_event(&devices, &event);
            if (event.type==SDL_EVENT_MOUSE_BUTTON_UP && ui->consume_release) {
                ui->consume_release=false;
                continue;
            }
            if (event.type==SDL_EVENT_MOUSE_BUTTON_DOWN || event.type==SDL_EVENT_KEY_DOWN ||
                event.type==SDL_EVENT_WINDOW_RESTORED) {
                ui->last_activity=SDL_GetTicks();
                if (ui->idle==DESKTOP_ASLEEP && event.type!=SDL_EVENT_WINDOW_RESTORED) {
                    ui->consume_release=event.type==SDL_EVENT_MOUSE_BUTTON_DOWN;
                    ui->idle=DESKTOP_AWAKE;
                    continue;
                }
            }
            if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || event.type == SDL_EVENT_WINDOW_MOUSE_LEAVE ||
                event.type == SDL_EVENT_WINDOW_MINIMIZED || event.type == SDL_EVENT_KEY_DOWN ||
                event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) ui->pressed = false;
            const bool room_input = ui->page == PAGE_ROOM && ui->room_step != ROOM_MAIN;
#if XIAOTAI_DESKTOP_THING_CONNECT
            if (ui->ptt_held && ((event.type == SDL_EVENT_MOUSE_BUTTON_UP && event.button.button == SDL_BUTTON_LEFT) ||
                event.type == SDL_EVENT_WINDOW_FOCUS_LOST || event.type == SDL_EVENT_WINDOW_MOUSE_LEAVE ||
                event.type == SDL_EVENT_WINDOW_MINIMIZED || event.type == SDL_EVENT_KEY_DOWN ||
                (event.type == SDL_EVENT_MOUSE_MOTION && !(event.motion.state & SDL_BUTTON_LMASK)))) {
                ui->ptt_held = false;
                desktop_network_room(*connection, XIAOTAI_ROOM_ACTION_TALK_STOP, NULL, NULL);
                if (event.type == SDL_EVENT_MOUSE_BUTTON_UP) continue;
            }
#endif
            if (!network_view.offer_generation && !room_input && !ui->editing_endpoint && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
                (event.key.key == SDLK_F2 || event.key.key == SDLK_TAB || (console->open && event.key.key == SDLK_ESCAPE))) {
                console_toggle(console,window);
                continue;
            }
            if (console->open) {
                if (event.type==SDL_EVENT_WINDOW_FOCUS_LOST || event.type==SDL_EVENT_WINDOW_FOCUS_GAINED)
                    console_focus(console,window,event.type==SDL_EVENT_WINDOW_FOCUS_GAINED);
                if (console->unfocused && (event.type==SDL_EVENT_KEY_DOWN ||
                    event.type==SDL_EVENT_TEXT_INPUT || event.type==SDL_EVENT_TEXT_EDITING ||
                    event.type==SDL_EVENT_MOUSE_BUTTON_UP || event.type==SDL_EVENT_MOUSE_BUTTON_DOWN)) continue;
                if (event.type==SDL_EVENT_TEXT_EDITING) {
                    console->composing=event.edit.text && *event.edit.text;
                    continue;
                }
                if (event.type == SDL_EVENT_TEXT_INPUT) {
                    console->composing=false;
                    if (!console_append(console,event.text.text))
                        SDL_strlcpy(console->reply,"请一次输入一条短指令",sizeof(console->reply));
                    continue;
                }
                if (event.type == SDL_EVENT_KEY_DOWN) {
                    if (console->composing) continue;
                    if (event.key.key==SDLK_V && (event.key.mod & (SDL_KMOD_CTRL|SDL_KMOD_GUI))) {
                        if (!event.key.repeat) {
                            char *paste=SDL_GetClipboardText();
                            if (!console_append(console,paste))
                                SDL_strlcpy(console->reply,"请一次粘贴一条短指令",sizeof(console->reply));
                            SDL_free(paste);
                        }
                        continue;
                    }
                    if (event.key.key == SDLK_BACKSPACE && *console->line) {
                        size_t i = strlen(console->line) - 1;
                        while (i && (console->line[i] & 0xc0) == 0x80) --i;
                        console->line[i] = 0;
                    } else if (console_submit(console) && !event.key.repeat && (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER)) {
                        console_command(ui, window, &devices, prefs, connection, &network_view);
                    }
                    continue;
                }
                if (event.type == SDL_EVENT_MOUSE_WHEEL) {
                    if (event.wheel.y>0 && console->offset+5<console->count) ++console->offset;
                    if (event.wheel.y<0 && console->offset) --console->offset;
                    continue;
                }
                if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                    float x,y;
                    if (event.button.button!=SDL_BUTTON_LEFT ||
                        !window_to_logical(window,renderer,ui,event.button.x,event.button.y,&x,&y)) continue;
                    ui_action_t cmd = pointer_action(ui, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN, x, y);
                    if (cmd==ACT_DEBUG) {
                        console_toggle(console,window);
                    } else if (cmd==ACT_WATCH_STOP) ui->allow_watch=false;
                    else if (cmd==ACT_DEBUG_FOLDER || cmd==ACT_DEBUG_COPY) {
                        const char *msg=cmd==ACT_DEBUG_FOLDER ?
                            (console_folder(console) ? "已打开日志目录" : "日志目录不可用") :
                            (console_copy(console) ? "已复制近期日志" : "复制失败");
                        SDL_strlcpy(console->reply,msg,sizeof(console->reply));
                    } else if (cmd==ACT_DEBUG_SEND && console_submit(console)) {
                        console_command(ui,window,&devices,prefs,connection,&network_view);
                    } else if (cmd==ACT_DEBUG_HELP || cmd==ACT_DEBUG_STATUS) {
                        char saved[sizeof(console->line)];
                        SDL_strlcpy(saved,console->line,sizeof(saved));
                        SDL_strlcpy(console->line,cmd==ACT_DEBUG_HELP ? "help" : "status",sizeof(console->line));
                        console_command(ui,window,&devices,prefs,connection,&network_view);
                        SDL_strlcpy(console->line,saved,sizeof(console->line));
                    }
                    continue;
                }
            }
            switch (event.type) {
            case SDL_EVENT_QUIT:
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                running = false;
                break;
            case SDL_EVENT_WINDOW_MINIMIZED:
                paused = true;
                ui->allow_watch=false;
                aquarium_save(aquarium);
                break;
            case SDL_EVENT_WINDOW_RESTORED:
                paused = false;
                next_frame = SDL_GetTicks();
                break;
            case SDL_EVENT_TEXT_INPUT:
                if (ui->editing_endpoint && event.text.text) {
                    const size_t cur = SDL_strlen(ui->endpoint_draft);
                    const size_t add = SDL_strlen(event.text.text);
                    if (cur + add < sizeof(ui->endpoint_draft)) {
                        SDL_strlcat(ui->endpoint_draft, event.text.text, sizeof(ui->endpoint_draft));
                    }
                }
                break;
            case SDL_EVENT_KEY_DOWN:
                if (ui->editing_endpoint) {
                    if (event.key.key == SDLK_BACKSPACE) {
                        const size_t len = SDL_strlen(ui->endpoint_draft);
                        if (len > 0) {
                            size_t start = len - 1;
                            while (start && (ui->endpoint_draft[start] & 0xc0) == 0x80) --start;
                            ui->endpoint_draft[start] = 0;
                        }
                    } else if (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER) {
                        if (save_endpoint(ui, prefs)) {
                            ui->editing_endpoint = false;
                            SDL_StopTextInput(window);
                        }
                    } else if (event.key.key == SDLK_ESCAPE) {
                        ui->editing_endpoint = false;
                        SDL_StopTextInput(window);
                    }
                    break;
                }
                if (event.key.repeat) break;
                if (event.key.key == SDLK_ESCAPE) {
                    if (ui->page == PAGE_CALL) break;
                    if (ui->page == PAGE_ROOM) handle_action(ui, ACT_ROOM_BACK, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                    else if (ui->page == PAGE_RESET_CONFIRM) handle_action(ui, ACT_RESET_CANCEL, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                    else if (ui->page == PAGE_NETWORK) handle_action(ui, ACT_NETWORK_BACK, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                    else if (ui->page == PAGE_CONTACT_DETAIL) handle_action(ui, ACT_CONTACTS_BACK, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                    else if (ui->page == PAGE_EMOJI_PREVIEW) handle_action(ui, ACT_EMOJIS_BACK, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                    else if (ui->page == PAGE_AI_CHAT) handle_action(ui, ACT_AI_BACK, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                    else if (ui->page == PAGE_AQUARIUM) handle_action(ui, ACT_AQUARIUM_BACK, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                    else if (ui->page == PAGE_BINDING) handle_action(ui, ACT_BINDING_BACK, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                    else if (ui->page == PAGE_CONTACTS)
                        handle_action(ui, ACT_CONTACTS_EXIT, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                    else if (ui->page == PAGE_WECHAT_QR && ui->qr_from_contacts)
                        handle_action(ui, ACT_CONTACTS_BACK, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                    else if (ui->page == PAGE_EMOJIS || ui->page == PAGE_SETTINGS || ui->page == PAGE_DIAGNOSTICS)
                        handle_action(ui, ACT_MENU, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                    else if (ui->page != PAGE_HOME_FACE && ui->page != PAGE_HOME_CLOCK)
                        handle_action(ui, ACT_HOME, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                } else if ((event.key.key == SDLK_LEFT || event.key.key == SDLK_RIGHT) &&
                           (ui->page == PAGE_HOME_FACE || ui->page == PAGE_HOME_CLOCK)) {
                    handle_action(ui, ACT_HOME_TOGGLE_CLOCK, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                } else if (event.key.key == SDLK_M &&
                           (ui->page == PAGE_HOME_FACE || ui->page == PAGE_HOME_CLOCK)) {
                    handle_action(ui, ACT_MENU, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                } else if (ui->page == PAGE_MENU && event.key.key >= SDLK_1 && event.key.key <= SDLK_7) {
                    static const ui_action_t menu_acts[7] = {
                        ACT_MENU_AI, ACT_MENU_CONTACTS, ACT_MENU_ROOM,
                        ACT_MENU_AQUARIUM, ACT_MENU_SETTINGS, ACT_MENU_DIAGNOSTICS, ACT_DEBUG,
                    };
                    handle_action(ui, menu_acts[event.key.key - SDLK_1], window, &devices, prefs, connection, *connection ? &network_view : NULL);
                } else if (ui->page == PAGE_DIAGNOSTICS && event.key.key >= SDLK_1 && event.key.key <= SDLK_3) {
                    static const ui_action_t diag_acts[3] = {ACT_DIAG_SYSTEM, ACT_DIAG_AUDIO, ACT_DIAG_EVENTS};
                    handle_action(ui, diag_acts[event.key.key - SDLK_1], window, &devices, prefs, connection, *connection ? &network_view : NULL);
                } else if (ui->page == PAGE_SETTINGS && event.key.key == SDLK_N) {
                    handle_action(ui, ACT_OPEN_NETWORK, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                } else if (ui->page == PAGE_SETTINGS && event.key.key == SDLK_MINUS) {
                    handle_action(ui, ACT_VOL_DOWN, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                } else if (ui->page == PAGE_SETTINGS && event.key.key == SDLK_EQUALS) {
                    handle_action(ui, ACT_VOL_UP, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                } else if (ui->page == PAGE_SETTINGS && event.key.key == SDLK_K) {
                    handle_action(ui, ACT_TOGGLE_MIC, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                } else if (ui->page == PAGE_SETTINGS && event.key.key == SDLK_X) {
                    handle_action(ui, ACT_RESET_OPEN, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                } else if (ui->page == PAGE_EMOJIS && event.key.key == SDLK_2) {
                    handle_action(ui, (ui_action_t)(ACT_EMOJI_ITEM_BASE + 1), window, &devices, prefs, connection, *connection ? &network_view : NULL);
                } else if (ui->page == PAGE_EMOJI_PREVIEW && (event.key.key == SDLK_RETURN || event.key.key == SDLK_SPACE)) {
                    handle_action(ui, ACT_EMOJI_APPLY, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                } else if (ui->page == PAGE_AQUARIUM && event.key.key == SDLK_A) {
                    handle_action(ui, ACT_AQUARIUM_AI, window, &devices, prefs, connection, *connection ? &network_view : NULL);
                } else if (event.key.key == SDLK_R) {
                    desktop_devices_rescan(&devices);
                }
#if XIAOTAI_DESKTOP_THING_CONNECT
                else if (*connection && event.key.key == SDLK_B) {
                    desktop_network_pairing(*connection, DESKTOP_PAIRING_RETRY);
                } else if (*connection && event.key.key == SDLK_C) {
                    desktop_network_pairing(*connection, DESKTOP_PAIRING_USER_CONFIRMED);
                }
#endif
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
            case SDL_EVENT_WINDOW_MOUSE_LEAVE:
                ui->mouse_inside = false;
                aquarium_canvas_pointer(aquarium, SCRIPT_TOUCH_CANCEL, 0.0f, 0.0f);
                break;
            case SDL_EVENT_MOUSE_MOTION: {
                float lx = 0.0f, ly = 0.0f;
                if (window_to_logical(window, renderer, ui, event.motion.x, event.motion.y, &lx, &ly)) {
                    ui->mouse_lx = lx;
                    ui->mouse_ly = ly;
                    ui->mouse_inside = (lx >= 0.0f && lx <= (float)LOGICAL_W &&
                                        ly >= 0.0f && ly <= (float)LOGICAL_H);
                    if (ui->page == PAGE_AQUARIUM && aquarium->pointer.active) {
                        aquarium_canvas_pointer(aquarium, SCRIPT_TOUCH_MOVE, lx, ly);
                    }
                }
                break;
            }
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (event.button.button == SDL_BUTTON_LEFT) {
                    float lx = 0.0f, ly = 0.0f;
                    if (window_to_logical(window, renderer, ui, event.button.x, event.button.y, &lx, &ly)) {
                        ui->mouse_lx = lx;
                        ui->mouse_ly = ly;
                        ui->mouse_inside = true;
                        const bool in_aq_water = (ui->page == PAGE_AQUARIUM &&
                                                  lx >= (float)AQ_LX && lx < (float)(AQ_LX + AQ_LW) &&
                                                  ly >= (float)AQ_LY && ly < (float)(AQ_LY + AQ_LH));
                        if (in_aq_water) {
                            aquarium_canvas_pointer(aquarium,
                                event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? SCRIPT_TOUCH_DOWN : SCRIPT_TOUCH_UP,
                                lx, ly);
                        } else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN &&
                                   ui->page == PAGE_ROOM && hit_test(ui, lx, ly) == ACT_ROOM_PTT) {
                            handle_action(ui, ACT_ROOM_PTT, window, &devices, prefs, connection, &network_view);
                        } else {
                            if (aquarium->pointer.active) aquarium_canvas_pointer(aquarium, SCRIPT_TOUCH_CANCEL, 0, 0);
                            const ui_action_t act = pointer_action(ui, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN, lx, ly);
                            if (act != ACT_NONE && act != ACT_ROOM_PTT) {
                                handle_action(ui, act, window, &devices, prefs, connection,
                                              *connection ? &network_view : NULL);
                            }
                        }
                    }
                }
                break;
            }
        }

        if (console->wifi_thread && SDL_GetAtomicInt(&console->wifi_result)) {
            SDL_WaitThread(console->wifi_thread,NULL);
            console->wifi_thread=NULL;
            console->restart=SDL_GetAtomicInt(&console->wifi_result)>0;
            SDL_strlcpy(console->reply,console->restart?"Wi-Fi updated, restarting":"Wi-Fi operation failed",sizeof(console->reply));
            puts(console->reply);
            fflush(stdout);
        }
        if (console->snapshot_end) {
            bool stop=SDL_GetTicks()>=console->snapshot_end || network_view.owner!=XIAOTAI_OWNER_NONE ||
                      network_view.offer_generation || !devices.requested[DESKTOP_CAMERA] || console->restart;
            SDL_Surface *frame=!stop && devices.camera?SDL_AcquireCameraFrame(devices.camera,NULL):NULL;
            if (frame || stop) {
                bool ok=frame && desktop_debug_snapshot(frame,console->snapshot_native);
                if (frame) SDL_ReleaseCameraFrame(devices.camera,frame);
                if (devices.requested[DESKTOP_CAMERA]) desktop_devices_toggle(&devices,DESKTOP_CAMERA);
                console->snapshot_end=0;
                SDL_strlcpy(console->reply,ok?"snapshot ready":"snapshot failed",sizeof(console->reply));
                puts(console->reply);
                fflush(stdout);
            }
        }
        desktop_devices_update(&devices);
        if (console->restart) break;
        const Uint64 now = SDL_GetTicks();

#if XIAOTAI_DESKTOP_THING_CONNECT
        if (*connection) {
            const desktop_device_status_t mic = devices.info[DESKTOP_MICROPHONE].status;
            const desktop_device_status_t spk = devices.info[DESKTOP_SPEAKER].status;
            desktop_network_audio(*connection,
                mic == DESKTOP_DEVICE_DETECTED || mic == DESKTOP_DEVICE_OPEN,
                spk == DESKTOP_DEVICE_DETECTED || spk == DESKTOP_DEVICE_OPEN);
            const desktop_audio_settings_t audio_cfg = {
                .allow_watch = ui->allow_watch,
                .volume = prefs->current.volume,
                .mic_sensitivity = prefs->current.mic_sensitivity,
                .speaker_muted = prefs->current.speaker_muted,
                .mic_muted = prefs->current.mic_muted,
            };
            desktop_network_settings(*connection, &audio_cfg);
            network_view = desktop_network_view(*connection);
            if (network_view.watch_denied!=ui->watch_denied_seen) {
                ui->watch_denied_seen=network_view.watch_denied;
                if (network_view.watch_denied && !ui->allow_watch) {
                    ui->watch_hint_until=SDL_GetTicks()+15000;
                    ui->last_activity=SDL_GetTicks();
                }
            }
            if (network_view.binding != XIAOTAI_BINDING_ONLINE || !network_view.mqtt_ready ||
                !network_view.rtc_ready || !network_view.audio_available)
                ui->allow_watch=false;

            if (network_view.dial_error && !ui->dial_error_seen)
                set_notice(ui, network_view.wx_result ? wx_failure(network_view.wx_result) : "呼叫未成功", 2800);
            ui->dial_error_seen = network_view.dial_error;
            /* Append completed/new AI captions to transcript. */
            if (network_view.owner == XIAOTAI_OWNER_AI) {
                xiaotai_ai_history_update(&ui->ai_history, &network_view.ai_view, network_view.call_generation);
            }

            /* Track AI end reasons for factual user feedback. */
            if (network_view.ai_end_reason != ui->seen_end_reason) {
                ui->seen_end_reason = network_view.ai_end_reason;
                if (network_view.ai_end_reason == XIAOTAI_AI_END_REMOTE_NORMAL)
                    set_notice(ui, "AI 对话已完成", 2800);
                else if (network_view.ai_end_reason == XIAOTAI_AI_END_LOCAL)
                    set_notice(ui, "已结束 AI 对讲", 2200);
                else if (network_view.ai_end_reason == XIAOTAI_AI_END_REJECTED)
                    set_notice(ui, "服务端拒绝了 AI 会话", 3600);
                else if (network_view.ai_end_reason == XIAOTAI_AI_END_TIMEOUT)
                    set_notice(ui, "AI 连接超时，请重试", 3600);
                else if (network_view.ai_end_reason == XIAOTAI_AI_END_REMOTE_ERROR)
                    set_notice(ui, "AI 语音连接中断", 3600);
                else if (network_view.ai_end_reason == XIAOTAI_AI_END_MEDIA_UNAVAILABLE)
                    set_notice(ui, "音频设备不可用，已结束 AI", 3600);
            }

            /* Incoming/active call preempts current screen (exact S3 rule). */
            const bool in_call = network_view.offer_generation != 0 ||
                                 network_view.call == XIAOTAI_STATE_CALL_INCOMING ||
                                 network_view.call == XIAOTAI_STATE_CALL_CONNECTING ||
                                 network_view.call == XIAOTAI_STATE_CALL_ACTIVE ||
                                 network_view.call == XIAOTAI_STATE_CALL_ENDING;
            if (!in_call) ui->video_generation = ui->video_angle = 0;
            if (in_call) {
                if (network_view.offer_generation != ui->displayed_offer ||
                    network_view.call_generation != ui->displayed_call) {
                    ui->pressed = false;
                    ui->button_count = 0;
                }
                if (network_view.offer_generation && console->open) console_toggle(console, window);
                if (ui->editing_endpoint) {
                    ui->editing_endpoint = false;
                    SDL_StopTextInput(window);
                }
                if (!ui->was_in_call) {
                    ui->call_was_active = false;
                    ui->notice[0] = 0;
                }
                ui->call_was_wechat = network_view.wechat;
                ui->call_was_active |= network_view.call == XIAOTAI_STATE_CALL_ACTIVE;
                if (ui->page != PAGE_CALL) {
                    ui->return_page = ui->page == PAGE_CONTACT_DETAIL && ui->contacts_from_play ?
                                      PAGE_AQUARIUM : ui->page;
                    ui->page = PAGE_CALL;
                    log_ui_event(ui, network_view.video ? "进入视频通话页" : "进入语音通话页");
                }
            } else if (ui->was_in_call && ui->page == PAGE_CALL) {
                const unsigned wx=network_view.wx_trace;
                const char *message=ui->call_was_active ? "通话已结束" : "通话未接通";
                if (ui->call_was_wechat && !ui->call_was_active) {
                    if (wx & WX_TIMEOUT) {
                        message = !(wx & WX_PUSH) ? "等待微信回推超时" :
                                  !(wx & WX_MATCHED) ? "微信回推未匹配" :
                                  !(wx & WX_WHIP_READY) ? "媒体连接超时" : "等待接听确认超时";
                    } else if (network_view.dial_error) message=wx_failure(network_view.wx_result);
                }
                SDL_strlcpy(ui->call_result, message, sizeof(ui->call_result));
                ui->call_result_until_ms = now + 2600U;
                ui->notice[0] = 0;
                ui->page = PAGE_CALL_RESULT;
            }
            ui->was_in_call = in_call;
            if (ui->page == PAGE_CALL_RESULT && now >= ui->call_result_until_ms) {
                ui->page = ui->return_page == PAGE_AQUARIUM ? PAGE_AQUARIUM : PAGE_HOME_FACE;
            }

            /* Auto-show binding code page once per new server-issued verification code,
             * matching starter_product.c without trapping the user if they press Back. */
            const bool need_bind = (network_view.binding == XIAOTAI_BINDING_WAITING_GRANT ||
                                    network_view.binding == XIAOTAI_BINDING_WAITING_ACK);
            const bool completed = desktop_ui_binding_completed(&ui->binding_was_pending, network_view.binding, network_view.pairing_pending);
            if (!in_call && need_bind && network_view.code[0] &&
                strcmp(network_view.code, ui->last_auto_binding_code) != 0) {
                SDL_strlcpy(ui->last_auto_binding_code, network_view.code,
                            sizeof(ui->last_auto_binding_code));
                if (ui->page == PAGE_HOME_FACE || ui->page == PAGE_HOME_CLOCK) {
                    ui->return_page = PAGE_HOME_FACE;
                    ui->page = PAGE_BINDING;
                    log_ui_event(ui, "收到绑定验证码");
                }
            } else if (completed && ui->page == PAGE_BINDING) {
                ui->page = PAGE_HOME_FACE;
                set_notice(ui, "绑定成功，已上线", 2800);
            }
        } else {
            network_view = (desktop_network_view_t){0};
        }
#endif

#if XIAOTAI_MAC_VIDEO
        if (!network_view.video || network_view.call != XIAOTAI_STATE_CALL_ACTIVE) desktop_video_clear();
#endif
        if (!startup_test) {
            console_monitor(console, &network_view, now);
            if (!ui->editing_endpoint && (ui->page != PAGE_ROOM || ui->room_step == ROOM_MAIN) && console_read(console))
                console_command(ui, window, &devices, prefs, connection, &network_view);
        }
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (ui->room_visible && ui->page != PAGE_ROOM) {
            ui->ptt_held = false;
            ui->room_step = ROOM_MAIN;
            memset(ui->room_input, 0, sizeof(ui->room_input));
            desktop_network_room(*connection, XIAOTAI_ROOM_ACTION_END, NULL, NULL);
        }
        ui->room_visible = ui->page == PAGE_ROOM;
#endif
        if (ui->prompt && (now>=ui->prompt_end || ui->page!=PAGE_SETTINGS ||
            prefs->current.speaker_muted || !prefs->current.volume || network_view.offer_generation ||
            network_view.owner!=XIAOTAI_OWNER_NONE)) stop_prompt(ui);
        bool home = ui->page==PAGE_HOME_FACE || ui->page==PAGE_HOME_CLOCK;
        bool idle_home = home && !console->open && !startup_test &&
            !network_view.offer_generation && network_view.owner==XIAOTAI_OWNER_NONE;
        if (!idle_home) ui->last_activity=now;
        if (network_view.offer_generation || network_view.owner==XIAOTAI_OWNER_STREAM) {
            if (paused) SDL_RestoreWindow(window);
        }
        if (prefs->current.mic_muted) ui->sound_wake=false;
        if (console->sample_tick) {
            ++console->sample_frames;
            if (now>=console->sample_tick) {
                double elapsed=(now-console->sample_tick+5000)/1000.0;
                SDL_snprintf(console->reply,sizeof(console->reply),
                    "CPU %.1f%% loops/s %.1f hardware threads %d",
                    100.0*(console_cpu_seconds()-console->sample_cpu)/elapsed,
                    console->sample_frames/elapsed,SDL_GetNumLogicalCPUCores());
                console->sample_tick=0;
                puts(console->reply);
                fflush(stdout);
            }
        }
        if (console->voice_end && (now>=console->voice_end || paused || prefs->current.mic_muted ||
            network_view.owner!=XIAOTAI_OWNER_NONE || network_view.offer_generation)) {
            SDL_snprintf(console->reply,sizeof(console->reply),"voice level=%u peak=%u\nmic=%s threshold=%u",
                devices.level,devices.peak,desktop_device_status_name(devices.info[DESKTOP_MICROPHONE].status),
                devices.threshold?devices.threshold:900);
            console->voice_end=0;
            puts(console->reply);
            fflush(stdout);
        }
        bool listen = (idle_home && ui->sound_wake && !paused) || console->voice_end;
        if (listen != ui->monitoring) {
            ui->monitoring=listen;
            if (devices.requested[DESKTOP_MICROPHONE]!=listen)
                desktop_devices_toggle(&devices,DESKTOP_MICROPHONE);
        }
        if (listen && (devices.info[DESKTOP_MICROPHONE].status==DESKTOP_DEVICE_DENIED ||
                       devices.info[DESKTOP_MICROPHONE].status==DESKTOP_DEVICE_FAILED ||
                       devices.info[DESKTOP_MICROPHONE].status==DESKTOP_DEVICE_MISSING)) {
            ui->sound_wake=false;
            set_notice(ui,"声音唤醒已停用，请检查麦克风权限和设备",3000);
        }
        if (listen && devices.last_sound_ms>ui->last_activity) {
            ui->last_activity=devices.last_sound_ms;
            ui->sound_until=now+1800;
        }
        desktop_idle_t previous=ui->idle;
        ui->idle=desktop_idle_stage(now-ui->last_activity,prefs->current.auto_sleep_index,idle_home);
        if (ui->idle==DESKTOP_ASLEEP && previous!=DESKTOP_ASLEEP) {
            SDL_SetRenderDrawColor(renderer,0,0,0,255);
            SDL_RenderClear(renderer);
            SDL_RenderPresent(renderer);
        }
        if (!paused && ui->idle!=DESKTOP_ASLEEP && now >= next_frame) {
            aquarium->visit_role = ui->page == PAGE_CALL && ui->return_page == PAGE_AQUARIUM ?
                                   network_view.visit_role : 0;
            aquarium->visit_generation = aquarium->visit_role ? network_view.call_generation : 0;
            memcpy(aquarium->visit_rx, network_view.visit_rx, 14);
            const bool need_aquarium = ui->page == PAGE_AQUARIUM || aquarium->visit_role || startup_test;
            if (need_aquarium && !aquarium_tick(aquarium, (int32_t)(now - start), &devices)) {
                success = false;
                break;
            }
#if XIAOTAI_DESKTOP_THING_CONNECT
            if (aquarium->visit_role && aquarium->visit_send && *connection)
                desktop_network_visit(*connection, aquarium->visit_generation, aquarium->visit_tx);
#endif
            if (!draw_app(ui, renderer, texture, gfx, text, aquarium, &devices, prefs,
                          *connection ? &network_view : NULL)) {
                success = false;
                break;
            }
            if (startup_test && aquarium->frame.count) {
                SDL_Log("Native window presented. Camera: %s (%d). Aquarium growth=%d palette=%d",
                        desktop_device_status_name(devices.info[DESKTOP_CAMERA].status),
                        devices.info[DESKTOP_CAMERA].count, aquarium->saved[0], aquarium->saved[2]);
                break;
            }
            next_frame = now + 30;
        }
        if (now >= next_save) {
            aquarium_save(aquarium);
            next_save = now + 15000;
        }
        SDL_Delay(5);
    }

#if XIAOTAI_DESKTOP_THING_CONNECT
    desktop_network_close(*connection);
    *connection = NULL;
#endif
    if (console->wifi_thread) SDL_WaitThread(console->wifi_thread,NULL);
    desktop_debug_reset();
    if (console->log) {
        fputs("window closed\n", console->log);
        fclose(console->log);
    }
    stop_prompt(ui);
    desktop_devices_close(&devices);
    aquarium_save(aquarium);
    return success;
}

static int inspect_devices(bool probe_input)
{
    desktop_devices_t devices;
    desktop_devices_init(&devices);
    if (probe_input) {
        desktop_devices_toggle(&devices, DESKTOP_MICROPHONE);
        const Uint64 deadline = SDL_GetTicks() + 5000;
        while (SDL_GetTicks() < deadline && devices.captured_bytes == 0) {
            const desktop_device_status_t status = devices.info[DESKTOP_MICROPHONE].status;
            if (status != DESKTOP_DEVICE_PENDING && status != DESKTOP_DEVICE_OPEN) break;
            SDL_Event event;
            while (SDL_PollEvent(&event)) desktop_devices_event(&devices, &event);
            desktop_devices_update(&devices);
            SDL_Delay(5);
        }
        SDL_Log("Microphone check received %llu bytes of PCM",
                (unsigned long long)devices.captured_bytes);
    }
    static const char *labels[] = {"microphone", "speaker", "camera"};
    for (unsigned i = 0; i < DESKTOP_DEVICE_COUNT; ++i)
        SDL_Log("%s: %s, %d detected, default %s", labels[i],
                desktop_device_status_name(devices.info[i].status), devices.info[i].count,
                devices.info[i].name[0] ? devices.info[i].name : "(none)");
    const bool success = !probe_input || devices.captured_bytes > 0;
    desktop_devices_close(&devices);
    SDL_Quit();
    return success ? 0 : 1;
}

int main(int argc, char **argv)
{
#if !defined(_WIN32)
    /* Ignore SIGPIPE process-wide: libmosquitto/OpenSSL and TiRTC write to TLS
     * sockets that remote brokers close immediately after binding ACK/DISCONNECT. */
    signal(SIGPIPE, SIG_IGN);
#endif
#if XIAOTAI_MAC_VIDEO
    if (argc==2 && !strcmp(argv[1],"--video-probe")) return desktop_video_probe();
#endif
    if (argc==2 && !strcmp(argv[1],"--prompt-test")) {
        if (!SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER,"dummy",SDL_HINT_OVERRIDE) || !SDL_Init(SDL_INIT_AUDIO)) return 1;
        ui_state_t check={0};
        bool ok=!strcmp(SDL_GetCurrentAudioDriver(),"dummy") &&
            preview_prompt(&check,false,7) && check.prompt &&
            preview_prompt(&check,true,7) && check.prompt &&
            preview_prompt(&check,true,0) && !check.prompt;
        stop_prompt(&check);
        SDL_Quit();
        return ok ? 0 : 1;
    }
    const bool replay = argc == 2 && !SDL_strcmp(argv[1], "--ui-test");
    const bool smoke = argc == 2 && SDL_strcmp(argv[1], "--smoke-test") == 0;
    const bool save_test = argc == 2 && SDL_strcmp(argv[1], "--save-test") == 0;
    const bool inspect = argc == 2 && SDL_strcmp(argv[1], "--inspect-devices") == 0;
    const bool probe_input = argc == 2 && SDL_strcmp(argv[1], "--probe-input") == 0;
    const bool startup = argc == 2 && SDL_strcmp(argv[1], "--startup-test") == 0;
    bool platform = false;
#if XIAOTAI_DESKTOP_THING_CONNECT
    platform = argc == 4 && SDL_strcmp(argv[1], "--platform") == 0;
    if (platform && !desktop_preferences_endpoint_valid(argv[2])) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Invalid HTTPS service base");
        return 1;
    }
    if (argc == 4 && SDL_strcmp(argv[1], "--platform-preflight") == 0) {
        if (desktop_network_preflight(argv[2], argv[3])) return 0;
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Platform preflight: %s", SDL_GetError());
        return 1;
    }
    if (argc == 2 && SDL_strcmp(argv[1], "--platform-preflight") == 0) {
        char auto_sdk[1024];
        if (!desktop_network_find_sdk(auto_sdk, sizeof(auto_sdk))) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Platform preflight: TiRTC SDK not found");
            return 1;
        }
        if (desktop_network_preflight(DESKTOP_DEFAULT_ENDPOINT, auto_sdk)) return 0;
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Platform preflight: %s", SDL_GetError());
        return 1;
    }
#endif
    if (argc > 1 && !replay && !smoke && !save_test && !inspect && !probe_input && !startup && !platform) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Usage: xiaotai-desktop [--ui-test | --smoke-test | --save-test | --startup-test | --inspect-devices | --probe-input]");
#if XIAOTAI_DESKTOP_THING_CONNECT
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Platform mode: xiaotai-desktop --platform HTTPS_ENDPOINT TIRTC_LIBRARY");
#endif
        return 2;
    }
    if (inspect || probe_input) return inspect_devices(probe_input);
restart_board:
    SDL_ResetLogPriorities();
    const bool headless = replay || smoke || save_test;
    if (headless) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "SDL: %s", SDL_GetError());
        return 1;
    }
    static aquarium_t aquarium;
    memset(&aquarium,0,sizeof(aquarium));
    SDL_Window *window = SDL_CreateWindow("小钛 XiaoTai", WIN_W, WIN_H,
        headless ? SDL_WINDOW_HIDDEN : SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, headless ? "software" : NULL) : NULL;
    SDL_Texture *texture = renderer ? SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565,
        SDL_TEXTUREACCESS_STREAMING, LUA_APP_WIDTH, LUA_APP_HEIGHT) : NULL;
    desktop_gfx_t *gfx = renderer ? desktop_gfx_create(renderer, 2.0f) : NULL;
    desktop_text_t *text = renderer ? desktop_text_create(renderer, 2.0f) : NULL;
    const char *test_profile = SDL_getenv("XIAOTAI_DESKTOP_TEST_PROFILE");
    if (test_profile && !*test_profile) test_profile = NULL;
    aquarium_open(&aquarium, test_profile || (!headless && !startup), test_profile);
    desktop_preferences_store_t prefs;
    desktop_preferences_store_open(&prefs, test_profile);
    if (!headless && !startup && !test_profile) desktop_clock_start(prefs.current.ntp);

    ui_state_t ui = {
        .page = PAGE_HOME_FACE,
        .return_page = PAGE_HOME_FACE,
        .selected_contact_idx = -1,
        .scale = 2.0f,
        .cli_platform_mode = platform,
    };
    desktop_network_t *network = NULL;
#if XIAOTAI_DESKTOP_THING_CONNECT
    if (desktop_tirtc_restart_required() && !headless && !startup) {
        ui.page = PAGE_NETWORK;
        set_notice(&ui, "音视频未能停止，请完全退出并重开应用", 12000);
    } else if (platform && texture) {
        SDL_strlcpy(ui.sdk_path, argv[3], sizeof(ui.sdk_path));
        ui.sdk_found = true;
        desktop_preferences_set_endpoint(&prefs.current, argv[2]);
        network = desktop_network_open(argv[2], argv[3]);
    } else if (!headless && !startup && texture) {
        ui.sdk_found = desktop_network_find_sdk(ui.sdk_path, sizeof(ui.sdk_path));
        if (ui.sdk_found && desktop_preferences_endpoint_valid(prefs.current.endpoint)) {
            network = desktop_network_open(prefs.current.endpoint, ui.sdk_path);
        }
    }
#endif
    bool success = texture && gfx && text &&
        SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST) &&
        (!platform || network || ui.page == PAGE_NETWORK);
    if (success) {
        if (replay) {
            success = ui_replay(&aquarium, renderer, texture, gfx, text);
        } else if (smoke) {
            success = smoke_test(&aquarium, renderer, texture, gfx, text);
            if (success) aquarium_save(&aquarium);
        } else if (save_test) {
            success = smoke_save(&aquarium, renderer, texture, gfx, text);
        } else {
            success = run_window(&aquarium, window, renderer, texture, gfx, text, startup,
                                 &prefs, &network, &ui);
        }
    }
    if (!success) SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "%s", SDL_GetError());
#if XIAOTAI_DESKTOP_THING_CONNECT
    desktop_network_close(network);
#endif
    desktop_clock_stop();
    desktop_preferences_store_close(&prefs);
    aquarium_close(&aquarium);
    desktop_text_destroy(text);
    desktop_gfx_destroy(gfx);
    if (texture) SDL_DestroyTexture(texture);
#if XIAOTAI_MAC_VIDEO
    desktop_video_clear();
#endif
    if (renderer) SDL_DestroyRenderer(renderer);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
    if (success && ui.console.restart) goto restart_board;
    return success ? 0 : 1;
}
