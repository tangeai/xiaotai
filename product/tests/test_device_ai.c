#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai_device_ai.h"

typedef struct {
    unsigned tokens, whips, prepares, cmds, uplinks, stop_uplinks;
    unsigned playback_ends, rounds, closes, immediate_closes;
    bool drained;
    char last_cmd[512];
    uint32_t generation;
} ai_fixture_t;

static bool req_token(void *ctx, uint32_t gen)
{
    ai_fixture_t *f = ctx;
    f->generation = gen;
    ++f->tokens;
    return true;
}

static bool conn_whip(void *ctx, uint32_t gen, const char *peer, const char *tok)
{
    ai_fixture_t *f = ctx;
    assert(gen == f->generation && peer && *peer && tok && *tok);
    ++f->whips;
    return true;
}

static bool prep_media(void *ctx, uint32_t gen)
{
    ai_fixture_t *f = ctx;
    assert(gen == f->generation);
    ++f->prepares;
    return true;
}

static bool fail_ack;
static bool send_cmd(void *ctx, uint32_t gen, const char *json, size_t len)
{
    ai_fixture_t *f = ctx;
    assert(gen == f->generation && json && len > 0 && len < sizeof(f->last_cmd));
    memcpy(f->last_cmd, json, len);
    f->last_cmd[len] = '\0';
    ++f->cmds;
    return !fail_ack;
}

static bool start_up(void *ctx, uint32_t gen)
{
    ai_fixture_t *f = ctx;
    assert(gen == f->generation);
    ++f->uplinks;
    return true;
}

static void stop_up(void *ctx, uint32_t gen)
{
    ai_fixture_t *f = ctx;
    assert(gen == f->generation);
    ++f->stop_uplinks;
}

static void set_pb_end(void *ctx, uint32_t gen, bool ended)
{
    ai_fixture_t *f = ctx;
    assert(gen == f->generation);
    if (ended) ++f->playback_ends;
}

static void beg_round(void *ctx, uint32_t gen)
{
    ai_fixture_t *f = ctx;
    assert(gen == f->generation);
    ++f->rounds;
}

static bool is_drained(void *ctx, uint32_t gen)
{
    ai_fixture_t *f = ctx;
    assert(gen == f->generation);
    return f->drained;
}

static void close_ai(void *ctx, uint32_t gen, bool immediate)
{
    ai_fixture_t *f = ctx;
    assert(gen == f->generation);
    ++f->closes;
    if (immediate) ++f->immediate_closes;
}

static int dials;
static bool available(void *ctx, const xiaotai_contact_t *target)
{
    return ctx && target->online;
}

static void dial(void *ctx, const xiaotai_contact_t *target, bool video, uint32_t now)
{
    assert(ctx && !video && !strcmp(target->id, "dev-1") && now == 9050);
    ++dials;
}

int main(void)
{
    xiaotai_runtime_t runtime;
    xiaotai_runtime_init(&runtime);
    ai_fixture_t f = {.drained = false};
    const xiaotai_device_ai_port_t port = {
        .context = &f,
        .request_token = req_token,
        .connect_whip = conn_whip,
        .prepare_media = prep_media,
        .send_command = send_cmd,
        .start_uplink = start_up,
        .stop_uplink = stop_up,
        .set_playback_end = set_pb_end,
        .begin_round = beg_round,
        .playback_drained = is_drained,
        .close_ai = close_ai, .can_dial = available, .dial = dial,
    };
    xiaotai_device_ai_t ai;
    xiaotai_device_ai_init(&ai, &runtime, &port);
    xiaotai_device_ai_set_device_id(&ai, "dev-01");

    /* 1. Offline, muted, missing audio rejections must not request token or claim owner. */
    assert(xiaotai_device_ai_start(&ai, 10) == XIAOTAI_AI_REJECT_OFFLINE);
    xiaotai_device_ai_online(&ai, true, 11);
    assert(xiaotai_device_ai_start(&ai, 12) == XIAOTAI_AI_REJECT_NO_AUDIO);
    xiaotai_device_ai_audio(&ai, true, true, 13);
    xiaotai_device_ai_set_mic_muted(&ai, true);
    assert(xiaotai_device_ai_start(&ai, 14) == XIAOTAI_AI_REJECT_MIC_MUTED);
    assert(f.tokens == 0 && runtime.owner == XIAOTAI_OWNER_NONE);
    xiaotai_device_ai_set_mic_muted(&ai, false);

    /* 2. Full online start -> negotiate alaw/16k & opus/16k -> captions -> server end_session tail drain (1.5s grace, 5s max). */
    assert(xiaotai_device_ai_start(&ai, 100) == XIAOTAI_AI_REJECT_NONE);
    const uint32_t g1 = runtime.generation;
    assert(g1 != 0 && runtime.owner == XIAOTAI_OWNER_AI && runtime.state == XIAOTAI_STATE_AI_CONNECTING);
    assert(xiaotai_device_ai_start(&ai, 101) == XIAOTAI_AI_REJECT_BUSY);
    xiaotai_device_ai_token(&ai, g1, "whip://ai.example/session", "tok-1", "assistant", 110);
    assert(f.whips == 1);
    xiaotai_device_ai_connected(&ai, g1, true, 120);
    assert(f.prepares == 1 && f.cmds == 1 && f.uplinks == 0);
    assert(strstr(f.last_cmd, "\"method\":\"start_session\"") != NULL);
    assert(strstr(f.last_cmd, "\"codec\":\"alaw\",\"sample_rate\":16000") != NULL);
    assert(strstr(f.last_cmd, "\"codec\":\"opus\",\"sample_rate\":16000") != NULL);

    /* Reject wrong format must abort. Check normal accept first: build response with ai.request_id. */
    char accept_msg[256];
    snprintf(accept_msg, sizeof(accept_msg),
             "{\"jsonrpc\":\"2.0\",\"id\":\"%s\",\"result\":{\"session_id\":\"s1\","
             "\"input_audio\":{\"codec\":\"alaw\",\"sample_rate\":16000,\"channels\":1},"
             "\"output_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1}}}",
             ai.request_id);
    xiaotai_device_ai_command(&ai, g1, accept_msg, strlen(accept_msg), NULL, 130);
    assert(f.uplinks == 1 && runtime.state == XIAOTAI_STATE_AI_ACTIVE);

    const char *caption = "{\"jsonrpc\":\"2.0\",\"method\":\"caption\",\"params\":{\"caption_type\":1,\"text\":\"你好 25℃\",\"emotion\":\"开心\",\"is_final\":true}}";
    xiaotai_device_ai_command(&ai, g1, caption, strlen(caption), NULL, 200);
    assert(strcmp(ai.view.emotion, "happy") == 0 && strcmp(ai.view.caption, "你好 25℃") == 0);

    const char *end_msg = "{\"jsonrpc\":\"2.0\",\"method\":\"end_session\"}";
    xiaotai_device_ai_command(&ai, g1, end_msg, strlen(end_msg), NULL, 1000);
    assert(f.stop_uplinks == 1 && f.playback_ends == 1 && ai.end_drain.pending);
    f.drained = true;
    /* Must NOT disconnect before 1500 ms arrival grace! */
    xiaotai_device_ai_tick(&ai, 2400);
    assert(runtime.owner == XIAOTAI_OWNER_AI && f.closes == 0);
    xiaotai_device_ai_tick(&ai, 2500);
    assert(f.closes == 1);
    xiaotai_device_ai_closed(&ai, g1, false, 2510);
    assert(runtime.owner == XIAOTAI_OWNER_NONE && ai.last_end_reason == XIAOTAI_AI_END_REMOTE_NORMAL);

    /* 3. Remote transport close with tail audio still buffered must drain up to 3000 ms. */
    f.drained = false;
    assert(xiaotai_device_ai_start(&ai, 3000) == XIAOTAI_AI_REJECT_NONE);
    const uint32_t g2 = runtime.generation;
    assert(g2 != g1);
    xiaotai_device_ai_token(&ai, g2, "whip://ai.example/s2", "tok-2", "", 3010);
    xiaotai_device_ai_connected(&ai, g2, true, 3020);
    snprintf(accept_msg, sizeof(accept_msg),
             "{\"jsonrpc\":\"2.0\",\"id\":\"%s\",\"result\":{\"session_id\":\"s2\","
             "\"input_audio\":{\"codec\":\"alaw\",\"sample_rate\":16000,\"channels\":1},"
             "\"output_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1}}}",
             ai.request_id);
    xiaotai_device_ai_command(&ai, g2, accept_msg, strlen(accept_msg), NULL, 3030);
    assert(runtime.state == XIAOTAI_STATE_AI_ACTIVE);
    /* Stale generation g1 close/command must be ignored. */
    xiaotai_device_ai_closed(&ai, g1, true, 3040);
    assert(runtime.owner == XIAOTAI_OWNER_AI);
    /* Remote transport closes while tail not yet drained -> enters 3s remote drain. */
    xiaotai_device_ai_closed(&ai, g2, false, 4000);
    assert(ai.remote_draining && runtime.owner == XIAOTAI_OWNER_AI && f.closes == 2);
    xiaotai_device_ai_tick(&ai, 6999);
    assert(runtime.owner == XIAOTAI_OWNER_AI && f.closes == 2);
    xiaotai_device_ai_tick(&ai, 7000);
    assert(runtime.owner == XIAOTAI_OWNER_NONE && f.closes == 3 && ai.last_end_reason == XIAOTAI_AI_END_REMOTE_NORMAL);

    /* 4. Active local stop must cancel drain and release immediately. */
    f.drained = false;
    assert(xiaotai_device_ai_start(&ai, 8000) == XIAOTAI_AI_REJECT_NONE);
    const uint32_t g3 = runtime.generation;
    xiaotai_device_ai_token(&ai, g3, "whip://ai.example/s3", "tok-3", "default", 8010);
    xiaotai_device_ai_connected(&ai, g3, true, 8020);
    xiaotai_device_ai_stop(&ai, g3, 8030);
    assert(runtime.owner == XIAOTAI_OWNER_NONE && f.immediate_closes >= 1 && ai.last_end_reason == XIAOTAI_AI_END_LOCAL);

    assert(xiaotai_device_ai_start(&ai, 9000) == XIAOTAI_AI_REJECT_NONE);
    const uint32_t g4 = runtime.generation;
    xiaotai_device_ai_token(&ai, g4, "whip://ai.example/s2", "tok-2", "", 9010);
    xiaotai_device_ai_connected(&ai, g4, true, 9020);
    snprintf(accept_msg, sizeof(accept_msg),
             "{\"jsonrpc\":\"2.0\",\"id\":\"%s\",\"result\":{\"session_id\":\"s2\","
             "\"input_audio\":{\"codec\":\"alaw\",\"sample_rate\":16000,\"channels\":1},"
             "\"output_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1}}}",
             ai.request_id);
    xiaotai_device_ai_command(&ai, g4, accept_msg, strlen(accept_msg), NULL, 9030);
    assert(runtime.state == XIAOTAI_STATE_AI_ACTIVE);
    xiaotai_contacts_t book = {.count = 1, .entries = {
        {.type = XIAOTAI_CONTACT_DEVICE, .id = "dev-1", .name = "front desk"}}};
    const char intent[] = "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"device_action\","
        "\"params\":{\"name\":\"call_contact\",\"arguments\":{"
        "\"contact_name\":\"front desk\",\"call_type\":\"audio\",\"contact_type\":\"device\"}}}";
    xiaotai_device_ai_command(&ai, g4, intent, strlen(intent), &book, 9040);
    assert(!dials && runtime.owner == XIAOTAI_OWNER_AI);
    book.entries[0].online = true;
    book.entries[1] = book.entries[0];
    strcpy(book.entries[1].id, "dev-2");
    book.count = 2;
    xiaotai_device_ai_command(&ai, g4, intent, strlen(intent), &book, 9041);
    assert(!dials && strstr(f.last_cmd, "ambiguous"));
    book.count = 1;
    fail_ack = true;
    xiaotai_device_ai_command(&ai, g4, intent, strlen(intent), &book, 9042);
    assert(!dials && runtime.owner == XIAOTAI_OWNER_AI);
    fail_ack = false;
    xiaotai_device_ai_command(&ai, g4, intent, strlen(intent), &book, 9050);
    assert(dials == 1 && runtime.owner == XIAOTAI_OWNER_NONE && strstr(f.last_cmd, "accepted"));
    xiaotai_device_ai_command(&ai, g4, intent, strlen(intent), &book, 9060);
    assert(dials == 1);
    return 0;
}
