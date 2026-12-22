// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_service.h"

#ifdef XIAOTAI_PCMA_RATE_HZ
#error "Cloud control must not include the standard media frame header"
#endif

#include "xiaotai/framework.h"

typedef xiaotai_cloud_service_session Session;
typedef xiaotai_cloud_service_call_signal Signal;
typedef xiaotai_cloud_service_rtc_command_event Command;
typedef xiaotai_cloud_service_rtc_key_event Key;

#define CHECK(name, ...) \
    _Static_assert(_Generic(&xiaotai_cloud_service_##name, \
                            xiaotai_err_t (*)(Session *, __VA_ARGS__): 1, default: 0), #name)
CHECK(ai_role_id, xiaotai_cloud_service_access_ref, char *, size_t);
CHECK(online_generation, uint64_t *);
CHECK(rtc_subscribe_audio, uint64_t, uint8_t, bool);
CHECK(rtc_request_key, uint64_t, uint8_t);
CHECK(rtc_send_command, uint64_t, uint32_t, const uint8_t *, size_t);

_Static_assert(sizeof(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL) > 1 &&
               sizeof(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_COMMAND) > 1 &&
               sizeof(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY) > 1, "Named events");
_Static_assert(_Generic(((Signal *)0)->kind, xiaotai_cloud_service_signal_kind: 1, default: 0),
               "Typed call signals");
_Static_assert(sizeof(((Signal *)0)->room_id) == 64 && sizeof(((Signal *)0)->caller_id) == 65,
               "Room and caller capacities include NUL");
_Static_assert(sizeof(((Signal *)0)->online_generation) == 8 &&
               sizeof(((Command *)0)->generation) == 8 && sizeof(((Key *)0)->generation) == 8,
               "Events keep the entire generation");
_Static_assert(sizeof(((Command *)0)->word) == 4 && sizeof(((Command *)0)->data) == 2048 &&
               XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX == 2048, "Complete word and bounded command");
_Static_assert(sizeof(Signal) <= XIAOTAI_EVENT_DATA_MAX && sizeof(Command) <= XIAOTAI_EVENT_DATA_MAX &&
               sizeof(Key) <= XIAOTAI_EVENT_DATA_MAX, "Queued events must fit the framework");

typedef xiaotai_cloud_service_session_options SessionOptions;
typedef xiaotai_cloud_service_selftest_result Selftest;
_Static_assert(_Generic(&xiaotai_cloud_service_selftest,
                        xiaotai_err_t (*)(const Session *, const SessionOptions *,
                                          const xiaotai_cloud_service_profile_fields *, Selftest *): 1,
                        default: 0),
               "Local self-test takes optional session or config reference, profile, and scalar result");

#define CHECK_RESULT(field, type) \
    _Static_assert(_Generic(((Selftest *)0)->field, type: 1, default: 0), #field)
CHECK_RESULT(demo_code, uint32_t);
CHECK_RESULT(bind_reports, uint8_t);
CHECK_RESULT(granted, bool);
CHECK_RESULT(logged_in, bool);
CHECK_RESULT(profiled, bool);
CHECK_RESULT(contacts, uint16_t);
CHECK_RESULT(devices, uint16_t);
CHECK_RESULT(wechat, uint16_t);
CHECK_RESULT(faults_safe, uint8_t);
CHECK_RESULT(faults_total, uint8_t);
CHECK_RESULT(requests, uint32_t);
CHECK_RESULT(refused, uint32_t);
#undef CHECK_RESULT
