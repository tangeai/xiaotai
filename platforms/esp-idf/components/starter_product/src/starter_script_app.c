#include "starter_script_app.h"

#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sha/sha_core.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef CONFIG_STARTER_LUA_APP
#include "xiaotai_lua_app.h"
#include <stdatomic.h>
#define SCRIPT_NAMESPACE "luaapp"
#define APP_PACKAGE_MAX LUA_APP_PACKAGE_MAX
typedef lua_app_package_t app_package_t;
typedef lua_app_shape_t app_shape_t;
typedef lua_app_frame_t app_frame_t;
typedef lua_app_input_t app_input_t;
static lua_app_t s_vm;
static int32_t s_words[LUA_APP_SAVE_WORDS];
#else
#define SCRIPT_NAMESPACE "scriptapp"
#define APP_PACKAGE_MAX XAP_PACKAGE_MAX
typedef xap_program_t app_package_t;
typedef xap_shape_t app_shape_t;
typedef xap_frame_t app_frame_t;
typedef xap_input_t app_input_t;
#endif
#define SCRIPT_PERIOD_MS 33U
#define SCRIPT_MIN_UPDATE_US 30000U
#define SCRIPT_WALL_MISS_LIMIT 3U
#define SCRIPT_SEND_US 200000U
#define SCRIPT_SAVE_US 5000000U

typedef struct {
    uint32_t generation;
    uint16_t size;
    uint8_t digest[32];
    uint8_t bytes[APP_PACKAGE_MAX];
} script_record_t;

typedef struct {
    char id[XAP_ID_SIZE];
    int32_t words[XAP_SAVE_WORDS];
} script_save_t;

static const char *const package_keys[SCRIPT_ROUTES][2] = {
    {"local0", "local1"}, {"companion0", "companion1"},
};
static const char *const state_keys[SCRIPT_ROUTES] = {"localstate", "peerstate"};
static const char *const TAG = "script_app";
static script_record_t s_cached[SCRIPT_ROUTES], s_upload;
static uint32_t s_rejected_generation[SCRIPT_ROUTES];
static uint8_t s_slot[SCRIPT_ROUTES];
static starter_script_route_t s_upload_route;
#ifdef CONFIG_STARTER_LUA_APP
static bool s_rollback_upload;
static atomic_bool s_lua_trial;
#endif
static bool s_upload_open, s_ready, s_has_frame, s_companion_enabled;
static app_package_t s_program;
#ifndef CONFIG_STARTER_LUA_APP
static xap_state_t s_state;
#define s_words s_state.registers
#endif
static app_frame_t s_frames[2];
static const starter_script_channel_t *s_channel;
static lv_obj_t *s_canvas;
static starter_script_route_t s_route;
static unsigned s_front;
static app_input_t s_input;
static uint64_t s_started_us, s_last_step_us, s_next_send_us, s_next_save_us[SCRIPT_ROUTES];
static uint32_t s_steps, s_max_step_us, s_failures;
static uint32_t s_wall_streak, s_wall_drops, s_max_attempt_us;
static script_save_t s_saved[SCRIPT_ROUTES];
static QueueHandle_t s_save_queue[SCRIPT_ROUTES];
static TaskHandle_t s_save_task;
static bool s_installing[SCRIPT_ROUTES];

static uint64_t now_us(void *unused)
{
    (void)unused;
    return esp_timer_get_time();
}

#ifndef CONFIG_STARTER_LUA_APP
static void log_step_budget(const char *action, const char *id, xap_step_result_t result,
                            const xap_step_stats_t *stats)
{
    static const char *const reasons[] = {
        [XAP_STEP_INVALID_PROGRAM] = "invalid-program",
        [XAP_STEP_INSTRUCTION_BUDGET] = "instructions",
        [XAP_STEP_SHAPE_BUDGET] = "shapes",
        [XAP_STEP_PIXEL_BUDGET] = "pixels",
        [XAP_STEP_CPU_BUDGET] = "cpu-budget",
        [XAP_STEP_WALL_BUDGET] = "wall-deadline",
    };
    char cpu[24] = "na";
    if (stats->has_cpu) snprintf(cpu, sizeof(cpu), "%" PRIu64, stats->cpu_us);
    ESP_LOGW(TAG, "%s %.6s reason=%s instructions=%u shapes=%u pixels=%" PRIu32
             " wall-us=%" PRIu64 " cpu-us=%s", action, id, reasons[result],
             stats->instructions, stats->shapes, stats->pixels, stats->wall_us, cpu);
}

static bool record_step_result(xap_step_result_t result, const xap_step_stats_t *stats)
{
    if (stats->wall_us > s_max_attempt_us)
        s_max_attempt_us = stats->wall_us > UINT32_MAX ? UINT32_MAX : (uint32_t)stats->wall_us;
    if (result == XAP_STEP_OK) {
        s_wall_streak = 0;
        return true;
    }
    if (result == XAP_STEP_WALL_BUDGET) {
        ++s_wall_drops;
        // A wall miss may include scheduling time. Keep the last committed
        // frame and let the next regular tick try again. Persistent misses stop.
        if (++s_wall_streak < SCRIPT_WALL_MISS_LIMIT) {
            if (s_wall_drops == 1) log_step_budget("wall-drop", s_program.id, result, stats);
            return true;
        }
    }
    ++s_failures;
    log_step_budget("stopped", s_program.id, result, stats);
    return false;
}

#endif
static bool parse(app_package_t *program, const uint8_t *data, size_t size)
{
#ifdef CONFIG_STARTER_LUA_APP
    return lua_app_package(program, data, size);
#else
    return xap_open(program, data, size);
#endif
}

static bool verify(const script_record_t *record, size_t bytes, app_package_t *program)
{
    uint8_t digest[32];
    if (record->size > APP_PACKAGE_MAX ||
        bytes != offsetof(script_record_t, bytes) + record->size ||
        !parse(program, record->bytes, record->size)) return false;
    esp_sha(SHA2_256, record->bytes, record->size, digest);
    return !memcmp(record->digest, digest, sizeof(digest));
}

static void load_cached_package(nvs_handle_t handle, starter_script_route_t route)
{
    for (unsigned slot = 0; slot < 2; ++slot) {
        size_t bytes = sizeof(s_upload);
        app_package_t program;
        if (nvs_get_blob(handle, package_keys[route][slot], &s_upload, &bytes) != ESP_OK ||
            !verify(&s_upload, bytes, &program) ||
            s_upload.generation <= s_cached[route].generation) continue;
        s_cached[route] = s_upload;
        s_slot[route] = slot;
    }
}

static esp_err_t store(const char *key, const void *bytes, size_t size)
{
    nvs_handle_t handle;
    esp_err_t status = nvs_open(SCRIPT_NAMESPACE, NVS_READWRITE, &handle);
    if (status == ESP_OK) {
        status = nvs_set_blob(handle, key, bytes, size);
        if (status == ESP_OK) status = nvs_commit(handle);
        nvs_close(handle);
    }
    return status;
}

static void save_task(void *unused)
{
    (void)unused;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (unsigned route = 0; route < SCRIPT_ROUTES; ++route) {
            script_save_t request;
            if (xQueueReceive(s_save_queue[route], &request, 0) != pdTRUE) continue;
            esp_err_t status = store(state_keys[route], &request, sizeof(request));
            if (status == ESP_OK) {
                ESP_LOGI(TAG, "saved %.6s value=%" PRId32, request.id, request.words[0]);
            } else {
                ESP_LOGE(TAG, "checkpoint failed %.6s: %s", request.id, esp_err_to_name(status));
                if (xQueueSendToFront(s_save_queue[route], &request, 0) == pdTRUE) {
                    vTaskDelay(pdMS_TO_TICKS(1000));
                    xTaskNotifyGive(s_save_task);
                }
            }
        }
    }
}

esp_err_t starter_script_init(void)
{
    if (s_ready) return ESP_OK;
    nvs_handle_t handle;
    if (nvs_open(SCRIPT_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        for (unsigned route = 0; route < SCRIPT_ROUTES; ++route) {
            load_cached_package(handle, route);
            size_t size = sizeof(s_saved[route]);
            if (nvs_get_blob(handle, state_keys[route], &s_saved[route], &size) != ESP_OK ||
                size != sizeof(s_saved[route])) s_saved[route] = (script_save_t){0};
        }
        nvs_close(handle);
    }
    for (unsigned route = 0; route < SCRIPT_ROUTES; ++route) {
        if (!s_save_queue[route]) s_save_queue[route] = xQueueCreate(1, sizeof(script_save_t));
        if (!s_save_queue[route]) return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(save_task, "script_save", 3072, NULL, 2, &s_save_task) != pdPASS)
        return ESP_ERR_NO_MEM;
    s_ready = true;
    return ESP_OK;
}

bool starter_script_available(starter_script_route_t route)
{
#ifdef CONFIG_STARTER_LUA_APP
    if (atomic_load(&s_lua_trial)) return false;
#endif
    return s_ready && !s_installing[route] && s_cached[route].generation &&
           s_cached[route].generation != s_rejected_generation[route] &&
           (route != SCRIPT_COMPANION || s_companion_enabled);
}

static void checkpoint(uint64_t now, bool leaving)
{
    script_save_t *saved = &s_saved[s_route];
    const int32_t zeros[XAP_SAVE_WORDS] = {0};
    const void *previous = memcmp(saved->id, s_program.id, XAP_ID_SIZE) ? zeros : saved->words;
    if ((!leaving && now < s_next_save_us[s_route]) ||
        !memcmp(previous, s_words, sizeof(saved->words))) return;
    s_next_save_us[s_route] = now + SCRIPT_SAVE_US;
    memcpy(saved->id, s_program.id, XAP_ID_SIZE);
    memcpy(saved->words, s_words, sizeof(saved->words));
    xQueueOverwrite(s_save_queue[s_route], saved);
    xTaskNotifyGive(s_save_task);
}

void starter_script_detach(void)
{
    if (s_canvas) checkpoint(now_us(NULL), true);
#ifdef CONFIG_STARTER_LUA_APP
    lua_app_close(&s_vm);
#endif
    s_canvas = NULL;
    s_channel = NULL;
    s_has_frame = false;
}

void starter_script_companion_enabled(bool enabled)
{
    s_companion_enabled = enabled;
    if (!enabled && s_canvas && s_route == SCRIPT_COMPANION) {
        lv_obj_invalidate(s_canvas);
        starter_script_detach();
    }
}

bool starter_script_attach(starter_script_route_t route, lv_obj_t *canvas,
                           const starter_script_channel_t *channel)
{
    if (!starter_script_available(route) ||
        !parse(&s_program, s_cached[route].bytes, s_cached[route].size)) return false;
#ifdef CONFIG_STARTER_LUA_APP
    lua_app_result_t result = lua_app_open(&s_vm, &s_program, now_us, NULL);
    if (result != LUA_APP_OK) {
        s_rejected_generation[route] = s_cached[route].generation;
        ESP_LOGW(TAG, "open-rejected %.6s reason=%s", s_program.id, lua_app_result_name(result));
        return false;
    }
#endif
    s_canvas = canvas;
    s_route = route;
    s_channel = channel;
#ifdef CONFIG_STARTER_LUA_APP
    memset(s_words, 0, sizeof(s_words));
#else
    s_state = (xap_state_t){0};
#endif
    if (!memcmp(s_program.id, s_saved[route].id, XAP_ID_SIZE))
        memcpy(s_words, s_saved[route].words, sizeof(s_saved[route].words));
    s_frames[0].count = s_frames[1].count = 0;
    s_has_frame = false;
    s_wall_streak = s_wall_drops = s_max_attempt_us = 0;
    s_input = (app_input_t){.x = -1, .y = -1, .remote = -1};
    s_started_us = now_us(NULL);
    s_last_step_us = s_next_send_us = s_steps = s_max_step_us = 0;
    ESP_LOGI(TAG, "opened %.6s slot=%u generation=%" PRIu32 " value=%" PRId32,
             s_program.id, s_slot[route], s_cached[route].generation, s_words[0]);
    return starter_script_step();
}

static lv_area_t shape_area(const app_shape_t *shape, const lv_area_t *canvas)
{
    return (lv_area_t){canvas->x1 + shape->x, canvas->y1 + shape->y,
                       canvas->x1 + shape->x + shape->w - 1,
                       canvas->y1 + shape->y + shape->h - 1};
}

static bool same_shape(const app_shape_t *a, const app_shape_t *b)
{
    return a->x == b->x && a->y == b->y && a->w == b->w && a->h == b->h &&
           a->color == b->color && a->rounded == b->rounded;
}

bool starter_script_step(void)
{
    if (!s_canvas) return false;
    uint64_t now = now_us(NULL);
    if (s_last_step_us && now - s_last_step_us < SCRIPT_MIN_UPDATE_US) return true;
    s_last_step_us = now;
    app_frame_t *old = &s_frames[s_front], *next = &s_frames[s_front ^ 1U];
#ifdef CONFIG_STARTER_LUA_APP
    s_input.ms = (int32_t)(((now - s_started_us) / 1000U) % INT32_MAX);
    s_input.remote = -1;
    s_input.online = s_channel && s_channel->receive(s_program.id, &s_input.remote);
    s_input.has_remote = s_input.online && s_input.remote != -1;
    s_input.guest = false;
    s_input.generation = 0;
    s_input.authorized = s_program.rtc && s_channel && s_channel->control && s_channel->session;
    if (s_input.authorized) s_channel->session(&s_input);
    s_input.can_send = s_input.online && now >= s_next_send_us;
    lua_app_result_t result = lua_app_step(&s_vm, &s_input, s_words, next);
    uint32_t wall = now_us(NULL) - now;
    if (wall > s_max_attempt_us) s_max_attempt_us = wall;
    if (result != LUA_APP_OK) {
        ++s_failures;
        s_rejected_generation[s_route] = s_cached[s_route].generation;
        ESP_LOGW(TAG, "stopped %.6s reason=%s peak-bytes=%zu wall-us=%" PRIu32,
                 s_program.id, lua_app_result_name(result), s_vm.peak, wall);
        lv_obj_invalidate(s_canvas);
        starter_script_detach();
        return false;
    }
    if (wall > s_max_step_us) s_max_step_us = wall;
    memcpy(s_words, next->state, sizeof(s_words));
    s_input.intent = LUA_APP_NO_ACTION;
    s_input.consent = 0;
    s_input.receipt = next->request.ticket;
    s_input.receipt_status = next->request.ticket && s_input.authorized
        ? s_channel->control(&next->request) : 0;
#else
    s_input.tick = ((now - s_started_us) / (SCRIPT_PERIOD_MS * 1000U)) % INT32_MAX;
    s_input.remote = -1;
    s_input.connected = s_channel && s_channel->receive(s_program.id, &s_input.remote);
    // TiRTC requires the existing FreeRTOS ABI on this target. No per-task
    // CPU clock is available here. The 1500 us deadline measures elapsed wall time.
    xap_step_stats_t stats;
    xap_step_result_t result = xap_step_diagnosed(&s_program, &s_state, &s_input, next,
                                                now_us, NULL, NULL, &stats);
    if (!record_step_result(result, &stats)) {
        s_rejected_generation[s_route] = s_cached[s_route].generation;
        lv_obj_invalidate(s_canvas);
        starter_script_detach();
        return false;
    }
    if (result != XAP_STEP_OK) return true;
    if (stats.wall_us > s_max_step_us) s_max_step_us = (uint32_t)stats.wall_us;
#endif
    s_has_frame = true;
    ++s_steps;
    s_input.x = s_input.y = -1;
    if (next->send && s_channel && now >= s_next_send_us) {
        s_next_send_us = now + SCRIPT_SEND_US;
        s_channel->send(s_program.id, next->message);
    }
    checkpoint(now, false);
    lv_area_t canvas;
    lv_obj_get_coords(s_canvas, &canvas);
    size_t count = old->count > next->count ? old->count : next->count;
    for (size_t i = 0; i < count; ++i) {
        if (i < old->count && i < next->count && same_shape(&old->scene[i], &next->scene[i])) continue;
        if (i < old->count) {
            lv_area_t area = shape_area(&old->scene[i], &canvas);
            lv_obj_invalidate_area(s_canvas, &area);
        }
        if (i < next->count) {
            lv_area_t area = shape_area(&next->scene[i], &canvas);
            lv_obj_invalidate_area(s_canvas, &area);
        }
    }
    s_front ^= 1U;
    return true;
}

bool starter_script_draw(lv_event_t *event)
{
    if (!s_has_frame || !s_canvas || lv_event_get_target(event) != s_canvas) return false;
    lv_draw_ctx_t *draw = lv_event_get_draw_ctx(event);
    lv_area_t canvas;
    lv_obj_get_coords(s_canvas, &canvas);
    lv_draw_rect_dsc_t style;
    lv_draw_rect_dsc_init(&style);
    style.bg_opa = LV_OPA_COVER;
    const app_frame_t *frame = &s_frames[s_front];
    for (size_t i = 0; i < frame->count; ++i) {
        const app_shape_t *shape = &frame->scene[i];
        lv_area_t area = shape_area(shape, &canvas);
        // XAP uses solid fills without outlines or shadows. Skip off-clip
        // shapes without changing the rectangle (and its corner radius).
        if (!_lv_area_is_on(&area, draw->clip_area)) continue;
        style.bg_color = lv_color_hex(shape->color);
        style.radius = shape->rounded ? LV_RADIUS_CIRCLE : 0;
        lv_draw_rect(draw, &style, &area);
    }
    return true;
}

bool starter_script_touch(lv_event_t *event)
{
    if (!s_canvas || lv_event_get_target(event) != s_canvas) return false;
    lv_indev_t *pointer = lv_indev_get_act();
    if (!pointer || lv_indev_get_type(pointer) != LV_INDEV_TYPE_POINTER) return true;
    lv_area_t canvas;
    lv_point_t point;
    lv_obj_get_coords(s_canvas, &canvas);
    lv_indev_get_point(pointer, &point);
    int x = point.x - canvas.x1, y = point.y - canvas.y1;
    if (x >= 0 && x < XAP_WIDTH && y >= 0 && y < XAP_HEIGHT) {
        s_input.x = x;
        s_input.y = y;
    }
    return true;
}

void starter_script_status(void)
{
    printf("script active=%u id=%.6s route=%u slot=%u steps=%" PRIu32
           " vm-max-us=%" PRIu32 " failures=%" PRIu32 " state0=%" PRId32
           " vm-bss=%zu\n", s_canvas != NULL, s_canvas ? s_program.id : "",
           s_route, s_slot[s_route], s_steps, s_max_step_us, s_failures, s_words[0],
           sizeof(s_cached) + sizeof(s_upload) + sizeof(s_words) + sizeof(s_frames));
#ifdef CONFIG_STARTER_LUA_APP
    printf("lua memory-bytes=%zu peak-bytes=%zu cap-bytes=%u max-wall-us=%" PRIu32 "\n",
           s_vm.bytes, s_vm.peak, LUA_APP_MEMORY_MAX, s_max_attempt_us);
#endif
    printf("script-budget wall-drops=%" PRIu32 " wall-streak=%" PRIu32 " wall-miss-limit=%u"
           " vm-wall-attempt-max-us=%" PRIu32 " vm-cpu-us=na\n",
           s_wall_drops, s_wall_streak, SCRIPT_WALL_MISS_LIMIT, s_max_attempt_us);
}

static bool decode_hex(const char *text, uint8_t *bytes, size_t size)
{
    const char *digits = "0123456789abcdef";
    if (strlen(text) != 2 * size) return false;
    for (size_t i = 0; i < size; ++i) {
        const char *high = strchr(digits, text[2 * i]);
        const char *low = strchr(digits, text[2 * i + 1]);
        if (!high || !low) return false;
        bytes[i] = ((high - digits) << 4) | (low - digits);
    }
    return true;
}

esp_err_t starter_script_begin(starter_script_route_t route, const char *digest)
{
    if (!s_ready) return ESP_ERR_INVALID_STATE;
#ifdef CONFIG_STARTER_LUA_APP
    s_rollback_upload = false;
#endif
    s_upload = (script_record_t){0};
    s_upload_route = route;
    s_upload_open = decode_hex(digest, s_upload.digest, sizeof(s_upload.digest));
    return s_upload_open ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t starter_script_append(const char *offset, const char *hex)
{
    size_t chars = strlen(hex);
    if (!s_upload_open || !offset[0] || strspn(offset, "0123456789") != strlen(offset) ||
        strtoul(offset, NULL, 10) != s_upload.size || !chars || chars % 2 || chars > 256 ||
        chars / 2 > sizeof(s_upload.bytes) - s_upload.size ||
        !decode_hex(hex, s_upload.bytes + s_upload.size, chars / 2)) {
        s_upload_open = false;
        return ESP_ERR_INVALID_ARG;
    }
    s_upload.size += chars / 2;
    return ESP_OK;
}

esp_err_t starter_script_install(void)
{
    app_package_t program;
    size_t bytes = offsetof(script_record_t, bytes) + s_upload.size;
    bool pending = s_upload_open;
    s_upload_open = false;
    if (!pending) return ESP_ERR_INVALID_STATE;
    if (!verify(&s_upload, bytes, &program)) return ESP_ERR_INVALID_CRC;
#ifdef CONFIG_STARTER_LUA_APP
    if (!lvgl_port_lock(100)) return ESP_ERR_TIMEOUT;
    if (s_canvas) {
        lvgl_port_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&s_lua_trial, true);
    lvgl_port_unlock();
    lua_app_t trial = {0};
    lua_app_result_t result = lua_app_open(&trial, &program, now_us, NULL);
    if (result == LUA_APP_OK) {
        app_frame_t frame;
        const int32_t words[LUA_APP_SAVE_WORDS] = {0};
        const app_input_t in = {.x = -1, .y = -1};
        result = lua_app_step(&trial, &in, words, &frame);
    }
    lua_app_close(&trial);
    atomic_store(&s_lua_trial, false);
    if (result != LUA_APP_OK) {
        ESP_LOGW(TAG, "install-rejected %.6s reason=%s peak-bytes=%zu",
                 program.id, lua_app_result_name(result), trial.peak);
        return result == LUA_APP_TIME ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_ARG;
    }
#else
    xap_state_t state = {0};
    xap_frame_t frame;
    xap_input_t input = {.x = -1, .y = -1, .remote = -1};
    xap_step_stats_t stats;
    xap_step_result_t result = xap_step_diagnosed(&program, &state, &input, &frame,
                                                now_us, NULL, NULL, &stats);
    if (result != XAP_STEP_OK) {
        log_step_budget("install-rejected", program.id, result, &stats);
        return result == XAP_STEP_WALL_BUDGET ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_ARG;
    }
#endif
    if (!lvgl_port_lock(1000)) return ESP_ERR_TIMEOUT;
    script_record_t *cache = &s_cached[s_upload_route];
    if ((s_canvas && s_route == s_upload_route) || cache->generation == UINT32_MAX) {
        lvgl_port_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    s_installing[s_upload_route] = true;
    s_upload.generation = cache->generation + 1;
    unsigned slot = s_slot[s_upload_route] ^ 1U;
#ifdef CONFIG_STARTER_LUA_APP
    if (s_rollback_upload) slot = s_slot[s_upload_route];
    s_rollback_upload = false;
#endif
    lvgl_port_unlock();
    esp_err_t status = store(package_keys[s_upload_route][slot], &s_upload, bytes);
    /* The selected route cannot attach while the console writes flash. */
    while (!lvgl_port_lock(1000)) vTaskDelay(1);
    if (status == ESP_OK) {
        *cache = s_upload;
        s_slot[s_upload_route] = slot;
    }
    s_installing[s_upload_route] = false;
    lvgl_port_unlock();
    return status;
}


#ifdef CONFIG_STARTER_LUA_APP
bool starter_script_consent(lua_app_action_t action, uint32_t handle)
{
    if (!handle || !s_canvas || !s_program.rtc || !s_channel || !s_channel->control) return false;
    if (s_input.intent != LUA_APP_NO_ACTION) return true;
    s_input.intent = action;
    s_input.consent = handle;
    return true;
}

esp_err_t starter_script_rollback(starter_script_route_t route)
{
    s_upload_open = false;
    if (!s_ready || !s_cached[route].generation) return ESP_ERR_INVALID_STATE;
    nvs_handle_t handle;
    esp_err_t status = nvs_open(SCRIPT_NAMESPACE, NVS_READONLY, &handle);
    if (status != ESP_OK) return status;
    size_t size = sizeof(s_upload);
    status = nvs_get_blob(handle, package_keys[route][s_slot[route] ^ 1U], &s_upload, &size);
    nvs_close(handle);
    if (status != ESP_OK) return status;
    app_package_t program;
    if (!verify(&s_upload, size, &program) ||
        !s_upload.generation || s_upload.generation >= s_cached[route].generation)
        return ESP_ERR_INVALID_CRC;
    s_upload_route = route;
    s_upload_open = true;
    s_rollback_upload = true;
    status = starter_script_install();
    s_rollback_upload = false;
    return status;
}
#endif
