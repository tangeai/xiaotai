// SPDX-License-Identifier: MIT
#include "bus_internal.h"
#include "xiaotai/port/mqtt.h"
#define VERSION(f)                                                                                      \
    XIAOTAI_##f##_API_VERSION_MAJOR, XIAOTAI_##f##_API_VERSION_MINOR, XIAOTAI_##f##_API_VERSION_PATCH
#define META(id, f, bits) {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_##id, VERSION(f), bits, 0, 0, NULL}
#define BUS(f, bits, max, table)                                                                        \
    {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_##f, VERSION(f), bits, max, sizeof(table), &table}
static const xiaotai_chip_cap_t caps[] = {
    META(DISCOVERY, CHIP, 0),
    META(SYSTEM, SYSTEM, 0),
#ifdef BUS_WIFI
    META(NETWORK, NETWORK, XIAOTAI_CHIP_NETWORK_TLS | XIAOTAI_CHIP_NETWORK_WIFI),
#else
    META(NETWORK, NETWORK, XIAOTAI_CHIP_NETWORK_TLS),
#endif
    META(STORAGE, STORAGE, XIAOTAI_CHIP_STORAGE_KV),
    META(HTTP, HTTP, 0),
#if !defined(ESP_PLATFORM) || defined(BUS_NATIVE_MQTT)
    META(MQTT, MQTT, 0),
#endif
    BUS(I2C, 0, BUS_BYTES, bus_i2c),
    BUS(SPI, 0, BUS_BYTES, bus_spi),
    BUS(GPIO, XIAOTAI_GPIO_TASK | XIAOTAI_GPIO_VIRTUAL, BUS_VIRTUAL, bus_gpio),
    BUS(PWM, 0, PWM_LIMIT, bus_pwm)};
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
    for (uint32_t i = 0; i < sizeof(caps) / sizeof(*caps); ++i)
        if (caps[i].id == id)
            return &caps[i];
    return NULL;
}
