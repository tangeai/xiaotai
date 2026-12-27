// SPDX-License-Identifier: MIT
/* Signalling bridge: include/xiaotai/bridge.h. */
#include "xiaotai/bridge.h"

#include <stdatomic.h>
#include <string.h>

#include "xiaotai/desk.h"
#include "xiaotai/cloud_protocol.h"

enum { FRAMES_IN, FRAMES_REFUSED, FRAMES_OUT, PROFILES, SEND_FAILURES, COUNTERS };

/* Set by the glue before start, read on the owner task. */
static xiaotai_bridge_send_fn s_send;
static void *s_ctx;
static char s_profile[XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX + 1U];
static size_t s_profile_length;
static atomic_uint_least32_t s_counters[COUNTERS];

static void count(unsigned which) { atomic_fetch_add(&s_counters[which], 1U); }

static void send_frame(const char *json, size_t length, bool profile)
{
    if (s_send == NULL || s_send(json, length, s_ctx) != XIAOTAI_OK) {
        count(SEND_FAILURES);
        return;
    }
    count(FRAMES_OUT);
    if (profile) count(PROFILES);
}

static void on_frame(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (event->data == NULL || event->size == 0 ||
        xiaotai_desk_frame((const char *)event->data, event->size) != XIAOTAI_OK) {
        count(FRAMES_REFUSED);
        return;
    }
    count(FRAMES_IN);
}

static void on_changed(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (event->args.value == 1 && s_profile_length) send_frame(s_profile, s_profile_length, true);
}

static void on_reply(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (event->data != NULL && event->size) send_frame((const char *)event->data, event->size, false);
}

static void profile_intent(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    if (s_profile_length) send_frame(s_profile, s_profile_length, true);
}

static xiaotai_err_t bridge_init(void)
{
    if (s_send == NULL || !s_profile_length) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_err_t err;
    if ((err = xiaotai_event_subscribe(XIAOTAI_BRIDGE_EVENT_FRAME, on_frame, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_event_subscribe(XIAOTAI_BRIDGE_EVENT_CHANGED, on_changed, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_event_subscribe(XIAOTAI_DESK_EVENT_REPLY, on_reply, NULL)) != XIAOTAI_OK) return err;
    return xiaotai_intent_handle(XIAOTAI_BRIDGE_INTENT_PROFILE, profile_intent, NULL);
}

xiaotai_err_t xiaotai_bridge_configure(const xiaotai_bridge_config_t *config)
{
    if (config == NULL || config->send == NULL) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_cloud_protocol_frame frame;
    char json[sizeof s_profile];
    size_t length = 0;
    if (xiaotai_cloud_protocol_profile_fill(&frame, config->version, config->chip, config->board, config->hw_rev,
                                      config->family) != XIAOTAI_OK ||
        xiaotai_cloud_protocol_write(&frame, json, sizeof json, &length) != XIAOTAI_OK)
        return XIAOTAI_ERR_INVALID_ARG;
    memcpy(s_profile, json, length + 1U);
    s_profile_length = length;
    s_send = config->send;
    s_ctx = config->ctx;
    for (unsigned i = 0; i < COUNTERS; ++i) atomic_store(&s_counters[i], 0U);
    return XIAOTAI_OK;
}

const xiaotai_module_t *xiaotai_bridge_module(void)
{
    static const char *const depends[] = {"desk", NULL};
    static const xiaotai_module_t bridge = {.name = "bridge", .depends = depends, .init = bridge_init};
    return &bridge;
}

xiaotai_err_t xiaotai_bridge_profile(char *out, size_t capacity, size_t *length)
{
    if (out == NULL || capacity == 0) return XIAOTAI_ERR_INVALID_ARG;
    out[0] = '\0';
    if (!s_profile_length) return XIAOTAI_ERR_INVALID_STATE;
    if (s_profile_length >= capacity) return XIAOTAI_ERR_INVALID_SIZE;
    memcpy(out, s_profile, s_profile_length + 1U);
    if (length != NULL) *length = s_profile_length;
    return XIAOTAI_OK;
}

void xiaotai_bridge_stats(xiaotai_bridge_stats_t *stats)
{
    if (stats == NULL) return;
    stats->frames_in = atomic_load(&s_counters[FRAMES_IN]);
    stats->frames_refused = atomic_load(&s_counters[FRAMES_REFUSED]);
    stats->frames_out = atomic_load(&s_counters[FRAMES_OUT]);
    stats->profiles = atomic_load(&s_counters[PROFILES]);
    stats->send_failures = atomic_load(&s_counters[SEND_FAILURES]);
}
