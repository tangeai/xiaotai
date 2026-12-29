// SPDX-License-Identifier: MIT
#include "bus_host.h"
#include "coprocessor_host.h"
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

int main(void)
{
    const uint32_t id = XIAOTAI_CHIP_COPROCESSOR;
    const xiaotai_chip_cap_t *absent = xiaotai_chip_query(id);
    assert(!absent && chip_check_cap(absent, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    xiaotai_chip_cap_t old = { .struct_size = sizeof(old), .id = XIAOTAI_CHIP_DISCOVERY,
                               .major = 1, .minor = 7 };
    assert(chip_check_cap(&old, XIAOTAI_CHIP_DISCOVERY, 8) == XIAOTAI_ERR_NOT_SUPPORTED);

    host_coprocessor_t sample = {.chip_id = 42, .ready_after_ms = 2, .project = "radio",
                                  .version = "v2", .protocol = "1.2.3"};
    memset(sample.elf_sha256, 0xab, sizeof(sample.elf_sha256));
    host_coprocessor_install(&sample);
    const xiaotai_chip_cap_t *actual = xiaotai_chip_query(id);
    assert(chip_check_cap(actual, id, 0) == XIAOTAI_OK);
    xiaotai_coprocessor_ops_t ops = *(const xiaotai_coprocessor_ops_t *)actual->ops;
    xiaotai_chip_cap_t cap = *actual;
    cap.ops = &ops;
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
    ops = *(const xiaotai_coprocessor_ops_t *)actual->ops;
    ops.wait_ready = NULL;
    assert(chip_check_cap(&cap, id, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops = *(const xiaotai_coprocessor_ops_t *)actual->ops;
    cap.features |= 1U << 31;
    assert(chip_check_cap(&cap, id, 0) == XIAOTAI_OK);

    char text[4][sizeof("radio")];
    memset(text, 0x55, sizeof(text));
    xiaotai_coprocessor_identity_t out = {sizeof(out), sizeof(text[0]), text[0], text[1], text[2], text[3], {0}};
    uint32_t chip = 99;
    assert(ops.wait_ready(1, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops.wait_ready(0, &chip) == XIAOTAI_ERR_TIMEOUT && chip == 99);
    assert(ops.identify(&out) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops.wait_ready(1, &chip) == XIAOTAI_ERR_TIMEOUT && chip == 99);
    assert(ops.wait_ready(UINT32_MAX, &chip) == XIAOTAI_OK && chip == 42);
    assert(ops.wait_ready(0, &chip) == XIAOTAI_OK);
    assert(ops.identify(NULL) == XIAOTAI_ERR_INVALID_ARG);
    out.struct_size--;
    assert(ops.identify(&out) == XIAOTAI_ERR_INVALID_SIZE);
    out.struct_size++;
    out.protocol = NULL;
    assert(ops.identify(&out) == XIAOTAI_ERR_INVALID_ARG);
    out.protocol = text[3];
    memset(out.elf_sha256, 0x55, sizeof(out.elf_sha256));
    out.capacity--;
    assert(ops.identify(&out) == XIAOTAI_ERR_INVALID_SIZE);
    for (size_t i = 0; i < sizeof(text); ++i) assert(((char *)text)[i] == 0x55);
    for (size_t i = 0; i < 32; ++i) assert(out.elf_sha256[i] == 0x55);
    out.capacity++;
    assert(ops.identify(&out) == XIAOTAI_OK && !strcmp(out.protocol, "1.2.3"));
    assert(!strcmp(out.project, "radio") && !strcmp(out.version, "v2") && !out.platform[0]);
    assert(out.elf_sha256[31] == 0xab);
    struct { xiaotai_coprocessor_identity_t v1; uint32_t tail; } future = {out, 123};
    future.v1.struct_size = sizeof(future);
    assert(ops.identify(&future.v1) == XIAOTAI_OK && future.tail == 123);
    char *required[] = {sample.project, sample.version, sample.protocol};
    for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); ++i) {
        char first = required[i][0];
        required[i][0] = 0;
        assert(ops.identify(&out) == XIAOTAI_ERR_NOT_FOUND);
        assert(!strcmp(out.project, "radio") && !strcmp(out.version, "v2"));
        assert(!strcmp(out.protocol, "1.2.3") && out.elf_sha256[31] == 0xab);
        required[i][0] = first;
    }
    memset(sample.project, 'a', sizeof(sample.project));
    char wide[4][33];
    assert(actual->limit == sizeof(wide[0]));
    xiaotai_coprocessor_identity_t full = {sizeof(full), actual->limit, wide[0], wide[1], wide[2], wide[3], {0}};
    assert(ops.identify(&full) == XIAOTAI_OK && strlen(full.project) == sizeof(sample.project));
    memset(sample.elf_sha256, 0, sizeof(sample.elf_sha256));
    assert(ops.identify(&full) == XIAOTAI_OK);
    for (size_t i = 0; i < sizeof(full.elf_sha256); ++i) assert(full.elf_sha256[i] == 0);
    assert(ops.identify(&out) == XIAOTAI_ERR_INVALID_SIZE && out.elf_sha256[31] == 0xab);
    sample.read_error = XIAOTAI_ERR_TIMEOUT;
    assert(ops.identify(&out) == XIAOTAI_ERR_TIMEOUT);
    sample.read_error = XIAOTAI_ERR_INVALID_STATE;
    assert(ops.identify(&out) == XIAOTAI_ERR_INVALID_STATE);
    sample.read_error = XIAOTAI_OK;
    assert(ops.identify(&out) == XIAOTAI_ERR_INVALID_STATE);
    host_coprocessor_install(NULL);
    assert(!xiaotai_chip_query(id));
    return 0;
}
