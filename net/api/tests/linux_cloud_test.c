// SPDX-License-Identifier: MIT
/* ARM loopback test. All services and the broker are confined to loopback. */
#include "xiaotai/cloud_service.h"
#include "xiaotai/cloud_recognition.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/task_scope.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef xiaotai_cloud_service_session Session;
void cloud_packet_replay(Session *s, xiaotai_cloud_service_access_ref stale, bool inline_delivery);

static Session *login(const char *url)
{
    assert(!strncmp(url, "http://127.0.0.1:", 17));
    xiaotai_cloud_service_session_options opts = {
        .bind_budget_ms = 30000, .cleanup_margin_ms = 1000, .http_ms = 6000};
    assert(strlen(url) < sizeof opts.builtin_url);
    strcpy(opts.builtin_url, url);
    Session *s = NULL;
    assert(!xiaotai_cloud_service_session_create(&opts, &s));
    xiaotai_cloud_service_report_fields report = {.fingerprint = "02:00:00:00:00:01"};
    assert(!xiaotai_cloud_service_bind_report(s, &report, 6000));
    char code[16];
    xiaotai_cloud_service_expiry expiry;
    assert(!xiaotai_cloud_service_bind_code(s, code, sizeof code, &expiry) && !strcmp(code, "654321"));
    xiaotai_cloud_service_bind_reason reason;
    assert(!xiaotai_cloud_service_bind_open(s, 6000, &reason) && !reason);
    xiaotai_cloud_service_grant_ref grant;
    assert(!xiaotai_cloud_service_bind_receive(s, 6000, &grant, &reason) && !reason);
    xiaotai_cloud_service_login_fields login = {.fingerprint = "02:00:00:00:00:01"};
    assert(!xiaotai_cloud_service_bind_read_identity(s, grant, &login.identity));
    assert(!strcmp(login.identity.device_id, "test-device") && !strcmp(login.identity.device_key, "fixture-key"));
    xiaotai_cloud_service_delivery delivery;
    assert(!xiaotai_cloud_service_bind_confirm(s, grant, 6000, &delivery, &reason));
    assert(!reason && delivery == XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED);
    assert(xiaotai_cloud_service_bind_confirm(s, grant, 6000, &delivery, &reason) == XIAOTAI_ERR_INVALID_STATE);
    assert(delivery == XIAOTAI_CLOUD_SERVICE_NOT_SENT);
    int64_t deadline = xiaotai_time_us() + 6000000;
    xiaotai_err_t status;
    while ((status = xiaotai_cloud_service_bind_close(s)) == XIAOTAI_ERR_BUSY) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(5);
    }
    assert(status == XIAOTAI_OK);
    xiaotai_cloud_service_identity stale;
    assert(xiaotai_cloud_service_bind_read_identity(s, grant, &stale) == XIAOTAI_ERR_INVALID_STATE);
    assert(!stale.device_id[0] && !stale.device_key[0]);
    assert(!xiaotai_cloud_service_session_login(s, &login, 6000));
    xiaotai_cloud_service_identity_clear(&login.identity);
    assert(!xiaotai_cloud_service_online_start(s, 6000));
    return s;
}

static void profile(Session *s)
{
    const xiaotai_cloud_service_profile_scene scene = {.op = XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE,
                                                       .up_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
                                                       .down_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
                                                       .up_video = XIAOTAI_CLOUD_SERVICE_CODEC_H264,
                                                       .down_video = XIAOTAI_CLOUD_SERVICE_CODEC_H264};
    xiaotai_cloud_service_profile_fields p = {.version = "1.2.3",
                                              .chip = "fixture",
                                              .board = "mock",
                                              .family = "xiaotai",
                                              .build_number = 1000,
                                              .stream = scene,
                                              .voip = scene,
                                              .call = scene};
    assert(!xiaotai_cloud_service_profile(s, &p));
    p.build_number = 0;
    p.family[0] = 0;
    strcpy(p.chip, "测试");
    strcpy(p.board, "a\"b");
    strcpy(p.hw_rev, "R1");
    strcpy(p.version, "1.2.3-rc.92");
    assert(!xiaotai_cloud_service_profile(s, &p));
    strcpy(p.version, "1.2.3-dev");
    assert(!xiaotai_cloud_service_profile(s, &p));
    strcpy(p.version, "1.2.3-rc.01");
    assert(xiaotai_cloud_service_profile(s, &p) == XIAOTAI_ERR_INVALID_ARG);
    strcpy(p.version, "1.2.3");
    strcpy(p.chip, "\xED\xA0\x80");
    assert(xiaotai_cloud_service_profile(s, &p) == XIAOTAI_ERR_INVALID_ARG);
    memset(p.chip, 'q', sizeof p.chip);
    assert(xiaotai_cloud_service_profile(s, &p) == XIAOTAI_ERR_INVALID_SIZE);
}

static void contacts(Session *s)
{
    xiaotai_cloud_service_contact book[18];
    xiaotai_cloud_service_contact_stats stats;
    xiaotai_cloud_service_wechat_entry stale, current;
    assert(!xiaotai_cloud_service_contacts(s, book, 18, &stats));
    assert(stats.devices == 16 && stats.wechat == 1 && stats.count == 17 && !stats.skipped && !stats.dropped);
    assert(!strcmp(book[2].name, "Alias") && !strcmp(book[2].id, "d2") && book[2].online);
    assert(!xiaotai_cloud_service_wechat_contact_get(s, 0, &stale));
    assert(!xiaotai_cloud_service_contacts(s, book, 16, &stats));
    assert(stats.count == 16 && stats.dropped == 1 && stats.wechat == 1);
    assert(!xiaotai_cloud_service_wechat_contact_get(s, 0, &current));
    assert(!strcmp(current.name, "WeChat"));
    assert(xiaotai_cloud_service_voip_call_by_ref(s, stale.ref, XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO, 1) ==
           XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_cloud_service_voip_call_by_ref(s, current.ref, XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO, 2));
    assert(!xiaotai_cloud_service_voip_cancel(s, 2));
    assert(!xiaotai_cloud_service_voip_call_by_ref(s, current.ref, XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV, 3));
    assert(!xiaotai_cloud_service_voip_cancel(s, 3));
    xiaotai_cloud_service_access access;
    char role[65];
    assert(!xiaotai_cloud_service_ai_access(s, &access));
    assert(!xiaotai_cloud_service_ai_role_id(s, access.ref, role, sizeof role) && !strcmp(role, "r"));
    cloud_packet_replay(s, access.ref, false);
}

static void rooms(Session *s)
{
    assert(xiaotai_cloud_service_room_join(s, "1234a6", "0042") == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_cloud_service_room_join(s, "1234567", "0042") == XIAOTAI_ERR_INVALID_SIZE);
    assert(xiaotai_cloud_service_room_create(s, "777") == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_cloud_service_room_join(s, "000123", "12a4") == XIAOTAI_ERR_INVALID_ARG);
    assert(!xiaotai_cloud_service_room_create(s, ""));
    assert(!xiaotai_cloud_service_room_join(s, "000123", ""));
    assert(!xiaotai_cloud_service_room_create(s, "0042"));
    assert(!xiaotai_cloud_service_room_join(s, "123456", "0042"));
    xiaotai_cloud_service_link current = {.session_id = "11111111111111111111111111111111"};
    assert(!xiaotai_cloud_service_room_assignment(s, &current.room));
    assert(current.room.assigned && !strcmp(current.room.id, "r1") && current.room.version == 3 &&
           !strcmp(current.room.code, "123456"));
    xiaotai_cloud_service_access access = {.heartbeat_s = 88};
    current.session_id[31] = 'G';
    assert(xiaotai_cloud_service_room_connect(s, &current, &access) == XIAOTAI_ERR_INVALID_ARG);
    assert(!access.ref.opaque[0] && !access.heartbeat_s);
    current.session_id[31] = '1';
    assert(!xiaotai_cloud_service_room_connect(s, &current, &access));
    assert(access.heartbeat_s == 1);
    assert(!xiaotai_cloud_service_room_presence(s, &current, XIAOTAI_CLOUD_SERVICE_JOINED));
    xiaotai_delay_ms(1700);
    assert(!xiaotai_cloud_service_room_presence(s, &current, XIAOTAI_CLOUD_SERVICE_LEFT));
    assert(!xiaotai_cloud_service_room_leave(s, &current.room));
}

/* Wait on file markers generated by the local server, never by simulated time. */
static void wait_for_request(const char *marker)
{
    int64_t until = xiaotai_time_us() + 3000000;
    FILE *f;
    while (!(f = fopen(marker, "rb"))) {
        assert(xiaotai_time_us() < until);
        xiaotai_delay_ms(5);
    }
    fclose(f);
}

static void reject_worker(void *s)
{
    assert(!xiaotai_cloud_service_call_reject(s, "slow"));
}

static void dial_worker(void *s)
{
    char room[64];
    assert(!xiaotai_cloud_service_call_request(s, "hold", false, room, sizeof room));
    assert(!strcmp(room, "r2"));
}

static void calls(Session *s, const char *dial_marker, const char *reject_marker)
{
    xiaotai_cloud_service_access access;
    char room[64] = "old";
    assert(xiaotai_cloud_service_call_request(s, "d2", false, room, 2) == XIAOTAI_ERR_INVALID_SIZE && !room[0]);
    char long_peer[66];
    memset(long_peer, 'x', 65);
    long_peer[65] = 0;
    assert(xiaotai_cloud_service_call_info(s, long_peer, "r2", &access) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!access.ref.opaque[0] && !access.heartbeat_s);
    assert(!xiaotai_cloud_service_call_request(s, "d2", false, room, sizeof room));
    assert(!strcmp(room, "r2"));
    assert(!xiaotai_cloud_service_call_info(s, "d2", room, &access) && !access.heartbeat_s);
    assert(!xiaotai_cloud_service_call_hangup(s, room));
    xiaotai_task_scope_t *worker = NULL;
    xiaotai_task_config_t cfg = {.name = "test_dial",
                                 .entry = dial_worker,
                                 .arg = s,
                                 .stack_bytes = 512u * 1024u,
                                 .stack = XIAOTAI_MEM_INTERNAL,
                                 .priority = 5,
                                 .core = XIAOTAI_CORE_ANY};
    assert(!xiaotai_scope_start(&worker, &cfg));
    wait_for_request(dial_marker);
    assert(!xiaotai_cloud_service_call_reject(s, "wake"));
    assert(!xiaotai_scope_wait(&worker, 5000));
    cfg.entry = reject_worker;
    assert(!xiaotai_scope_start(&worker, &cfg));
    wait_for_request(reject_marker);
    assert(xiaotai_cloud_service_online_stop(s) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_cloud_service_call_reject(s, "r2") == XIAOTAI_ERR_BUSY);
    assert(xiaotai_cloud_service_bind_close(s) == XIAOTAI_ERR_BUSY);
    assert(!xiaotai_cloud_service_call_cancel(s, "r2"));
    assert(!xiaotai_scope_wait(&worker, 5000));
    assert(!xiaotai_cloud_service_call_reject(s, "r2"));
}

static void recognition(Session *s)
{
    static int16_t pcm[32000] = {[123] = 4321};
    xiaotai_cloud_recognition_query q = {.id = {.epoch = 7, .serial = 1}, .op = XIAOTAI_RECOGNITION_CONFIG};
    xiaotai_cloud_recognition_request *request = NULL;
    xiaotai_cloud_recognition_info info;
    assert(!xiaotai_cloud_recognition_open(s, &q, &request));
    assert(!xiaotai_cloud_recognition_execute(request, NULL, 0, 6000));
    assert(!xiaotai_cloud_recognition_read(request, &info));
    assert(info.effective_enabled && info.config_revision == 3 && info.scheme_count == 1 &&
           info.cap_samples == 320000);
    assert(!xiaotai_cloud_recognition_close(&request) && !request);
    q.id.serial++;
    q.op = XIAOTAI_RECOGNITION_SUBMIT;
    q.config_revision = info.config_revision;
    strcpy(q.request_id, "request-42");
    assert(!xiaotai_cloud_recognition_open(s, &q, &request));
    assert(!xiaotai_cloud_recognition_execute(request, pcm, sizeof pcm, 6000));
    assert(!xiaotai_cloud_recognition_read(request, &info));
    assert(!info.terminal && info.state == XIAOTAI_RECOGNITION_QUEUED);
    assert(!xiaotai_cloud_recognition_close(&request));
    q.id.serial++;
    q.op = XIAOTAI_RECOGNITION_STATUS;
    q.config_revision = 0;
    assert(!xiaotai_cloud_recognition_open(s, &q, &request));
    assert(!xiaotai_cloud_recognition_execute(request, NULL, 0, 6000));
    assert(!xiaotai_cloud_recognition_read(request, &info));
    assert(info.terminal && info.state == XIAOTAI_RECOGNITION_SUCCEEDED && info.result_count == 1);
    xiaotai_cloud_recognition_result item;
    assert(!xiaotai_cloud_recognition_result_at(request, 0, &item));
    assert(!strcmp(item.item_id, "i1") && item.has_result && !item.alarm);
    char summary[32];
    size_t need;
    assert(!xiaotai_cloud_recognition_read_text(request, XIAOTAI_RECOGNITION_SUMMARY, 0, 0, summary, sizeof summary,
                                                &need));
    assert(!strcmp(summary, "quiet"));
    assert(!xiaotai_cloud_recognition_close(&request));
    q.id.serial++;
    q.op = XIAOTAI_RECOGNITION_SPEECH;
    strcpy(q.item_id, item.item_id);
    assert(!xiaotai_cloud_recognition_open(s, &q, &request));
    assert(!xiaotai_cloud_recognition_execute(request, NULL, 0, 6000));
    uint8_t *wav = NULL;
    size_t size = 0;
    assert(!xiaotai_cloud_recognition_take_audio(request, &wav, &size));
    assert(!xiaotai_cloud_recognition_close(&request));
    assert(wav && size == 46 && !memcmp(wav, "RIFF", 4) && wav[44] == 5);
    xiaotai_mem_free(wav);
}

int main(int argc, char **argv)
{
    assert(argc == 4);
    const char *daemon = "system";
    assert(!xiaotai_clock_init(
        &(xiaotai_clock_config_t){.servers = &daemon, .server_count = 1, .trust_kept_time = true}));
    assert(xiaotai_clock_synced());
    Session *s = login(argv[1]);
    profile(s);
    recognition(s);
    contacts(s);
    rooms(s);
    calls(s, argv[2], argv[3]);
    assert(!xiaotai_cloud_service_online_stop(s));
    assert(!xiaotai_cloud_service_session_destroy(&s) && !s);
    puts("PASS: cloud loopback");
    return 0;
}
