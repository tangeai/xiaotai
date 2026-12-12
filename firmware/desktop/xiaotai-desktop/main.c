#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "aquarium_assets.h"
#include "desktop_devices.h"
#include "desktop_font.h"
#include "desktop_network.h"
#include "desktop_preferences.h"
#if XIAOTAI_DESKTOP_THING_CONNECT
#include "desktop_thing_identity.h"
#endif
#include "xiaotai_scene2d.h"
#include "xiaotai_script_engine.h"
#include "xiaotai_ui_copy.h"

enum {
    SCALE = 2,
    AQ_W = LUA_APP_WIDTH * SCALE,   /* 608 */
    AQ_H = LUA_APP_HEIGHT * SCALE,  /* 384 */
    WIN_W = 720,
    WIN_H = 520,
    TOP_BAR_H = 44,
    AQ_X = (WIN_W - AQ_W) / 2,      /* 56 */
    AQ_Y = TOP_BAR_H + 10,          /* 54 */
    CONTACTS_PER_PAGE = 5,
    MAX_BUTTONS = 32,
};

typedef enum {
    PAGE_HOME = 0,
    PAGE_CONTACTS,
    PAGE_WECHAT_GUIDE,
    PAGE_SETTINGS,
    PAGE_AQUARIUM,
} ui_page_t;

typedef enum {
    ACT_NONE = 0,
    ACT_GO_HOME,
    ACT_GO_CONTACTS,
    ACT_GO_SETTINGS,
    ACT_GO_AQUARIUM,
    ACT_AI_TOGGLE,
    ACT_QUICK_CALL,
    ACT_CONTACTS_REFRESH,
    ACT_CONTACTS_PREV,
    ACT_CONTACTS_NEXT,
    ACT_CONTACT_SELECT_BASE = 100, /* + index 0..4 */
    ACT_VOL_DOWN = 200,
    ACT_VOL_UP,
    ACT_SENS_DOWN,
    ACT_SENS_UP,
    ACT_TOGGLE_SPEAKER,
    ACT_TOGGLE_MIC,
    ACT_CYCLE_SLEEP,
    ACT_TOGGLE_TONE,
    ACT_EDIT_ENDPOINT,
    ACT_CONNECT_PLATFORM,
    ACT_RESCAN_DEVICES,
    ACT_TOGGLE_DEV_BASE = 220,     /* + 0..2 */
    ACT_RESET_OPEN = 230,
    ACT_RESET_CANCEL,
    ACT_RESET_CONFIRM,
    ACT_CALL_ACCEPT = 240,
    ACT_CALL_REJECT,
    ACT_CALL_HANGUP,
    ACT_PAIRING_RETRY,
    ACT_PAIRING_CONFIRM,
    ACT_REQUEST_MIC_PERM,
} ui_action_t;

typedef struct {
    SDL_FRect rect;
    ui_action_t action;
} ui_button_t;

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
    bool dirty;
} aquarium_t;

typedef struct {
    ui_page_t page;
    ui_button_t buttons[MAX_BUTTONS];
    unsigned button_count;
    int contact_page;
    int selected_contact; /* index into grouped array, -1 if none */
    bool reset_modal;
    bool editing_endpoint;
    char endpoint_draft[DESKTOP_ENDPOINT_MAX];
    char notice[160];
    Uint64 notice_until_ms;
    char sdk_path[1024];
    bool sdk_found;
    bool cli_platform_mode;
    xiaotai_ai_end_reason_t seen_end_reason;
    xiaotai_ai_reject_t seen_reject;
} ui_state_t;

/* Palette */
static const SDL_Color COL_BG       = {13, 24, 32, 255};
static const SDL_Color COL_SURFACE  = {22, 39, 50, 255};
static const SDL_Color COL_CARD     = {29, 51, 65, 255};
static const SDL_Color COL_BORDER   = {52, 86, 105, 255};
static const SDL_Color COL_PRIMARY  = {28, 152, 140, 255};
static const SDL_Color COL_ACCENT   = {42, 126, 184, 255};
static const SDL_Color COL_DANGER   = {190, 58, 66, 255};
static const SDL_Color COL_WARN     = {196, 138, 36, 255};
static const SDL_Color COL_MUTED    = {146, 174, 186, 255};
static const SDL_Color COL_TEXT     = {236, 246, 244, 255};
static const SDL_Color COL_DARK_TXT = {14, 24, 30, 255};

static uint64_t clock_us(void *context)
{
    (void)context;
    return SDL_GetTicksNS() / 1000;
}

static void set_notice(ui_state_t *ui, const char *text, Uint64 duration_ms)
{
    if (!ui || !text) return;
    SDL_strlcpy(ui->notice, text, sizeof(ui->notice));
    ui->notice_until_ms = SDL_GetTicks() + duration_ms;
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
        .physical_width = AQ_W, .physical_height = AQ_H,
        .capabilities = SCRIPT_HOST_EVENTS, .lifecycle = SCRIPT_RESUME,
    };
    if (devices->info[DESKTOP_MICROPHONE].status == DESKTOP_DEVICE_OPEN &&
        devices->info[DESKTOP_SPEAKER].status == DESKTOP_DEVICE_OPEN) {
        input.capabilities |= SCRIPT_HOST_AUDIO;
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

static unsigned aquarium_canvas_pointer(aquarium_t *aquarium, unsigned gesture, int x, int y)
{
    const bool in_canvas = x >= AQ_X && x < AQ_X + AQ_W && y >= AQ_Y && y < AQ_Y + AQ_H;
    const unsigned target = in_canvas ? 1U : 0U;
    const int canvas_x = (x - AQ_X) / SCALE;
    const int canvas_y = (y - AQ_Y) / SCALE;
    const unsigned clicked = script_host_pointer(&aquarium->pointer, gesture, 1, canvas_x, canvas_y, target);
    if (in_canvas || gesture == SCRIPT_TOUCH_CANCEL)
        script_host_push_touch(&aquarium->touch, (script_host_touch_t){
            .kind = gesture, .id = 1, .x = canvas_x, .y = canvas_y, .click = clicked == 1,
        });
    return clicked;
}

/* ── UI Drawing Helpers ──────────────────────────────────────────────────── */

static void set_color(SDL_Renderer *r, SDL_Color c)
{
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
}

static void fill_box(SDL_Renderer *r, SDL_FRect box, SDL_Color bg, SDL_Color border)
{
    set_color(r, bg);
    SDL_RenderFillRect(r, &box);
    set_color(r, border);
    SDL_RenderRect(r, &box);
}

static void add_button(ui_state_t *ui, SDL_Renderer *r, desktop_font_t *font,
                       SDL_FRect box, ui_action_t action, SDL_Color bg,
                       SDL_Color fg, const char *label, float scale)
{
    fill_box(r, box, bg, COL_BORDER);
    desktop_font_draw_centered(font, r, box, scale, fg, label);
    if (action != ACT_NONE && ui->button_count < MAX_BUTTONS) {
        ui->buttons[ui->button_count++] = (ui_button_t){.rect = box, .action = action};
    }
}

static ui_action_t hit_button(const ui_state_t *ui, float x, float y)
{
    for (unsigned i = ui->button_count; i > 0; --i) {
        const ui_button_t *b = &ui->buttons[i - 1];
        if (x >= b->rect.x && x <= b->rect.x + b->rect.w &&
            y >= b->rect.y && y <= b->rect.y + b->rect.h) {
            return b->action;
        }
    }
    return ACT_NONE;
}

static void draw_face(SDL_Renderer *r, float cx, float cy, const char *emotion,
                      bool speaking, Uint64 ticks)
{
    const SDL_FRect head = {cx - 64, cy - 42, 128, 84};
    fill_box(r, head, (SDL_Color){16, 30, 40, 255}, COL_PRIMARY);
    const bool blink = ((ticks / 150) % 28) == 0;
    const bool happy = emotion && (strcmp(emotion, "happy") == 0 ||
                                   strcmp(emotion, "laughing") == 0 ||
                                   strcmp(emotion, "loving") == 0);
    const bool sleepy = emotion && strcmp(emotion, "sleepy") == 0;
    const bool thinking = emotion && (strcmp(emotion, "thinking") == 0 ||
                                      strcmp(emotion, "confused") == 0);
    const bool angry = emotion && strcmp(emotion, "angry") == 0;

    set_color(r, angry ? (SDL_Color){245, 110, 100, 255} : (SDL_Color){90, 232, 214, 255});
    const float eye_h = (blink || sleepy) ? 4.0f : happy ? 10.0f : 18.0f;
    const float eye_y = cy - 16 - eye_h * 0.5f;
    const SDL_FRect left_eye = {cx - 34, eye_y, 20, eye_h};
    const SDL_FRect right_eye = {cx + 14, thinking ? eye_y - 3 : eye_y, 20, eye_h};
    SDL_RenderFillRect(r, &left_eye);
    SDL_RenderFillRect(r, &right_eye);

    /* Mouth / speaking indicator */
    if (speaking) {
        for (int i = 0; i < 7; ++i) {
            const float phase = (float)((ticks / 70 + (Uint64)i * 2) % 6);
            const float h = 4.0f + (phase < 3.0f ? phase : 6.0f - phase) * 4.5f;
            const SDL_FRect bar = {cx - 27 + i * 8, cy + 20 - h * 0.5f, 5, h};
            set_color(r, h > 11.0f ? (SDL_Color){248, 204, 104, 255} :
                         h > 7.0f ? (SDL_Color){92, 224, 152, 255} : (SDL_Color){80, 214, 230, 255});
            SDL_RenderFillRect(r, &bar);
        }
    } else {
        set_color(r, (SDL_Color){160, 224, 218, 255});
        const SDL_FRect mouth = {cx - 16, cy + 18, 32, happy ? 6 : 4};
        SDL_RenderFillRect(r, &mouth);
    }
}

static const char *device_status_zh(desktop_device_status_t st)
{
    switch (st) {
    case DESKTOP_DEVICE_MISSING:  return "未检测到";
    case DESKTOP_DEVICE_DETECTED: return "已就绪";
    case DESKTOP_DEVICE_PENDING:  return "等待授权";
    case DESKTOP_DEVICE_DENIED:   return "已拒绝权限";
    case DESKTOP_DEVICE_STARTING: return "等待首帧";
    case DESKTOP_DEVICE_OPEN:     return "运行中";
    case DESKTOP_DEVICE_FAILED:   return "不可用";
    }
    return "未知";
}

static void draw_top_bar(ui_state_t *ui, SDL_Renderer *r, desktop_font_t *font,
                         const desktop_preferences_t *prefs,
                         const desktop_network_view_t *net)
{
    fill_box(r, (SDL_FRect){0, 0, WIN_W, TOP_BAR_H}, COL_SURFACE, COL_BORDER);
    if (ui->page != PAGE_HOME) {
        add_button(ui, r, font, (SDL_FRect){10, 7, 104, 30}, ACT_GO_HOME,
                   COL_CARD, COL_TEXT, "< 返回首页", 0.9f);
    } else {
        desktop_font_draw(font, r, 14, 13, 1.05f, COL_TEXT, "小钛 XiaoTai");
    }

    const char *title = ui->page == PAGE_CONTACTS ? "通讯录" :
                        ui->page == PAGE_WECHAT_GUIDE ? "添加微信联系人" :
                        ui->page == PAGE_SETTINGS ? "设备设置" :
                        ui->page == PAGE_AQUARIUM ? "电子鱼缸" : "";
    if (*title) {
        desktop_font_draw(font, r, 128, 13, 1.0f, COL_TEXT, title);
    }

    /* Status pill */
    const char *conn_text = "离线";
    SDL_Color conn_col = COL_MUTED;
    if (net) {
        if (net->binding == XIAOTAI_BINDING_ONLINE && net->rtc_ready) {
            conn_text = "已在线";
            conn_col = COL_PRIMARY;
        } else if (net->code_remaining > 0) {
            conn_text = "待绑定";
            conn_col = COL_WARN;
        } else if (net->sdk_missing) {
            conn_text = "缺少 SDK";
            conn_col = COL_DANGER;
        } else if (net->binding == XIAOTAI_BINDING_FAILED) {
            conn_text = net->retrying ? "重试中..." : "连接失败";
            conn_col = COL_DANGER;
        } else {
            conn_text = "连接中...";
            conn_col = COL_ACCENT;
        }
    }
    fill_box(r, (SDL_FRect){360, 9, 96, 26}, conn_col, COL_BORDER);
    desktop_font_draw_centered(font, r, (SDL_FRect){360, 9, 96, 26}, 0.85f, COL_TEXT, conn_text);

    char audio_pill[48];
    SDL_snprintf(audio_pill, sizeof(audio_pill), "%s 音:%u",
                 prefs->mic_muted ? "麦闭" : "麦开",
                 prefs->speaker_muted ? 0U : (unsigned)prefs->volume);
    fill_box(r, (SDL_FRect){464, 9, 134, 26}, prefs->mic_muted ? COL_DANGER : COL_CARD, COL_BORDER);
    desktop_font_draw_centered(font, r, (SDL_FRect){464, 9, 134, 26}, 0.85f, COL_TEXT, audio_pill);

    time_t now_t = time(NULL);
    struct tm tm_buf;
#if defined(_WIN32)
    localtime_s(&tm_buf, &now_t);
#else
    localtime_r(&now_t, &tm_buf);
#endif
    char clock_buf[16];
    SDL_snprintf(clock_buf, sizeof(clock_buf), "%02d:%02d", tm_buf.tm_hour, tm_buf.tm_min);
    desktop_font_draw(font, r, 650, 14, 1.0f, COL_TEXT, clock_buf);
}

static void draw_call_banner(ui_state_t *ui, SDL_Renderer *r, desktop_font_t *font,
                             const desktop_network_view_t *net)
{
    if (!net) return;
    if (net->offer_generation) {
        const SDL_FRect bar = {16, TOP_BAR_H + 8, WIN_W - 32, 54};
        fill_box(r, bar, (SDL_Color){42, 62, 46, 255}, COL_PRIMARY);
        char line[96];
        SDL_snprintf(line, sizeof(line), "设备来电: %.32s%s", net->caller,
                     net->audio_available ? "" : " (请先授予麦克风权限)");
        desktop_font_draw(font, r, 28, bar.y + 18, 0.95f, COL_TEXT, line);
        add_button(ui, r, font, (SDL_FRect){WIN_W - 196, bar.y + 10, 80, 34},
                   ACT_CALL_ACCEPT, COL_PRIMARY, COL_TEXT, "接听", 0.95f);
        add_button(ui, r, font, (SDL_FRect){WIN_W - 108, bar.y + 10, 80, 34},
                   ACT_CALL_REJECT, COL_DANGER, COL_TEXT, "拒绝", 0.95f);
    } else if (net->owner == XIAOTAI_OWNER_DEVICE_CALL &&
               (net->call == XIAOTAI_STATE_CALL_CONNECTING ||
                net->call == XIAOTAI_STATE_CALL_ACTIVE ||
                net->call == XIAOTAI_STATE_CALL_ENDING)) {
        const SDL_FRect bar = {16, TOP_BAR_H + 8, WIN_W - 32, 48};
        fill_box(r, bar, (SDL_Color){30, 74, 88, 255}, COL_ACCENT);
        const char *st = net->call == XIAOTAI_STATE_CALL_ACTIVE ? "设备语音通话中" :
                         net->call == XIAOTAI_STATE_CALL_ENDING ? "正在结束设备通话..." :
                         "正在连接设备语音通话...";
        desktop_font_draw(font, r, 28, bar.y + 15, 0.95f, COL_TEXT, st);
        if (net->call != XIAOTAI_STATE_CALL_ENDING) {
            add_button(ui, r, font, (SDL_FRect){WIN_W - 120, bar.y + 7, 92, 34},
                       ACT_CALL_HANGUP, COL_DANGER, COL_TEXT, "挂断", 0.95f);
        }
    }
}

static void draw_home(ui_state_t *ui, SDL_Renderer *r, desktop_font_t *font,
                      const desktop_devices_t *devices,
                      const desktop_preferences_t *prefs,
                      const desktop_network_view_t *net)
{
    const float top = (net && (net->offer_generation || net->owner == XIAOTAI_OWNER_DEVICE_CALL)) ?
                      TOP_BAR_H + 70.0f : TOP_BAR_H + 14.0f;
    const float dock_y = WIN_H - 76.0f;
    const SDL_FRect hero = {16, top, WIN_W - 32, dock_y - top - 14.0f};
    fill_box(r, hero, COL_SURFACE, COL_BORDER);

    const bool ai_busy = net && net->owner == XIAOTAI_OWNER_AI;
    const bool show_binding = net && net->code_remaining > 0 && !ai_busy;

    if (show_binding) {
        /* Official binding guidance from xiaotai_ui_copy.h */
        desktop_font_draw_centered(font, r, (SDL_FRect){hero.x, hero.y + 16, hero.w, 24},
                                   1.15f, COL_TEXT, XIAOTAI_UI_BIND_TITLE);
        desktop_font_draw_centered(font, r, (SDL_FRect){hero.x, hero.y + 52, hero.w, 22},
                                   0.95f, COL_TEXT, XIAOTAI_UI_BIND_URL);
        desktop_font_draw_centered(font, r, (SDL_FRect){hero.x, hero.y + 80, hero.w, 22},
                                   0.95f, COL_MUTED, XIAOTAI_UI_BIND_ACCOUNT);
        desktop_font_draw_centered(font, r, (SDL_FRect){hero.x, hero.y + 108, hero.w, 22},
                                   0.95f, COL_MUTED, XIAOTAI_UI_BIND_ENTER);

        const SDL_FRect code_box = {hero.x + 190, hero.y + 146, hero.w - 380, 76};
        fill_box(r, code_box, COL_CARD, COL_PRIMARY);
        char spaced[24];
        SDL_snprintf(spaced, sizeof(spaced), "%c %c %c %c %c %c",
                     net->code[0] ? net->code[0] : '-', net->code[1] ? net->code[1] : '-',
                     net->code[2] ? net->code[2] : '-', net->code[3] ? net->code[3] : '-',
                     net->code[4] ? net->code[4] : '-', net->code[5] ? net->code[5] : '-');
        desktop_font_draw_centered(font, r, code_box, 1.8f, COL_TEXT, spaced);

        char countdown[64];
        SDL_snprintf(countdown, sizeof(countdown), "有效期剩余 %u 秒", (unsigned)net->code_remaining);
        desktop_font_draw_centered(font, r, (SDL_FRect){hero.x, hero.y + 236, hero.w, 24},
                                   0.95f, COL_WARN, countdown);
    } else if (ai_busy) {
        const char *phase_zh = net->ai_draining ? "正在收尾排音..." :
                               net->call == XIAOTAI_STATE_AI_CONNECTING ? "正在连接 AI 服务..." :
                               net->ai_phase == XIAOTAI_AI_UI_SPEAKING ? "回复中" :
                               net->ai_phase == XIAOTAI_AI_UI_THINKING ? "思考中" : "聆听中";
        draw_face(r, hero.x + hero.w * 0.5f, hero.y + 66, net->ai_emotion,
                  net->ai_phase == XIAOTAI_AI_UI_SPEAKING && !prefs->speaker_muted && prefs->volume > 0,
                  SDL_GetTicks());
        char status_line[128];
#if XIAOTAI_DESKTOP_THING_CONNECT
        const char *emo_zh = xiaotai_ai_emotion_label_zh(net->ai_emotion);
#else
        const char *emo_zh = "平静";
#endif
        SDL_snprintf(status_line, sizeof(status_line), "AI 语音对讲 · %s · 表情:%s  (上行:%u 下行:%u)",
                     phase_zh, emo_zh ? emo_zh : "平静",
                     (unsigned)net->ai_tx_frames, (unsigned)net->ai_rx_frames);
        desktop_font_draw_centered(font, r, (SDL_FRect){hero.x, hero.y + 118, hero.w, 22},
                                   0.9f, COL_PRIMARY, status_line);

        const SDL_FRect cap_box = {hero.x + 28, hero.y + 148, hero.w - 56, 112};
        fill_box(r, cap_box, COL_CARD, COL_BORDER);
        const char *caption = net->ai_caption[0] ? net->ai_caption :
                              (net->call == XIAOTAI_STATE_AI_CONNECTING ?
                               "等待服务端确认 16 kHz A-law / Opus 会话..." : "请开始说话...");
        desktop_font_draw_wrapped(font, r, cap_box.x + 14, cap_box.y + 12,
                                  cap_box.w - 28, 4, 0.95f, COL_TEXT, caption);

        add_button(ui, r, font, (SDL_FRect){hero.x + hero.w * 0.5f - 90, hero.y + hero.h - 46, 180, 36},
                   ACT_AI_TOGGLE, COL_DANGER, COL_TEXT, "结束 AI 对讲", 0.95f);
    } else {
        draw_face(r, hero.x + hero.w * 0.5f, hero.y + 68, "happy", false, SDL_GetTicks());

        /* Real connection / pairing / permission status */
        char line1[160] = "离线模式：可在「设备设置」配置平台并连接";
        SDL_Color line1_col = COL_MUTED;
        if (net) {
            if (net->binding == XIAOTAI_BINDING_ONLINE && net->rtc_ready) {
                if (net->pairing_pending) {
                    SDL_strlcpy(line1, net->error == DESKTOP_BINDING_STORAGE ?
                        "已在线，但配对确认记录保存失败" : "已在线，配对结果待手机端确认", sizeof(line1));
                    line1_col = COL_WARN;
                } else {
                    SDL_snprintf(line1, sizeof(line1), "已在线 (%s) · 点击下方「AI 对讲」开始语音对话",
                                 net->device_id[0] ? net->device_id : "已绑定");
                    line1_col = COL_PRIMARY;
                }
            } else if (net->sdk_missing) {
                SDL_strlcpy(line1, "未找到 TiRTC v2.6.3 校验库，请确认安装或使用 --platform 指定", sizeof(line1));
                line1_col = COL_DANGER;
            } else if (net->binding == XIAOTAI_BINDING_FAILED) {
                const char *err = net->error == DESKTOP_BINDING_STORAGE ? "凭据安全存储不可用" :
                                  net->error == DESKTOP_BINDING_EXPIRED ? "绑定码已过期，正在刷新" :
                                  net->error == DESKTOP_BINDING_GRANT_INTERRUPTED ? "绑定中断，正在重试" :
                                  "平台服务暂不可用，正在重试";
                SDL_snprintf(line1, sizeof(line1), "%s (%s)", err, prefs->endpoint);
                line1_col = COL_DANGER;
            } else {
                SDL_snprintf(line1, sizeof(line1), "正在连接小钛平台: %s ...", prefs->endpoint);
                line1_col = COL_ACCENT;
            }
        }
        desktop_font_draw_centered(font, r, (SDL_FRect){hero.x + 12, hero.y + 124, hero.w - 24, 24},
                                   0.9f, line1_col, line1);

        /* Clear microphone & speaker permission/readiness panel */
        const desktop_device_status_t mic_st = devices->info[DESKTOP_MICROPHONE].status;
        const desktop_device_status_t spk_st = devices->info[DESKTOP_SPEAKER].status;
        char perm_line[160];
        SDL_snprintf(perm_line, sizeof(perm_line), "麦克风: %s (%d)   扬声器: %s (%d)%s",
                     device_status_zh(mic_st), devices->info[DESKTOP_MICROPHONE].count,
                     device_status_zh(spk_st), devices->info[DESKTOP_SPEAKER].count,
                     prefs->mic_muted ? "   [全局已闭麦]" : "");
        const bool mic_ok = mic_st == DESKTOP_DEVICE_DETECTED || mic_st == DESKTOP_DEVICE_OPEN;
        const bool spk_ok = spk_st == DESKTOP_DEVICE_DETECTED || spk_st == DESKTOP_DEVICE_OPEN;
        const SDL_FRect perm_box = {hero.x + 28, hero.y + 158, hero.w - 56, 44};
        fill_box(r, perm_box, COL_CARD, (mic_ok && spk_ok && !prefs->mic_muted) ? COL_BORDER : COL_WARN);
        desktop_font_draw(font, r, perm_box.x + 14, perm_box.y + 14, 0.85f, COL_TEXT, perm_line);
        if (!mic_ok) {
            add_button(ui, r, font, (SDL_FRect){perm_box.x + perm_box.w - 134, perm_box.y + 7, 124, 30},
                       ACT_REQUEST_MIC_PERM, COL_WARN, COL_DARK_TXT, "请求麦克风权限", 0.8f);
        }

        if (net && net->binding == XIAOTAI_BINDING_ONLINE && net->pairing_pending) {
            add_button(ui, r, font, (SDL_FRect){hero.x + 120, hero.y + 214, 200, 34},
                       ACT_PAIRING_RETRY, COL_WARN, COL_DARK_TXT, "重试配对 (B)", 0.9f);
            add_button(ui, r, font, (SDL_FRect){hero.x + 360, hero.y + 214, 220, 34},
                       ACT_PAIRING_CONFIRM, COL_PRIMARY, COL_TEXT, "确认手机已成功 (C)", 0.9f);
        } else if (!net) {
            add_button(ui, r, font, (SDL_FRect){hero.x + hero.w * 0.5f - 105, hero.y + 214, 210, 36},
                       ACT_CONNECT_PLATFORM, COL_ACCENT, COL_TEXT, "连接平台 / 首次配对", 0.9f);
        }

        if (ui->notice[0] && SDL_GetTicks() < ui->notice_until_ms) {
            fill_box(r, (SDL_FRect){hero.x + 28, hero.y + hero.h - 42, hero.w - 56, 32},
                     (SDL_Color){46, 36, 26, 255}, COL_WARN);
            desktop_font_draw_centered(font, r, (SDL_FRect){hero.x + 28, hero.y + hero.h - 42, hero.w - 56, 32},
                                       0.85f, COL_TEXT, ui->notice);
        }
    }

    /* Bottom 5-button actionable dock */
    const float btn_w = 128.0f, btn_h = 54.0f, gap = 12.0f;
    const float start_x = (WIN_W - (5 * btn_w + 4 * gap)) * 0.5f;
    add_button(ui, r, font, (SDL_FRect){start_x + 0 * (btn_w + gap), dock_y, btn_w, btn_h},
               ACT_AI_TOGGLE, ai_busy ? COL_DANGER : COL_PRIMARY, COL_TEXT,
               ai_busy ? "结束 AI" : "AI 对讲", 0.95f);
    add_button(ui, r, font, (SDL_FRect){start_x + 1 * (btn_w + gap), dock_y, btn_w, btn_h},
               ACT_QUICK_CALL, COL_ACCENT, COL_TEXT, "快捷呼叫", 0.95f);
    add_button(ui, r, font, (SDL_FRect){start_x + 2 * (btn_w + gap), dock_y, btn_w, btn_h},
               ACT_GO_CONTACTS, COL_CARD, COL_TEXT, "通讯录", 0.95f);
    add_button(ui, r, font, (SDL_FRect){start_x + 3 * (btn_w + gap), dock_y, btn_w, btn_h},
               ACT_GO_AQUARIUM, COL_CARD, COL_TEXT, "电子鱼缸", 0.95f);
    add_button(ui, r, font, (SDL_FRect){start_x + 4 * (btn_w + gap), dock_y, btn_w, btn_h},
               ACT_GO_SETTINGS, COL_CARD, COL_TEXT, "设备设置", 0.95f);
}

static void draw_contacts(ui_state_t *ui, SDL_Renderer *r, desktop_font_t *font,
                          const desktop_network_view_t *net)
{
    const float y0 = TOP_BAR_H + 14.0f;
    add_button(ui, r, font, (SDL_FRect){WIN_W - 126, y0, 110, 32},
               ACT_CONTACTS_REFRESH, COL_ACCENT, COL_TEXT, "刷新列表", 0.9f);

    if (!net || net->binding != XIAOTAI_BINDING_ONLINE) {
        const SDL_FRect box = {16, y0 + 44, WIN_W - 32, 340};
        fill_box(r, box, COL_SURFACE, COL_BORDER);
        desktop_font_draw_centered(font, r, (SDL_FRect){box.x, box.y + 110, box.w, 28},
                                   1.0f, COL_WARN, "尚未连接或绑定平台，无法加载真实联系人");
        add_button(ui, r, font, (SDL_FRect){WIN_W * 0.5f - 85, box.y + 166, 170, 38},
                   ACT_GO_SETTINGS, COL_PRIMARY, COL_TEXT, "前往设置连接", 0.95f);
        return;
    }

    char summary[96];
    if (net->contacts_loading) {
        SDL_strlcpy(summary, "正在从平台加载联系人...", sizeof(summary));
    } else if (net->contacts_error) {
        SDL_strlcpy(summary, "联系人加载失败，请点击右侧「刷新列表」重试", sizeof(summary));
    } else {
        SDL_snprintf(summary, sizeof(summary), "已加载 %u 位真实联系人（保留平台原始顺序）",
                     (unsigned)net->contacts.count);
    }
    desktop_font_draw(font, r, 18, y0 + 8, 0.9f, net->contacts_error ? COL_DANGER : COL_MUTED, summary);

    if (net->contacts.count == 0) {
        const SDL_FRect box = {16, y0 + 44, WIN_W - 32, 380};
        fill_box(r, box, COL_SURFACE, COL_BORDER);
        desktop_font_draw_centered(font, r, (SDL_FRect){box.x, box.y + 24, box.w, 24},
                                   1.0f, COL_TEXT, "暂无联系人");
        desktop_font_draw_centered(font, r, (SDL_FRect){box.x, box.y + 54, box.w, 24},
                                   0.9f, COL_MUTED, "请扫码或在 https://xiaotai.chat 授权添加联系人");
        desktop_font_draw_qr(r, WIN_W * 0.5f - 82, box.y + 98, 4.0f);
        return;
    }

    size_t indices[XIAOTAI_CONTACTS_MAX];
#if XIAOTAI_DESKTOP_THING_CONNECT
    const size_t total = xiaotai_contacts_grouped_indices(&net->contacts, indices, XIAOTAI_CONTACTS_MAX);
#else
    const size_t total = 0;
#endif
    const int pages = (int)((total + CONTACTS_PER_PAGE - 1) / CONTACTS_PER_PAGE);
    if (ui->contact_page >= pages) ui->contact_page = pages > 0 ? pages - 1 : 0;
    if (ui->selected_contact >= (int)total) ui->selected_contact = (int)total - 1;
    if (ui->selected_contact < 0 && total > 0) ui->selected_contact = 0;

    /* Left list */
    const SDL_FRect list_box = {16, y0 + 44, 370, 390};
    fill_box(r, list_box, COL_SURFACE, COL_BORDER);
    const int start = ui->contact_page * CONTACTS_PER_PAGE;
    for (int row = 0; row < CONTACTS_PER_PAGE && start + row < (int)total; ++row) {
        const xiaotai_contact_t *c = &net->contacts.entries[indices[start + row]];
        const bool sel = (start + row) == ui->selected_contact;
        const SDL_FRect rbox = {list_box.x + 10, list_box.y + 12 + row * 64, list_box.w - 20, 54};
        fill_box(r, rbox, sel ? COL_ACCENT : COL_CARD, sel ? COL_TEXT : COL_BORDER);
        char line[128];
        SDL_snprintf(line, sizeof(line), "[%s] %s",
                     c->type == XIAOTAI_CONTACT_VOIP ? "微信" : "设备",
                     c->name[0] ? c->name : c->id);
        desktop_font_draw(font, r, rbox.x + 10, rbox.y + 10, 0.9f, COL_TEXT, line);
        char sub[96];
        SDL_snprintf(sub, sizeof(sub), "%s · ID: %.26s", c->online ? "在线" : "离线", c->id);
        desktop_font_draw(font, r, rbox.x + 10, rbox.y + 32, 0.78f, COL_MUTED, sub);
        if (ui->button_count < MAX_BUTTONS) {
            ui->buttons[ui->button_count++] = (ui_button_t){
                .rect = rbox, .action = (ui_action_t)(ACT_CONTACT_SELECT_BASE + row),
            };
        }
    }
    if (pages > 1) {
        if (ui->contact_page > 0) {
            add_button(ui, r, font, (SDL_FRect){list_box.x + 10, list_box.y + 344, 96, 34},
                       ACT_CONTACTS_PREV, COL_CARD, COL_TEXT, "上一页", 0.85f);
        }
        char pbuf[32];
        SDL_snprintf(pbuf, sizeof(pbuf), "%d / %d", ui->contact_page + 1, pages);
        desktop_font_draw_centered(font, r, (SDL_FRect){list_box.x + 116, list_box.y + 344, 138, 34},
                                   0.9f, COL_MUTED, pbuf);
        if (ui->contact_page + 1 < pages) {
            add_button(ui, r, font, (SDL_FRect){list_box.x + list_box.w - 106, list_box.y + 344, 96, 34},
                       ACT_CONTACTS_NEXT, COL_CARD, COL_TEXT, "下一页", 0.85f);
        }
    }

    /* Right detail panel */
    const SDL_FRect detail = {398, y0 + 44, WIN_W - 414, 390};
    fill_box(r, detail, COL_SURFACE, COL_BORDER);
    if (ui->selected_contact >= 0 && ui->selected_contact < (int)total) {
        const xiaotai_contact_t *c = &net->contacts.entries[indices[ui->selected_contact]];
        desktop_font_draw(font, r, detail.x + 16, detail.y + 18, 1.05f, COL_TEXT,
                          c->name[0] ? c->name : "(未命名)");
        char info[128];
        SDL_snprintf(info, sizeof(info), "类型: %s",
                     c->type == XIAOTAI_CONTACT_VOIP ? "微信联系人 (VoIP)" : "设备联系人");
        desktop_font_draw(font, r, detail.x + 16, detail.y + 56, 0.9f, COL_MUTED, info);
        SDL_snprintf(info, sizeof(info), "状态: %s", c->online ? "在线" : "离线");
        desktop_font_draw(font, r, detail.x + 16, detail.y + 84, 0.9f,
                          c->online ? COL_PRIMARY : COL_MUTED, info);
        SDL_snprintf(info, sizeof(info), "ID: %.28s", c->id);
        desktop_font_draw(font, r, detail.x + 16, detail.y + 112, 0.85f, COL_MUTED, info);

        desktop_font_draw_wrapped(font, r, detail.x + 16, detail.y + 158, detail.w - 32, 5, 0.85f,
            COL_TEXT,
            "当前桌面版已接入真实通讯录加载、联系人选择、设备来电接听与真实 AI 语音对讲。"
            "主叫外呼尚未接入，不伪造拨通。");
    }
}

static void draw_wechat_guide(ui_state_t *ui, SDL_Renderer *r, desktop_font_t *font)
{
    (void)ui;
    const SDL_FRect box = {24, TOP_BAR_H + 18, WIN_W - 48, WIN_H - TOP_BAR_H - 36};
    fill_box(r, box, COL_SURFACE, COL_BORDER);
    desktop_font_draw_centered(font, r, (SDL_FRect){box.x, box.y + 20, box.w, 26},
                               1.1f, COL_TEXT, "暂无可用的微信联系人");
    desktop_font_draw_centered(font, r, (SDL_FRect){box.x, box.y + 56, box.w, 24},
                               0.9f, COL_MUTED, "请使用微信扫描下方小程序码，或在 https://xiaotai.chat 授权添加联系人");
    desktop_font_draw_qr(r, WIN_W * 0.5f - 82, box.y + 104, 4.0f);
    desktop_font_draw_centered(font, r, (SDL_FRect){box.x, box.y + 292, box.w, 24},
                               0.88f, COL_WARN, "快捷呼叫按平台返回顺序选择首个微信联系人，不会改拨设备联系人");
    add_button(ui, r, font, (SDL_FRect){WIN_W * 0.5f - 80, box.y + 340, 160, 38},
               ACT_GO_CONTACTS, COL_ACCENT, COL_TEXT, "查看通讯录", 0.95f);
}

static void draw_settings(ui_state_t *ui, SDL_Renderer *r, desktop_font_t *font,
                          const desktop_devices_t *devices,
                          const desktop_preferences_store_t *store,
                          const desktop_network_view_t *net)
{
    const desktop_preferences_t *p = &store->current;
    const float y0 = TOP_BAR_H + 12.0f;

    /* Save status pill */
    const char *save_txt = store->save_status == DESKTOP_PREF_SAVE_SAVED ? "设置已保存" :
                           store->save_status == DESKTOP_PREF_SAVE_FAILED ? XIAOTAI_UI_SAVE_RETRY : "默认/已加载";
    const SDL_Color save_col = store->save_status == DESKTOP_PREF_SAVE_FAILED ? COL_DANGER :
                               store->save_status == DESKTOP_PREF_SAVE_SAVED ? COL_PRIMARY : COL_MUTED;
    desktop_font_draw(font, r, WIN_W - 150, y0 + 2, 0.85f, save_col, save_txt);

    /* Left column: Persisted product settings (PRODUCT_INTERACTION_PROFILES §6.2.2) */
    const SDL_FRect left = {14, y0 + 26, 354, WIN_H - y0 - 40};
    fill_box(r, left, COL_SURFACE, COL_BORDER);
    float ry = left.y + 12;

    /* Row 1: Speaker Volume 0-10 */
    add_button(ui, r, font, (SDL_FRect){left.x + 10, ry, 42, 34}, ACT_VOL_DOWN,
               p->volume > 0 ? COL_CARD : COL_BG, COL_TEXT, "-", 1.1f);
    char vbuf[48];
    SDL_snprintf(vbuf, sizeof(vbuf), "%s: %u / 10", XIAOTAI_UI_VOLUME, (unsigned)p->volume);
    desktop_font_draw_centered(font, r, (SDL_FRect){left.x + 56, ry, 242, 34}, 0.9f, COL_TEXT, vbuf);
    add_button(ui, r, font, (SDL_FRect){left.x + left.w - 52, ry, 42, 34}, ACT_VOL_UP,
               p->volume < 10 ? COL_CARD : COL_BG, COL_TEXT, "+", 1.1f);
    ry += 44;

    /* Row 2: Mic Sensitivity 1-5 */
    add_button(ui, r, font, (SDL_FRect){left.x + 10, ry, 42, 34}, ACT_SENS_DOWN,
               p->mic_sensitivity > 1 ? COL_CARD : COL_BG, COL_TEXT, "-", 1.1f);
    SDL_snprintf(vbuf, sizeof(vbuf), "%s: %s", XIAOTAI_UI_SENSITIVITY,
                 desktop_preferences_mic_sens_label(p->mic_sensitivity));
    desktop_font_draw_centered(font, r, (SDL_FRect){left.x + 56, ry, 242, 34}, 0.85f, COL_TEXT, vbuf);
    add_button(ui, r, font, (SDL_FRect){left.x + left.w - 52, ry, 42, 34}, ACT_SENS_UP,
               p->mic_sensitivity < 5 ? COL_CARD : COL_BG, COL_TEXT, "+", 1.1f);
    ry += 46;

    /* Row 3: Speaker & Mic Switches */
    add_button(ui, r, font, (SDL_FRect){left.x + 10, ry, 162, 38}, ACT_TOGGLE_SPEAKER,
               p->speaker_muted ? COL_DANGER : COL_PRIMARY, COL_TEXT,
               p->speaker_muted ? "扬声器: 已关闭" : "扬声器: 已开启", 0.88f);
    add_button(ui, r, font, (SDL_FRect){left.x + 182, ry, 162, 38}, ACT_TOGGLE_MIC,
               p->mic_muted ? COL_DANGER : COL_PRIMARY, COL_TEXT,
               p->mic_muted ? "麦克风: 已关闭" : "麦克风: 已开启", 0.88f);
    ry += 48;

    /* Row 4: Auto Sleep & Response Tone */
    char sbuf[48];
    SDL_snprintf(sbuf, sizeof(sbuf), "息屏: %s", desktop_preferences_sleep_label(p->auto_sleep_index));
    add_button(ui, r, font, (SDL_FRect){left.x + 10, ry, 162, 38}, ACT_CYCLE_SLEEP,
               COL_CARD, COL_TEXT, sbuf, 0.88f);
    add_button(ui, r, font, (SDL_FRect){left.x + 182, ry, 162, 38}, ACT_TOGGLE_TONE,
               p->response_tone ? COL_ACCENT : COL_CARD, COL_TEXT,
               p->response_tone ? "回应声: 已开启" : "回应声: 已关闭", 0.88f);
    ry += 52;

    /* Row 5: Platform Endpoint & Connect */
    desktop_font_draw(font, r, left.x + 12, ry, 0.85f, COL_MUTED, "服务发现地址 (点击编辑，回车确认):");
    ry += 22;
    const SDL_FRect ep_box = {left.x + 10, ry, left.w - 20, 34};
    fill_box(r, ep_box, COL_BG, ui->editing_endpoint ? COL_PRIMARY : COL_BORDER);
    const char *ep_show = ui->editing_endpoint ? ui->endpoint_draft : p->endpoint;
    desktop_font_draw(font, r, ep_box.x + 8, ep_box.y + 9, 0.82f, COL_TEXT, ep_show);
    if (ui->button_count < MAX_BUTTONS) {
        ui->buttons[ui->button_count++] = (ui_button_t){.rect = ep_box, .action = ACT_EDIT_ENDPOINT};
    }
    ry += 44;

    add_button(ui, r, font, (SDL_FRect){left.x + 10, ry, 162, 38}, ACT_CONNECT_PLATFORM,
               COL_ACCENT, COL_TEXT, net ? "重新连接平台" : "连接平台", 0.9f);
    add_button(ui, r, font, (SDL_FRect){left.x + 182, ry, 162, 38}, ACT_RESET_OPEN,
               COL_DANGER, COL_TEXT, "重置设备", 0.9f);

    /* Right column: Peripheral Permissions & Network Info */
    const SDL_FRect right = {380, y0 + 26, WIN_W - 394, WIN_H - y0 - 40};
    fill_box(r, right, COL_SURFACE, COL_BORDER);
    float dy = right.y + 12;
    desktop_font_draw(font, r, right.x + 12, dy, 0.95f, COL_TEXT, "外设权限与自检");
    add_button(ui, r, font, (SDL_FRect){right.x + right.w - 116, dy - 4, 104, 28},
               ACT_RESCAN_DEVICES, COL_CARD, COL_TEXT, "重扫 (R)", 0.82f);
    dy += 34;

    static const char *dev_labels[DESKTOP_DEVICE_COUNT] = {"麦克风", "扬声器", "摄像头"};
    for (unsigned i = 0; i < DESKTOP_DEVICE_COUNT; ++i) {
        const SDL_FRect row = {right.x + 10, dy, right.w - 20, 44};
        fill_box(r, row, COL_CARD, COL_BORDER);
        char dline[96];
        SDL_snprintf(dline, sizeof(dline), "%s: %s [%d]%s", dev_labels[i],
                     device_status_zh(devices->info[i].status), devices->info[i].count,
                     (i == DESKTOP_MICROPHONE && devices->capture && devices->captured_bytes) ? " PCM" : "");
        desktop_font_draw(font, r, row.x + 8, row.y + 14, 0.82f, COL_TEXT, dline);
        add_button(ui, r, font, (SDL_FRect){row.x + row.w - 84, row.y + 7, 76, 30},
                   (ui_action_t)(ACT_TOGGLE_DEV_BASE + i),
                   devices->requested[i] ? COL_DANGER : COL_PRIMARY, COL_TEXT,
                   devices->requested[i] ? "停止" : "测试", 0.82f);
        dy += 52;
    }

    dy += 8;
    desktop_font_draw(font, r, right.x + 12, dy, 0.95f, COL_TEXT, "网络与 SDK 信息");
    dy += 26;
    char nbuf[128];
    SDL_snprintf(nbuf, sizeof(nbuf), "TiRTC SDK: %s",
                 ui->sdk_found ? "v2.6.3 已发现" : "未发现 (离线)");
    desktop_font_draw(font, r, right.x + 12, dy, 0.82f, ui->sdk_found ? COL_PRIMARY : COL_WARN, nbuf);
    dy += 24;
    SDL_snprintf(nbuf, sizeof(nbuf), "设备 ID: %s",
                 (net && net->device_id[0]) ? net->device_id : "(未绑定)");
    desktop_font_draw(font, r, right.x + 12, dy, 0.82f, COL_MUTED, nbuf);
    dy += 24;
    SDL_snprintf(nbuf, sizeof(nbuf), "MQTT: %s   TiRTC: %s",
                 (net && net->mqtt_ready) ? "已连接" : "未连接",
                 (net && net->rtc_ready) ? "就绪" : "未就绪");
    desktop_font_draw(font, r, right.x + 12, dy, 0.82f, COL_MUTED, nbuf);

    /* Two-step Reset Confirmation Modal */
    if (ui->reset_modal) {
        const SDL_FRect modal = {130, 140, WIN_W - 260, 220};
        fill_box(r, modal, COL_BG, COL_DANGER);
        desktop_font_draw_centered(font, r, (SDL_FRect){modal.x, modal.y + 18, modal.w, 26},
                                   1.05f, COL_TEXT, "确认重置设备？");
        desktop_font_draw_wrapped(font, r, modal.x + 22, modal.y + 60, modal.w - 44, 3, 0.88f,
            COL_MUTED, "将清除本机设置、服务地址覆盖项以及设备绑定凭据，并断开当前平台连接。");
        add_button(ui, r, font, (SDL_FRect){modal.x + 30, modal.y + modal.h - 54, 170, 38},
                   ACT_RESET_CANCEL, COL_CARD, COL_TEXT, "取消", 0.95f);
        add_button(ui, r, font, (SDL_FRect){modal.x + modal.w - 200, modal.y + modal.h - 54, 170, 38},
                   ACT_RESET_CONFIRM, COL_DANGER, COL_TEXT, "确认重置", 0.95f);
    }
}

static void draw_aquarium_page(ui_state_t *ui, SDL_Renderer *r, SDL_Texture *texture,
                               desktop_font_t *font, const aquarium_t *aquarium,
                               const desktop_network_view_t *net)
{
    const bool ai_busy = net && net->owner == XIAOTAI_OWNER_AI;
    add_button(ui, r, font, (SDL_FRect){230, 7, 118, 30}, ACT_AI_TOGGLE,
               ai_busy ? COL_DANGER : COL_PRIMARY, COL_TEXT,
               ai_busy ? "结束 AI" : "AI 对讲", 0.9f);

    const SDL_FRect view = {AQ_X, AQ_Y, AQ_W, AQ_H};
    SDL_UpdateTexture(texture, NULL, aquarium->pixels, LUA_APP_WIDTH * sizeof(uint16_t));
    SDL_RenderTexture(r, texture, NULL, &view);
    set_color(r, COL_BORDER);
    SDL_RenderRect(r, &view);

    for (unsigned i = 0; i < aquarium->frame.text_count; ++i) {
        const uint32_t color = aquarium->frame.texts[i].color;
        SDL_SetRenderDrawColor(r, color >> 16, color >> 8, color, 255);
        SDL_RenderDebugText(r, AQ_X + aquarium->frame.texts[i].x * SCALE,
                            AQ_Y + aquarium->frame.texts[i].y * SCALE, aquarium->frame.texts[i].text);
    }

    if (ai_busy && net->ai_caption[0]) {
        const SDL_FRect sub = {AQ_X + 16, AQ_Y + AQ_H - 68, AQ_W - 32, 58};
        fill_box(r, sub, (SDL_Color){10, 22, 30, 210}, COL_PRIMARY);
        desktop_font_draw_wrapped(font, r, sub.x + 10, sub.y + 8, sub.w - 20, 2, 0.88f,
                                  COL_TEXT, net->ai_caption);
    }

    char footer[128];
    SDL_snprintf(footer, sizeof(footer), "点击鱼缸投喂 · 点击左上角换配色 · 成长:%d 配色:%d · Esc 返回首页",
                 aquarium->saved[0], aquarium->saved[2]);
    desktop_font_draw_centered(font, r, (SDL_FRect){0, AQ_Y + AQ_H + 14, WIN_W, 24},
                               0.85f, COL_MUTED, footer);
}

static bool draw_app(ui_state_t *ui, SDL_Renderer *r, SDL_Texture *texture,
                     desktop_font_t *font, const aquarium_t *aquarium,
                     const desktop_devices_t *devices,
                     const desktop_preferences_store_t *store,
                     const desktop_network_view_t *net)
{
    ui->button_count = 0;
    set_color(r, COL_BG);
    if (!SDL_RenderClear(r)) return false;

    draw_top_bar(ui, r, font, &store->current, net);
    switch (ui->page) {
    case PAGE_HOME:
        draw_home(ui, r, font, devices, &store->current, net);
        break;
    case PAGE_CONTACTS:
        draw_contacts(ui, r, font, net);
        break;
    case PAGE_WECHAT_GUIDE:
        draw_wechat_guide(ui, r, font);
        break;
    case PAGE_SETTINGS:
        draw_settings(ui, r, font, devices, store, net);
        break;
    case PAGE_AQUARIUM:
        draw_aquarium_page(ui, r, texture, font, aquarium, net);
        break;
    }
    draw_call_banner(ui, r, font, net);
    return SDL_RenderPresent(r);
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

static bool smoke_test(aquarium_t *aquarium, SDL_Renderer *renderer, SDL_Texture *texture,
                       desktop_font_t *font)
{
    const desktop_devices_t devices = {0};
    desktop_preferences_store_t store = {0};
    desktop_preferences_defaults(&store.current);
    ui_state_t ui = {.page = PAGE_AQUARIUM};
    if (!aquarium_tick(aquarium, 0, &devices) || !aquarium->frame.count) return false;
    const int32_t original_palette = aquarium->saved[2], original_growth = aquarium->saved[0];
    aquarium_canvas_pointer(aquarium, SCRIPT_TOUCH_DOWN, AQ_X + 16, AQ_Y + 16);
    aquarium_canvas_pointer(aquarium, SCRIPT_TOUCH_UP, AQ_X + 16, AQ_Y + 16);
    if (!aquarium_tick(aquarium, 30, &devices) ||
        !smoke_hold(aquarium, &aquarium->business, 60, &devices) ||
        !aquarium_tick(aquarium, 90, &devices)) return false;
    if (!aquarium->business.lua.vm || aquarium->saved[2] != (original_palette + 1) % 4)
        return SDL_SetError("Aquarium did not recover and apply pointer input");
    aquarium_canvas_pointer(aquarium, SCRIPT_TOUCH_DOWN, AQ_X + 116, AQ_Y + 160);
    aquarium_canvas_pointer(aquarium, SCRIPT_TOUCH_UP, AQ_X + 116, AQ_Y + 160);
    if (!aquarium_tick(aquarium, 120, &devices) ||
        !smoke_hold(aquarium, &aquarium->renderer, 150, &devices)) return false;
    for (int ms = 180; ms <= 3600; ms += 30)
        if (!aquarium_tick(aquarium, ms, &devices)) return false;
    if (!aquarium->renderer.lua.vm || aquarium->saved[0] != original_growth + 1)
        return SDL_SetError("Aquarium did not recover and consume exactly one pellet");
    SDL_Log("Aquarium retained both timed-out frames and consumed one pellet, saved growth=%d", aquarium->saved[0]);
    if (!draw_app(&ui, renderer, texture, font, aquarium, &devices, &store, NULL)) return false;
    ui.page = PAGE_HOME;
    return draw_app(&ui, renderer, texture, font, aquarium, &devices, &store, NULL);
}

static bool smoke_save(aquarium_t *aquarium, SDL_Renderer *renderer, SDL_Texture *texture,
                       desktop_font_t *font)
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
                   smoke_test(aquarium, renderer, texture, font);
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
    aquarium_close(aquarium);
    *aquarium = (aquarium_t){0};
    aquarium_open(aquarium, false, NULL);
    aquarium->save_path = SDL_strdup(path);
    static const char corrupt[] = "8 9999999999999999999999999 3 0";
    success = SDL_SaveFile(path, corrupt, sizeof(corrupt) - 1) && success;
    aquarium_load_save(aquarium);
    success = success && aquarium->saved[0] == 0 && aquarium->saved[1] == 0 && aquarium->saved[2] == 0;
    SDL_RemovePath(path);
    return success || SDL_SetError("Aquarium save did not restore or reject corrupted input");
}

/* ── Main Interactive Window Loop ────────────────────────────────────────── */

static void stop_diagnostic_audio(desktop_devices_t *devices)
{
    if (devices->requested[DESKTOP_MICROPHONE]) desktop_devices_toggle(devices, DESKTOP_MICROPHONE);
    if (devices->requested[DESKTOP_SPEAKER]) desktop_devices_toggle(devices, DESKTOP_SPEAKER);
}

static void handle_action(ui_state_t *ui, ui_action_t action, SDL_Window *window,
                          desktop_devices_t *devices, desktop_preferences_store_t *prefs,
                          desktop_network_t **connection, const desktop_network_view_t *net)
{
    desktop_network_t *network = *connection;
    if (action != ACT_EDIT_ENDPOINT && ui->editing_endpoint) {
        ui->editing_endpoint = false;
        SDL_StopTextInput(window);
    }

    if (action >= ACT_CONTACT_SELECT_BASE && action < ACT_CONTACT_SELECT_BASE + CONTACTS_PER_PAGE) {
        ui->selected_contact = ui->contact_page * CONTACTS_PER_PAGE + (int)(action - ACT_CONTACT_SELECT_BASE);
        return;
    }
    if (action >= ACT_TOGGLE_DEV_BASE && action < ACT_TOGGLE_DEV_BASE + DESKTOP_DEVICE_COUNT) {
        desktop_devices_toggle(devices, (desktop_device_kind_t)(action - ACT_TOGGLE_DEV_BASE));
        return;
    }

    switch (action) {
    case ACT_GO_HOME:
        ui->page = PAGE_HOME;
        ui->reset_modal = false;
        break;
    case ACT_GO_CONTACTS:
        ui->page = PAGE_CONTACTS;
        ui->reset_modal = false;
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network) desktop_network_action(network, DESKTOP_NETWORK_REFRESH_CONTACTS, 0);
#endif
        break;
    case ACT_GO_SETTINGS:
        ui->page = PAGE_SETTINGS;
        ui->reset_modal = false;
        break;
    case ACT_GO_AQUARIUM:
        ui->page = PAGE_AQUARIUM;
        ui->reset_modal = false;
        break;
    case ACT_CONTACTS_REFRESH:
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network) desktop_network_action(network, DESKTOP_NETWORK_REFRESH_CONTACTS, 0);
        else set_notice(ui, "当前离线，无法刷新联系人", 3500);
#endif
        break;
    case ACT_CONTACTS_PREV:
        if (ui->contact_page > 0) --ui->contact_page;
        break;
    case ACT_CONTACTS_NEXT:
        ++ui->contact_page;
        break;
    case ACT_QUICK_CALL: {
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (!network || !net || net->binding != XIAOTAI_BINDING_ONLINE) {
            set_notice(ui, "当前离线或未绑定，无法发起快捷呼叫", 3500);
            break;
        }
        xiaotai_contact_t first_wx;
        if (xiaotai_contacts_first_of_type(&net->contacts, XIAOTAI_CONTACT_VOIP, &first_wx) !=
            XIAOTAI_CONTACT_MATCH_OK) {
            ui->page = PAGE_WECHAT_GUIDE;
        } else {
            char msg[128];
            SDL_snprintf(msg, sizeof(msg), "首个微信联系人: %s（桌面端暂未接入外呼信令）",
                         first_wx.name[0] ? first_wx.name : first_wx.id);
            set_notice(ui, msg, 4500);
            ui->page = PAGE_CONTACTS;
        }
#else
        set_notice(ui, "当前构建未启用 Thing Connect 联网模块", 3500);
#endif
        break;
    }
    case ACT_AI_TOGGLE: {
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network && net && net->owner == XIAOTAI_OWNER_AI) {
            desktop_network_action(network, DESKTOP_NETWORK_AI_STOP, net->call_generation);
            set_notice(ui, "正在结束 AI 对讲...", 2500);
            break;
        }
        if (prefs->current.mic_muted) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "AI start blocked: global microphone muted (enable in Settings)");
            set_notice(ui, "麦克风已关闭，请在设置中开启", 4000);
            break;
        }
        if (!network || !net || net->binding != XIAOTAI_BINDING_ONLINE || !net->rtc_ready) {
            set_notice(ui, "离线或未完成绑定，无法启动 AI 对讲", 4000);
            break;
        }
        const desktop_device_status_t mic = devices->info[DESKTOP_MICROPHONE].status;
        const desktop_device_status_t spk = devices->info[DESKTOP_SPEAKER].status;
        const bool mic_ok = mic == DESKTOP_DEVICE_DETECTED || mic == DESKTOP_DEVICE_OPEN;
        const bool spk_ok = spk == DESKTOP_DEVICE_DETECTED || spk == DESKTOP_DEVICE_OPEN;
        if (!mic_ok || !spk_ok) {
            set_notice(ui, mic == DESKTOP_DEVICE_DENIED ?
                       "麦克风权限被拒绝，请在系统设置中授权" :
                       "请先授予麦克风权限并连接音频设备", 4500);
            break;
        }
        stop_diagnostic_audio(devices);
        desktop_network_action(network, DESKTOP_NETWORK_AI_START, 0);
#else
        set_notice(ui, "当前构建未启用 Thing Connect 联网模块", 3500);
#endif
        break;
    }
    case ACT_REQUEST_MIC_PERM:
        if (!devices->requested[DESKTOP_MICROPHONE])
            desktop_devices_toggle(devices, DESKTOP_MICROPHONE);
        desktop_devices_update(devices);
        if (devices->requested[DESKTOP_MICROPHONE] &&
            devices->info[DESKTOP_MICROPHONE].status == DESKTOP_DEVICE_OPEN) {
            desktop_devices_toggle(devices, DESKTOP_MICROPHONE);
        }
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
    case ACT_CYCLE_SLEEP:
        prefs->current.auto_sleep_index = (uint8_t)((prefs->current.auto_sleep_index + 1U) % DESKTOP_SLEEP_COUNT);
        (void)desktop_preferences_store_save(prefs);
        break;
    case ACT_TOGGLE_TONE:
        prefs->current.response_tone = !prefs->current.response_tone;
        (void)desktop_preferences_store_save(prefs);
        break;
    case ACT_EDIT_ENDPOINT:
        ui->editing_endpoint = true;
        SDL_strlcpy(ui->endpoint_draft, prefs->current.endpoint, sizeof(ui->endpoint_draft));
        SDL_StartTextInput(window);
        break;
    case ACT_CONNECT_PLATFORM:
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (!ui->sdk_found) ui->sdk_found = desktop_network_find_sdk(ui->sdk_path, sizeof(ui->sdk_path));
        if (!ui->sdk_found) {
            set_notice(ui, "未找到 TiRTC v2.6.3 校验库，无法联网", 4000);
            break;
        }
        if (!desktop_preferences_endpoint_valid(prefs->current.endpoint)) {
            set_notice(ui, "服务发现地址必须为有效的 https:// URL", 4000);
            break;
        }
        desktop_network_close(*connection);
        *connection = desktop_network_open(prefs->current.endpoint, ui->sdk_path);
        ui->page = PAGE_HOME;
        set_notice(ui, *connection ? "正在连接小钛平台..." : "无法启动平台连接线程", 3000);
#else
        set_notice(ui, "当前构建未启用 Thing Connect", 3500);
#endif
        break;
    case ACT_RESCAN_DEVICES:
        desktop_devices_rescan(devices);
        break;
    case ACT_RESET_OPEN:
        ui->reset_modal = true;
        break;
    case ACT_RESET_CANCEL:
        ui->reset_modal = false;
        break;
    case ACT_RESET_CONFIRM:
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
            ui->reset_modal = false;
            set_notice(ui, pref_ok ? "已重置设备设置与绑定凭据" : "重置失败，请重试", 4000);
        }
        break;
    case ACT_CALL_ACCEPT:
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
    case ACT_PAIRING_RETRY:
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network) desktop_network_pairing(network, DESKTOP_PAIRING_RETRY);
#endif
        break;
    case ACT_PAIRING_CONFIRM:
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (network) desktop_network_pairing(network, DESKTOP_PAIRING_USER_CONFIRMED);
#endif
        break;
    default:
        break;
    }
}

static bool run_window(aquarium_t *aquarium, SDL_Window *window, SDL_Renderer *renderer,
                       SDL_Texture *texture, desktop_font_t *font, bool startup_test,
                       desktop_preferences_store_t *prefs, desktop_network_t **connection,
                       ui_state_t *ui)
{
    desktop_devices_t devices;
    desktop_devices_init(&devices);
    desktop_network_view_t network_view = {0};
    const Uint64 start = SDL_GetTicks();
    Uint64 next_frame = start, next_save = start + 15000;
    bool running = true, paused = false, success = true;

    while (running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            desktop_devices_event(&devices, &event);
            switch (event.type) {
            case SDL_EVENT_QUIT: running = false; break;
            case SDL_EVENT_WINDOW_MINIMIZED: paused = true; break;
            case SDL_EVENT_WINDOW_RESTORED: paused = false; break;
            case SDL_EVENT_TEXT_INPUT:
                if (ui->editing_endpoint) {
                    const size_t cur = SDL_strlen(ui->endpoint_draft);
                    const size_t add = SDL_strlen(event.text.text);
                    if (cur + add < sizeof(ui->endpoint_draft))
                        SDL_strlcat(ui->endpoint_draft, event.text.text, sizeof(ui->endpoint_draft));
                }
                break;
            case SDL_EVENT_KEY_DOWN:
                if (ui->editing_endpoint) {
                    if (event.key.key == SDLK_BACKSPACE) {
                        const size_t len = SDL_strlen(ui->endpoint_draft);
                        if (len > 0) ui->endpoint_draft[len - 1] = '\0';
                    } else if (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER) {
                        ui->editing_endpoint = false;
                        SDL_StopTextInput(window);
                        if (desktop_preferences_set_endpoint(&prefs->current, ui->endpoint_draft)) {
                            (void)desktop_preferences_store_save(prefs);
                            set_notice(ui, "服务地址已保存，点击「重新连接平台」生效", 3500);
                        } else {
                            set_notice(ui, "地址格式无效，须以 https:// 开头", 3500);
                        }
                    } else if (event.key.key == SDLK_ESCAPE) {
                        ui->editing_endpoint = false;
                        SDL_StopTextInput(window);
                    }
                    break;
                }
                if (event.key.repeat) break;
                if (event.key.key == SDLK_ESCAPE) {
                    if (ui->reset_modal) ui->reset_modal = false;
                    else if (ui->page != PAGE_HOME) ui->page = PAGE_HOME;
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
                aquarium_canvas_pointer(aquarium, SCRIPT_TOUCH_CANCEL, 0, 0);
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (event.button.button == SDL_BUTTON_LEFT &&
                    SDL_ConvertEventToRenderCoordinates(renderer, &event)) {
                    const float mx = event.button.x, my = event.button.y;
                    if (ui->page == PAGE_AQUARIUM && my >= AQ_Y && my < AQ_Y + AQ_H &&
                        mx >= AQ_X && mx < AQ_X + AQ_W) {
                        aquarium_canvas_pointer(aquarium,
                            event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? SCRIPT_TOUCH_DOWN : SCRIPT_TOUCH_UP,
                            (int)mx, (int)my);
                    } else if (event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                        const ui_action_t act = hit_button(ui, mx, my);
                        if (act != ACT_NONE) {
                            handle_action(ui, act, window, &devices, prefs, connection,
                                          *connection ? &network_view : NULL);
                        }
                    }
                }
                break;
            case SDL_EVENT_MOUSE_MOTION:
                if (ui->page == PAGE_AQUARIUM && aquarium->pointer.active &&
                    SDL_ConvertEventToRenderCoordinates(renderer, &event)) {
                    aquarium_canvas_pointer(aquarium, SCRIPT_TOUCH_MOVE,
                                            (int)event.motion.x, (int)event.motion.y);
                }
                break;
            }
        }
        desktop_devices_update(&devices);
#if XIAOTAI_DESKTOP_THING_CONNECT
        if (*connection) {
            const desktop_device_status_t mic = devices.info[DESKTOP_MICROPHONE].status;
            const desktop_device_status_t speaker = devices.info[DESKTOP_SPEAKER].status;
            desktop_network_audio(*connection,
                mic == DESKTOP_DEVICE_DETECTED || mic == DESKTOP_DEVICE_OPEN,
                speaker == DESKTOP_DEVICE_DETECTED || speaker == DESKTOP_DEVICE_OPEN);
            const desktop_audio_settings_t audio_cfg = {
                .volume = prefs->current.volume,
                .mic_sensitivity = prefs->current.mic_sensitivity,
                .speaker_muted = prefs->current.speaker_muted,
                .mic_muted = prefs->current.mic_muted,
            };
            desktop_network_settings(*connection, &audio_cfg);
            network_view = desktop_network_view(*connection);
            if (network_view.ai_end_reason != ui->seen_end_reason) {
                ui->seen_end_reason = network_view.ai_end_reason;
                if (network_view.ai_end_reason == XIAOTAI_AI_END_REMOTE_NORMAL)
                    set_notice(ui, "AI 对话已完成", 3000);
                else if (network_view.ai_end_reason == XIAOTAI_AI_END_LOCAL)
                    set_notice(ui, "已结束 AI 对讲", 2500);
                else if (network_view.ai_end_reason == XIAOTAI_AI_END_REJECTED)
                    set_notice(ui, "服务端拒绝了 AI 会话或音频格式不匹配", 4500);
                else if (network_view.ai_end_reason == XIAOTAI_AI_END_TIMEOUT)
                    set_notice(ui, "AI 连接超时，请重试", 4000);
                else if (network_view.ai_end_reason == XIAOTAI_AI_END_REMOTE_ERROR)
                    set_notice(ui, "AI 语音连接中断", 4000);
                else if (network_view.ai_end_reason == XIAOTAI_AI_END_MEDIA_UNAVAILABLE)
                    set_notice(ui, "音频设备不可用，已结束 AI 对讲", 4000);
            }
        } else {
            network_view = (desktop_network_view_t){0};
        }
#endif
        const Uint64 now = SDL_GetTicks();
        if (!paused && now >= next_frame) {
            const bool need_aquarium = ui->page == PAGE_AQUARIUM || startup_test;
            if (need_aquarium && !aquarium_tick(aquarium, (int32_t)(now - start), &devices)) {
                success = false;
                break;
            }
            if (!draw_app(ui, renderer, texture, font, aquarium, &devices, prefs,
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
    const bool smoke = argc == 2 && SDL_strcmp(argv[1], "--smoke-test") == 0;
    const bool save_test = argc == 2 && SDL_strcmp(argv[1], "--save-test") == 0;
    const bool inspect = argc == 2 && SDL_strcmp(argv[1], "--inspect-devices") == 0;
    const bool probe_input = argc == 2 && SDL_strcmp(argv[1], "--probe-input") == 0;
    const bool startup = argc == 2 && SDL_strcmp(argv[1], "--startup-test") == 0;
    bool platform = false;
#if XIAOTAI_DESKTOP_THING_CONNECT
    platform = argc == 4 && SDL_strcmp(argv[1], "--platform") == 0;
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
    if (argc > 1 && !smoke && !save_test && !inspect && !probe_input && !startup && !platform) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Usage: xiaotai-desktop [--smoke-test | --save-test | --startup-test | --inspect-devices | --probe-input]");
#if XIAOTAI_DESKTOP_THING_CONNECT
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Platform mode: xiaotai-desktop --platform HTTPS_ENDPOINT TIRTC_LIBRARY");
#endif
        return 2;
    }
    if (inspect || probe_input) return inspect_devices(probe_input);
    const bool headless = smoke || save_test;
    if (headless) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "SDL: %s", SDL_GetError());
        return 1;
    }
    static aquarium_t aquarium;
    SDL_Window *window = SDL_CreateWindow("小钛 XiaoTai Desktop", WIN_W, WIN_H,
        headless ? SDL_WINDOW_HIDDEN : SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, headless ? "software" : NULL) : NULL;
    SDL_Texture *texture = renderer ? SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565,
        SDL_TEXTUREACCESS_STREAMING, LUA_APP_WIDTH, LUA_APP_HEIGHT) : NULL;
    desktop_font_t *font = renderer ? desktop_font_create(renderer) : NULL;
    const char *test_profile = (smoke || startup) ? SDL_getenv("XIAOTAI_DESKTOP_TEST_PROFILE") : NULL;
    if (test_profile && !*test_profile) test_profile = NULL;
    aquarium_open(&aquarium, test_profile || (!headless && !startup), test_profile);
    desktop_preferences_store_t prefs;
    desktop_preferences_store_open(&prefs, test_profile);

    ui_state_t ui = {.page = PAGE_HOME, .selected_contact = -1, .cli_platform_mode = platform};
    desktop_network_t *network = NULL;
#if XIAOTAI_DESKTOP_THING_CONNECT
    if (platform && texture) {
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
    bool success = texture && font &&
        SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST) &&
        SDL_SetRenderLogicalPresentation(renderer, WIN_W, WIN_H, SDL_LOGICAL_PRESENTATION_LETTERBOX) &&
        (!platform || network);
    if (success) {
        if (smoke) {
            success = smoke_test(&aquarium, renderer, texture, font);
            if (success) aquarium_save(&aquarium);
        } else if (save_test) {
            success = smoke_save(&aquarium, renderer, texture, font);
        } else {
            success = run_window(&aquarium, window, renderer, texture, font, startup,
                                 &prefs, &network, &ui);
        }
    }
    if (!success) SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "%s", SDL_GetError());
#if XIAOTAI_DESKTOP_THING_CONNECT
    desktop_network_close(network);
#endif
    desktop_preferences_store_close(&prefs);
    aquarium_close(&aquarium);
    desktop_font_destroy(font);
    if (texture) SDL_DestroyTexture(texture);
    if (renderer) SDL_DestroyRenderer(renderer);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
    return success ? 0 : 1;
}
