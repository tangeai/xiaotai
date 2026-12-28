// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_live.h"
#include "xiaotai/cloud_live.h"
#include <stddef.h>

#ifdef __cplusplus
#include <type_traits>

/* A matching pointer type alone cannot detect lost C linkage. */
extern "C" {
xiaotai_err_t xiaotai_live_station_bind(const xiaotai_station_service_t *);
xiaotai_err_t xiaotai_cloud_live_begin(const xiaotai_station_service_t *);
xiaotai_err_t xiaotai_cloud_live_prepare(const xiaotai_cloud_live_input_t *,
                                         xiaotai_module_t *, xiaotai_module_t *);
xiaotai_err_t xiaotai_cloud_live_finish(xiaotai_err_t);
xiaotai_cloud_live_health_t xiaotai_cloud_live_health(void);
xiaotai_err_t xiaotai_live_start_last_error(void);
void xiaotai_live_start_reset(void);
}

#define CHECK static_assert
#define TYPE(expr, type) CHECK(std::is_same<decltype(expr), type>::value, #expr)
#else
#define CHECK _Static_assert
#define TYPE(expr, type) CHECK(_Generic((expr), type: 1, default: 0), #expr)
#endif

TYPE(&xiaotai_live_station_bind, xiaotai_err_t (*)(const xiaotai_station_service_t *));
TYPE(&xiaotai_cloud_live_begin, xiaotai_err_t (*)(const xiaotai_station_service_t *));
TYPE(&xiaotai_cloud_live_prepare, xiaotai_err_t (*)(const xiaotai_cloud_live_input_t *,
                                                  xiaotai_module_t *, xiaotai_module_t *));
TYPE(&xiaotai_cloud_live_finish, xiaotai_err_t (*)(xiaotai_err_t));
TYPE(&xiaotai_cloud_live_health, xiaotai_cloud_live_health_t (*)(void));
TYPE(&xiaotai_live_start_last_error, xiaotai_err_t (*)(void));
TYPE(&xiaotai_live_start_reset, void (*)(void));

typedef xiaotai_cloud_live_input_t input_t;
TYPE(&((input_t *)0)->available_needs, uint32_t *);
TYPE(&((input_t *)0)->url, char (*)[256]);
CHECK(XIAOTAI_CLOUD_LIVE_URL_MAX == 256U, "URL includes terminator");
CHECK(sizeof(input_t) == 260 && offsetof(input_t, available_needs) == 0 &&
      offsetof(input_t, url) == 4, "startup input layout");

typedef xiaotai_cloud_live_health_t health_t;
TYPE(&((health_t *)0)->startup, uint8_t *);
TYPE(&((health_t *)0)->binding, uint8_t *);
TYPE(&((health_t *)0)->profile_accepted, uint8_t *);
CHECK(sizeof(health_t) == 3 && offsetof(health_t, startup) == 0 &&
      offsetof(health_t, binding) == 1 && offsetof(health_t, profile_accepted) == 2,
      "health layout");
CHECK(XIAOTAI_CLOUD_LIVE_PENDING == 0 && XIAOTAI_CLOUD_LIVE_STARTED == 1 &&
      XIAOTAI_CLOUD_LIVE_FAILED == 2, "startup states");
CHECK(XIAOTAI_CLOUD_LIVE_UNKNOWN == 0 && XIAOTAI_CLOUD_LIVE_UNBOUND == 1 &&
      XIAOTAI_CLOUD_LIVE_BOUND == 2, "initial binding states");
