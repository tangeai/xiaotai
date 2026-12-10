#ifndef STARTER_SCRIPT_APP_H
#define STARTER_SCRIPT_APP_H

#include "esp_err.h"
#include "lvgl.h"
#include "xiaotai_script_app.h"
#ifdef CONFIG_STARTER_LUA_APP
#include "xiaotai_lua_app.h"
#endif
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
#include "starter_runtime.h"
#endif

typedef enum {SCRIPT_LOCAL, SCRIPT_COMPANION, SCRIPT_ROUTES} starter_script_route_t;
typedef struct {
    bool (*receive)(const char id[XAP_ID_SIZE], int32_t *value);
    void (*send)(const char id[XAP_ID_SIZE], int32_t value);
#ifdef CONFIG_STARTER_LUA_APP
    void (*session)(lua_app_input_t *state);
    esp_err_t (*control)(const lua_app_request_t *request);
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    bool (*current)(const lua_app_input_t *input);
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    esp_err_t (*offer)(const char id[XAP_ID_SIZE],int32_t value,starter_aquarium_script_scope_t scope,
                       uint64_t deadline_us);
    esp_err_t (*control_until)(const lua_app_request_t *request,starter_aquarium_script_scope_t scope,
                              uint64_t deadline_us);
    void (*present_words)(lua_app_checkpoint_t *words);
#endif
#endif
#endif
} starter_script_channel_t;

/* Optional initial save for a missing application record. Return ESP_OK
 * with the initial words, ESP_ERR_NVS_NOT_FOUND for an empty start, or an
 * I/O error to retry on the next entry. Runs on the save task. */
typedef esp_err_t (*starter_script_save_seed_t)(const char id[XAP_ID_SIZE],
                                                int32_t words[XAP_SAVE_WORDS]);
esp_err_t starter_script_init(starter_script_save_seed_t seed_save);
/* UI entry points are serialized by the LVGL lock. */
bool starter_script_attach(starter_script_route_t route, lv_obj_t *canvas,
                           const starter_script_channel_t *channel);
void starter_script_detach(void);
bool starter_script_step(void);
bool starter_script_draw(lv_event_t *event);
bool starter_script_touch(lv_event_t *event);
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
void starter_script_pointer(lv_event_t *event);
void starter_script_suspend(bool paused);
bool starter_script_waiting(void);
#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
bool starter_script_waiting_for_scene(void);
#endif
typedef struct {
    char id[XAP_ID_SIZE+1];
    uint32_t generation, steps, vm_max_us, failures, max_attempt_us;
    uint32_t wall_drops, wall_streak, cpu_samples, cpu_missing, visual_deferrals;
    uint32_t cpu_max_us, draw_max_us, frame_max_us;
    uint32_t queue_max_us, ready_max_us, receive_max_us, publish_max_us, above_target, detail_frames;
    uint32_t binding_max_us, gc_max_us, template_max_us, template_builds;
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    uint32_t checkpoint_samples,checkpoint_missing,checkpoint_pressure_frames;
    uint32_t checkpoint_cpu_max_us,checkpoint_wall_max_us;
#endif
    size_t memory, peak;
    int32_t state0, state1;
    uint8_t route, slot, engine;
    bool active, loading;
} starter_script_observation_t;
starter_script_observation_t starter_script_observe(void);
#ifdef CONFIG_STARTER_SCRIPT_DISPLAY_COMPARE
typedef struct {
    uint64_t sampled_us;
    uint32_t metrics_generation, frames, pixels, call_generation, played, dropped, write_failed, dma_gaps;
} starter_script_compare_load_t;
bool starter_script_compare_replaying(void);
void starter_script_compare_load(starter_script_compare_load_t sample);
esp_err_t starter_script_compare(const char *mode,unsigned seconds);
esp_err_t starter_script_compare_dump(unsigned offset);
#endif
void starter_script_print_observation(const starter_script_observation_t *sample);
#endif
bool starter_script_available(starter_script_route_t route);
void starter_script_companion_enabled(bool enabled);
#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
void starter_script_status(void);
#endif
/* Download staging runs on the local console task. */
esp_err_t starter_script_begin(starter_script_route_t route, const char *digest);
esp_err_t starter_script_append(const char *offset, const char *hex);
esp_err_t starter_script_install(void);
#ifdef CONFIG_STARTER_LUA_APP
esp_err_t starter_script_rollback(starter_script_route_t route);
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
esp_err_t starter_script_rollback_rom(void);
esp_err_t starter_script_set_frame_detail(const char *mode);
#endif
bool starter_script_consent(lua_app_action_t action, uint32_t handle);
#endif

#endif
