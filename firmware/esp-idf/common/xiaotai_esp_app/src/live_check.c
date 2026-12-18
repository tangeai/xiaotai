// SPDX-License-Identifier: MIT
/* The live check: the device goes online with the service for real, once,
 * during the boot check (live_check.h). Only a device that stores its own
 * environment (the base an earlier firmware's "ep-set" kept in service_env /
 * ep_base) takes part: the built-in address is never logged in to, so a
 * device without a stored environment stays off the service. The stored
 * values are read, never written.
 *
 *   1. the clock from the time servers (the signed login needs the date);
 *   2. the service list from <stored base>/services;
 *   3. the signed login with the stored identity (net/api) for the MQTT token;
 *   4. presence over MQTT (net/signaling): "sn_<device id>", user the device
 *      id, password the token; online, then a heartbeat every
 *      LIVE_HEARTBEAT_MS for LIVE_ONLINE_MS;
 *   5. one break: the network engine leaves the network, the client must go
 *      offline, the engine joins again and the client must come back online
 *      by itself and send another heartbeat;
 *   6. the contact list, read only, into a book (core/cloud): its size;
 *   7. resident: the device stays online (a heartbeat every 30 s), and in the
 *      TiRTC build the AI talks on demand (live_ai.c: AT+AI, the main key,
 *      the screen's button). The network check then leaves the link up.
 * Nothing is printed of the addresses, the identity or the token. */
#include "live_check.h"

#include "live_ai.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/api.h"
#include "xiaotai/cloud.h"
#include "xiaotai/contacts.h"
#include "xiaotai/discovery.h"
#include "xiaotai/framework.h"
#include "xiaotai/json.h"
#include "xiaotai/identity.h"
#include "xiaotai/net.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"
#include "xiaotai/presence.h"

#define ENV_SPACE "service_env"
#define ENV_KEY "ep_base"
#define KV_TIMEOUT_MS 2000U
#define CLOCK_TIMEOUT_MS 15000U
#define DISCOVERY_TIMEOUT_MS 10000U
#define CONNECT_TIMEOUT_MS 20000U
#define LIVE_ONLINE_MS 65000U
#define LIVE_HEARTBEAT_MS 15000U
#define REJOIN_TIMEOUT_MS 30000U
#define OFFLINE_HOLD_MS 2000U
#define POLL_MS 100U
#define API_BODY_BYTES 16384U
#define CONTACTS_CAPACITY 64U
#define CONTACT_TOKENS 1024U
#define TOPIC_BYTES 96U

static const char *const TIME_SERVERS[] = {"ntp.aliyun.com", "pool.ntp.org"};

typedef struct {
    xiaotai_discovery_t document;
    char body[XIAOTAI_DISCOVERY_DOCUMENT_MAX];
    char api_body[API_BODY_BYTES];
    char token[XIAOTAI_API_TOKEN_MAX];
    xiaotai_identity_t identity;
    char client_id[XIAOTAI_IDENTITY_DEVICE_ID_MAX + 4U];
    char status_topic[TOPIC_BYTES], signal_topic[TOPIC_BYTES], frame_topic[TOPIC_BYTES], reply_topic[TOPIC_BYTES];
    xiaotai_contact_t contacts[CONTACTS_CAPACITY];
    xiaotai_json_token_t tokens[CONTACT_TOKENS];
} live_work_t;

#define RESIDENT_HEARTBEAT_MS 30000U

/* What the resident device keeps after the check. */
static struct {
    atomic_bool resident;
    xiaotai_presence_t *presence;
    live_work_t *work;
    xiaotai_api_t api;
    atomic_uint heartbeats, refused;
    size_t contacts;                 /* entries of work->contacts */
    atomic_uint frames, signals, wx_ignored;
} s_live;

static void keep_online(void *arg);

static uint32_t ms_since(int64_t since_us) { return (uint32_t)((xiaotai_time_us() - since_us) / 1000); }

/* Waits until the presence is (or is no longer) connected. */
static int wait_presence(xiaotai_presence_t *presence, bool connected, uint32_t timeout_ms)
{
    const int64_t began = xiaotai_time_us();
    for (;;) {
        xiaotai_presence_stats_t stats;
        xiaotai_presence_stats(presence, &stats);
        if (stats.connected == connected) return (int)ms_since(began);
        if (ms_since(began) >= timeout_ms) return -1;
        xiaotai_delay_ms(POLL_MS);
    }
}

static int wait_net(bool up, uint32_t timeout_ms)
{
    const int64_t began = xiaotai_time_us();
    for (;;) {
        xiaotai_net_status_t status;
        xiaotai_net_status(&status);
        const bool is_up = status.state == XIAOTAI_NET_UP && status.ipv4;
        const bool is_held = status.state == XIAOTAI_NET_HELD && !status.control_pending;
        if (up ? is_up : is_held) return (int)ms_since(began);
        if (ms_since(began) >= timeout_ms) return -1;
        xiaotai_delay_ms(POLL_MS);
    }
}

static void print_presence(const char *when, xiaotai_presence_t *presence)
{
    xiaotai_presence_stats_t s;
    xiaotai_presence_stats(presence, &s);
    printf("live presence %s: connected %d, online %" PRIu32 " offline %" PRIu32 ", heartbeats %" PRIu32
           " skipped %" PRIu32 ", signals %" PRIu32 " rejected %" PRIu32 ", frames %" PRIu32 " rejected %" PRIu32
           ", publish failures %" PRIu32 ", subscribe failures %" PRIu32 ", errors %" PRIu32 ", events dropped %" PRIu32
           "\n",
           when, s.connected ? 1 : 0, s.online, s.offline, s.heartbeats, s.heartbeats_skipped, s.signals,
           s.signals_rejected, s.frames, s.frames_rejected, s.publish_failures, s.subscribe_failures, s.errors,
           s.events_dropped);
}

static void print_api(const char *what, xiaotai_err_t err, const xiaotai_api_result_t *r)
{
    printf("live %s: 0x%x, transport 0x%x, HTTP %d, code %s%" PRId64 ", %u body bytes, %" PRIu32 " ms\n", what,
           (unsigned)err, (unsigned)r->transport, r->status, r->has_code ? "" : "none ",
           r->has_code ? r->code : (int64_t)0, (unsigned)r->body_bytes, r->elapsed_ms);
}

/* Online for LIVE_ONLINE_MS with a heartbeat every LIVE_HEARTBEAT_MS; the
 * connection must not drop. Returns the failed steps. */
static unsigned hold_online(xiaotai_presence_t *presence)
{
    xiaotai_presence_stats_t before, after;
    xiaotai_presence_stats(presence, &before);
    const int64_t began = xiaotai_time_us();
    unsigned asked = 0, refused = 0;
    while (ms_since(began) < LIVE_ONLINE_MS) {
        xiaotai_delay_ms(LIVE_HEARTBEAT_MS);
        const xiaotai_err_t err = xiaotai_presence_heartbeat(presence);
        ++asked;
        if (err != XIAOTAI_OK) ++refused;
        xiaotai_delay_ms(500);
        xiaotai_presence_stats_t now;
        xiaotai_presence_stats(presence, &now);
        printf("live heartbeat %u at %" PRIu32 " s: 0x%x, connected %d, accepted %" PRIu32 "\n", asked,
               ms_since(began) / 1000U, (unsigned)err, now.connected ? 1 : 0, now.heartbeats - before.heartbeats);
    }
    xiaotai_presence_stats(presence, &after);
    const uint32_t held_s = ms_since(began) / 1000U;
    const uint32_t accepted = after.heartbeats - before.heartbeats;
    printf("live online: held %" PRIu32 " s, heartbeats %u asked %" PRIu32 " accepted, drops %" PRIu32 "\n", held_s,
           asked, accepted, after.offline - before.offline);
    unsigned failures = 0;
    if (refused || accepted != asked || after.offline != before.offline || !after.connected) ++failures;
    return failures;
}

/* One break of the link, the orderly way: the client leaves the broker
 * first (no torn connection, no transport errors), then the network engine
 * leaves the network; it joins again and the client connects again and sends
 * a heartbeat. */
static unsigned break_and_rejoin(xiaotai_presence_t *presence)
{
    xiaotai_presence_stats_t before, after;
    xiaotai_presence_stats(presence, &before);
    const int64_t began = xiaotai_time_us();
    const xiaotai_err_t quiet = xiaotai_presence_stop(presence);
    const int offline_ms = wait_presence(presence, false, REJOIN_TIMEOUT_MS);
    const xiaotai_err_t left = xiaotai_net_disconnect();
    const int held_ms = left == XIAOTAI_OK ? wait_net(false, REJOIN_TIMEOUT_MS) : -1;
    printf("live break: mqtt stop 0x%x, offline in %d ms; net disconnect 0x%x, held in %d ms\n", (unsigned)quiet,
           offline_ms, (unsigned)left, held_ms);
    /* HELD confirms the local request, not that the access point has seen
     * the old station leave. Exercise a real outage, not a same-tick retry. */
    if (held_ms >= 0) xiaotai_delay_ms(OFFLINE_HOLD_MS);
    const int64_t rejoining = xiaotai_time_us();
    const xiaotai_err_t retried = xiaotai_net_retry();
    const int up_ms = retried == XIAOTAI_OK ? wait_net(true, REJOIN_TIMEOUT_MS) : -1;
    const xiaotai_err_t restarted = up_ms >= 0 ? xiaotai_presence_start(presence) : XIAOTAI_ERR_INVALID_STATE;
    const int online_ms = restarted == XIAOTAI_OK ? wait_presence(presence, true, CONNECT_TIMEOUT_MS) : -1;
    const xiaotai_err_t beat = online_ms >= 0 ? xiaotai_presence_heartbeat(presence) : XIAOTAI_ERR_INVALID_STATE;
    xiaotai_delay_ms(1000);
    xiaotai_presence_stats(presence, &after);
    printf("live rejoin: mqtt start 0x%x; net retry 0x%x, up in %d ms, presence wait %d ms, elapsed %u ms after the retry (%u ms after "
           "the break), heartbeat 0x%x, online %" PRIu32 " -> %" PRIu32 ", offline %" PRIu32 " -> %" PRIu32 "\n",
           (unsigned)restarted, (unsigned)retried, up_ms, online_ms, (unsigned)ms_since(rejoining), (unsigned)ms_since(began), (unsigned)beat,
           before.online, after.online, before.offline, after.offline);
    unsigned failures = 0;
    if (quiet != XIAOTAI_OK || left != XIAOTAI_OK || held_ms < 0 || offline_ms < 0) ++failures;
    if (retried != XIAOTAI_OK || up_ms < 0 || restarted != XIAOTAI_OK || online_ms < 0 || beat != XIAOTAI_OK)
        ++failures;
    if (after.online != before.online + 1U || after.offline != before.offline + 1U ||
        after.heartbeats != before.heartbeats + 1U)
        ++failures;
    return failures;
}

static unsigned contacts_read(live_work_t *w, const xiaotai_api_t *api, const char *call)
{
    if (!call) {
        printf("live contacts: no call service in the list\n");
        return 1;
    }
    xiaotai_contacts_t book;
    if (xiaotai_contacts_init(&book, w->contacts, CONTACTS_CAPACITY) != XIAOTAI_OK) return 1;
    const xiaotai_cloud_t cloud = {.api = *api, .device_base = xiaotai_discovery_find(&w->document, "device"),
                                   .call_base = call};
    xiaotai_api_result_t result = {0};
    const xiaotai_err_t err = xiaotai_cloud_contacts(&cloud, w->token, &book, w->tokens, CONTACT_TOKENS, &result);
    print_api("contacts (read only)", err, &result);
    s_live.contacts = book.count;
    printf("live contacts: %u in the book (by source %u and %u), skipped %u, dropped %u\n", (unsigned)book.count,
           (unsigned)book.totals[0], (unsigned)book.totals[1], (unsigned)book.skipped, (unsigned)book.dropped);
    return err == XIAOTAI_OK ? 0U : 1U;
}

/* Discovery, login and presence with the stored base. */
static unsigned go_online(live_work_t *w, const char *url, const char *fingerprint)
{
    static const char *const required[] = {"device", "mqtt"};
    xiaotai_discovery_result_t fetched = {0};
    xiaotai_err_t err = xiaotai_discovery_fetch(url, DISCOVERY_TIMEOUT_MS, required, 2, w->body, sizeof w->body,
                                                &w->document, &fetched);
    printf("live discovery: 0x%x, transport 0x%x, HTTP %d, %u body bytes, %" PRIu32 " ms, %u services, device %s, "
           "mqtt %s, call %s\n",
           (unsigned)err, (unsigned)fetched.transport, fetched.status, (unsigned)fetched.body_bytes,
           fetched.elapsed_ms, (unsigned)w->document.count,
           xiaotai_discovery_find(&w->document, "device") ? "present" : "missing",
           xiaotai_discovery_find(&w->document, "mqtt") ? "present" : "missing",
           xiaotai_discovery_find(&w->document, "call") ? "present" : "missing");
    if (err != XIAOTAI_OK) return 1;

    err = xiaotai_identity_get(&w->identity);
    printf("live identity: 0x%x (stored credentials, read only)\n", (unsigned)err);
    if (err != XIAOTAI_OK) return 1;
    const xiaotai_api_t api = {.transport = xiaotai_api_http_transport, .body = w->api_body,
                               .capacity = sizeof w->api_body};
    const xiaotai_api_auth_t auth = {
        .device_id = w->identity.device_id, .device_key = w->identity.device_key, .fingerprint = fingerprint,
        .unix_s = (uint64_t)(xiaotai_clock_unix_ms() / 1000), .nonce_high = xiaotai_random(),
        .nonce_low = xiaotai_random(),
    };
    xiaotai_api_result_t result = {0};
    err = xiaotai_api_login(&api, xiaotai_discovery_find(&w->document, "device"), &auth, w->token, sizeof w->token,
                            &result);
    print_api("login", err, &result);
    if (err == XIAOTAI_ERR_NOT_FOUND) printf("live login: the service says this device is not bound\n");
    if (err != XIAOTAI_OK) return 1;
    printf("live login: token of %u characters\n", (unsigned)strlen(w->token));

    const char *device = w->identity.device_id;
    snprintf(w->client_id, sizeof w->client_id, "sn_%s", device);
    snprintf(w->status_topic, sizeof w->status_topic, "device/%s/up", w->client_id);
    /* Whole messages of the command topic reach the core as frames (the call
     * signals among them); the notify topic is only classified. */
    snprintf(w->frame_topic, sizeof w->frame_topic, "device/%s/cmd", w->client_id);
    snprintf(w->signal_topic, sizeof w->signal_topic, "device/%s/notify", w->client_id);
    snprintf(w->reply_topic, sizeof w->reply_topic, "device/%s/ack", w->client_id);
    const xiaotai_presence_config_t config = {
        .uri = xiaotai_discovery_find(&w->document, "mqtt"), .client_id = w->client_id, .username = device,
        .password = w->token, .keepalive_s = 60, .reconnect_ms = 3000, .status_topic = w->status_topic,
        .signal_topic = w->signal_topic, .frame_topic = w->frame_topic, .reply_topic = w->reply_topic,
    };
    xiaotai_presence_t *presence = NULL;
    err = xiaotai_presence_create(&config, &presence);
    if (err == XIAOTAI_OK) err = xiaotai_presence_start(presence);
    const int online_ms = err == XIAOTAI_OK ? wait_presence(presence, true, CONNECT_TIMEOUT_MS) : -1;
    printf("live mqtt: start 0x%x, online in %d ms\n", (unsigned)err, online_ms);
    unsigned failures = 0;
    if (online_ms < 0) {
        ++failures;
    } else {
        xiaotai_delay_ms(1000);
        print_presence("after connect", presence);
        failures += hold_online(presence);
        failures += break_and_rejoin(presence);
        failures += contacts_read(w, &api, xiaotai_discovery_find(&w->document, "call"));
    }
    if (presence && online_ms >= 0 && failures == 0) {
        /* Resident: the device stays online; the AI talks on demand. */
        s_live.api = api;
        const live_ai_input_t ai = {
            .api = &s_live.api, .ai_base = xiaotai_discovery_find(&w->document, "ai"),
            .call_base = xiaotai_discovery_find(&w->document, "call"),
            .tirtc_endpoint = xiaotai_discovery_find(&w->document, "tirtc"), .bearer = w->token,
            .device_id = w->identity.device_id, .device_secret = w->identity.device_key,
            .client_id = w->identity.client_id,
        };
        s_live.presence = presence;
        s_live.work = w;
        const xiaotai_err_t served = live_ai_serve(&ai);
        xiaotai_task_t task;
        const xiaotai_task_config_t keeper = {.name = "live_keep", .entry = keep_online, .stack_bytes = 3072,
                                              .stack = XIAOTAI_MEM_INTERNAL, .priority = 4, .core = XIAOTAI_CORE_ANY};
        const xiaotai_err_t kept = xiaotai_task_create(&keeper, &task);
        atomic_store(&s_live.resident, kept == XIAOTAI_OK);
        printf("live resident: %s, heartbeat every %u s, AI on demand 0x%x\n",
               kept == XIAOTAI_OK ? "online and staying" : "could not stay", RESIDENT_HEARTBEAT_MS / 1000U,
               (unsigned)served);
        if (kept == XIAOTAI_OK) return failures;
    }
    if (presence) {
        print_presence("before stop", presence);
        const xiaotai_err_t stopped = xiaotai_presence_stop(presence);
        const xiaotai_err_t destroyed = xiaotai_presence_destroy(presence);
        printf("live mqtt: stop 0x%x, destroy 0x%x\n", (unsigned)stopped, (unsigned)destroyed);
        if (stopped != XIAOTAI_OK || destroyed != XIAOTAI_OK) ++failures;
    }
    return failures;
}

/* The resident heartbeat: one record every RESIDENT_HEARTBEAT_MS while
 * online (the client keeps the connection and reconnects by itself). */
static void keep_online(void *arg)
{
    (void)arg;
    for (;;) {
        xiaotai_delay_ms(RESIDENT_HEARTBEAT_MS);
        xiaotai_presence_stats_t st;
        xiaotai_presence_stats(s_live.presence, &st);
        if (!st.connected) continue;
        if (xiaotai_presence_heartbeat(s_live.presence) == XIAOTAI_OK) atomic_fetch_add(&s_live.heartbeats, 1U);
        else atomic_fetch_add(&s_live.refused, 1U);
    }
}

unsigned live_check(const char *fingerprint)
{
    char base[XIAOTAI_ENDPOINT_BASE_MAX + 1U] = {0};
    const xiaotai_err_t read = xiaotai_kv_get_str(ENV_SPACE, ENV_KEY, base, sizeof base, KV_TIMEOUT_MS);
    if (read == XIAOTAI_ERR_NOT_FOUND || (read == XIAOTAI_OK && !base[0])) {
        printf("live check: off, no stored environment (the built-in service is not logged in to)\n");
        return 0;
    }
    char url[XIAOTAI_ENDPOINT_URL_MAX];
    bool overridden = false;
    const xiaotai_err_t made = read == XIAOTAI_OK ? xiaotai_discovery_url(base, NULL, url, sizeof url, &overridden)
                                                  : read;
    const size_t length = strlen(base);
    const bool pre = length >= 4 && !strcmp(base + length - 4, "/pre");
    printf("live check: stored environment read 0x%x, %s, url 0x%x\n", (unsigned)read,
           pre ? "the pre-release one" : "not the pre-release one", (unsigned)made);
    if (made != XIAOTAI_OK || !overridden || !fingerprint) return 1;

    static const xiaotai_clock_config_t CLOCK = {.servers = TIME_SERVERS, .server_count = 2, .timezone = "CST-8",
                                                 .probe = true};
    const xiaotai_err_t clock_init = xiaotai_clock_init(&CLOCK);
    const int64_t syncing = xiaotai_time_us();
    const xiaotai_err_t synced = xiaotai_clock_sync(CLOCK_TIMEOUT_MS);
    printf("live clock: init 0x%x, sync 0x%x in %" PRIu32 " ms\n", (unsigned)clock_init, (unsigned)synced,
           ms_since(syncing));
    if (synced != XIAOTAI_OK) return 1;

    live_work_t *work = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *work);
    if (!work) {
        printf("live check: no memory\n");
        return 1;
    }
    const unsigned failures = go_online(work, url, fingerprint);
    if (atomic_load(&s_live.resident)) return failures; /* the resident service keeps the work */
    xiaotai_identity_wipe(&work->identity, sizeof work->identity);
    xiaotai_identity_wipe(work->token, sizeof work->token);
    xiaotai_identity_wipe(work->api_body, sizeof work->api_body);
    xiaotai_mem_free(work);
    return failures;
}

bool live_resident(void) { return atomic_load(&s_live.resident); }

void live_status(live_status_t *out)
{
    *out = (live_status_t){.resident = atomic_load(&s_live.resident)};
    if (!out->resident) return;
    xiaotai_presence_stats_t st;
    xiaotai_presence_stats(s_live.presence, &st);
    out->online = st.connected;
    out->online_changes = st.online;
    out->offline_changes = st.offline;
    out->heartbeats = st.heartbeats;
    out->errors = st.errors;
}

bool live_contact_is_device(const char *id)
{
    if (!atomic_load(&s_live.resident) || !id || !id[0]) return false;
    for (size_t i = 0; i < s_live.contacts; ++i) {
        const xiaotai_contact_t *c = &s_live.work->contacts[i];
        if (c->source == XIAOTAI_CONTACT_DEVICE && !strcmp(c->id, id)) return true;
    }
    return false;
}

/* [owner] A whole message of the command topic: the call signals go to the
 * call service; anything of the WeChat channel is dropped here, unread. */
static void on_frame(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    atomic_fetch_add(&s_live.frames, 1U);
    if (!event->data || !event->size) return;
    xiaotai_json_token_t tokens[64];
    xiaotai_json_doc_t doc;
    size_t count = 0;
    if (xiaotai_json_parse(event->data, event->size, tokens, 64, &count, &doc) != XIAOTAI_OK ||
        doc.tokens[0].type != XIAOTAI_JSON_OBJECT)
        return;
    char type[32] = "", channel[16] = "", room[64] = "", caller[XIAOTAI_IDENTITY_DEVICE_ID_MAX + 1U] = "";
    (void)xiaotai_json_string(&doc, xiaotai_json_get(&doc, 0, "type"), type, sizeof type, NULL);
    (void)xiaotai_json_string(&doc, xiaotai_json_get(&doc, 0, "channel"), channel, sizeof channel, NULL);
    const int payload = xiaotai_json_get(&doc, 0, "payload");
    if (!channel[0] && payload >= 0)
        (void)xiaotai_json_string(&doc, xiaotai_json_get(&doc, payload, "channel"), channel, sizeof channel, NULL);
    if (!strcmp(channel, "wx") || strstr(type, "wx") || strstr(type, "voip") || strstr(type, "wechat")) {
        atomic_fetch_add(&s_live.wx_ignored, 1U);
        printf("live signal: a WeChat message, ignored\n");
        return;
    }
    if (payload < 0) return;
    (void)xiaotai_json_string(&doc, xiaotai_json_get(&doc, payload, "room_id"), room, sizeof room, NULL);
    (void)xiaotai_json_string(&doc, xiaotai_json_get(&doc, payload, "caller_id"), caller, sizeof caller, NULL);
    if (!room[0]) return;
    atomic_fetch_add(&s_live.signals, 1U);
    printf("live signal: %s (room of %u characters%s)\n", type, (unsigned)strlen(room),
           caller[0] ? (live_contact_is_device(caller) ? ", a device contact calls" : ", a caller not in the book")
                     : "");
    live_call_signal(type, room, caller);
}

static xiaotai_err_t live_module_init(void)
{
    return xiaotai_event_subscribe(XIAOTAI_EVENT_PRESENCE_FRAME, on_frame, NULL);
}

const xiaotai_module_t *live_module(void)
{
    static const xiaotai_module_t module = {.name = "live", .init = live_module_init};
    return &module;
}

bool live_device_contact(unsigned index, char *name, size_t name_size, char *id, size_t id_size, bool *online)
{
    if (!atomic_load(&s_live.resident)) return false;
    unsigned seen = 0;
    for (size_t i = 0; i < s_live.contacts; ++i) {
        const xiaotai_contact_t *c = &s_live.work->contacts[i];
        if (c->source != XIAOTAI_CONTACT_DEVICE) continue; /* never a WeChat user */
        if (seen++ != index) continue;
        if (name) snprintf(name, name_size, "%s", c->name);
        if (id) snprintf(id, id_size, "%s", c->id);
        if (online) *online = c->online_known && c->online;
        return true;
    }
    return false;
}

bool live_contact_name(const char *id, char *name, size_t name_size)
{
    if (!atomic_load(&s_live.resident) || !id || !id[0]) return false;
    for (size_t i = 0; i < s_live.contacts; ++i) {
        const xiaotai_contact_t *c = &s_live.work->contacts[i];
        if (c->source == XIAOTAI_CONTACT_DEVICE && !strcmp(c->id, id)) {
            snprintf(name, name_size, "%s", c->name);
            return true;
        }
    }
    return false;
}

