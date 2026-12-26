// SPDX-License-Identifier: MIT
#pragma once
/* Private assembly hooks for the business worker. No storage types escape.
 * Read returns NOT_FOUND only for a writable first-binding state. Install
 * returns INVALID_RESPONSE on conflict, never replacing a valid identity. */
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

xiaotai_err_t first_identity_read(char *id, size_t id_cap, char *key, size_t key_cap);
xiaotai_err_t first_identity_install(const char *id, const char *key);
/* Signed grant only. Reject a stale signing generation before any write. */
xiaotai_err_t first_identity_replace(uint32_t generation, const char *id, const char *key);
/* Binding worker only, before rereading the signing pair and generation
 * after a failed replacement. Synchronous; never call from storage done. */
xiaotai_err_t first_identity_recover(void);
xiaotai_err_t first_identity_check(const char *id, const char *key);

/* Hold the verified storage generation through the entire publish operation.
 * A successful hold must be released once by the same serialized worker. */
xiaotai_err_t first_identity_hold(const char *id, const char *key);
void first_identity_release(void);
