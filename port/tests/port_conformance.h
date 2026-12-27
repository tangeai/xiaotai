// SPDX-License-Identifier: MIT
#pragma once
#include "chip_suite.h"
#include <stddef.h>

/* Validate every advertised family. The fixture additionally names the
 * capabilities whose absence would be a regression for this build. */
typedef struct {
    uint32_t id, minor, features;
    int (*run)(void); /* optional behavior probe after validating the table */
} port_requirement_t;

int port_conformance(xiaotai_chip_query_t query, const port_requirement_t *required, size_t count);
