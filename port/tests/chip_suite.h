// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

/* All entry points return zero on success. Run each case on a reset fixture.
 * On a failed assertion stop the fixture externally before reclaiming storage. */
xiaotai_err_t chip_check_cap(const xiaotai_chip_cap_t *cap, uint32_t id, uint32_t minor);

typedef struct {
    uint32_t controller, native_cs, hz;
    void *ctx;
    xiaotai_err_t (*select_external)(void *ctx, uint32_t active);
    uint32_t (*clocked_bytes)(void *ctx);
} chip_spi_fixture_t;

int chip_check_spi(const xiaotai_chip_cap_t *cap, const chip_spi_fixture_t *fixture);

typedef struct {
    xiaotai_stream_config_t config;
    xiaotai_buffer_t info;
    const uint8_t *input, *reference;
    uint8_t *output;
    uint32_t capacity;
    void *ctx;
    uint32_t (*returns)(void *ctx);
    void (*complete)(void *ctx);
    xiaotai_err_t expected_result;
} chip_stream_fixture_t;

/* Hold completion until complete(). Run submit modes twice, wait then cancel. */
int chip_check_stream(const xiaotai_chip_cap_t *cap, uint32_t id,
                      const chip_stream_fixture_t *fixture, int cancel);

#ifdef __cplusplus
}
#endif
