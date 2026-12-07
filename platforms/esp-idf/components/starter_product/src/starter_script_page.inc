/* UI and console plumbing for a standalone app. No knowledge of its app ID. */
static atomic_bool s_script_ui_ready;
static starter_script_route_t s_script_page_route;

bool starter_product_script_ready(void)
{
    return atomic_load_explicit(&s_script_ui_ready, memory_order_acquire);
}

static void script_page_draw(lv_event_t *event)
{
    (void)starter_script_draw(event);
}

static void script_page_touch(lv_event_t *event)
{
    (void)starter_script_touch(event);
}

static void script_page_tick(lv_timer_t *timer)
{
    (void)timer;
    if (s_page == PAGE_SCRIPT && !starter_script_step()) {
        s_page = PAGE_MENU;
        render_page();
    }
}

static void render_script_page(lv_obj_t *screen)
{
    (void)make_header_back_button(screen, ACTION_MENU);
    render_header(screen, "本地应用");
    lv_obj_t *canvas = lv_obj_create(screen);
    lv_obj_remove_style_all(canvas);
    lv_obj_set_pos(canvas, 8, 40);
    lv_obj_set_size(canvas, XAP_WIDTH, XAP_HEIGHT);
    lv_obj_clear_flag(canvas, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(canvas, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(canvas, script_page_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(canvas, script_page_touch, LV_EVENT_CLICKED, NULL);
    (void)starter_script_attach(s_script_page_route, canvas, NULL);
}

static void script_open_async(void *companion)
{
    starter_script_route_t route = companion ? SCRIPT_COMPANION : SCRIPT_LOCAL;
    starter_runtime_status_t status = starter_runtime_status_snapshot();
    if (!starter_script_available(route) || status.state != STARTER_RUNTIME_WAITING) return;
    note_interaction();
    s_script_page_route = route;
    s_page = PAGE_SCRIPT;
    render_page();
}

esp_err_t starter_product_show_script(bool companion)
{
    if (!lvgl_port_lock(100)) return ESP_ERR_TIMEOUT;
    esp_err_t status = ESP_ERR_NOT_FOUND;
    if (starter_runtime_status_snapshot().state != STARTER_RUNTIME_WAITING)
        status = ESP_ERR_INVALID_STATE;
    else if (starter_script_available(companion ? SCRIPT_COMPANION : SCRIPT_LOCAL))
        status = lv_async_call(script_open_async, (void *)(uintptr_t)companion) == LV_RES_OK
            ? ESP_OK : ESP_ERR_NO_MEM;
    lvgl_port_unlock();
    return status;
}

static void script_companion_async(void *enabled)
{
    const int64_t started = esp_timer_get_time();
    bool redrawn = false;
    starter_script_companion_enabled(enabled != NULL);
#ifdef CONFIG_STARTER_AQUARIUM
    if (s_page == PAGE_AQUARIUM) {
        render_page();
        redrawn = true;
    }
#endif
    ESP_LOGI(TAG, "script-switch mode=%s result=applied redrawn=%u apply-wall-us=%lld",
             enabled ? "script" : "native", (unsigned)redrawn,
             (long long)(esp_timer_get_time() - started));
}

esp_err_t starter_product_script_companion(bool enabled)
{
    const int64_t started = esp_timer_get_time();
    const char *mode = enabled ? "script" : "native";
    if (!lvgl_port_lock(100)) {
        ESP_LOGW(TAG, "script-switch mode=%s result=lock-timeout lock-budget-ms=100 lock-wall-us=%lld",
                 mode, (long long)(esp_timer_get_time() - started));
        return ESP_ERR_TIMEOUT;
    }
    const long long waited = (long long)(esp_timer_get_time() - started);
    lv_res_t status = lv_async_call(script_companion_async, (void *)(uintptr_t)enabled);
    lvgl_port_unlock();
    ESP_LOGI(TAG, "script-switch mode=%s result=%s lock-budget-ms=100 lock-wall-us=%lld",
             mode, status == LV_RES_OK ? "queued" : "queue-failed", waited);
    return status == LV_RES_OK ? ESP_OK : ESP_ERR_NO_MEM;
}
