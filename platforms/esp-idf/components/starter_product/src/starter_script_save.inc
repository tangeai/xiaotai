/* The I/O task owns the flash access. Only fixed-size values cross these
 * mailboxes, and only the UI owns the current in-memory checkpoint. */
typedef struct {
    char id[XAP_ID_SIZE];
    uint32_t entry,package,session;
    uint64_t deadline;
    starter_script_route_t route;
} script_save_request_t;

typedef struct {
    script_save_request_t request;
    script_save_t save;
    esp_err_t status;
} script_save_reply_t;

static EXT_RAM_BSS_ATTR QueueHandle_t s_save_reads,s_save_replies;
static EXT_RAM_BSS_ATTR bool s_save_ready;
static EXT_RAM_BSS_ATTR starter_script_route_t s_save_owner;
static EXT_RAM_BSS_ATTR script_save_request_t s_save_request;
static starter_script_save_seed_t s_seed_save;

static esp_err_t read_app_save(script_save_t *save,const char id[XAP_ID_SIZE])
{
    if (!esp_task_stack_is_sane_cache_disabled()) return ESP_ERR_INVALID_STATE;
    nvs_handle_t handle;
    esp_err_t status=nvs_open(SCRIPT_NAMESPACE,NVS_READONLY,&handle);
    if (status==ESP_OK) {
        char key[9];
        save_key(key,id);
        size_t size=sizeof(*save);
        status=nvs_get_blob(handle,key,save,&size);
        if (status==ESP_ERR_NVS_NOT_FOUND && s_seed_save) {
            /* Typed NVS reads can report NOT_FOUND for an occupied key. */
            status=nvs_find_key(handle,key,NULL);
            if (status==ESP_OK) status=ESP_ERR_INVALID_CRC;
        }
        nvs_close(handle);
        if (status==ESP_OK && (size!=sizeof(*save) || memcmp(save->id,id,XAP_ID_SIZE)))
            status=ESP_ERR_INVALID_CRC;
    }
    return status;
}

static esp_err_t load_app_save(script_save_t *save,const char id[XAP_ID_SIZE])
{
    esp_err_t status=read_app_save(save,id);
    if (status!=ESP_ERR_NVS_NOT_FOUND || !s_seed_save) return status;

    script_save_t initial={0};
    status=s_seed_save(id,initial.words);
    if (status!=ESP_OK) return status;

    /* The save task drains prior writes and owns both the read and the
     * creation. Only admit the initial words after committing the record. */
    char key[9];
    save_key(key,id);
    memcpy(initial.id,id,sizeof(initial.id));
    if (!config_store_write_begin()) return ESP_ERR_INVALID_STATE;
    status=store(key,&initial,sizeof(initial));
    config_store_write_end();
    if (status==ESP_OK) {
        *save=initial;
        ESP_LOGI(TAG,"script-save-initialized %.6s",id);
    }
    return status;
}

static void prime_startup_save(const char id[XAP_ID_SIZE])
{
    script_save_t saved;
    if (read_app_save(&saved,id)!=ESP_OK) return;
    s_saved[SCRIPT_COMPANION]=saved;
    s_save_owner=SCRIPT_COMPANION;
}

static void request_startup_save(void)
{
    s_save_ready=s_save_owner==s_route &&
        !memcmp(s_saved[s_route].id,s_program.id,XAP_ID_SIZE);
    if (s_save_ready) {
        memcpy(s_words,s_saved[s_route].words,sizeof(s_saved[s_route].words));
        return;
    }
    s_save_request=(script_save_request_t){.entry=s_script_entry,
        .package=s_cached[s_route].generation,.session=starter_runtime_status_snapshot().session_generation,
        .deadline=s_started_us+startup_wait_us(),.route=s_route};
    memcpy(s_save_request.id,s_program.id,XAP_ID_SIZE);
    xQueueOverwrite(s_save_reads,&s_save_request);
    xTaskNotifyGive(s_save_task);
}

static bool startup_save_ready(void)
{
    if (s_save_ready) return true;
    const script_save_request_t *request=&s_save_request;
    if (request->entry!=s_script_entry || request->route!=s_route ||
        request->package!=s_cached[s_route].generation ||
        request->session!=starter_runtime_status_snapshot().session_generation ||
        now_us(NULL)>=request->deadline) {
        starter_script_detach();
        return false;
    }
    script_save_reply_t reply;
    if (xQueueReceive(s_save_replies,&reply,0)!=pdTRUE ||
        reply.request.entry!=request->entry || reply.request.route!=request->route ||
        reply.request.package!=request->package || reply.request.session!=request->session ||
        reply.request.deadline!=request->deadline || memcmp(reply.request.id,request->id,XAP_ID_SIZE))
        return false;
    if (reply.status!=ESP_OK && reply.status!=ESP_ERR_NVS_NOT_FOUND) {
        ++s_failures;
        ESP_LOGW(TAG,"script-save-read %.6s entry=%" PRIu32 " status=%s",
                 request->id,request->entry,esp_err_to_name(reply.status));
        starter_script_detach();
        return false;
    }
    if (reply.status==ESP_ERR_NVS_NOT_FOUND) {
        reply.save=(script_save_t){0};
        memcpy(reply.save.id,request->id,XAP_ID_SIZE);
    }
    s_saved[s_route]=reply.save;
    s_save_owner=s_route;
    memcpy(s_words,reply.save.words,sizeof(s_words));
    s_save_ready=true;
    ESP_LOGI(TAG,"script-save-read %.6s entry=%" PRIu32 " status=%s words=%" PRId32 ",%" PRId32,
             request->id,request->entry,esp_err_to_name(reply.status),s_words[0],s_words[1]);
    return true;
}
