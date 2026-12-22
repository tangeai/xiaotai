// SPDX-License-Identifier: MIT
/* Compile only. No backend, registration or production definitions. */
#include "xiaotai/live_business.h"
#include <stddef.h>

#ifdef __cplusplus
#define CHECK static_assert
#else
#define CHECK _Static_assert
#endif

CHECK(XIAOTAI_LIVE_CONFIG_VERSION == 1 && sizeof(xiaotai_live_config_t) == 12, "owner config ABI");
CHECK(offsetof(xiaotai_live_config_t, ring_timeout_ms) == 4 &&
      offsetof(xiaotai_live_config_t, answer_timeout_ms) == 8, "independent owner deadlines");
CHECK(sizeof(((xiaotai_live_config_t *)0)->ring_timeout_ms) == 4, "ring deadline");
CHECK(sizeof(((xiaotai_live_config_t *)0)->answer_timeout_ms) == 4, "answer deadline");
CHECK(sizeof(&xiaotai_live_register) > 0, "registration");
CHECK(sizeof(&xiaotai_live_first_bind_start) > 0, "production first binding");

#ifdef __cplusplus
extern "C" {
#endif
xiaotai_err_t xiaotai_live_register(const xiaotai_live_config_t *);
xiaotai_err_t xiaotai_live_first_bind_start(uint64_t);
#ifdef __cplusplus
}
#endif
