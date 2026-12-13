#ifndef XIAOTAI_DESKTOP_THING_IDENTITY_H
#define XIAOTAI_DESKTOP_THING_IDENTITY_H

#include "desktop_thing_http.h"
#include <stddef.h>

typedef enum {
    DESKTOP_IDENTITY_ERROR,
    DESKTOP_IDENTITY_MISSING,
    DESKTOP_IDENTITY_FOUND,
} desktop_identity_result_t;

/* The platform stores the install ID and the device credentials atomically
 * as one record. MISSING permits creation, ERROR does not. */
desktop_identity_result_t desktop_identity_load(desktop_thing_identity_t *identity);
#ifdef __APPLE__
/* Foreground only, following a deliberate tap. Never used during auto-retry. */
desktop_identity_result_t desktop_identity_authorize(desktop_thing_identity_t *identity);
#endif
bool desktop_identity_save(const desktop_thing_identity_t *identity);
bool desktop_identity_clear(void);
bool desktop_identity_decode(desktop_thing_identity_t *identity, const void *bytes, size_t size);
bool desktop_identity_valid(const desktop_thing_identity_t *identity);

#endif
