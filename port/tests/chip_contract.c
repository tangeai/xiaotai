// SPDX-License-Identifier: MIT
#include "xiaotai/port/chip.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/spi.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/pwm.h"
#include "xiaotai/port/pcm.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/codec.h"
#include "xiaotai/port/ota.h"
#include "xiaotai/port/sleep.h"
#include <stddef.h>

#ifdef __cplusplus
#define CHECK_LAYOUT static_assert
#define ALIGN alignof
#else
#define CHECK_LAYOUT _Static_assert
#define ALIGN _Alignof
#endif

#define TABLE(name, count) \
    CHECK_LAYOUT(sizeof(xiaotai_##name##_ops_t) == (count) * sizeof(void *), #name); \
    CHECK_LAYOUT(ALIGN(xiaotai_##name##_ops_t) == ALIGN(void *), #name)
TABLE(i2c, 3);
TABLE(spi, 3);
TABLE(gpio, 8);
TABLE(pwm, 3);
TABLE(stream, 7);
TABLE(pcm, 7);
TABLE(camera, 7);
TABLE(display, 7);
TABLE(codec, 7);
CHECK_LAYOUT(sizeof(xiaotai_spi_segment_t) == 2 * sizeof(void *) + 8, "segment stride");
CHECK_LAYOUT(sizeof(xiaotai_gpio_provider_t) == 5 * sizeof(void *), "provider");
CHECK_LAYOUT(ALIGN(xiaotai_buffer_t) == ALIGN(uint64_t), "timestamp alignment");
CHECK_LAYOUT(sizeof(xiaotai_chip_cap_t) == 32 + sizeof(void *), "cap size");
TABLE(ota, 8);
TABLE(sleep, 2);
CHECK_LAYOUT(sizeof(xiaotai_err_t) == 4, "status");
CHECK_LAYOUT(offsetof(xiaotai_chip_cap_t, ops) == 32, "descriptor prefix");
CHECK_LAYOUT(sizeof(xiaotai_stream_config_t) == 32, "config");
CHECK_LAYOUT(offsetof(xiaotai_buffer_t, timestamp_us) == 8, "timestamp");
CHECK_LAYOUT(sizeof(xiaotai_buffer_t) == 40, "buffer");
CHECK_LAYOUT(XIAOTAI_I2C_API_VERSION_MAJOR == 1U, "i2c major");

static xiaotai_err_t transfer(xiaotai_i2c_t *bus, uint32_t address,
                              const uint8_t *tx, uint32_t written,
                              uint8_t *rx, uint32_t read_len, uint32_t timeout_ms)
{
    (void)bus;
    (void)timeout_ms;
    if (address < 8 || address > 0x77 || (!written && !read_len) ||
        (written && !tx) || (read_len && !rx))
        return XIAOTAI_ERR_INVALID_ARG;
    return XIAOTAI_OK;
}

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static const xiaotai_chip_cap_t discovery = {
        sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_DISCOVERY,
        XIAOTAI_CHIP_API_VERSION_MAJOR, XIAOTAI_CHIP_API_VERSION_MINOR,
        XIAOTAI_CHIP_API_VERSION_PATCH, 0, 0, 0, NULL
    };
    return id == XIAOTAI_CHIP_DISCOVERY ? &discovery : NULL;
}

static xiaotai_err_t wait_job(xiaotai_job_t *job, uint32_t timeout_ms,
                              xiaotai_err_t *result, uint32_t *produced)
{
    (void)job;
    if (!timeout_ms) return XIAOTAI_ERR_TIMEOUT;
    *result = XIAOTAI_ERR_INVALID_RESPONSE;
    *produced = 0;
    return XIAOTAI_OK;
}

static xiaotai_err_t consume(const xiaotai_chip_cap_t *cap, uint32_t minor)
{
    if (!cap) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->struct_size < offsetof(xiaotai_chip_cap_t, ops) + sizeof(cap->ops))
        return XIAOTAI_ERR_INVALID_SIZE;
    if (cap->id != XIAOTAI_CHIP_I2C || cap->major != XIAOTAI_I2C_API_VERSION_MAJOR ||
        cap->minor < minor || !cap->ops) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->ops_size < sizeof(xiaotai_i2c_ops_t)) return XIAOTAI_ERR_INVALID_SIZE;
    const xiaotai_i2c_ops_t *ops = (const xiaotai_i2c_ops_t *)cap->ops;
    return ops->transfer ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED;
}

#define REQUIRE(expr) do { if (!(expr)) return __LINE__; } while (0)
int main(void)
{
    xiaotai_chip_query_t lookup = query;
    REQUIRE(lookup(XIAOTAI_CHIP_DISCOVERY)->major == 1);
    REQUIRE(lookup(UINT32_MAX) == NULL);
    REQUIRE(lookup(XIAOTAI_CHIP_SLEEP) == NULL);
    const xiaotai_codec_ops_t codec = {NULL, NULL, NULL, NULL, wait_job, NULL, NULL};
    xiaotai_err_t result = XIAOTAI_FAIL;
    uint32_t bytes = 9;
    REQUIRE(codec.wait(NULL, 0, &result, &bytes) == XIAOTAI_ERR_TIMEOUT);
    REQUIRE(result == XIAOTAI_FAIL && bytes == 9);
    REQUIRE(codec.wait(NULL, UINT32_MAX, &result, &bytes) == XIAOTAI_OK);
    REQUIRE(result == XIAOTAI_ERR_INVALID_RESPONSE && bytes == 0);

    static const xiaotai_i2c_ops_t ops = {NULL, transfer, NULL};
    struct extended { xiaotai_chip_cap_t cap; uint32_t tail; };
    struct extended item = {{sizeof(struct extended), XIAOTAI_CHIP_I2C, 1, 1, 0,
                             UINT32_MAX, 256, sizeof(ops), &ops}, 42};
    xiaotai_chip_cap_t *cap = &item.cap;
    REQUIRE(consume(NULL, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    REQUIRE(consume(cap, 0) == XIAOTAI_OK);
    REQUIRE(consume(cap, 2) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap->major++;
    REQUIRE(consume(cap, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap->major--;
    cap->ops = NULL;
    REQUIRE(consume(cap, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap->ops = &ops;
    cap->ops_size--;
    REQUIRE(consume(cap, 0) == XIAOTAI_ERR_INVALID_SIZE);
    cap->ops_size++;
    cap->struct_size = sizeof(*cap) - 1;
    REQUIRE(consume(cap, 0) == XIAOTAI_ERR_INVALID_SIZE);
    uint8_t reg = 1, value = 0;
    REQUIRE(ops.transfer(NULL, 0x20, &reg, 1, &value, 1, 0) == XIAOTAI_OK);
    REQUIRE(ops.transfer(NULL, 0x80, &reg, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_ARG);
    REQUIRE(ops.transfer(NULL, 8, NULL, 1, NULL, 0, UINT32_MAX) == XIAOTAI_ERR_INVALID_ARG);
    REQUIRE(ops.transfer(NULL, 8, NULL, 0, NULL, 0, 0) == XIAOTAI_ERR_INVALID_ARG);
    return 0;
}
