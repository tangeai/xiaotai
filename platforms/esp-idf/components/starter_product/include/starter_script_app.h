#ifndef STARTER_SCRIPT_APP_H
#define STARTER_SCRIPT_APP_H

#include "esp_err.h"
#include "lvgl.h"
#include "xiaotai_script_app.h"

typedef enum {SCRIPT_LOCAL, SCRIPT_COMPANION, SCRIPT_ROUTES} starter_script_route_t;
typedef struct {
    bool (*receive)(const char id[XAP_ID_SIZE], int32_t *value);
    void (*send)(const char id[XAP_ID_SIZE], int32_t value);
} starter_script_channel_t;

esp_err_t starter_script_init(void);
/* UI entry points are serialized by the LVGL lock. */
bool starter_script_attach(starter_script_route_t route, lv_obj_t *canvas,
                           const starter_script_channel_t *channel);
void starter_script_detach(void);
bool starter_script_step(void);
bool starter_script_draw(lv_event_t *event);
bool starter_script_touch(lv_event_t *event);
bool starter_script_available(starter_script_route_t route);
void starter_script_companion_enabled(bool enabled);
void starter_script_status(void);
/* Download staging runs on the local console task. */
esp_err_t starter_script_begin(starter_script_route_t route, const char *digest);
esp_err_t starter_script_append(const char *offset, const char *hex);
esp_err_t starter_script_install(void);
#ifdef CONFIG_STARTER_LUA_APP
esp_err_t starter_script_rollback(starter_script_route_t route);
#endif

#endif
