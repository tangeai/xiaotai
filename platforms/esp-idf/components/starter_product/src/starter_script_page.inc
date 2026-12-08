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
    if (s_page == PAGE_SCRIPT && !starter_script_step()
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
        && !starter_script_waiting()
#endif
    ) {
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

#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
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

#endif

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
enum { SCRIPT_UI_WAIT_US=300000, SCRIPT_UI_RECEIPT_BITS=3 };
enum { SCRIPT_UI_APPLIED=1, SCRIPT_UI_EXPIRED, SCRIPT_UI_CANCELLED, SCRIPT_UI_REJECTED };
static atomic_uint s_script_page_epoch, s_script_generation, s_script_receipt;
static void script_reset_metrics(uint32_t generation);
static void script_publish_observation(const starter_media_status_t *media);
#ifdef CONFIG_STARTER_AQUARIUM
static esp_err_t product_open_aquarium_ui(void);
#endif

static const char *script_ui_mode(script_ui_action_t action)
{
    if (action==SCRIPT_UI_AQUARIUM) return "aquarium";
    if (action==SCRIPT_UI_METRICS) return "metrics";
    return action==SCRIPT_UI_COMPANION?"script":"native";
}

static const char *script_ui_result(unsigned result)
{
    static const char *const names[]={"none","applied","timeout","cancelled","rejected"};
    return names[result];
}

static void script_ui_note_page(product_page_t page)
{
    static int previous=-1;
    if (page==(product_page_t)previous) return;
    previous=page;
    atomic_fetch_add(&s_script_page_epoch,1);
}

static esp_err_t script_ui_submit(script_ui_action_t action)
{
    if (!s_voice_queue ||
        (action==SCRIPT_UI_COMPANION && !starter_product_script_ready())) return ESP_ERR_INVALID_STATE;
    const starter_runtime_status_t runtime=starter_runtime_status_snapshot();
    uint32_t generation=(atomic_fetch_add(&s_script_generation,1)+1U) &
                        (UINT32_MAX>>SCRIPT_UI_RECEIPT_BITS);
    const product_ui_event_t event={.script=true,.request={
        .action=action,.generation=generation,.submitted_us=esp_timer_get_time(),
        .page_epoch=atomic_load(&s_script_page_epoch),.session_generation=runtime.session_generation,
    }};
    if (xQueueSend(s_voice_queue,&event,0)!=pdTRUE) {
        ESP_LOGW(TAG,"script-switch mode=%s result=queue-full generation=%lu",
                 script_ui_mode(action),(unsigned long)generation);
        return ESP_ERR_TIMEOUT;
    }
    ESP_LOGI(TAG,"script-switch mode=%s result=queued generation=%lu",
             script_ui_mode(action),(unsigned long)generation);
    return ESP_OK;
}

static void script_ui_finish(const script_ui_request_t *request,unsigned result,int64_t start)
{
    unsigned receipt=(request->generation<<SCRIPT_UI_RECEIPT_BITS)|result;
    atomic_store(&s_script_receipt,receipt);
    ESP_LOGI(TAG,"script-switch mode=%s result=%s generation=%lu queue-wall-us=%lld apply-wall-us=%lld",
        script_ui_mode(request->action),script_ui_result(result),(unsigned long)request->generation,
        (long long)(start-request->submitted_us),(long long)(esp_timer_get_time()-start));
}

static void script_ui_apply_batch(const script_ui_request_t *requests,unsigned count,bool blocked)
{
    for (unsigned i=0;i<count;++i) {
        const script_ui_request_t *request=&requests[i];
        int64_t start=esp_timer_get_time();
        unsigned result=SCRIPT_UI_CANCELLED;
        const starter_runtime_status_t runtime=starter_runtime_status_snapshot();
        if (start-request->submitted_us>=SCRIPT_UI_WAIT_US) result=SCRIPT_UI_EXPIRED;
        else if (request->action==SCRIPT_UI_METRICS) {
            script_reset_metrics(request->generation);
            result=SCRIPT_UI_APPLIED;
        } else if (!(i+1<count && request->action<=SCRIPT_UI_COMPANION &&
                     requests[i+1].action<=SCRIPT_UI_COMPANION) &&
                 !blocked && runtime.state==STARTER_RUNTIME_WAITING &&
                 runtime.session_generation==request->session_generation &&
                 atomic_load(&s_script_page_epoch)==request->page_epoch) {
#ifdef CONFIG_STARTER_AQUARIUM
            if (request->action==SCRIPT_UI_AQUARIUM) {
                result=product_open_aquarium_ui()==ESP_OK?SCRIPT_UI_APPLIED:SCRIPT_UI_REJECTED;
            } else
#endif
            {
                starter_script_companion_enabled(request->action==SCRIPT_UI_COMPANION);
#ifdef CONFIG_STARTER_AQUARIUM
                if (s_page==PAGE_AQUARIUM) render_page();
#endif
                result=SCRIPT_UI_APPLIED;
            }
        }
        script_ui_finish(request,result,start);
    }
}

void starter_product_script_switch_status(void)
{
    unsigned receipt=atomic_load(&s_script_receipt);
    printf("script-switch-status generation=%u result=%s\n",receipt>>SCRIPT_UI_RECEIPT_BITS,
           script_ui_result(receipt&((1U<<SCRIPT_UI_RECEIPT_BITS)-1U)));
}

esp_err_t starter_product_script_companion(bool enabled)
{
    return script_ui_submit(enabled?SCRIPT_UI_COMPANION:SCRIPT_UI_NATIVE);
}
#else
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
#endif
