// SPDX-License-Identifier: MIT
#include "xiaotai/framework.h"
#include "xiaotai/resource_lease.h"
#include "xiaotai/net.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/cloud_protocol.h"
#include "xiaotai/media_observation.h"

#ifdef __cplusplus
#define CHECK static_assert
#else
#define CHECK _Static_assert
#endif
#define OFFSET(type, field, bytes) CHECK(offsetof(type, field) == (bytes), #type "." #field)
#define SIZE(type, bytes) CHECK(sizeof(type) == (bytes), #type)

CHECK(sizeof(void *) == 8 || sizeof(void *) == 4, "LP64 or ILP32");
SIZE(xiaotai_args_t, 68);
OFFSET(xiaotai_args_t, value, 0);
OFFSET(xiaotai_args_t, text, 4);
SIZE(xiaotai_event_t, sizeof(void *) == 8 ? 96 : 80);
OFFSET(xiaotai_event_t, name, 0);
OFFSET(xiaotai_event_t, args, sizeof(void *));
OFFSET(xiaotai_event_t, data, sizeof(void *) == 8 ? 80 : 72);
OFFSET(xiaotai_event_t, size, sizeof(void *) == 8 ? 88 : 76);
SIZE(xiaotai_lease_key_t, 16);
OFFSET(xiaotai_lease_key_t, id, 0);
OFFSET(xiaotai_lease_key_t, generation, 8);
SIZE(xiaotai_lease_event_t, 24);
OFFSET(xiaotai_lease_event_t, key, 0);
OFFSET(xiaotai_lease_event_t, resources, 16);
OFFSET(xiaotai_lease_event_t, change, 20);
SIZE(xiaotai_event_meta_t, 8);
OFFSET(xiaotai_event_meta_t, id, 0);
OFFSET(xiaotai_event_meta_t, payload_type, 2);
OFFSET(xiaotai_event_meta_t, payload_ver, 3);
OFFSET(xiaotai_event_meta_t, payload_size, 4);
CHECK(XIAOTAI_EVENT_PAYLOAD_NONE == 0, "no payload by default");
SIZE(xiaotai_lease_event_t, XIAOTAI_EVENT_SIZE_LEASE);
SIZE(uint32_t, XIAOTAI_EVENT_SIZE_SETTING_REVISION);
SIZE(xiaotai_net_status_t, XIAOTAI_EVENT_SIZE_NET_STATUS);
SIZE(xiaotai_net_prepare_t, XIAOTAI_EVENT_SIZE_NET_PREPARE);
SIZE(xiaotai_net_provision_status_t, XIAOTAI_EVENT_SIZE_NET_PROVISION);
SIZE(uint8_t[6], XIAOTAI_EVENT_SIZE_MAC);
SIZE(int32_t, XIAOTAI_EVENT_SIZE_RESULT);
SIZE(xiaotai_cloud_service_rtc_event, XIAOTAI_EVENT_SIZE_RTC);
SIZE(xiaotai_cloud_service_rtc_ended_event, XIAOTAI_EVENT_SIZE_RTC_ENDED);
SIZE(xiaotai_cloud_service_rtc_command_event, XIAOTAI_EVENT_SIZE_RTC_COMMAND);
SIZE(xiaotai_cloud_service_rtc_key_event, XIAOTAI_EVENT_SIZE_RTC_KEY);
SIZE(xiaotai_cloud_service_rtc_signal, XIAOTAI_EVENT_SIZE_RTC_SIGNAL);
SIZE(xiaotai_cloud_service_call_signal, XIAOTAI_EVENT_SIZE_CALL_SIGNAL);
SIZE(xiaotai_cloud_service_voip_signal, XIAOTAI_EVENT_SIZE_VOIP_SIGNAL);
SIZE(xiaotai_cloud_service_contacts_updated, XIAOTAI_EVENT_SIZE_CONTACTS_UPDATED);
SIZE(xiaotai_cloud_service_connection, XIAOTAI_EVENT_SIZE_CLOUD_CONNECTION);
SIZE(xiaotai_cloud_service_room_signal, XIAOTAI_EVENT_SIZE_ROOM_SIGNAL);
SIZE(xiaotai_cloud_protocol_frame, XIAOTAI_EVENT_SIZE_DESK_FRAME);
SIZE(xiaotai_media_observation_t, XIAOTAI_EVENT_SIZE_MEDIA_OBSERVATION);
SIZE(uint64_t, XIAOTAI_EVENT_SIZE_GENERATION);
SIZE(uint64_t[2], XIAOTAI_EVENT_SIZE_GENERATION_VALUE);

OFFSET(xiaotai_cloud_service_rtc_event, generation, 0);
OFFSET(xiaotai_cloud_service_rtc_event, state, 8);
OFFSET(xiaotai_cloud_service_rtc_event, result, 12);
OFFSET(xiaotai_media_observation_t, generation, 0);
OFFSET(xiaotai_media_observation_t, sequence, 8);
OFFSET(xiaotai_media_observation_t, sampled_ms, 16);
OFFSET(xiaotai_media_observation_t, version, 24);
OFFSET(xiaotai_media_observation_t, bytes, 26);
OFFSET(xiaotai_media_observation_t, flags, 28);
OFFSET(xiaotai_media_observation_t, spatial, 32);
OFFSET(xiaotai_media_observation_t, temporal, 36);
OFFSET(xiaotai_media_observation_t, count, 40);
OFFSET(xiaotai_media_observation_t, reserved, 44);
OFFSET(xiaotai_media_observation_t, regions, 48);

#ifdef __cplusplus
constexpr xiaotai_event_t empty_event{};
constexpr xiaotai_event_meta_t empty_meta{};
CHECK(!empty_event.name && !empty_event.data && !empty_event.size &&
      !empty_event.args.value && !empty_event.args.text[0], "empty event");
CHECK(!empty_meta.id && !empty_meta.payload_type && !empty_meta.payload_ver &&
      !empty_meta.payload_size, "unregistered");
#endif
