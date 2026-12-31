// SPDX-License-Identifier: MIT
/* Declaration-only coverage. No live or media implementation is linked. */
#include "xiaotai/live_provider.h"
#include "xiaotai/live_provider.h"
#include <stddef.h>

typedef xiaotai_live_system_hooks_t hooks_t;
typedef xiaotai_err_t (*guide_fn)(uint8_t, uint64_t, void *);

#ifdef __cplusplus
#include <type_traits>
#define CHECK(expr) static_assert((expr), #expr)
static_assert(std::is_same<decltype(hooks_t::on_local_guide), guide_fn>::value, "guide signature");
#else
#define CHECK(expr) _Static_assert((expr), #expr)
CHECK(_Generic(((hooks_t *)0)->on_local_guide, guide_fn: 1, default: 0));
#endif

/* Freeze the existing prefix in both station configurations. */
typedef struct {
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    xiaotai_err_t (*station_read)(live_station_t *);
    xiaotai_err_t (*station_row)(uint64_t, uint16_t, xiaotai_ui_wifi_row_t *);
    xiaotai_err_t (*station_submit)(const xiaotai_ui_request_t *, const xiaotai_ui_wifi_profile_t *);
#endif
    xiaotai_err_t (*reprovision)(void *);
    xiaotai_err_t (*factory_reset)(void *);
    xiaotai_err_t (*contacts_refresh)(void *);
    xiaotai_err_t (*on_setting_changed)(xiaotai_ui_setting_key_t, uint16_t, void *);
    void *ctx;
} prefix_t;

#define PREFIX(field) CHECK(offsetof(hooks_t, field) == offsetof(prefix_t, field))
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
PREFIX(station_read);
PREFIX(station_row);
PREFIX(station_submit);
#endif
PREFIX(reprovision);
PREFIX(factory_reset);
PREFIX(contacts_refresh);
PREFIX(on_setting_changed);
PREFIX(ctx);
CHECK(offsetof(hooks_t, on_local_guide) == sizeof(prefix_t));
CHECK(sizeof(hooks_t) == sizeof(prefix_t) + sizeof(guide_fn));
CHECK(XIAOTAI_LIVE_GUIDE_NONE == 0);
CHECK(XIAOTAI_LIVE_GUIDE_WECHAT_AUTHORIZATION == 1);
CHECK(XIAOTAI_LIVE_GUIDE_CANCEL == 2);
CHECK(XIAOTAI_LIVE_GUIDE_AP_PROVISIONING == 3);

int main(void)
{
#ifdef __cplusplus
    constexpr hooks_t hooks{};
    CHECK(hooks.on_local_guide == nullptr);
#else
    const hooks_t hooks = {0};
#endif
    return hooks.ctx != NULL || hooks.on_local_guide != NULL;
}
