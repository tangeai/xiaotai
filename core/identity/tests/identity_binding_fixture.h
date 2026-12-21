// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/identity.h"

/* Test assembly only. The identity component supplies the actual operations. */
typedef struct {
    xiaotai_err_t (*read)(char *, size_t, char *, size_t);
    xiaotai_err_t (*install)(const char *, const char *);
    xiaotai_err_t (*check)(const char *, const char *);
    xiaotai_err_t (*hold)(const char *, const char *);
    void (*release)(void);
} identity_binding_fixture_t;
extern const identity_binding_fixture_t identity_binding_fixture;
