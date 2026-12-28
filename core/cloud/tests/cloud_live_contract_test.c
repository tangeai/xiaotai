// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_live.h"
#include "xiaotai/cloud_live.h"
#include <stddef.h>

#ifdef __cplusplus
#include <type_traits>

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
TYPE(&xiaotai_cloud_live_surface, xiaotai_err_t (*)(const xiaotai_cloud_live_surface_t *));
TYPE(&xiaotai_cloud_live_reset, xiaotai_err_t (*)(void));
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

typedef xiaotai_cloud_live_surface_t surface_t;
TYPE(&((surface_t *)0)->open, int (**)(xiaotai_ui_surface_t *));
TYPE(&((surface_t *)0)->install, xiaotai_err_t (**)(const xiaotai_ui_surface_t *,
                                                   xiaotai_live_video_generation_fn,
                                                   xiaotai_live_video_copy_fn));
TYPE(&((surface_t *)0)->uninstall, void (**)(void));
TYPE(&((surface_t *)0)->close, void (**)(void));
TYPE(&((surface_t *)0)->generation, xiaotai_live_video_generation_fn *);
TYPE(&((surface_t *)0)->copy, xiaotai_live_video_copy_fn *);
CHECK(offsetof(surface_t, open) == 0 && offsetof(surface_t, install) == sizeof(void (*)(void)) &&
      offsetof(surface_t, uninstall) == 2 * sizeof(void (*)(void)) &&
      offsetof(surface_t, close) == 3 * sizeof(void (*)(void)) &&
      offsetof(surface_t, generation) == 4 * sizeof(void (*)(void)) &&
      offsetof(surface_t, copy) == 5 * sizeof(void (*)(void)) &&
      sizeof(surface_t) == 6 * sizeof(void (*)(void)), "surface callback layout");

#ifdef __cplusplus
/* A matching pointer type alone cannot detect lost C linkage. */
extern "C" {
xiaotai_err_t xiaotai_live_station_bind(const xiaotai_station_service_t *);
xiaotai_err_t xiaotai_cloud_live_begin(const xiaotai_station_service_t *);
xiaotai_err_t xiaotai_cloud_live_prepare(const xiaotai_cloud_live_input_t *,
                                         xiaotai_module_t *, xiaotai_module_t *);
xiaotai_err_t xiaotai_cloud_live_finish(xiaotai_err_t);
xiaotai_cloud_live_health_t xiaotai_cloud_live_health(void);
xiaotai_err_t xiaotai_live_start_last_error(void);
xiaotai_err_t xiaotai_cloud_live_surface(const xiaotai_cloud_live_surface_t *);
xiaotai_err_t xiaotai_cloud_live_reset(void);
void xiaotai_live_start_reset(void);
}
#endif
