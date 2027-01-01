// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_ai_wire.h"
#include "xiaotai/cloud_protocol.h"
#include "xiaotai/cloud_contacts.h"
#include "xiaotai/contacts.h"
#ifdef XIAOTAI_JSON_TEXT_MAX
#error "Cloud and contact contracts must not expose the parser"
#endif

#ifdef __cplusplus
#include <type_traits>
#define CHECK_TYPE(fn, type) static_assert(std::is_same_v<decltype(&(fn)), type>, #fn)
#define CHECK(expr) static_assert(expr, #expr)
#else
#define CHECK_TYPE(fn, type) _Static_assert(_Generic(&(fn), type: 1, default: 0), #fn)
#define CHECK(expr) _Static_assert(expr, #expr)
#endif

typedef xiaotai_err_t (*decode_fn)(const char *, size_t, xiaotai_cloud_service_contact *, size_t,
                                   struct xiaotai_cloud_contacts *);
typedef xiaotai_err_t (*import_fn)(xiaotai_contacts_t *, const struct xiaotai_cloud_contacts *);
typedef xiaotai_err_t (*parse_fn)(const char *, size_t, struct xiaotai_cloud_protocol_frame *);
typedef xiaotai_err_t (*write_fn)(const struct xiaotai_cloud_protocol_frame *, char *, size_t, size_t *);
typedef xiaotai_err_t (*read_fn)(const char *, size_t, const char *, enum xiaotai_cloud_ai_audio,
                                 struct xiaotai_cloud_ai_scratch *, struct xiaotai_cloud_ai_message *,
                                 struct xiaotai_cloud_ai_packet *);
typedef xiaotai_err_t (*start_fn)(const char *, const char *, const char *, xiaotai_cloud_ai_audio_t,
                                  xiaotai_cloud_ai_packet *);
typedef xiaotai_err_t (*start_pair_fn)(const char *, const char *, const char *,
                                       const xiaotai_cloud_ai_audio_pair_t *, xiaotai_cloud_ai_packet *);
typedef xiaotai_err_t (*read_pair_fn)(const char *, size_t, const char *, const xiaotai_cloud_ai_audio_pair_t *,
                                      xiaotai_cloud_ai_scratch_t *, xiaotai_cloud_ai_message *,
                                      xiaotai_cloud_ai_packet *);
typedef xiaotai_err_t (*control_fn)(xiaotai_cloud_ai_packet *);
typedef xiaotai_err_t (*reply_fn)(const xiaotai_cloud_ai_message *, bool, int32_t, const char *, const char *,
                                  xiaotai_cloud_ai_channel, const char *, const char *, xiaotai_cloud_ai_packet *);
CHECK_TYPE(xiaotai_cloud_ai_start, start_fn);
CHECK_TYPE(xiaotai_cloud_ai_submit, control_fn);
CHECK_TYPE(xiaotai_cloud_ai_end, control_fn);
CHECK_TYPE(xiaotai_cloud_ai_tool_reply, reply_fn);
CHECK_TYPE(xiaotai_cloud_contacts_decode, decode_fn);
CHECK_TYPE(xiaotai_contacts_import, import_fn);
CHECK_TYPE(xiaotai_cloud_protocol_parse, parse_fn);
CHECK_TYPE(xiaotai_cloud_protocol_write, write_fn);
CHECK_TYPE(xiaotai_cloud_ai_read, read_fn);
CHECK_TYPE(xiaotai_cloud_ai_start_pair, start_pair_fn);
CHECK_TYPE(xiaotai_cloud_ai_read_pair, read_pair_fn);
CHECK(XIAOTAI_CLOUD_AI_FORMAT_ALAW_8KHZ == 0);
CHECK(XIAOTAI_CLOUD_AI_FORMAT_OPUS_16KHZ == 1);
CHECK(XIAOTAI_CLOUD_AI_FORMAT_ALAW_16KHZ == 2);
CHECK(offsetof(xiaotai_cloud_ai_audio_pair_t, uplink) == 0);
CHECK(offsetof(xiaotai_cloud_ai_audio_pair_t, downlink) == sizeof(xiaotai_cloud_ai_audio_format_t));
#ifdef __cplusplus
constexpr xiaotai_cloud_ai_audio_pair_t zero_pair{};
constexpr xiaotai_cloud_ai_audio_pair_t split_pair{XIAOTAI_CLOUD_AI_FORMAT_ALAW_16KHZ,
                                                  XIAOTAI_CLOUD_AI_FORMAT_OPUS_16KHZ};
CHECK(zero_pair.uplink == XIAOTAI_CLOUD_AI_FORMAT_ALAW_8KHZ &&
      zero_pair.downlink == XIAOTAI_CLOUD_AI_FORMAT_ALAW_8KHZ);
CHECK(split_pair.uplink == XIAOTAI_CLOUD_AI_FORMAT_ALAW_16KHZ &&
      split_pair.downlink == XIAOTAI_CLOUD_AI_FORMAT_OPUS_16KHZ);
#else
CHECK(_Generic(((xiaotai_cloud_ai_audio_pair_t *)0)->uplink, xiaotai_cloud_ai_audio_format_t: 1, default: 0));
CHECK(_Generic(((xiaotai_cloud_ai_audio_pair_t *)0)->downlink, xiaotai_cloud_ai_audio_format_t: 1, default: 0));
#endif

CHECK(XIAOTAI_OK == 0 && XIAOTAI_ERR_INVALID_ARG != XIAOTAI_ERR_INVALID_SIZE);
CHECK(XIAOTAI_ERR_NOT_SUPPORTED != XIAOTAI_OK && XIAOTAI_ERR_INVALID_RESPONSE != XIAOTAI_OK);
CHECK(offsetof(xiaotai_cloud_ai_message, kind) == 0);
CHECK(offsetof(xiaotai_cloud_protocol_frame, kind) == 0);
CHECK(offsetof(xiaotai_cloud_contacts, items) == 0);
CHECK(sizeof(((xiaotai_cloud_ai_packet *)0)->payload) == 768);
CHECK(XIAOTAI_CLOUD_AI_G711A_8KHZ == 0 && XIAOTAI_CLOUD_AI_OPUS_16KHZ == 1);
/* Unevaluated calls keep the contract test independent of the future codec. */
CHECK(sizeof(xiaotai_cloud_ai_start("1", "dev", "", XIAOTAI_CLOUD_AI_G711A_8KHZ,
                                    (xiaotai_cloud_ai_packet *)0)) == sizeof(xiaotai_err_t));
CHECK(sizeof(xiaotai_cloud_ai_start("1", "dev", NULL, XIAOTAI_CLOUD_AI_OPUS_16KHZ,
                                    (xiaotai_cloud_ai_packet *)0)) == sizeof(xiaotai_err_t));
CHECK(sizeof(((xiaotai_cloud_ai_message *)0)->u.caption.text) == 1024);
CHECK(offsetof(union xiaotai_cloud_ai_payload, caption) == offsetof(union xiaotai_cloud_ai_payload, method));
CHECK(sizeof(xiaotai_cloud_ai_message) <= 1072);
CHECK(XIAOTAI_CLOUD_AI_TOOL_UNKNOWN == 0 && XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT == 1 &&
      XIAOTAI_CLOUD_AI_TOOL_JOIN_ROOM == 2 && XIAOTAI_CLOUD_AI_TOOL_FORBIDDEN == 3 &&
      XIAOTAI_CLOUD_AI_TOOL_INVALID == 4 && XIAOTAI_CLOUD_AI_TOOL_ACTION == 5);
CHECK(sizeof(xiaotai_cloud_ai_method) <= sizeof(xiaotai_cloud_ai_caption));
CHECK(sizeof(((xiaotai_cloud_ai_method *)0)->actions) >= 7U * XIAOTAI_CLOUD_AI_ACTION_MAX);
CHECK(sizeof(((xiaotai_cloud_ai_method *)0)->raw_params_json) == sizeof(const char *));
CHECK(sizeof(((xiaotai_cloud_ai_method *)0)->raw_params_size) == sizeof(size_t));
/* Owner-resident scratch, never a local on the 3072-byte handler stack. */
CHECK(sizeof(xiaotai_cloud_ai_scratch_t) == 2304);
CHECK(sizeof(xiaotai_cloud_ai_scratch_t) +
      sizeof(((xiaotai_cloud_ai_packet *)0)->payload) <= 3072);
CHECK(sizeof(((xiaotai_cloud_ai_message *)0)->u.method) == sizeof(xiaotai_cloud_ai_method));
CHECK(sizeof(((xiaotai_cloud_protocol_frame *)0)->u.caption.text) == 256);
CHECK(sizeof(((xiaotai_cloud_service_contact *)0)->id) == sizeof(((xiaotai_contact_t *)0)->id));

int main(void)
{
#ifdef __cplusplus
    constexpr xiaotai_cloud_ai_message msg{};
    constexpr xiaotai_cloud_ai_method method{};
    static_assert(!method.reply_required && method.id_kind == XIAOTAI_CLOUD_AI_ID_NONE);
    constexpr xiaotai_cloud_ai_packet packet{};
    constexpr xiaotai_cloud_protocol_frame frame{};
    constexpr xiaotai_cloud_contacts list{};
    static_assert(msg.kind == XIAOTAI_CLOUD_AI_INVALID && !packet.size &&
                  frame.kind == XIAOTAI_CLOUD_PROTOCOL_NONE && !list.items);
#else
    static const xiaotai_cloud_ai_message msg;
    static const xiaotai_cloud_ai_method method;
    static const xiaotai_cloud_ai_packet packet;
    static const xiaotai_cloud_protocol_frame frame;
    static const xiaotai_cloud_contacts list;
#endif
    return msg.kind != XIAOTAI_CLOUD_AI_INVALID || method.reply_required || packet.size || packet.word ||
           frame.kind != XIAOTAI_CLOUD_PROTOCOL_NONE || list.items || list.count || list.skipped || list.dropped;
}
