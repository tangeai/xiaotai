#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include "cJSON.h"
#include "xiaotai_runtime.h"
#include "xiaotai_aquarium.h"

#define CONFIG_STARTER_AQUARIUM 1
#define CONFIG_IDF_TARGET_ESP32P4 0
#define CONFIG_IDF_TARGET_ESP32S3 0
#define STARTER_RUNTIME_WAITING XIAOTAI_STATE_WAITING
#define STARTER_RUNTIME_H5_ACTIVE XIAOTAI_STATE_STREAM_ACTIVE
#define STARTER_RUNTIME_AI_CONNECTING XIAOTAI_STATE_AI_CONNECTING
#define STARTER_RUNTIME_AI_ACTIVE XIAOTAI_STATE_AI_ACTIVE
#define STARTER_RUNTIME_CALL_CONNECTING XIAOTAI_STATE_CALL_CONNECTING
#define STARTER_RUNTIME_CALL_INCOMING XIAOTAI_STATE_CALL_INCOMING
#define STARTER_RUNTIME_CALL_ACTIVE XIAOTAI_STATE_CALL_ACTIVE
#define STARTER_RUNTIME_ROOM_CONNECTING XIAOTAI_STATE_ROOM_CONNECTING
#define STARTER_RUNTIME_ROOM_ACTIVE XIAOTAI_STATE_ROOM_ACTIVE
#define CALL_PENDING_TIMEOUT_MS 45000
#define CALL_CONNECT_TIMEOUT_MS 30000
#define AI_READY_WAIT_TIMEOUT_MS 30000
#define AI_REQUEST_TIMEOUT_MS 30000
#define XIAOTAI_CALL_CAMERA_ROTATION_JSON "0"
#define XIAOTAI_SIGNAL_NAME_OTA_CHECK "ota_check"
#define XIAOTAI_AI_GLOBAL_MUTE_REASON "muted"
#define XIAOTAI_AI_GLOBAL_MUTE_MESSAGE "muted"
#define ESP_OK 0
#define ESP_ERR_TIMEOUT -1
#define ESP_ERR_INVALID_STATE -2
#define ESP_ERR_INVALID_ARG -5
#define ESP_ERR_INVALID_RESPONSE -3
#define ESP_ERR_NO_MEM -4
#define CALL_COMMAND_HANGUP 42
#define AI_COMMAND 43
#define CALL_HANGUP_FLUSH_MS 50
#define STARTER_AI_UI_LISTENING 1
#define STARTER_AI_SUBTITLE_SIZE 193
#define ESP_LOGI(...)
#define ESP_LOGW(...)
#define ESP_LOGE(...)
#define ESP_LOGD(...)
#define taskENTER_CRITICAL(p) ((void)(p))
#define taskEXIT_CRITICAL(p) ((void)(p))
#define portMUX_INITIALIZER_UNLOCKED 0
#define pdMS_TO_TICKS(t) (t)
#define pdTRUE 1
typedef int portMUX_TYPE;
typedef int esp_err_t;
typedef int platform_service_t;
typedef xiaotai_runtime_state_t starter_runtime_state_t;
typedef enum {CALL_HTTP_DEVICE_DIAL, CALL_HTTP_VOIP_DIAL, CALL_HTTP_DEVICE_INFO} call_http_stage_t;
enum {PLATFORM_SERVICE_CALL, PLATFORM_SERVICE_VOIP, PLATFORM_SERVICE_AI};
enum {STARTER_CONTACT_DEVICE, STARTER_CONTACT_WECHAT};
enum {STARTER_ROOM_NONE, STARTER_ROOM_ASSIGNED, EVENT_VOIP_CONNECT, EVENT_AI_START, EVENT_AI_STOP};
typedef enum {
    STARTER_AQUARIUM_AI_NONE, STARTER_AQUARIUM_AI_BUSY, STARTER_AQUARIUM_AI_MUTED,
    STARTER_AQUARIUM_AI_UNAVAILABLE, STARTER_AQUARIUM_AI_FAILED,
} starter_aquarium_ai_feedback_t;
typedef struct {unsigned source; char id[65], name[65], wx_app_id[65], wx_model_id[65]; bool has_remark;} starter_product_contact_t;
typedef struct {char *text; size_t length; uint32_t generation, request_tag, command; int type; bool flag;} runtime_event_t;
enum {STARTER_AQUARIUM_OPEN, STARTER_AQUARIUM_VISIT, STARTER_AQUARIUM_CLOSE,
    STARTER_AQUARIUM_RETURN, STARTER_AQUARIUM_ACCEPT, STARTER_AQUARIUM_REJECT,
    STARTER_AQUARIUM_MIC, STARTER_AQUARIUM_FEED};
typedef struct {bool pending;} xiaotai_ota_notification_t;
typedef struct {uint32_t generation; unsigned char bytes[AQUARIUM_PACKET_MAX]; size_t length;} aqua_motion_event_t;

static xiaotai_runtime_t s_session;
static aquarium_t s_aqua;
static aquarium_view_t s_aqua_view;
static unsigned s_aqua_seen_next, s_aqua_offer_sequence, s_aqua_offer_page;
static atomic_uint s_aqua_page, s_call_cleanup_result;
static atomic_uint s_aqua_ai_owner;
static atomic_int s_aqua_ai_feedback;
static char s_aqua_seen_rooms[8][65];
static bool s_aqua_open, s_aqua_visible, s_aqua_saved_mute, s_aqua_mic_owned;
static uint32_t s_aqua_contacts_due, s_aqua_contact_verified, s_aqua_clock_due;
static void *s_aqua_motion_queue;
static char s_call_room_id[129], s_call_peer_id[65], s_call_peer_name[65];
static char s_call_id[65], s_call_connect_peer[1024], s_call_connect_token[1024];
static char s_call_wx_app_id[65], s_call_wx_model_id[65], s_call_wx_session_token[257], s_call_wx_payload[513];
static char s_call_cleanup_room[129];
static int64_t s_call_cleanup_due_ms;
static unsigned s_call_cleanup_sequence;
static bool s_call_wechat, s_call_video, s_call_outgoing, s_call_waiting_confirm;
static bool s_voip_profile_ready, s_voip_connect_inflight, s_call_peer_answered, s_call_p2p_connected;
static int64_t s_call_peer_media_due_ms;
static void log_device_call_audio(void) {}
static uint32_t s_connection_generation;
static char s_ai_role_id[65], s_ai_request_id[24], s_room_id[65], s_room_code[16];
static bool s_ai_start_pending, s_ai_media_pending, s_ai_transport_closed, s_room_page_active;
static bool s_room_desired, s_room_resume_pending;
static int64_t s_ai_ready_deadline_ms, s_ai_start_at_ms, s_room_sync_due_ms, s_room_start_at_ms;
static int64_t s_room_assignment_version, s_diagnostic_ai_started_ms;
static unsigned s_room_page_epoch;
static int s_ai_end_drain;
static atomic_int s_last_error;
static xiaotai_ota_notification_t s_ota_notification;
static const char s_device_id[] = "local-A";
static int64_t clock_ms;
static uint64_t wall_ms;
static bool mqtt_connected = true, ringing, ready = true, muted, h5_allowed;
static uint32_t captured_wake;
static runtime_event_t queued_ai;
static int dialed, ai_requested, answered, rejected, cancelled, hungup;
static char last_body[512];
static void (*http_reply)(const char *, void *);
static void *http_ticket;
static void *s_product_mutex = &s_product_mutex;
static struct {
    unsigned contact_count;
    starter_product_contact_t contacts[2];
    bool caption_is_ai, caption_final;
    uint32_t caption_sequence, caption_generation, caption_segment;
    char subtitle[STARTER_AI_SUBTITLE_SIZE], emotion[16];
} s_product_snapshot = {.contact_count=1, .contacts={{.id="remote-B", .name="B"}}};

static int64_t now_ms(void) { return clock_ms; }
static bool platform_client_ready(void) { return ready; }
static bool platform_client_mqtt_connected(void) { return mqtt_connected; }
static bool platform_client_clock_synchronized(void) { return wall_ms != 0; }
static int test_gettimeofday(struct timeval *value, void *zone) {
    value->tv_sec=wall_ms/1000;
    value->tv_usec=(wall_ms%1000)*1000;
    return 0;
}
#define gettimeofday test_gettimeofday
static bool starter_tirtc_started(void) { return true; }
static bool starter_tirtc_connected(void) { return false; }
static void starter_tirtc_expect_call(uint32_t gen) {}
static int starter_tirtc_disconnect(void) { return 0; }
static void starter_tirtc_accept_h5(bool enabled) { h5_allowed = enabled; }
static int starter_tirtc_send_command(int c, const char *d, size_t n) { return 0; }
static int starter_tirtc_call_connect(const char *p, const char *t, uint32_t g) { return 0; }
static void starter_media_stop(void) {}
static int starter_media_stop_for_ai(uint32_t token) { captured_wake=token; return ESP_OK; }
static void starter_media_cancel_ai_preroll(uint32_t token) {}
static void starter_media_set_wake_allowed(bool allowed) {}
static void starter_media_set_call_video(bool video) {}
static bool starter_media_camera_available(void) { return true; }
static void starter_media_set_microphone_muted(bool muted) {}
static void starter_media_set_uplink_enabled(bool enabled) {}
static struct {bool microphone_muted;} starter_media_status(void) { return (typeof(starter_media_status())){muted}; }
static bool xSemaphoreTake(void *mutex, int ticks) { return true; }
static void xSemaphoreGive(void *mutex) {}
static bool xQueueReceive(void *q, void *e, int ticks) { return false; }
static void vTaskDelay(int ticks) {}
static void product_set_call(bool incoming, bool wx, const char *p, bool muted) { ringing=incoming; }
static void product_set_call_result(const char *msg) {}
static void product_set_ai_start_pending(bool pending, const char *msg) {}
static void product_set_phase(unsigned phase) {}
static void product_set_room(unsigned phase, const char *msg) {}
static void product_snapshot_reset(void)
{
    s_product_snapshot.caption_sequence = s_product_snapshot.caption_generation = 0;
    s_product_snapshot.subtitle[0] = '\0';
}
static bool supported_emotion(const char *emotion) { return false; }
static void publish_state(void) {}
static void diagnostic_event(const char *msg, int value) {}
static void xiaotai_ai_end_drain_cancel(int *drain) {}
static bool suspend_mqtt_for_external_connect(void) { return true; }
static void resume_mqtt_after_external_connect(void) {}
static void starter_recognition_refresh(void) {}
static void starter_recognition_shutdown(void) {}
static int runtime_config_clear_tirtc(void) { return ESP_OK; }
static void esp_restart(void) { assert(false); }
static unsigned esp_random(void) { return 1; }
static void refresh_contacts(void) {}
static void room_request_token(void) {}
static void room_stop_connection(const char *msg, int error) {}
static void room_set_foreground(bool active) {}
static void request_device_profile(void) {}
static void connect_voip(void) { assert(false); }
static void reject_wechat_values(const char *a, const char *m, const char *t,
    const char *r, const char *payload, int reason) { assert(false); }
static void request_ai_token_response(const char *body, void *tag) {}
static void call_http_response(const char *body, void *tag) {}
static void *call_http_tag(uint32_t gen, unsigned stage) { return (void *)(uintptr_t)gen; }
static void maybe_activate_outgoing_device_call(const char *source) {}
static bool call_video_for_request(const char *media, bool wx) { return false; }
static bool xiaotai_voip_room_uses_video(const char *media) { return false; }
static bool queue_event(const runtime_event_t *event) {
    if (event->type==EVENT_AI_START || event->type==EVENT_AI_STOP) queued_ai=*event;
    return true;
}
static void dial_first_contact(void) { assert(false); }
static bool aqua_ai_running(void);
static void aqua_checkpoint(uint32_t now) {}
static int record_http(const char *path, const char *body) {
    if (body) snprintf(last_body, sizeof(last_body), "%s", body);
    if (!strcmp(path,"/v1/call/request")) ++dialed;
    else if (!strcmp(path,"/v1/call/device/info")) ++answered;
    else if (!strcmp(path,"/v1/call/reject")) ++rejected;
    else if (!strcmp(path,"/v1/call/cancel")) ++cancelled;
    else if (!strcmp(path,"/v1/call/hangup")) ++hungup;
    else if (!strcmp(path,"/v1/ai/token")) ++ai_requested;
    else assert(false);
    return ESP_OK;
}
static int platform_client_request(int service, const char *path, const char *body,
    void (*reply)(const char *, void *), void *tag) { return record_http(path, body); }
static int platform_client_request_timeout(int service, const char *path, const char *body,
    uint32_t timeout, void (*reply)(const char *, void *), void *tag) {
    http_reply=reply; http_ticket=tag;
    return record_http(path, body);
}
static void dial_contact(uint8_t index, bool video);
static void accept_call(void);
static void reject_or_hangup_call(bool reject);

/* INSERT 0 */
/* INSERT 1 */
/* INSERT 2 */
/* INSERT 3 */
/* INSERT 4 */
/* INSERT 5 */

/* INSERT 8 */
/* INSERT 9 */
/* INSERT 10 */
static aquarium_view_t s_aqua_latest_view, s_aqua_draw_view;
static enum {PAGE_AI_CHAT, PAGE_AQUARIUM} s_page;
static void render_page(void) { starter_runtime_aquarium_foreground(s_page==PAGE_AQUARIUM); }
static bool ui_approval(void) {
    /* Evaluate the two production UI gates, without compiling LVGL. */
    bool ai_now=session_state()==STARTER_RUNTIME_AI_CONNECTING || session_state()==STARTER_RUNTIME_AI_ACTIVE;
    /* INSERT 7 */
    if (s_page!=PAGE_AQUARIUM) return false;
    if (!starter_runtime_aquarium_snapshot(&s_aqua_draw_view)) return false;
    unsigned phase=s_aqua_draw_view.phase;
    /* INSERT 6 */
    return pending;
}

static void fresh(bool tank) {
    xiaotai_runtime_init(&s_session);
    const aquarium_port_t port = {.call=aqua_call};
    aquarium_init(&s_aqua, NULL, &port);
    clock_ms=100;
    wall_ms=0;
    captured_wake=0;
    muted=false;
    ready=true;
    s_aqua_ai_owner=0;
    s_aqua_ai_feedback=STARTER_AQUARIUM_AI_NONE;
    s_aqua_saved_mute=false;
    dialed=ai_requested=answered=rejected=cancelled=hungup=0;
    memset(s_aqua_seen_rooms,0,sizeof(s_aqua_seen_rooms));
    s_aqua_seen_next=s_aqua_offer_sequence=s_aqua_offer_page=0;
    s_aqua_contact_verified=clock_ms;
    s_aqua_contacts_due=s_aqua_clock_due=0;
    s_call_cleanup_room[0]=s_call_room_id[0]=s_call_peer_id[0]='\0';
    s_aqua_open=tank;
    s_aqua_page=tank ? 1 : 0;
    s_page=tank ? PAGE_AQUARIUM : PAGE_AI_CHAT;
    s_call_wechat=s_call_outgoing=s_call_video=ringing=false;
    s_connection_generation=0;
    aqua_tick(clock_ms);
}

static void signal(const char *json, unsigned page, unsigned received) {
    const runtime_event_t event = {
        .text=(char *)json, .length=strlen(json), .request_tag=received, .generation=page,
    };
    handle_platform_signal(&event);
}
static void incoming(const char *room, const char *peer, unsigned page, unsigned received) {
    char json[256];
    snprintf(json,sizeof(json),"{\"type\":\"call_incoming\",\"channel\":\"device\","
        "\"payload\":{\"room_id\":\"%s\",\"caller_id\":\"%s\",\"call_type\":\"audio\"}}",room,peer);
    signal(json,page,received);
}
static void dial_reply(const char *room, unsigned gen) {
    char json[256];
    snprintf(json,sizeof(json),"{\"code\":0,\"data\":{\"room_id\":\"%s\"}}",room);
    const runtime_event_t event={
        .text=json,.length=strlen(json),.request_tag=gen,.command=CALL_HTTP_DEVICE_DIAL,
    };
    handle_call_http(&event);
}
static unsigned request(bool bind) {
    assert(aquarium_request(&s_aqua,"remote-B","request-A",true));
    assert(dialed==1 && strstr(last_body,"\"call_type\":\"audio\""));
    assert(s_aqua.phase==AQUARIUM_REQUESTING && !s_aqua.host && s_call_outgoing);
    unsigned gen=session_generation();
    if (bind) {
        dial_reply("room-out",gen);
        assert(!strcmp(s_aqua.visit,"room-out") && !strcmp(s_call_room_id,"room-out"));
    }
    return gen;
}
static void seen(const char *case_name) { puts(case_name); }
static void decision(bool accept, unsigned sequence) {
    const runtime_event_t event={
        .command=accept ? STARTER_AQUARIUM_ACCEPT : STARTER_AQUARIUM_REJECT,
        .request_tag=sequence,
    };
    aqua_action(&event);
}
typedef struct {uint8_t data[AQUARIUM_PACKET_MAX]; size_t length;} packet_t;
static int capture_packet(uint32_t cmd, const void *raw, size_t length, void *context) {
    packet_t *packet=context;
    assert(cmd==AQUARIUM_COMMAND && length<=sizeof(packet->data));
    memcpy(packet->data,raw,length);
    packet->length=length;
    return (int)length;
}
static int reverse_dial(aquarium_call_action_t action, const char *peer, const char *visit, void *ctx) {
    assert(action==AQUARIUM_DIAL && !strcmp(peer,"local-A") && !strcmp(visit,"request-B"));
    return 0;
}

int main(void) {
    fresh(true);
    assert(starter_runtime_aquarium_ai_start() == ESP_OK && queued_ai.flag);
    starter_runtime_aquarium_foreground(false);
    starter_runtime_aquarium_foreground(true);
    begin_aquarium_ai(&queued_ai);
    assert(!ai_requested && session_state() == STARTER_RUNTIME_WAITING);
    assert(starter_runtime_aquarium_ai_start() == ESP_OK);
    muted = true;
    begin_aquarium_ai(&queued_ai);
    assert(!ai_requested && starter_runtime_aquarium_ai_feedback() == STARTER_AQUARIUM_AI_MUTED);
    muted = false;
    ready = false;
    begin_aquarium_ai(&queued_ai);
    assert(!ai_requested && starter_runtime_aquarium_ai_feedback() == STARTER_AQUARIUM_AI_UNAVAILABLE);
    ready = true;
    assert(xiaotai_runtime_offer_incoming(&s_session, XIAOTAI_OWNER_DEVICE_CALL, clock_ms, 1000));
    begin_aquarium_ai(&queued_ai);
    assert(!ai_requested && starter_runtime_aquarium_ai_feedback() == STARTER_AQUARIUM_AI_BUSY);
    assert(xiaotai_runtime_cancel_incoming(&s_session, NULL));
    begin_aquarium_ai(&queued_ai);
    begin_aquarium_ai(&queued_ai);
    unsigned aquarium_ai_generation = starter_runtime_aquarium_ai_owner();
    assert(aquarium_ai_generation && ai_requested == 1 && !h5_allowed && s_aqua_open);
    aqua_tick(clock_ms);
    assert(s_aqua_visible && !h5_allowed && s_aqua_view.phase == AQUARIUM_HOME);
    assert(xiaotai_runtime_connected(&s_session, aquarium_ai_generation));
    assert(xiaotai_runtime_media_started(&s_session, aquarium_ai_generation));
    uint32_t sequence = 0, segment = 0;
    char subtitle[STARTER_AI_SUBTITLE_SIZE];
    product_set_caption(false, false, "你好", false, NULL, 1);
    assert(!starter_runtime_aquarium_caption(aquarium_ai_generation + 1, &sequence, &segment, subtitle));
    assert(starter_runtime_aquarium_caption(aquarium_ai_generation, &sequence, &segment, subtitle));
    assert(segment == 1);
    assert(!strcmp(subtitle, "你：你好"));
    assert(!starter_runtime_aquarium_caption(aquarium_ai_generation, &sequence, &segment, subtitle));
    char long_reply[256] = "";
    for (unsigned i = 0; i < 80; ++i) strcat(long_reply, "鱼");
    product_set_caption(true, true, long_reply, false, NULL, 2);
    assert(starter_runtime_aquarium_caption(aquarium_ai_generation, &sequence, &segment, subtitle));
    assert(segment == 2);
    assert(strlen(subtitle) == 191 && !strcmp(subtitle + 188, "鱼"));
    product_set_caption(true, true, "", false, NULL, 2);
    assert(starter_runtime_aquarium_caption(aquarium_ai_generation, &sequence, &segment, subtitle) && !subtitle[0]);
    assert(starter_runtime_aquarium_ai_stop(aquarium_ai_generation + 1) == ESP_OK);
    end_aquarium_ai(&queued_ai);
    assert(session_state() == STARTER_RUNTIME_AI_ACTIVE);
    assert(starter_runtime_aquarium_ai_stop(aquarium_ai_generation) == ESP_OK);
    end_aquarium_ai(&queued_ai);
    assert(session_state() == STARTER_RUNTIME_WAITING && s_aqua_open && !h5_allowed);
    sequence = 0;
    assert(!starter_runtime_aquarium_caption(aquarium_ai_generation, &sequence, &segment, subtitle));
    assert(starter_runtime_aquarium_ai_start() == ESP_OK);
    begin_aquarium_ai(&queued_ai);
    assert(ai_requested == 2 && starter_runtime_aquarium_ai_owner() != aquarium_ai_generation);
    finish_session(ESP_ERR_TIMEOUT);
    assert(starter_runtime_aquarium_ai_feedback() == STARTER_AQUARIUM_AI_FAILED && s_aqua_open);
    seen("aquarium click intents survive normal start, failures, stale stop, retry and session finish");

    fresh(true);
    incoming("standard-call", "remote-B", s_aqua_page, clock_ms);
    assert(ringing && session_incoming_pending());
    assert(s_aqua.phase == AQUARIUM_HOME && !ui_approval() && !answered);
    accept_call();
    accept_call();
    assert(answered == 1 && session_state() == XIAOTAI_STATE_CALL_CONNECTING);
    seen("incoming aquarium context uses one ordinary accept without a separate invitation");

    fresh(true);
    request(true);
    incoming("room-out","remote-B",1,100);
    assert(!ringing && rejected==0 && !ui_approval());
    incoming("room-other","remote-B",1,100);
    assert(!ringing && rejected==1 && !ui_approval());
    seen("active outgoing request: same room is deduplicated, different room is busy");

    fresh(true);
    request(true);
    clock_ms=30099;
    s_aqua_contact_verified=clock_ms; /* simulate successful contact refresh */
    aqua_tick(clock_ms);
    assert(s_aqua.phase==AQUARIUM_REQUESTING && !ui_approval());
    clock_ms++;
    aqua_tick(clock_ms);
    assert(s_aqua.phase==AQUARIUM_HOME && session_state()==XIAOTAI_STATE_WAITING);
    assert(cancelled==1 && !strcmp(last_body,"{\"room_id\":\"room-out\"}"));
    assert(!s_call_cleanup_room[0] && aqua_room_seen("room-out"));
    seen("bound request: 30 s timeout cancels and retires exact room");

    fresh(true);
    request(false);
    clock_ms=15101;
    aqua_tick(clock_ms);
    assert(s_aqua.phase==AQUARIUM_HOME && !cancelled && !ui_approval());
    seen("15 s without a verified contact refresh ends unbound request early");

    fresh(true);
    unsigned outgoing=request(false);
    aquarium_return(&s_aqua);
    assert(!cancelled && !hungup && !s_call_room_id[0] && !s_call_cleanup_room[0]);
    s_page=PAGE_AI_CHAT; render_page(); begin_ai_session(0, false);
    assert(ai_requested==1 && session_state()==XIAOTAI_STATE_AI_CONNECTING && session_generation()!=outgoing);
    dial_reply("room-out",outgoing);
    assert(!s_call_room_id[0] && !s_call_cleanup_room[0] && !ui_approval());
    assert(cancelled==1 && !strcmp(last_body,"{\"room_id\":\"room-out\"}"));
    incoming("room-out","remote-B",2,clock_ms);
    assert(!ringing && s_aqua.phase==AQUARIUM_HOME && !ui_approval());
    assert(session_state()==XIAOTAI_STATE_AI_CONNECTING);
    assert(session_generation()!=outgoing && ai_requested==1);
    seen("late successful dial cancels only its returned room; AI generation and owner are retained");

    fresh(true);
    outgoing=request(false);
    aquarium_return(&s_aqua);
    dial_contact(0,false);
    unsigned replacement=session_generation();
    dial_reply("room-current",replacement);
    dial_reply("room-current",outgoing);
    assert(!cancelled && !strcmp(s_call_room_id,"room-current"));
    dial_reply("room\"invalid",outgoing);
    assert(!cancelled);
    dial_reply("room-old",outgoing);
    assert(cancelled==1 && !strcmp(last_body,"{\"room_id\":\"room-old\"}"));
    assert(session_generation()==replacement && !strcmp(s_call_room_id,"room-current"));
    seen("late cleanup ignores the new current room and malformed room, cancels the old room alone");

    fresh(true);
    outgoing=request(false);
    aquarium_return(&s_aqua);
    handle_main_key(false);
    assert(ai_requested==1 && s_aqua_page==2 && !s_aqua_open);
    incoming("room-queued","remote-B",1,clock_ms);
    assert(!ringing && !ui_approval() && s_page==PAGE_AI_CHAT);
    incoming("room-ordinary","remote-B",s_aqua_page,clock_ms);
    assert(ringing && !ui_approval() && !answered);
    assert(session_state()==XIAOTAI_STATE_AI_CONNECTING);
    seen("physical key exits aquarium before AI; queued tank offer drops, a new normal call remains eligible");

    fresh(true);
    handle_main_key(false);
    render_page(); /* Simulate a stale aquarium repaint before UI sees the AI session. */
    incoming("room-during-repaint","remote-B",s_aqua_page,clock_ms);
    assert(ringing && !ui_approval() && !s_aqua_open);
    seen("stale repaint after AI cannot reopen aquarium; new call remains ordinary");

    fresh(true);
    assert(starter_runtime_ai_start_from_wake(37)==ESP_OK && queued_ai.generation==37);
    begin_ai_session(queued_ai.generation, false);
    assert(captured_wake==37 && ai_requested==1 && !s_aqua_open && s_aqua_page==2);
    assert(!ui_approval() && s_page==PAGE_AI_CHAT);
    seen("wake event carries acoustic preroll token and leaves the aquarium");

    fresh(true);
    muted=true;
    begin_ai_session(0, false);
    assert(!ai_requested && s_aqua_page==1 && s_aqua_open);
    seen("rejected muted AI start leaves current aquarium open");

    fresh(true);
    incoming("room-shown","remote-B",1,clock_ms);
    assert(ringing && !ui_approval());
    starter_runtime_aquarium_foreground(false);
    s_page=PAGE_AI_CHAT;
    render_page();
    decision(true,1);
    assert(ringing && !answered && !rejected);
    accept_call();
    assert(answered==1 && !session_incoming_pending());
    seen("navigation never exposes a second aquarium approval for an ordinary incoming call");

    fresh(true);
    incoming("room-cleared","remote-B",1,clock_ms);
    const unsigned first_offer=1;
    signal("{\"type\":\"call_cancel\",\"channel\":\"device\",\"payload\":{\"room_id\":\"room-cleared\"}}",1,clock_ms);
    assert(!session_incoming_pending() && !ringing && session_state()==XIAOTAI_STATE_WAITING);
    aqua_tick(clock_ms);
    assert(s_aqua_view.phase==AQUARIUM_HOME && !ui_approval());
    decision(false,first_offer);
    decision(true,first_offer);
    assert(!rejected && !answered && !cancelled && !hungup);
    s_page=PAGE_AI_CHAT; render_page();
    incoming("room-new-ordinary","remote-B",s_aqua_page,clock_ms);
    assert(ringing && session_incoming_pending());
    decision(false,first_offer);
    decision(true,first_offer);
    assert(!rejected && !answered && !cancelled && !hungup && ringing);
    assert(!strcmp(s_call_room_id,"room-new-ordinary"));
    seen("idle after peer cancel: stale approve/reject cannot touch a subsequent ordinary incoming call");


    fresh(true);
    outgoing=request(true);
    aquarium_return(&s_aqua);
    incoming("room-other","remote-B",1,clock_ms);
    assert(ringing && !ui_approval());
    reject_or_hangup_call(true);
    aqua_tick(clock_ms);
    incoming("room-out","remote-B",1,clock_ms);
    assert(!ui_approval() && !ringing);
    seen("retired outgoing room stays suppressed after new offer replaces aquarium state");

    fresh(true);
    clock_ms=30100;
    incoming("room-stale","remote-B",1,100);
    assert(!ringing && !ui_approval());
    signal("{\"type\":\"call_cancel\",\"channel\":\"device\",\"payload\":{\"room_id\":\"room-ended\"}}",1,clock_ms);
    incoming("room-ended","remote-B",1,clock_ms);
    assert(!ringing && !ui_approval());
    wall_ms=1760000000123ULL;
    signal("{\"type\":\"call_incoming\",\"channel\":\"device\",\"ts\":\"2025-10-09T08:52:50.123Z\","
           "\"payload\":{\"room_id\":\"room-ts\",\"caller_id\":\"remote-B\",\"call_type\":\"audio\"}}",1,clock_ms);
    assert(!ringing && !ui_approval() && aqua_room_seen("room-ts"));
    seen("30 s local queue age, terminal-before-incoming and old trusted timestamp guard");

    fresh(false);
    begin_ai_session(0, false);
    incoming("ordinary-room","remote-B",0,100);
    assert(ringing && !ui_approval() && !answered && session_state()==XIAOTAI_STATE_AI_CONNECTING);
    accept_call();
    assert(answered==1 && strstr(last_body,"ordinary-room") && strstr(last_body,"remote-B"));
    assert(session_state()==XIAOTAI_STATE_CALL_CONNECTING);
    fresh(true);
    incoming("ordinary-room","remote-B",1,100);
    assert(ringing && !ui_approval() && s_aqua.phase==AQUARIUM_HOME && !answered);
    accept_call();
    assert(answered==1 && session_state()==XIAOTAI_STATE_CALL_CONNECTING);
    unsigned call_generation=session_generation();
    assert(xiaotai_runtime_connected(&s_session,call_generation));
    assert(xiaotai_runtime_media_started(&s_session,call_generation));
    s_connection_generation=call_generation;
    assert(!aqua_action(&(runtime_event_t){.command=STARTER_AQUARIUM_OPEN,.generation=call_generation+1}));
    assert(aqua_action(&(runtime_event_t){.command=STARTER_AQUARIUM_OPEN,.generation=call_generation}));
    s_aqua_contact_verified=clock_ms;
    aqua_tick(clock_ms);
    aquarium_view_t ordinary_view;
    aquarium_view(&s_aqua,&ordinary_view);
    assert(ordinary_view.fish_count==2 && ordinary_view.visiting);
    assert(!strcmp(ordinary_view.fish[1].id,"visitor-fish"));
    assert(answered==1 && session_state()==XIAOTAI_STATE_CALL_ACTIVE && !hungup);
    clock_ms+=16000;
    aqua_tick(clock_ms);
    aquarium_view(&s_aqua,&ordinary_view);
    assert(ordinary_view.fish_count==2 && session_state()==XIAOTAI_STATE_CALL_ACTIVE && !hungup);
    seen("ordinary audio keeps two fish without waiting for AQV1 or a contact refresh");

    fresh(true);
    request(true);
    aquarium_return(&s_aqua);
    aquarium_t remote;
    aquarium_scene_t remote_scene;
    aquarium_default_scene(&remote_scene,"fish-B",2);
    packet_t from_host={0},from_guest={0};
    const aquarium_port_t remote_port={.call=reverse_dial,.send=capture_packet,.ctx=&from_guest};
    aquarium_init(&remote,&remote_scene,&remote_port);
    assert(aquarium_request(&remote,"local-A","request-B",true));
    assert(aquarium_bind_visit(&remote,"local-A","request-B","room-reverse"));
    incoming(remote.visit,"remote-B",s_aqua_page,clock_ms);
    assert(ringing && !ui_approval() && !remote.host);
    unsigned previous_gen=session_generation();
    accept_call();
    unsigned host_gen=session_generation();
    assert(xiaotai_runtime_connected(&s_session,host_gen));
    assert(xiaotai_runtime_media_started(&s_session,host_gen));
    s_connection_generation=host_gen;
    assert(aqua_action(&(runtime_event_t){.command=STARTER_AQUARIUM_OPEN}));
    assert(host_gen!=previous_gen);
    s_aqua.port.send=capture_packet;
    s_aqua.port.ctx=&from_host;
    aquarium_connected(&s_aqua,host_gen);
    aquarium_connected(&remote,7);
    assert(from_guest.length && !from_host.length);
    assert(!aquarium_receive(&s_aqua,previous_gen,"remote-B",from_guest.data,from_guest.length));
    assert(!aquarium_receive(&s_aqua,host_gen,"wrong-address",from_guest.data,from_guest.length));
    assert(aquarium_receive(&s_aqua,host_gen,"remote-B",from_guest.data,from_guest.length));
    assert(aquarium_receive(&remote,7,"local-A",from_host.data,from_host.length));
    aquarium_view_t host_view,guest_view;
    aquarium_view(&s_aqua,&host_view); aquarium_view(&remote,&guest_view);
    assert(host_view.visiting && !host_view.remote_motion && guest_view.visiting && guest_view.remote_motion);
    assert(host_view.fish_count==2 && guest_view.fish_count==2);
    assert(!strcmp(host_view.fish[1].id,remote.local.fish.id));
    assert(!strcmp(guest_view.fish[0].id,s_aqua.local.fish.id));
    seen("paired reverse request: B dials and sends HELLO; A accepts and sends SNAPSHOT; wrong peer or connection generation drops");

    fresh(true);
    request(true);
    finish_call_session(0,"remote terminal");
    service_call_cleanup();
    assert(hungup==1 && !strcmp(s_call_cleanup_room,"room-out"));
    incoming("room-reverse","remote-B",1,100);
    assert(!ringing && rejected==1 && strstr(last_body,"busy"));
    assert(aqua_room_seen("room-reverse"));
    assert(http_reply); http_reply("{\"code\":200}",http_ticket);
    service_call_cleanup();
    assert(!s_call_cleanup_room[0]);
    incoming("room-reverse","remote-B",1,100);
    assert(!ringing && !ui_approval());
    incoming("room-new","remote-B",1,100);
    assert(ringing && !ui_approval());
    seen("tracked cleanup rejects device room busy and retires it; confirmation permits a new room");

    fresh(true);
    unsigned retry_gen=request(false);
    char busy_body[]="{\"code\":40202,\"data\":{\"room_id\":\"room-blocking\"}}";
    runtime_event_t busy={
        .text=busy_body,.length=strlen(busy_body),.request_tag=retry_gen,.command=CALL_HTTP_DEVICE_DIAL,
    };
    handle_call_http(&busy);
    assert(s_aqua.phase==AQUARIUM_HOME && !strcmp(s_call_cleanup_room,"room-blocking"));
    service_call_cleanup();
    void *first_ticket=http_ticket;
    http_reply("{\"code\":500}",first_ticket);
    service_call_cleanup();
    clock_ms+=1999;
    service_call_cleanup();
    assert(hungup==1);
    ++clock_ms;
    service_call_cleanup();
    assert(hungup==2 && http_ticket!=first_ticket);
    http_reply("{\"code\":200}",first_ticket);
    service_call_cleanup();
    assert(s_call_cleanup_room[0]);
    http_reply("{\"code\":40400}",http_ticket);
    service_call_cleanup();
    assert(!s_call_cleanup_room[0]);
    seen("HTTP 40202 tracks old room; cleanup retries in 2 s after failure and ignores stale reply tickets");

    fresh(true);
    incoming("no-self-contact","local-A",1,100);
    assert(ringing && !ui_approval());
    reject_or_hangup_call(true);
    s_product_snapshot.contacts[1]=(starter_product_contact_t){.id="local-A"};
    s_product_snapshot.contact_count=2;
    incoming("self-room","local-A",1,100);
    assert(ringing && !ui_approval() && !strcmp(s_call_peer_id,"local-A"));
    seen("contact identity does not create a separate incoming approval");
}
