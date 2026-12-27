// SPDX-License-Identifier: MIT
#include "port_conformance.h"
#include <stdio.h>

int port_conformance(xiaotai_chip_query_t query, const port_requirement_t *required, size_t count)
{
    if (!query || (count && !required) ||
        chip_check_cap(query(XIAOTAI_CHIP_DISCOVERY), XIAOTAI_CHIP_DISCOVERY, 0) ||
        query(UINT32_MAX)) return 1;

    for (uint32_t id = 0; id <= XIAOTAI_CHIP_SLEEP; ++id) {
        const xiaotai_chip_cap_t *cap = query(id);
        if (cap != query(id) || (cap && chip_check_cap(cap, id, 0))) {
            fprintf(stderr, "Invalid port capability %u\n", (unsigned)id);
            return 1;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        const port_requirement_t *r = &required[i];
        const xiaotai_chip_cap_t *cap = query(r->id);
        if (chip_check_cap(cap, r->id, r->minor) || (cap->features & r->features) != r->features) {
            fprintf(stderr, "Missing port capability %u or required features\n", (unsigned)r->id);
            return 1;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        if (required[i].run && required[i].run()) {
            fprintf(stderr, "Port behavior failed for %u\n", (unsigned)required[i].id);
            return 1;
        }
    }
    return 0;
}
