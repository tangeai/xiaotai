// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_ai_wire.h"
#include "xiaotai/cloud_protocol.h"
#include "xiaotai/cloud_contacts.h"
#ifdef XIAOTAI_JSON_TEXT_MAX
#error "Cloud contracts must not expose the parser"
#endif
#include "xiaotai/contacts.h"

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
typedef void (*read_fn)(const char *, size_t, const char *, struct xiaotai_cloud_ai_message *,
                        struct xiaotai_cloud_ai_packet *);
typedef xiaotai_err_t (*start_fn)(const char *, const char *, const char *, xiaotai_cloud_ai_packet *);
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

CHECK(XIAOTAI_OK == 0 && XIAOTAI_ERR_INVALID_ARG != XIAOTAI_ERR_INVALID_SIZE);
CHECK(XIAOTAI_ERR_NOT_SUPPORTED != XIAOTAI_OK && XIAOTAI_ERR_INVALID_RESPONSE != XIAOTAI_OK);
CHECK(offsetof(xiaotai_cloud_ai_message, kind) == 0);
CHECK(offsetof(xiaotai_cloud_protocol_frame, kind) == 0);
CHECK(offsetof(xiaotai_cloud_contacts, items) == 0);
CHECK(sizeof(((xiaotai_cloud_ai_packet *)0)->payload) == 768);
CHECK(sizeof(((xiaotai_cloud_ai_message *)0)->text) == 1024);
CHECK(sizeof(((xiaotai_cloud_protocol_frame *)0)->u.caption.text) == 256);
CHECK(sizeof(((xiaotai_cloud_service_contact *)0)->id) == sizeof(((xiaotai_contact_t *)0)->id));

int main(void)
{
#ifdef __cplusplus
    constexpr xiaotai_cloud_ai_message msg{};
    constexpr xiaotai_cloud_ai_packet packet{};
    constexpr xiaotai_cloud_protocol_frame frame{};
    constexpr xiaotai_cloud_contacts list{};
    static_assert(msg.kind == XIAOTAI_CLOUD_AI_INVALID && !packet.size &&
                  frame.kind == XIAOTAI_CLOUD_PROTOCOL_NONE && !list.items);
#else
    static const xiaotai_cloud_ai_message msg;
    static const xiaotai_cloud_ai_packet packet;
    static const xiaotai_cloud_protocol_frame frame;
    static const xiaotai_cloud_contacts list;
#endif
    return msg.kind != XIAOTAI_CLOUD_AI_INVALID || msg.reply_required || packet.size || packet.word ||
           frame.kind != XIAOTAI_CLOUD_PROTOCOL_NONE || list.items || list.count || list.skipped || list.dropped;
}
