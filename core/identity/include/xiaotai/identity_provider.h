// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Serialized binding worker only. NOT_FOUND permits a first install.
 * A conflicting install returns INVALID_RESPONSE without replacing the
 * verified identity. Wipe the caller's key buffer after use. */
xiaotai_err_t first_identity_read(char *id, size_t id_cap, char *key, size_t key_cap);
xiaotai_err_t first_identity_install(const char *id, const char *key);
/* Signed grant only. Reject a stale signing generation before any write. */
xiaotai_err_t first_identity_replace(uint32_t generation, const char *id, const char *key);
/* Binding worker only, before rereading the signing pair and generation
 * after a failed replacement. Synchronous; never call from storage done. */
xiaotai_err_t first_identity_recover(void);

/* Hold the verified storage generation through the entire publish operation.
 * A successful hold must be released once by the same serialized worker. */
xiaotai_err_t first_identity_hold(const char *id, const char *key);
void first_identity_release(void);

/* Initialize local preferences before the live UI starts. */
xiaotai_err_t live_choices_configure(void);

#ifdef __cplusplus
}
#endif
