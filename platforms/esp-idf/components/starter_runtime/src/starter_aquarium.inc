/* Included only by starter_runtime.c, on its single owning task. */
static int aqua_send(uint32_t command, const void *bytes, size_t length, void *context)
{
    (void)context;
    if (command != AQUARIUM_COMMAND || length > AQUARIUM_PACKET_MAX ||
        starter_tirtc_mode() != STARTER_TIRTC_CALL ||
        starter_tirtc_send_buffer_used() > 8192U) return -1;
    return starter_tirtc_send_command(command, bytes, (uint32_t)length);
}

static bool s_aqua_mic_owned;

static void aqua_mic(bool enabled, void *context)
{
    (void)context;
    if (s_aqua.linked && s_aqua.phase == AQUARIUM_ACTIVE) {
        s_aqua_mic_owned = true;
        starter_media_set_microphone_muted(!enabled);
    } else if (s_aqua_mic_owned) {
        /* The call can still be flushing its leave / hangup commands. Shut
         * its audio gate before restoring the user's microphone setting. */
        starter_media_set_uplink_enabled(false);
        s_aqua_mic_owned = false;
        starter_media_set_microphone_muted(s_aqua_saved_mute);
    }
}

static int aqua_contact_index(const char *peer)
{
    int found = -1;
    if (xSemaphoreTake(s_product_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        for (unsigned i=0; i<s_product_snapshot.contact_count; i++) {
            const starter_product_contact_t *c=&s_product_snapshot.contacts[i];
            if (c->source==STARTER_CONTACT_DEVICE && !strcmp(c->id,peer)) {
                found=(int)i; break;
            }
        }
        xSemaphoreGive(s_product_mutex);
    }
    return found;
}

/* A short retire list protects the same room across decisions and MQTT
 * reconnects. It stores only IDs, never contact names or credentials. */
static char s_aqua_seen_rooms[8][65];
static unsigned s_aqua_seen_next;

static bool aqua_room_id_valid(const char *room)
{
    size_t n=strlen(room);
    if (!n||n>=sizeof(s_aqua_seen_rooms[0])) return false;
    for (size_t i=0;i<n;i++) {
        char c=room[i];
        if (!((c>='0'&&c<='9')||(c>='a'&&c<='z')||(c>='A'&&c<='Z')||
              c=='-'||c=='_'||c==':')) return false;
    }
    return true;
}

static bool aqua_room_seen(const char *room)
{
    if (!aqua_room_id_valid(room)) return false;
    for (unsigned i=0;i<sizeof(s_aqua_seen_rooms)/sizeof(s_aqua_seen_rooms[0]);i++)
        if (!strcmp(s_aqua_seen_rooms[i],room)) return true;
    return false;
}

static void aqua_remember_room(const char *room)
{
    if (!aqua_room_id_valid(room)||aqua_room_seen(room)) return;
    strcpy(s_aqua_seen_rooms[s_aqua_seen_next],room);
    s_aqua_seen_next=(s_aqua_seen_next+1U)%(sizeof(s_aqua_seen_rooms)/sizeof(s_aqua_seen_rooms[0]));
}

static uint64_t aqua_trusted_utc_ms(void)
{
    struct timeval clock;
    if (!platform_client_clock_synchronized()||gettimeofday(&clock,NULL)!=0||
        clock.tv_sec<1700000000LL||clock.tv_sec>=4102444800LL) return 0;
    return (uint64_t)clock.tv_sec*1000U+(unsigned)clock.tv_usec/1000U;
}

typedef enum { AQUA_CALL_NORMAL, AQUA_CALL_DROP, AQUA_CALL_VISIT } aqua_call_route_t;

/* The original device MQTT envelope already carries fixed-width UTC milliseconds.
 * Legacy/clockless input can only be aged from local receipt and retired by room. */
static uint32_t aqua_legacy_remaining(const char *ts, uint64_t utc)
{
    if (!ts || strlen(ts) != 24 || !utc) return AQUARIUM_APPROVAL_MS;
    static const char layout[] = "0000-00-00T00:00:00.000Z";
    for (unsigned i = 0; i < sizeof(layout) - 1U; ++i) {
        if (layout[i] == '0' ? (ts[i] < '0' || ts[i] > '9') : (ts[i] != layout[i]))
            return AQUARIUM_APPROVAL_MS;
    }
    unsigned year, month, day, hour, minute, second, millis;
    if (sscanf(ts, "%4u-%2u-%2uT%2u:%2u:%2u.%3uZ",
               &year, &month, &day, &hour, &minute, &second, &millis) != 7 ||
        year < 1970U || year >= 2100U || !month || month > 12U ||
        !day || hour >= 24U || minute >= 60U || second >= 60U)
        return AQUARIUM_APPROVAL_MS;
    static const uint16_t month_start[] = {0,31,59,90,120,151,181,212,243,273,304,334,365};
    bool leap = year % 4U == 0;
    unsigned month_length = month_start[month] - month_start[month - 1U];
    if (day > month_length + (unsigned)(leap && month == 2U))
        return AQUARIUM_APPROVAL_MS;
    unsigned days = (year - 1970U)*365U + (year - 1969U)/4U +
                    month_start[month - 1U] + day - 1U + (unsigned)(leap && month > 2U);
    uint64_t sent = ((((uint64_t)days*24U + hour)*60U + minute)*60U + second)*1000U + millis;
    if (sent >= utc) return AQUARIUM_APPROVAL_MS;
    uint64_t age = utc - sent;
    return age < AQUARIUM_APPROVAL_MS ? AQUARIUM_APPROVAL_MS - (uint32_t)age : 0;
}

static aqua_call_route_t aqua_offer_route(bool device_audio, const char *media,
    const char *room, const char *peer, uint32_t receipt_page, uint32_t page,
    uint32_t received, uint32_t now, const char *ts, uint64_t utc,
    uint32_t *remaining)
{
    if (!device_audio || !(receipt_page & 1U) ||
        (media[0] && strcmp(media, "audio") && strcmp(media, "voice")) ||
        aqua_contact_index(peer) < 0)
        return AQUA_CALL_NORMAL;
    uint32_t age = now - received;
    uint32_t legacy = aqua_legacy_remaining(ts, utc);
    if (receipt_page != page ||
        !aqua_room_id_valid(room) || age >= AQUARIUM_APPROVAL_MS || !legacy)
        return AQUA_CALL_DROP;
    uint32_t local = AQUARIUM_APPROVAL_MS - age;
    *remaining = local < legacy ? local : legacy;
    return AQUA_CALL_VISIT;
}

void starter_runtime_aquarium_foreground(bool visible)
{
    /* Odd values indicate an open page. AI started by a physical key can
     * invalidate it on the runtime task before the UI renders its next page. */
    unsigned page = atomic_load(&s_aqua_page);
    while ((bool)(page & 1U) != visible &&
           !atomic_compare_exchange_weak(&s_aqua_page, &page, page + 1U)) {
    }
}

static bool aqua_pending_room_matches(void)
{
    return s_aqua.phase==AQUARIUM_PENDING&&s_aqua_open&&
        s_aqua_offer_sequence&&session_incoming_pending()&&!s_call_wechat&&!s_call_outgoing&&
        !strcmp(s_aqua.visit,s_call_room_id)&&!strcmp(s_aqua.peer,s_call_peer_id);
}

static bool aqua_pending_matches(void)
{
    return aqua_pending_room_matches() && s_aqua_offer_page == atomic_load(&s_aqua_page);
}

/* Only the already composed view crosses cores. The LVGL timer never
 * waits for the product/contact mutex, call control or the media SDK. */
static portMUX_TYPE s_aqua_view_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_aqua_view_page;

static void aqua_publish(void)
{
    static aquarium_view_t next;
    aquarium_view(&s_aqua,&next);
    if (s_aqua.follows_call && next.phase==AQUARIUM_ACTIVE)
        next.standard_role=s_call_outgoing?AQUARIUM_STANDARD_GUEST:AQUARIUM_STANDARD_HOST;
    if (aqua_pending_matches()) next.approval_generation=s_aqua_offer_sequence;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (s_aqua.phase==AQUARIUM_REQUESTING) next.outgoing_generation=s_aqua_outgoing_sequence;
#endif
    if (s_aqua.phase!=AQUARIUM_HOME)
        aquarium_peer_caption(next.peer_caption,sizeof(next.peer_caption),NULL,s_aqua.peer);
    if (s_aqua.phase!=AQUARIUM_HOME &&
        xSemaphoreTake(s_product_mutex,pdMS_TO_TICKS(10))==pdTRUE) {
        for (unsigned i=0;i<s_product_snapshot.contact_count;i++) {
            const starter_product_contact_t *contact=&s_product_snapshot.contacts[i];
            if (contact->source==STARTER_CONTACT_DEVICE&&!strcmp(contact->id,s_aqua.peer)) {
                if (contact->has_remark)
                    aquarium_peer_caption(next.peer_caption,sizeof(next.peer_caption),
                                          contact->name,s_aqua.peer);
                break;
            }
        }
        xSemaphoreGive(s_product_mutex);
    }
#if CONFIG_IDF_TARGET_ESP32S3
    if (next.visiting&&!s_aqua.quitting) {
        unsigned own=next.remote_motion?1U:0U;
        starter_media_call_speech((uint32_t)now_ms(),s_aqua.generation,
            &next.speaking[own],&next.speaking[1U-own]);
        if (!next.mic_enabled) next.speaking[own]=0;
    }
#endif
    taskENTER_CRITICAL(&s_aqua_view_lock);
    s_aqua_view=next;
    s_aqua_view_page=s_aqua_offer_page;
    s_aqua_visible=s_aqua_open;
    taskEXIT_CRITICAL(&s_aqua_view_lock);
}

static void aqua_cancel_pending(void)
{
    if (!aqua_pending_room_matches()) return;
    aquarium_cancelled(&s_aqua,s_call_peer_id,s_call_room_id);
    aqua_publish();
}

static void aqua_leave_for_ai(void)
{
    starter_runtime_aquarium_foreground(false);
    if (!s_aqua_open) return;
    if (aqua_pending_room_matches()) reject_or_hangup_call(true);
    s_aqua_open = false;
    aqua_publish();
}

static bool aqua_ai_running(void)
{
    const uint32_t owner = atomic_load(&s_aqua_ai_owner);
    return owner && owner == session_generation() &&
        (session_state() == STARTER_RUNTIME_AI_CONNECTING ||
         session_state() == STARTER_RUNTIME_AI_ACTIVE);
}

static void aqua_exit_for_video_call(void)
{
    starter_runtime_aquarium_foreground(false);
    if (!s_aqua_open && s_aqua.phase == AQUARIUM_HOME) return;
    aquarium_detach_keep_call(&s_aqua);
    s_aqua_open = false;
    s_aqua_mic_owned = false;
    aqua_publish();
}

static void aqua_cancel_late_dial(const char *room)
{
    if (!aqua_room_id_valid(room) || !strcmp(room, s_call_room_id) ||
        !strcmp(room, s_call_cleanup_room)) return;
    aqua_remember_room(room);
    char body[96];
    (void)snprintf(body, sizeof(body), "{\"room_id\":\"%s\"}", room);
    /* This response belongs to the original request. Use the ordinary
     * outgoing cancel once without placing the new owner in cleanup. */
    if (platform_client_request(PLATFORM_SERVICE_CALL, "/v1/call/cancel",
                                body, NULL, NULL) != ESP_OK)
        ESP_LOGW(TAG, "late device dial room cancel could not be queued");
}

static int aqua_call(aquarium_call_action_t action, const char *peer,
                     const char *visit, void *context)
{
    (void)visit; (void)context;
    if (action==AQUARIUM_DIAL || action==AQUARIUM_ACCEPT) aqua_publish();
    if (action==AQUARIUM_DIAL) {
        int index=aqua_contact_index(peer);
        if (index<0) return -1;
        dial_contact((uint8_t)index,false);
        return session_state()==STARTER_RUNTIME_CALL_CONNECTING ? 0 : -1;
    }
    if (strcmp(peer,s_call_peer_id)) return -1;
    if (action==AQUARIUM_ACCEPT) accept_call();
    else reject_or_hangup_call(action==AQUARIUM_REJECT);
    return 0;
}

#ifndef CONFIG_STARTER_AQUARIUM_LUA_ONLY
static void aqua_save_task(void *argument)
{
    (void)argument;
    bool saved=false;
    /* The runtime task uses a PSRAM stack. NVS may disable the cache, so
     * only an ordinary FreeRTOS task with an internal stack performs writes. */
    if (config_store_write_begin()) {
        nvs_handle_t store;
        if (nvs_open("aquarium",NVS_READWRITE,&store)==ESP_OK) {
            saved=nvs_set_blob(store,"state1",s_aqua_save_request.bytes,s_aqua_save_request.length)==ESP_OK&&
                nvs_commit(store)==ESP_OK;
            nvs_close(store);
        }
        config_store_write_end();
    }
    atomic_store(&s_aqua_save_state,saved?AQUA_SAVE_DONE:AQUA_SAVE_FAILED);
    vTaskDelete(NULL);
}

static void aqua_init(void)
{
    aquarium_scene_t scene;
    aquarium_progress_t progress;
    uint8_t bytes[AQUARIUM_SAVE_MAX],mac[6];
    char id[33],hardware_id[65];
    for (unsigned i=0;i<4;i++) snprintf(id+i*8,9,"%08lx",(unsigned long)esp_random());
    if (esp_read_mac(mac,ESP_MAC_WIFI_STA)==ESP_OK)
        snprintf(hardware_id,sizeof(hardware_id),"%02x%02x%02x%02x%02x%02x",
                 mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
    else snprintf(hardware_id,sizeof(hardware_id),"%s",s_device_id);
    aquarium_default_scene(&scene,id,esp_random());
    nvs_handle_t store;
    bool opened=nvs_open("aquarium",NVS_READONLY,&store)==ESP_OK;
    size_t length=sizeof(bytes);
    esp_err_t result=opened?nvs_get_blob(store,"state1",bytes,&length):ESP_ERR_NVS_NOT_FOUND;
    bool found=result!=ESP_ERR_NVS_NOT_FOUND;
    bool loaded=result==ESP_OK&&aquarium_save_decode(&scene,&progress,bytes,length);
    s_aqua_can_save=!found||loaded;
    if (!loaded) {
        length=sizeof(bytes);
        if (opened&&nvs_get_blob(store,"scene",bytes,&length)==ESP_OK) {
            aquarium_scene_t legacy;
            if(aquarium_scene_decode(&legacy,bytes,length)) scene=legacy;
        }
        aquarium_upgrade(&scene,&progress,hardware_id,s_device_id);
    }
    bool fish_migrated=loaded&&aquarium_update_default_fish(&scene,&progress);
    aquarium_port_t port={aqua_call,aqua_send,aqua_mic,NULL};
    s_aqua_saved_mute=starter_media_status().microphone_muted;
    aquarium_init(&s_aqua,&scene,&port);
    aquarium_progress_restore(&s_aqua,&progress);
    s_aqua_saved_progress=progress;
    s_aqua_save_needed=(!loaded||fish_migrated)&&s_aqua_can_save;
    if (opened) nvs_close(store);
    starter_media_set_microphone_muted(s_aqua_saved_mute);
    aqua_publish();
}

static void aqua_checkpoint(uint32_t now)
{
    bool visiting=s_aqua.phase==AQUARIUM_ACTIVE;
    bool left=s_aqua_was_visiting&&!visiting;
    s_aqua_was_visiting=visiting;
    if (left) s_aqua_save_due=now;
    int state=atomic_load(&s_aqua_save_state);
    if (state==AQUA_SAVE_WRITING) return;
    if (state==AQUA_SAVE_DONE) {
        s_aqua_saved_progress=s_aqua_save_request.progress;
        s_aqua_save_needed=false;
        ESP_LOGI(TAG,"aquarium checkpoint saved eaten=%u grass=%lu",
            (unsigned)s_aqua_saved_progress.eaten,(unsigned long)s_aqua_saved_progress.grass_seconds);
    } else if (state==AQUA_SAVE_FAILED) {
        s_aqua_save_needed=true;
        ESP_LOGW(TAG,"aquarium progress not persisted; will retry");
    }
    atomic_store(&s_aqua_save_state,AQUA_SAVE_IDLE);
    bool changed=s_aqua.progress.eaten!=s_aqua_saved_progress.eaten||
        s_aqua.progress.grass_seconds/900U!=s_aqua_saved_progress.grass_seconds/900U||
        (!s_aqua_saved_progress.checkpoint_epoch&&s_aqua.progress.checkpoint_epoch);
    if (!s_aqua_can_save||(!changed&&!s_aqua_save_needed)||(int32_t)(now-s_aqua_save_due)<0) return;
    s_aqua_save_due=now+5000U;
    int n=aquarium_save_encode(&s_aqua.local,&s_aqua.progress,s_aqua_save_request.bytes,
                              sizeof(s_aqua_save_request.bytes));
    if (n<0) return;
    s_aqua_save_request.length=(size_t)n;
    s_aqua_save_request.progress=s_aqua.progress;
    atomic_store(&s_aqua_save_state,AQUA_SAVE_WRITING);
    if (xTaskCreate(aqua_save_task,"aqua_nvs",4096,NULL,1,NULL)!=pdPASS)
        atomic_store(&s_aqua_save_state,AQUA_SAVE_FAILED);
}
#else
static void aqua_transport_initialize(void)
{
    char id[33];
    for (unsigned i=0;i<4;i++) snprintf(id+i*8,9,"%08lx",(unsigned long)esp_random());
    const aquarium_port_t port={aqua_call,aqua_send,aqua_mic,NULL};
    s_aqua_saved_mute=starter_media_status().microphone_muted;
    aquarium_transport_init(&s_aqua,id,&port);
    starter_media_set_microphone_muted(s_aqua_saved_mute);
    aqua_publish();
}
#endif

#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
static portMUX_TYPE s_script_receipt_lock=portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_script_mount_entry,s_script_mount_package,s_script_mount_first;
static struct {
    starter_aquarium_script_scope_t scope;
    uint32_t ticket;
    bool applied;
} s_script_receipt;

void starter_runtime_aquarium_script_mount(uint32_t entry,uint32_t package,uint32_t first_sequence)
{
    portENTER_CRITICAL(&s_script_receipt_lock);
    if (first_sequence) {
        s_script_mount_entry=entry;
        s_script_mount_package=package;
        s_script_mount_first=first_sequence;
        s_script_receipt.ticket=0;
    } else if (entry==s_script_mount_entry && package==s_script_mount_package) {
        s_script_mount_entry=s_script_mount_package=s_script_mount_first=s_script_receipt.ticket=0;
    }
    portEXIT_CRITICAL(&s_script_receipt_lock);
}

static bool aqua_script_scope_live(starter_aquarium_script_scope_t scope)
{
    portENTER_CRITICAL(&s_script_receipt_lock);
    const bool live=scope.entry && scope.entry==s_script_mount_entry && scope.package==s_script_mount_package &&
        (uint32_t)(scope.sequence-s_script_mount_first)<UINT32_C(0x80000000);
    portEXIT_CRITICAL(&s_script_receipt_lock);
    return live && scope.session==starter_runtime_status_snapshot().session_generation;
}

static void publish_aqua_receipt(const runtime_event_t *event,bool applied)
{
    portENTER_CRITICAL(&s_script_receipt_lock);
    s_script_receipt.scope=event->script_scope;
    s_script_receipt.ticket=event->script_ticket;
    s_script_receipt.applied=applied;
    portEXIT_CRITICAL(&s_script_receipt_lock);
}

bool starter_runtime_aquarium_script_receipt(starter_aquarium_script_scope_t scope,uint32_t ticket,bool *applied)
{
    if (!ticket || !applied) return false;
    portENTER_CRITICAL(&s_script_receipt_lock);
    const bool matches=ticket==s_script_receipt.ticket &&
        scope.sequence==s_script_receipt.scope.sequence && scope.entry==s_script_receipt.scope.entry &&
        scope.package==s_script_receipt.scope.package && scope.session==s_script_receipt.scope.session;
    if (matches) {
        *applied=s_script_receipt.applied;
        s_script_receipt.ticket=0;
    }
    portEXIT_CRITICAL(&s_script_receipt_lock);
    return matches;
}
#endif

static bool aqua_action(const runtime_event_t *event)
{
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
    if (event->script_deadline_us &&
        ((uint64_t)esp_timer_get_time()>=event->script_deadline_us ||
         !aqua_script_scope_live(event->script_scope)))
        return false;
#endif
    unsigned action=event->command;
    if (action==STARTER_AQUARIUM_OPEN || action==STARTER_AQUARIUM_VISIT) {
        const starter_runtime_state_t state = session_state();
        const bool opening = action == STARTER_AQUARIUM_OPEN;
        if (s_call_wechat && (session_incoming_pending() ||
            state == STARTER_RUNTIME_CALL_CONNECTING || state == STARTER_RUNTIME_CALL_ACTIVE))
            return false;
        if (s_call_video && state == STARTER_RUNTIME_CALL_ACTIVE) return false;
        const bool active_voice_call = opening && state == STARTER_RUNTIME_CALL_ACTIVE &&
            !s_call_video && s_connection_generation != 0;
        const bool waiting_for_call = opening && state == STARTER_RUNTIME_CALL_CONNECTING;
        if (action == STARTER_AQUARIUM_OPEN && event->generation &&
            (!active_voice_call || event->generation != session_generation()))
            return false;
        if (active_voice_call && s_aqua.phase == AQUARIUM_HOME) {
            s_aqua_saved_mute = starter_media_status().microphone_muted;
            if (!aquarium_attach_audio_call(&s_aqua, s_call_peer_id, s_call_room_id,
                                            s_connection_generation, !s_aqua_saved_mute))
                return false;
            s_aqua_contact_verified = (uint32_t)now_ms();
            s_aqua_mic_owned = true;
        } else if (!s_aqua_open && !waiting_for_call &&
                   (state != STARTER_RUNTIME_WAITING || session_incoming_pending())) {
            return false;
        }
        if (!s_aqua_open) {
            if (!active_voice_call)
                s_aqua_saved_mute = starter_media_status().microphone_muted;
            s_aqua_open = true;
            starter_tirtc_accept_h5(false);
        }
    }
    if (!s_aqua_open) return false;
    if (action==STARTER_AQUARIUM_CLOSE) {
        aquarium_return(&s_aqua);s_aqua_open=false;
        starter_media_set_microphone_muted(s_aqua_saved_mute);
        if (session_state()==STARTER_RUNTIME_WAITING) starter_tirtc_accept_h5(true);
    } else if (action==STARTER_AQUARIUM_VISIT) {
        char peer[65]="";
        if (xSemaphoreTake(s_product_mutex,
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
                           event->script_ticket?0:
#endif
                           pdMS_TO_TICKS(50))==pdTRUE) {
            if (event->text && event->length==sizeof(starter_product_contact_t)) {
                const starter_product_contact_t *selected=(const void *)event->text;
                if (selected->source==STARTER_CONTACT_DEVICE)
                    snprintf(peer,sizeof(peer),"%s",selected->id);
            }
            xSemaphoreGive(s_product_mutex);
        }
        char request[32];snprintf(request,sizeof(request),"request-%08lx",(unsigned long)esp_random());
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
        if (event->script_ticket && (uint64_t)esp_timer_get_time()>=event->script_deadline_us)
            return false;
#endif
        s_aqua_contact_verified=(uint32_t)now_ms();
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
        if (!aquarium_request(&s_aqua,peer,request,aqua_contact_index(peer)>=0)) return false;
        if (!++s_aqua_outgoing_sequence) ++s_aqua_outgoing_sequence;
    } else if (action==STARTER_AQUARIUM_CANCEL) {
        if (s_aqua.phase!=AQUARIUM_REQUESTING || !event->request_tag ||
            event->request_tag!=s_aqua_outgoing_sequence) return false;
        aquarium_return(&s_aqua);
#else
        return aquarium_request(&s_aqua,peer,request,aqua_contact_index(peer)>=0);
#endif
    } else if (action==STARTER_AQUARIUM_ACCEPT||action==STARTER_AQUARIUM_REJECT) {
        if (aqua_pending_matches() && event->request_tag==s_aqua_offer_sequence &&
            (int32_t)((uint32_t)now_ms()-s_aqua.deadline)<0 &&
            platform_client_mqtt_connected())
            return aquarium_decide(&s_aqua,action==STARTER_AQUARIUM_ACCEPT);
        return false;
    }
    else if (action==STARTER_AQUARIUM_RETURN) {
        if (event->request_tag && event->request_tag!=s_aqua.generation) return false;
        aquarium_return(&s_aqua);
    }
    else if (action==STARTER_AQUARIUM_MIC) {
        if (event->request_tag && event->request_tag == s_aqua.generation && s_aqua.linked) {
            const bool enabled = event->generation ? event->flag : !event->flag && !s_aqua.mic_enabled;
            return aquarium_local_mic(&s_aqua, enabled);
        }
        return false;
    }
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    else if (action==STARTER_AQUARIUM_FEED) return false;
#else
    else if (action==STARTER_AQUARIUM_FEED&&event->flag)
        (void)aquarium_feed_at(&s_aqua,(uint16_t)(event->request_tag>>16),(uint16_t)event->request_tag);
    else if (action==STARTER_AQUARIUM_FEED) (void)aquarium_feed(&s_aqua);
#endif
    return true;
}

esp_err_t starter_runtime_aquarium_feed_at(uint16_t x,uint16_t y)
{
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    (void)x;
    (void)y;
    return ESP_ERR_NOT_SUPPORTED;
#else
    runtime_event_t event={.type=EVENT_AQUARIUM,.command=STARTER_AQUARIUM_FEED,
        .request_tag=((uint32_t)x<<16)|y,.flag=true};
    return queue_event(&event)?ESP_OK:ESP_ERR_TIMEOUT;
#endif
}

static bool aqua_voice_only_due(uint32_t now)
{
    enum { AQUA_SOLO_PROMOTE_MS = 1500U };
    return s_aqua.phase == AQUARIUM_CONNECTING && s_aqua.linked &&
        !s_call_wechat && !s_call_video && session_state() == STARTER_RUNTIME_CALL_ACTIVE &&
        !strcmp(s_aqua.visit, s_call_room_id) &&
        ((int32_t)(now - s_aqua.last_rx) >= (int32_t)AQUA_SOLO_PROMOTE_MS ||
         (int32_t)(now - s_aqua.deadline) >= 0);
}

static void aqua_tick(uint32_t now)
{
#ifndef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    if ((int32_t)(now-s_aqua_clock_due)>=0) {
        uint32_t epoch=0;
        uint16_t minute=0;
        if (platform_client_clock_synchronized()) {
            time_t wall=time(NULL);
            struct tm local;
            if (wall>=1700000000&&wall<4102444800LL&&localtime_r(&wall,&local)) {
                epoch=(uint32_t)wall;minute=(uint16_t)(local.tm_hour*60+local.tm_min);
            }
        }
        aquarium_clock(&s_aqua,now,epoch,minute);
        s_aqua_clock_due=now+10000U;
    }
#endif
    if (s_aqua.phase==AQUARIUM_PENDING) {
        if (!aqua_pending_room_matches()) aquarium_cancelled(&s_aqua,s_aqua.peer,s_aqua.visit);
        else if (!aqua_pending_matches() || !platform_client_mqtt_connected() ||
                 (int32_t)(now - s_aqua.deadline) >= 0)
            reject_or_hangup_call(true);
    }
    if (s_call_video && (s_aqua_open || s_aqua.phase!=AQUARIUM_HOME) &&
        session_state()==STARTER_RUNTIME_CALL_ACTIVE) {
        aqua_exit_for_video_call();
    }
    if (s_aqua_open && s_aqua.phase==AQUARIUM_HOME &&
        session_state()!=STARTER_RUNTIME_WAITING &&
        session_state()!=STARTER_RUNTIME_CALL_CONNECTING &&
        session_state()!=STARTER_RUNTIME_CALL_ACTIVE && !session_incoming_pending() &&
        !aqua_ai_running()) {
        s_aqua_open=false;starter_media_set_microphone_muted(s_aqua_saved_mute);
    }
    if (s_aqua_open) {
        starter_tirtc_accept_h5(false);
        if (!s_call_wechat && !s_call_video && session_state()==STARTER_RUNTIME_CALL_ACTIVE &&
            !strcmp(s_aqua.visit,s_call_room_id)) aquarium_connected(&s_aqua,s_connection_generation);
        if (aqua_voice_only_due(now)) {
            /* Peer is outside the aquarium or on older firmware without AQV1.
             * Keep this device in the aquarium with a default visitor fish while
             * the ordinary audio call continues uninterrupted. */
            if (aquarium_enter_solo_active(&s_aqua))
                ESP_LOGI(TAG,"aquarium solo-active started; default visitor fish active");
        }
        aqua_motion_event_t motion;
        if (xQueueReceive(s_aqua_motion_queue,&motion,0)==pdTRUE && s_aqua_open)
            (void)aquarium_receive(&s_aqua,motion.generation,s_call_peer_id,motion.bytes,motion.length);
        if (s_aqua.phase == AQUARIUM_ACTIVE && !s_aqua_mic_owned) aqua_mic(false, NULL);
        aquarium_tick(&s_aqua,now);
        if (s_aqua.phase!=AQUARIUM_HOME && !s_aqua.follows_call && (int32_t)(now-s_aqua_contacts_due)>=0) {
            s_aqua_contacts_due=now+5000U;refresh_contacts();
        }
        if (s_aqua.phase!=AQUARIUM_HOME && !s_aqua.follows_call && now-s_aqua_contact_verified>15000U)
            aquarium_return(&s_aqua);
    }
#ifndef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    aqua_checkpoint(now);
#endif
    aqua_publish();
}

esp_err_t starter_runtime_aquarium_decision(bool accept,uint32_t approval_generation)
{
    if (!approval_generation) return ESP_ERR_INVALID_ARG;
    runtime_event_t event={.type=EVENT_AQUARIUM,
        .command=accept?STARTER_AQUARIUM_ACCEPT:STARTER_AQUARIUM_REJECT,
        .request_tag=approval_generation};
    return queue_event(&event)?ESP_OK:ESP_ERR_TIMEOUT;
}

esp_err_t starter_runtime_aquarium_microphone(uint32_t visit_generation, bool mute_only)
{
    if (!visit_generation) return ESP_ERR_INVALID_ARG;
    runtime_event_t event={.type=EVENT_AQUARIUM,.command=STARTER_AQUARIUM_MIC,
        .request_tag=visit_generation,.flag=mute_only};
    return queue_event(&event)?ESP_OK:ESP_ERR_TIMEOUT;
}

#ifdef CONFIG_STARTER_LUA_APP
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
esp_err_t starter_runtime_aquarium_cancel(uint32_t generation)
{
    if (!generation) return ESP_ERR_INVALID_ARG;
    runtime_event_t event={.type=EVENT_AQUARIUM,.command=STARTER_AQUARIUM_CANCEL,
        .request_tag=generation};
    return queue_event(&event)?ESP_OK:ESP_ERR_TIMEOUT;
}
#endif

bool starter_runtime_aquarium_contact_names(char names[8][32], unsigned *count)
{
    if (!s_product_mutex || xSemaphoreTake(s_product_mutex, 0) != pdTRUE) return false;
    *count = 0;
    for (unsigned i = 0; i < s_product_snapshot.contact_count && *count < 8; ++i) {
        const starter_product_contact_t *contact = &s_product_snapshot.contacts[i];
        if (contact->source != STARTER_CONTACT_DEVICE) continue;
        snprintf(names[*count], sizeof(names[*count]), "%.31s", contact->name);
        ++*count;
    }
    xSemaphoreGive(s_product_mutex);
    return true;
}

esp_err_t starter_runtime_aquarium_set_mic(uint32_t visit_generation, bool on)
{
    if (!visit_generation) return ESP_ERR_INVALID_ARG;
    runtime_event_t event={.type=EVENT_AQUARIUM,.command=STARTER_AQUARIUM_MIC,
        .request_tag=visit_generation,.generation=visit_generation,.flag=on};
    return queue_event(&event)?ESP_OK:ESP_ERR_TIMEOUT;
}

esp_err_t starter_runtime_aquarium_leave(uint32_t visit_generation)
{
    if (!visit_generation) return ESP_ERR_INVALID_ARG;
    runtime_event_t event={.type=EVENT_AQUARIUM,.command=STARTER_AQUARIUM_RETURN,
        .request_tag=visit_generation};
    return queue_event(&event)?ESP_OK:ESP_ERR_TIMEOUT;
}
#endif

esp_err_t starter_runtime_aquarium_follow_call(uint32_t generation)
{
    if (!generation) return ESP_ERR_INVALID_ARG;
    runtime_event_t event = {.type = EVENT_AQUARIUM, .command = STARTER_AQUARIUM_OPEN,
                             .generation = generation};
    return queue_event(&event) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t starter_runtime_aquarium_action(starter_aquarium_action_t action, uint8_t argument)
{
    if ((unsigned)action>STARTER_AQUARIUM_FEED || action==STARTER_AQUARIUM_MIC)
        return ESP_ERR_INVALID_ARG;
    runtime_event_t event={.type=EVENT_AQUARIUM,.command=(uint32_t)action};
    if (action==STARTER_AQUARIUM_VISIT) {
        starter_product_contact_t selected={0};
        if (!s_product_mutex || xSemaphoreTake(s_product_mutex,pdMS_TO_TICKS(50))!=pdTRUE)
            return ESP_ERR_INVALID_STATE;
        bool valid=argument<s_product_snapshot.contact_count;
        if (valid) selected=s_product_snapshot.contacts[argument];
        xSemaphoreGive(s_product_mutex);
        if (!valid || !copy_event_text(&event,&selected,sizeof(selected))) return ESP_ERR_INVALID_ARG;
    }
    if (queue_event(&event)) return ESP_OK;
    release_event(&event);return ESP_ERR_TIMEOUT;
}

bool starter_runtime_aquarium_snapshot(aquarium_view_t *view)
{
    if (!view) return false;
    taskENTER_CRITICAL(&s_aqua_view_lock);
    *view=s_aqua_view;
    if (s_aqua_view_page != atomic_load(&s_aqua_page))
        view->approval_generation=0;
    bool visible=s_aqua_visible;
    taskEXIT_CRITICAL(&s_aqua_view_lock);
    return visible;
}

esp_err_t starter_runtime_aquarium_visit_target(const starter_product_contact_t *target)
{
    if (!target || target->source!=STARTER_CONTACT_DEVICE || !memchr(target->id,0,sizeof(target->id)))
        return ESP_ERR_INVALID_ARG;
    runtime_event_t event={.type=EVENT_AQUARIUM,.command=STARTER_AQUARIUM_VISIT};
    if (!copy_event_text(&event,target,sizeof(*target))) return ESP_ERR_NO_MEM;
    if (queue_event(&event)) return ESP_OK;
    release_event(&event);return ESP_ERR_TIMEOUT;
}

#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
esp_err_t starter_runtime_aquarium_script_control(starter_aquarium_action_t action,uint32_t handle,
    bool enabled,const starter_product_contact_t *target,starter_aquarium_script_scope_t scope,
    uint32_t ticket,uint64_t deadline_us)
{
    if (action==STARTER_AQUARIUM_VISIT) {
        if (!target || target->source!=STARTER_CONTACT_DEVICE || !memchr(target->id,0,sizeof(target->id)))
            return ESP_ERR_INVALID_ARG;
    } else if (!handle || (action!=STARTER_AQUARIUM_ACCEPT && action!=STARTER_AQUARIUM_REJECT &&
               action!=STARTER_AQUARIUM_RETURN && action!=STARTER_AQUARIUM_MIC &&
               action!=STARTER_AQUARIUM_CANCEL)) return ESP_ERR_INVALID_ARG;
    if (!ticket || !scope.sequence || (uint64_t)esp_timer_get_time()>=deadline_us ||
        !aqua_script_scope_live(scope)) return ESP_ERR_INVALID_STATE;
    runtime_event_t event={.type=EVENT_AQUARIUM,.command=action,.request_tag=handle,
        .generation=action==STARTER_AQUARIUM_MIC?handle:0,.flag=enabled,
        .script_deadline_us=deadline_us,.script_scope=scope,.script_ticket=ticket};
    if (target && !copy_event_text(&event,target,sizeof(*target))) return ESP_ERR_NO_MEM;
    if (queue_event(&event)) return ESP_OK;
    release_event(&event);
    return ESP_ERR_TIMEOUT;
}
#endif
