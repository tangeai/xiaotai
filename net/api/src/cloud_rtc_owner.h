// SPDX-License-Identifier: MIT
#pragma once
/* Private to the RTC implementation. These calls stay on the backend
 * owner, except for allocation and collection on the serialized worker. */
#include "cloud_rtc_run.h"

#if defined(__GNUC__)
#define RTC_PRIVATE __attribute__((visibility("hidden")))
#else
#define RTC_PRIVATE
#endif

static inline void run_bridge_set(Run *r, int st)
{
    xiaotai_critical_enter(&r->lock);
    r->bridge_state = st;
    xiaotai_critical_exit(&r->lock);
}

static inline xiaotai_err_t mapped(xiaotai_err_t e)
{
    switch (e) {
    case XIAOTAI_OK:
    case XIAOTAI_ERR_BUSY:
    case XIAOTAI_ERR_INVALID_ARG:
    case XIAOTAI_ERR_INVALID_SIZE:
    case XIAOTAI_ERR_INVALID_STATE:
    case XIAOTAI_ERR_TIMEOUT:
    case XIAOTAI_ERR_NO_MEM:
    case XIAOTAI_ERR_INVALID_RESPONSE:
        return e;
    default:
        return XIAOTAI_FAIL;
    }
}

static inline xiaotai_rtc_start_t start_options(Session *s)
{
    return (xiaotai_rtc_start_t){
        .device_id = s->data->device, .device_secret = s->data->device_secret,
        .endpoint = service(s, "tirtc"),
        .client_id = s->data->rtc_client_id[0] ? s->data->rtc_client_id : NULL,
        .links = 1};
}

RTC_PRIVATE void cloud_rtc_execute(Run *r, xiaotai_rtc_backend_t b);
RTC_PRIVATE void cloud_rtc_seal(Run *r);
#if XIAOTAI_FEATURE_WECHAT
RTC_PRIVATE void cloud_rtc_hangup_voip(Run *r, xiaotai_rtc_backend_t b);
RTC_PRIVATE void cloud_rtc_release_reply(struct RejectReply *reply);
#endif
#if XIAOTAI_FEATURE_ROOM
RTC_PRIVATE struct Roster *cloud_rtc_new_roster(void);
RTC_PRIVATE void cloud_rtc_free_roster(Run *r);
RTC_PRIVATE void cloud_rtc_request_snapshot(Run *r, xiaotai_rtc_backend_t b);
#endif
#if XIAOTAI_FEATURE_ROOM || CLOUD_CONTACTS
RTC_PRIVATE void cloud_rtc_dispatch_signal(Run *r, uint32_t word, const uint8_t *data, uint16_t size);
#endif

RTC_PRIVATE void cloud_rtc_hw_send_defaults(Run *r, xiaotai_rtc_backend_t b);
RTC_PRIVATE void cloud_rtc_flush_early(Run *r, bool final);
RTC_PRIVATE void cloud_rtc_clear_notifications(Run *r);
RTC_PRIVATE void cloud_rtc_on_command(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word,
                                      const uint8_t *data, size_t size);
#if CLOUD_VIDEO
RTC_PRIVATE void cloud_rtc_on_key(void *ctx, xiaotai_rtc_conn_t conn, uint8_t stream);
#endif

#undef RTC_PRIVATE
