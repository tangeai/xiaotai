// SPDX-License-Identifier: MIT
#include "bus_host.h"
#include "chip_suite.h"
#include "xiaotai/port/coprocessor.h"
#include <assert.h>
#include <stddef.h>
#include <string.h>

_Static_assert(XIAOTAI_CHIP_API_VERSION_MAJOR == 1 && XIAOTAI_CHIP_API_VERSION_MINOR >= 8 &&
               XIAOTAI_CHIP_COPROCESSOR == 10, "discovery ID");
_Static_assert(XIAOTAI_COPROCESSOR_API_VERSION_MAJOR == 1 &&
               XIAOTAI_COPROCESSOR_API_VERSION_MINOR == 0 &&
               XIAOTAI_COPROCESSOR_API_VERSION_PATCH == 0, "identity v1");
_Static_assert(sizeof(xiaotai_coprocessor_identity_t) == 40 + 4 * sizeof(char *), "v1 prefix");

static int ready;
static xiaotai_err_t wait_ready(uint32_t timeout_ms, uint32_t *chip_id)
{
    if (!chip_id) return XIAOTAI_ERR_INVALID_ARG;
    if (!ready && !timeout_ms) return XIAOTAI_ERR_TIMEOUT;
    ready = 1;
    *chip_id = 42;
    return XIAOTAI_OK;
}

static xiaotai_err_t identify(xiaotai_coprocessor_identity_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->struct_size < sizeof(*out)) return XIAOTAI_ERR_INVALID_SIZE;
    if (!out->project || !out->version || !out->platform || !out->protocol) return XIAOTAI_ERR_INVALID_ARG;
    if (!ready) return XIAOTAI_ERR_INVALID_STATE;
    if (out->capacity < sizeof("1.2.3")) return XIAOTAI_ERR_INVALID_SIZE;
    memcpy(out->protocol, "1.2.3", sizeof("1.2.3"));
    memcpy(out->project, "radio", sizeof("radio"));
    memcpy(out->version, "v2", sizeof("v2"));
    out->platform[0] = 0;
    memset(out->elf_sha256, 0xab, sizeof(out->elf_sha256));
    return XIAOTAI_OK;
}

int main(void)
{
    const uint32_t id = XIAOTAI_CHIP_COPROCESSOR;
    const xiaotai_chip_cap_t *absent = xiaotai_chip_query(id);
    assert(!absent && chip_check_cap(absent, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    xiaotai_chip_cap_t old = { .struct_size = sizeof(old), .id = XIAOTAI_CHIP_DISCOVERY,
                               .major = 1, .minor = 7 };
    assert(chip_check_cap(&old, XIAOTAI_CHIP_DISCOVERY, 8) == XIAOTAI_ERR_NOT_SUPPORTED);

    xiaotai_coprocessor_ops_t ops = {wait_ready, identify};
    xiaotai_chip_cap_t cap = {sizeof(cap), id, 1, 0, 0, XIAOTAI_COPROCESSOR_IDENTITY,
                              sizeof("radio"), sizeof(ops), &ops};
    assert(chip_check_cap(&cap, id, 0) == XIAOTAI_OK);
    assert(chip_check_cap(&cap, id, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    xiaotai_chip_cap_t bad = cap;
    bad.struct_size--;
    assert(chip_check_cap(&bad, id, 0) == XIAOTAI_ERR_INVALID_SIZE);
    bad = cap;
    bad.ops_size--;
    assert(chip_check_cap(&bad, id, 0) == XIAOTAI_ERR_INVALID_SIZE);
    bad = cap;
    bad.major++;
    assert(chip_check_cap(&bad, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    bad = cap;
    bad.limit = 0;
    assert(chip_check_cap(&bad, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    bad = cap;
    bad.features = 0;
    assert(chip_check_cap(&bad, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    bad = cap;
    bad.ops = NULL;
    assert(chip_check_cap(&bad, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.identify = NULL;
    assert(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.identify = identify;
    ops.wait_ready = NULL;
    assert(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.wait_ready = wait_ready;
    cap.features |= 1U << 31;
    assert(chip_check_cap(&cap, id, 0) == XIAOTAI_OK);

    char text[4][sizeof("radio")] = {{0}};
    xiaotai_coprocessor_identity_t out = {sizeof(out), sizeof(text[0]), text[0], text[1], text[2], text[3], {0}};
    uint32_t chip = 99;
    assert(ops.wait_ready(1, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops.wait_ready(0, &chip) == XIAOTAI_ERR_TIMEOUT && chip == 99);
    assert(ops.identify(&out) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops.wait_ready(1, &chip) == XIAOTAI_OK && chip == 42);
    assert(ops.wait_ready(0, &chip) == XIAOTAI_OK);
    assert(ops.identify(NULL) == XIAOTAI_ERR_INVALID_ARG);
    out.struct_size--;
    assert(ops.identify(&out) == XIAOTAI_ERR_INVALID_SIZE);
    out.struct_size++;
    out.protocol = NULL;
    assert(ops.identify(&out) == XIAOTAI_ERR_INVALID_ARG);
    out.protocol = text[3];
    out.capacity--;
    assert(ops.identify(&out) == XIAOTAI_ERR_INVALID_SIZE && !out.project[0]);
    out.capacity++;
    assert(ops.identify(&out) == XIAOTAI_OK && !strcmp(out.protocol, "1.2.3"));
    assert(!strcmp(out.project, "radio") && !strcmp(out.version, "v2") && !out.platform[0]);
    assert(out.elf_sha256[31] == 0xab);
    return 0;
}
