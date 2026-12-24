// SPDX-License-Identifier: MIT
/* Compile only. The lease service is implemented separately from this contract. */
#include "xiaotai/resource_lease.h"

#ifdef __cplusplus
#include <string_view>
#include <type_traits>
#define CHECK static_assert
#define CHECK_TYPE(expr, type) static_assert(std::is_same_v<decltype(expr), type>, #expr)
#else
#define CHECK _Static_assert
#define CHECK_TYPE(expr, type) _Static_assert(_Generic((expr), type: 1, default: 0), #expr)
#endif

/* Keep the original activity API, its 32-bit generation and all five bit assignments. */
typedef xiaotai_err_t (*Begin)(const xiaotai_activity_t *, uint32_t *);
typedef void (*End)(uint32_t);
typedef void (*Revoke)(uint32_t, xiaotai_revoke_t, void *);
CHECK_TYPE(&xiaotai_activity_begin, Begin);
CHECK_TYPE(&xiaotai_activity_end, End);
CHECK_TYPE(((xiaotai_activity_t *)0)->revoked, Revoke);
CHECK_TYPE(((xiaotai_activity_t *)0)->generation, uint32_t);
CHECK(XIAOTAI_RESOURCE_AUDIO_IN == 1 && XIAOTAI_RESOURCE_AUDIO_OUT == 2 &&
      XIAOTAI_RESOURCE_LINK == 4 && XIAOTAI_RESOURCE_CAMERA == 8 &&
      XIAOTAI_RESOURCE_SCREEN == 16 && XIAOTAI_LEASE_ALL == 31, "resource mask");

typedef xiaotai_err_t (*Request)(const xiaotai_lease_request_t *, xiaotai_lease_key_t *);
typedef xiaotai_err_t (*Cancel)(xiaotai_lease_key_t);
typedef xiaotai_err_t (*Confirm)(xiaotai_lease_key_t, uint32_t);
typedef xiaotai_err_t (*Snapshot)(xiaotai_lease_key_t, xiaotai_lease_snapshot_t *);
typedef bool (*Idle)(void);
CHECK_TYPE(&xiaotai_lease_request, Request);
CHECK_TYPE(&xiaotai_lease_cancel, Cancel);
CHECK_TYPE(&xiaotai_lease_confirm_return, Confirm);
CHECK_TYPE(&xiaotai_lease_confirm_recovery, Confirm);
CHECK_TYPE(&xiaotai_lease_snapshot, Snapshot);
CHECK_TYPE(&xiaotai_lease_idle, Idle);

CHECK_TYPE(((xiaotai_lease_key_t *)0)->id, uint64_t);
CHECK_TYPE(((xiaotai_lease_key_t *)0)->generation, uint64_t);
CHECK_TYPE(((xiaotai_lease_request_t *)0)->name, const char *);
CHECK_TYPE(((xiaotai_lease_request_t *)0)->generation, uint64_t);
CHECK_TYPE(((xiaotai_lease_request_t *)0)->deadline_us, int64_t);
CHECK_TYPE(((xiaotai_lease_request_t *)0)->resources, uint32_t);
CHECK_TYPE(((xiaotai_lease_request_t *)0)->may_preempt, bool);
CHECK_TYPE(((xiaotai_lease_snapshot_t *)0)->pending, uint32_t);
CHECK_TYPE(((xiaotai_lease_snapshot_t *)0)->held, uint32_t);
CHECK_TYPE(((xiaotai_lease_snapshot_t *)0)->returning, uint32_t);
CHECK_TYPE(((xiaotai_lease_snapshot_t *)0)->recovering, uint32_t);
CHECK_TYPE(((xiaotai_lease_event_t *)0)->key, xiaotai_lease_key_t);
CHECK_TYPE(((xiaotai_lease_event_t *)0)->resources, uint32_t);
CHECK_TYPE(((xiaotai_lease_event_t *)0)->change, xiaotai_lease_change_t);
CHECK(sizeof(xiaotai_lease_event_t) <= XIAOTAI_EVENT_DATA_MAX, "event payload must fit");
CHECK(XIAOTAI_LEASE_GRANTED == 0 && XIAOTAI_LEASE_RETURN_REQUESTED == 1 &&
      XIAOTAI_LEASE_RETURNED == 2 && XIAOTAI_LEASE_CANCELED == 3 &&
      XIAOTAI_LEASE_TIMED_OUT == 4 && XIAOTAI_LEASE_RECLAIMED == 5 &&
      XIAOTAI_LEASE_RECOVERED == 6, "v1 change codes");
#ifdef __cplusplus
CHECK(std::string_view(XIAOTAI_EVENT_LEASE_CHANGED) == "lease.changed", "change topic");
CHECK(std::string_view(XIAOTAI_EVENT_LEASE_IDLE) == "lease.idle", "idle topic");
#endif
