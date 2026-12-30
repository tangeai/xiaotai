// SPDX-License-Identifier: Apache-2.0
#include "gc2145.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"
#include <stddef.h>

enum { ADDRESS = 0x3c, PAGE = 0xfe, OUTPUT = 0xf2 };

// VGA RGB565 BE register data adapted from esp_cam_sensor
// espressif/esp-video-components @ 45aa0fd2b4dada59e2a4ab5660935a0d841c1955
// gc2145_dvp_8bit_20Minput_640x480_rgb565_be_15fps_windowing.h
// SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
// Reset and delay handled separately; both output enables kept off until
// explicit stream start. Preserve repeated writes to the ISP data ports.
static const uint8_t mode[][2] = {
    {0xfc, 0x06}, {0xf6, 0x00}, {0xf7, 0x1d}, {0xf8, 0x84}, {0xfa, 0x00},
    {0xf9, 0xfe}, {0xfd, 0x00}, {0xc2, 0x00}, {0xf2, 0x00},
    {PAGE, 0x00}, {0x03, 0x04}, {0x04, 0x62}, {0x05, 0x01}, {0x06, 0x56},
    {0x09, 0x00}, {0x0a, 0x00}, {0x0b, 0x00}, {0x0c, 0x00}, {0x0d, 0x04},
    {0x0e, 0xc0}, {0x0f, 0x06}, {0x10, 0x52}, {0x12, 0x2e}, {0x17, 0x14},
    {0x18, 0x22}, {0x19, 0x0f}, {0x1a, 0x01}, {0x1b, 0x4b}, {0x1c, 0x07},
    {0x1d, 0x10}, {0x1e, 0x88}, {0x1f, 0x78}, {0x20, 0x03}, {0x21, 0x40},
    {0x22, 0xa0}, {0x24, 0x1e}, {0x25, 0x01}, {0x26, 0x10}, {0x2d, 0x60},
    {0x30, 0x01}, {0x31, 0x90}, {0x33, 0x06}, {0x34, 0x01}, {0x80, 0xff},
    {0x81, 0x24}, {0x82, 0xfa}, {0x83, 0x00}, {0x84, 0x06}, {0x86, 0x03},
    {0x88, 0x03}, {0x89, 0x03}, {0x85, 0x30}, {0x8a, 0x00}, {0x8b, 0x00},
    {0xb0, 0x55}, {0xc3, 0x00}, {0xc4, 0x80}, {0xc5, 0x90}, {0xc6, 0x38},
    {0xc7, 0x40}, {0xec, 0x06}, {0xed, 0x04}, {0xee, 0x60}, {0xef, 0x90},
    {0xb6, 0x01}, {0x90, 0x01}, {0x91, 0x00}, {0x92, 0x00}, {0x93, 0x00},
    {0x94, 0x00}, {0x95, 0x04}, {0x96, 0xb0}, {0x97, 0x06}, {0x98, 0x40},
    {0x18, 0x02}, {0x40, 0x42}, {0x41, 0x00}, {0x43, 0x54}, {0x5e, 0x00},
    {0x5f, 0x00}, {0x60, 0x00}, {0x61, 0x00}, {0x62, 0x00}, {0x63, 0x00},
    {0x64, 0x00}, {0x65, 0x00}, {0x66, 0x20}, {0x67, 0x20}, {0x68, 0x20},
    {0x69, 0x20}, {0x76, 0x00}, {0x6a, 0x00}, {0x6b, 0x00}, {0x6c, 0x3e},
    {0x6d, 0x3e}, {0x6e, 0x3f}, {0x6f, 0x3f}, {0x70, 0x00}, {0x71, 0x00},
    {0x76, 0x00}, {0x72, 0xf0}, {0x7e, 0x3c}, {0x7f, 0x00},
    {PAGE, 0x02}, {0x48, 0x15}, {0x49, 0x00}, {0x4b, 0x0b},
    {PAGE, 0x00},
    {PAGE, 0x01}, {0x01, 0x04}, {0x02, 0xc0}, {0x03, 0x04}, {0x04, 0x90},
    {0x05, 0x30}, {0x06, 0x90}, {0x07, 0x20}, {0x08, 0x70}, {0x09, 0x00},
    {0x0a, 0xc2}, {0x0b, 0x11}, {0x0c, 0x10}, {0x13, 0x40}, {0x17, 0x00},
    {0x1c, 0x11}, {0x1e, 0x61}, {0x1f, 0x30}, {0x20, 0x40}, {0x22, 0x80},
    {0x23, 0x20},
    {PAGE, 0x02}, {0x0f, 0x04},
    {PAGE, 0x01}, {0x12, 0x35}, {0x15, 0x50}, {0x10, 0x31}, {0x3e, 0x28},
    {0x3f, 0xe0}, {0x40, 0x20}, {0x41, 0x0f},
    {PAGE, 0x02}, {0x0f, 0x05},
    {PAGE, 0x02}, {0x90, 0x6c}, {0x91, 0x03}, {0x92, 0xc8}, {0x94, 0x66},
    {0x95, 0xb5}, {0x97, 0x64}, {0xa2, 0x11},
    {PAGE, 0x00},
    {PAGE, 0x02}, {0x80, 0xc1}, {0x81, 0x08}, {0x82, 0x08}, {0x83, 0x08},
    {0x84, 0x0a}, {0x86, 0xf0}, {0x87, 0x50}, {0x88, 0x15}, {0x89, 0x50},
    {0x8a, 0x30}, {0x8b, 0x10},
    {PAGE, 0x01}, {0x21, 0x14},
    {PAGE, 0x02}, {0xa3, 0x40}, {0xa4, 0x20}, {0xa5, 0x40}, {0xa6, 0x80},
    {0xab, 0x40}, {0xae, 0x0c}, {0xb3, 0x34}, {0xb4, 0x44}, {0xb6, 0x38},
    {0xb7, 0x02}, {0xb9, 0x30}, {0x3c, 0x08}, {0x3d, 0x30}, {0x4b, 0x0d},
    {0x4c, 0x20},
    {PAGE, 0x00},
    {PAGE, 0x02}, {0x10, 0x10}, {0x11, 0x15}, {0x12, 0x1a}, {0x13, 0x1f},
    {0x14, 0x2c}, {0x15, 0x39}, {0x16, 0x45}, {0x17, 0x54}, {0x18, 0x69},
    {0x19, 0x7d}, {0x1a, 0x8f}, {0x1b, 0x9d}, {0x1c, 0xa9}, {0x1d, 0xbd},
    {0x1e, 0xcd}, {0x1f, 0xd9}, {0x20, 0xe3}, {0x21, 0xea}, {0x22, 0xef},
    {0x23, 0xf5}, {0x24, 0xf9}, {0x25, 0xff},
    {PAGE, 0x02}, {0x26, 0x0f}, {0x27, 0x14}, {0x28, 0x19}, {0x29, 0x1e},
    {0x2a, 0x27}, {0x2b, 0x33}, {0x2c, 0x3b}, {0x2d, 0x45}, {0x2e, 0x59},
    {0x2f, 0x69}, {0x30, 0x7c}, {0x31, 0x89}, {0x32, 0x98}, {0x33, 0xae},
    {0x34, 0xc0}, {0x35, 0xcf}, {0x36, 0xda}, {0x37, 0xe2}, {0x38, 0xe9},
    {0x39, 0xf3}, {0x3a, 0xf9}, {0x3b, 0xff},
    {PAGE, 0x02}, {0xd1, 0x30}, {0xd2, 0x30}, {0xd3, 0x45}, {0xdd, 0x14},
    {0xde, 0x86}, {0xed, 0x01}, {0xee, 0x28}, {0xef, 0x30}, {0xd8, 0xd8},
    {PAGE, 0x01}, {0xa1, 0x80}, {0xa2, 0x80}, {0xa4, 0x00}, {0xa5, 0x00},
    {0xa6, 0x70}, {0xa7, 0x00}, {0xa8, 0x77}, {0xa9, 0x77}, {0xaa, 0x1f},
    {0xab, 0x0d}, {0xac, 0x19}, {0xad, 0x24}, {0xae, 0x0e}, {0xaf, 0x1d},
    {0xb0, 0x12}, {0xb1, 0x0c}, {0xb2, 0x06}, {0xb3, 0x13}, {0xb4, 0x10},
    {0xb5, 0x0c}, {0xb6, 0x6a}, {0xb7, 0x46}, {0xb8, 0x40}, {0xb9, 0x0b},
    {0xba, 0x04}, {0xbb, 0x00}, {0xbc, 0x53}, {0xbd, 0x37}, {0xbe, 0x2d},
    {0xbf, 0x0a}, {0xc0, 0x0a}, {0xc1, 0x14}, {0xc2, 0x34}, {0xc3, 0x22},
    {0xc4, 0x18}, {0xc5, 0x23}, {0xc6, 0x0f}, {0xc7, 0x3c}, {0xc8, 0x20},
    {0xc9, 0x1f}, {0xca, 0x17}, {0xcb, 0x2d}, {0xcc, 0x12}, {0xcd, 0x20},
    {0xd0, 0x61}, {0xd1, 0x2f}, {0xd2, 0x39}, {0xd3, 0x45}, {0xd4, 0x2c},
    {0xd5, 0x21}, {0xd6, 0x64}, {0xd7, 0x2d}, {0xd8, 0x30}, {0xd9, 0x42},
    {0xda, 0x27}, {0xdb, 0x13},
    {PAGE, 0x00},
    {PAGE, 0x01}, {0x4f, 0x00}, {0x4f, 0x00}, {0x4b, 0x01}, {0x4f, 0x00},
    {0x4c, 0x01}, {0x4d, 0x6f}, {0x4e, 0x02}, {0x4c, 0x01}, {0x4d, 0x70},
    {0x4e, 0x02}, {0x4c, 0x01}, {0x4d, 0x8f}, {0x4e, 0x02}, {0x4c, 0x01},
    {0x4d, 0x90}, {0x4e, 0x02}, {0x4c, 0x01}, {0x4d, 0xed}, {0x4e, 0x33},
    {0x4c, 0x01}, {0x4d, 0xcd}, {0x4e, 0x33}, {0x4c, 0x01}, {0x4d, 0xec},
    {0x4e, 0x03}, {0x4c, 0x01}, {0x4d, 0x6c}, {0x4e, 0x03}, {0x4c, 0x01},
    {0x4d, 0x6d}, {0x4e, 0x03}, {0x4c, 0x01}, {0x4d, 0x6e}, {0x4e, 0x03},
    {0x4c, 0x01}, {0x4d, 0x8c}, {0x4e, 0x03}, {0x4c, 0x01}, {0x4d, 0x8d},
    {0x4e, 0x03}, {0x4c, 0x01}, {0x4d, 0x8e}, {0x4e, 0x03}, {0x4c, 0x01},
    {0x4d, 0xab}, {0x4e, 0x03}, {0x4c, 0x01}, {0x4d, 0xac}, {0x4e, 0x03},
    {0x4c, 0x01}, {0x4d, 0xad}, {0x4e, 0x03}, {0x4c, 0x01}, {0x4d, 0xae},
    {0x4e, 0x03}, {0x4c, 0x01}, {0x4d, 0xcb}, {0x4e, 0x03}, {0x4c, 0x01},
    {0x4d, 0xcc}, {0x4e, 0x03}, {0x4c, 0x01}, {0x4d, 0xce}, {0x4e, 0x03},
    {0x4c, 0x01}, {0x4d, 0xeb}, {0x4e, 0x03}, {0x4c, 0x01}, {0x4d, 0xec},
    {0x4e, 0x03}, {0x4c, 0x01}, {0x4d, 0xee}, {0x4e, 0x03}, {0x4c, 0x02},
    {0x4d, 0x0c}, {0x4e, 0x03}, {0x4c, 0x02}, {0x4d, 0x0d}, {0x4e, 0x03},
    {0x4c, 0x01}, {0x4d, 0xea}, {0x4e, 0x03}, {0x4c, 0x01}, {0x4d, 0xaf},
    {0x4e, 0x03}, {0x4c, 0x01}, {0x4d, 0xcf}, {0x4e, 0x03}, {0x4c, 0x01},
    {0x4d, 0xca}, {0x4e, 0x04}, {0x4c, 0x02}, {0x4d, 0x0b}, {0x4e, 0x05},
    {0x4c, 0x02}, {0x4d, 0xc8}, {0x4e, 0x06}, {0x4c, 0x02}, {0x4d, 0xa8},
    {0x4e, 0x06}, {0x4c, 0x02}, {0x4d, 0xa9}, {0x4e, 0x06}, {0x4c, 0x02},
    {0x4d, 0x89}, {0x4e, 0x06}, {0x4c, 0x02}, {0x4d, 0x69}, {0x4e, 0x06},
    {0x4c, 0x02}, {0x4d, 0x6a}, {0x4e, 0x06}, {0x4c, 0x02}, {0x4d, 0xc7},
    {0x4e, 0x07}, {0x4c, 0x02}, {0x4d, 0xe7}, {0x4e, 0x07}, {0x4c, 0x03},
    {0x4d, 0x07}, {0x4e, 0x07}, {0x4c, 0x02}, {0x4d, 0xe8}, {0x4e, 0x07},
    {0x4c, 0x02}, {0x4d, 0xe9}, {0x4e, 0x07}, {0x4c, 0x03}, {0x4d, 0x08},
    {0x4e, 0x07}, {0x4c, 0x03}, {0x4d, 0x09}, {0x4e, 0x07}, {0x4c, 0x03},
    {0x4d, 0x27}, {0x4e, 0x07}, {0x4c, 0x03}, {0x4d, 0x28}, {0x4e, 0x07},
    {0x4c, 0x03}, {0x4d, 0x29}, {0x4e, 0x07}, {0x4c, 0x03}, {0x4d, 0x47},
    {0x4e, 0x07}, {0x4c, 0x03}, {0x4d, 0x48}, {0x4e, 0x07}, {0x4c, 0x03},
    {0x4d, 0x49}, {0x4e, 0x07}, {0x4c, 0x03}, {0x4d, 0x67}, {0x4e, 0x07},
    {0x4c, 0x03}, {0x4d, 0x68}, {0x4e, 0x07}, {0x4c, 0x03}, {0x4d, 0x69},
    {0x4e, 0x07}, {0x4f, 0x01},
    {PAGE, 0x01}, {0x50, 0x80}, {0x51, 0xa8}, {0x52, 0x57}, {0x53, 0x38},
    {0x54, 0xc7}, {0x56, 0x0e}, {0x58, 0x08}, {0x5b, 0x00}, {0x5c, 0x74},
    {0x5d, 0x8b}, {0x61, 0xd3}, {0x62, 0xb5}, {0x63, 0x00}, {0x65, 0x04},
    {0x67, 0xb2}, {0x68, 0xac}, {0x69, 0x00}, {0x6a, 0xb2}, {0x6b, 0xac},
    {0x6c, 0xb2}, {0x6d, 0xac}, {0x6e, 0x40}, {0x6f, 0x18}, {0x73, 0x00},
    {0x70, 0x10}, {0x71, 0xe8}, {0x72, 0xc0}, {0x74, 0x01}, {0x75, 0x01},
    {0x7f, 0x08}, {0x76, 0x70}, {0x77, 0x58}, {0x78, 0xa0},
    {PAGE, 0x00},
    {PAGE, 0x02}, {0xc0, 0x01}, {0xC1, 0x50}, {0xc2, 0xF9}, {0xc3, 0x00},
    {0xc4, 0xe8}, {0xc5, 0x48}, {0xc6, 0xf0}, {0xC7, 0x50}, {0xc8, 0xf2},
    {0xc9, 0x00}, {0xcA, 0xE0}, {0xcB, 0x45}, {0xcC, 0xec}, {0xCd, 0x45},
    {0xce, 0xf0}, {0xcf, 0x00}, {0xe3, 0xf0}, {0xe4, 0x45}, {0xe5, 0xe8},
    {PAGE, 0x00}, {0xf2, 0x00},
    {PAGE, 0x00}, {0xf7, 0x1d}, {0xf8, 0x84}, {0x03, 0x04}, {0x04, 0xe2},
    {0x05, 0x01}, {0x06, 0x56}, {0x07, 0x00}, {0x08, 0x32},
    {PAGE, 0x01}, {0x25, 0x00}, {0x26, 0xFA}, {0x27, 0x01}, {0x28, 0xF4},
    {0x29, 0x02}, {0x2a, 0xEE}, {0x2b, 0x03}, {0x2c, 0xE8}, {0x2d, 0x05},
    {0x2e, 0xDC}, {0x3c, 0x30},
    {PAGE, 0x00},
    {PAGE, 0x00}, {0x18, 0x22},
    {PAGE, 0x02}, {0x40, 0xbf}, {0x46, 0xcf},
    {PAGE, 0x00}, {0xfa, 0x00}, {0xfd, 0x01}, {0xb6, 0x01},
    {PAGE, 0x00}, {0x99, 0x55}, {0x9a, 0x06}, {0x9b, 0x01}, {0x9c, 0x23},
    {0x9d, 0x00}, {0x9e, 0x00}, {0x9f, 0x01}, {0xa0, 0x23}, {0xa1, 0x00},
    {0xa2, 0x00}, {0x90, 0x01}, {0x91, 0x00}, {0x92, 0x00}, {0x93, 0x00},
    {0x94, 0x00}, {0x95, 0x01}, {0x96, 0xe0}, {0x97, 0x02}, {0x98, 0x80},
    {PAGE, 0x00}, {0xec, 0x01}, {0xed, 0x02}, {0xee, 0x30}, {0xef, 0x48},
    {PAGE, 0x01}, {0x74, 0x00},
    {PAGE, 0x01}, {0x01, 0x04}, {0x02, 0x60}, {0x03, 0x02}, {0x04, 0x48},
    {0x05, 0x18}, {0x06, 0x4c}, {0x07, 0x14}, {0x08, 0x36}, {0x0a, 0xc0},
    {0x21, 0x14},
    {PAGE, 0x00},
};

static xiaotai_err_t write_reg(gc2145_t *dev, uint8_t reg, uint8_t value, uint32_t ms)
{
    const uint8_t data[] = {reg, value};
    return dev->ops->transfer(dev->bus, ADDRESS, data, sizeof(data), NULL, 0, ms);
}

static xiaotai_err_t read_reg(gc2145_t *dev, uint8_t reg, uint8_t *value, uint32_t ms)
{
    return dev->ops->transfer(dev->bus, ADDRESS, &reg, 1, value, 1, ms);
}

static xiaotai_err_t output(gc2145_t *dev, bool enable, uint32_t ms)
{
    xiaotai_err_t err = write_reg(dev, PAGE, 0, ms);
    if (!err)
        err = write_reg(dev, OUTPUT, enable ? 0x0f : 0, ms);
    dev->state = err ? GC2145_RECOVER : (enable ? GC2145_RUNNING : GC2145_STANDBY);
    return err;
}

static xiaotai_err_t open_sensor(gc2145_t *dev, xiaotai_chip_query_t query,
                                 xiaotai_i2c_t *bus, uint32_t ms)
{
    if (!dev || !query || !bus)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state != GC2145_CLOSED)
        return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != XIAOTAI_I2C_API_VERSION_MAJOR || cap->limit < 2 ||
        !cap->ops || cap->ops_size < sizeof(xiaotai_i2c_ops_t))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_i2c_ops_t *ops = cap->ops;
    if (!ops->transfer)
        return XIAOTAI_ERR_NOT_SUPPORTED;

    gc2145_t sensor = {.ops = ops, .bus = bus};
    uint8_t high, low;
    xiaotai_err_t err = write_reg(&sensor, PAGE, 0, ms);
    if (!err)
        err = read_reg(&sensor, 0xf0, &high, ms);
    if (!err)
        err = read_reg(&sensor, 0xf1, &low, ms);
    if (err)
        return err;
    if (high != 0x21 || low != 0x45)
        return XIAOTAI_ERR_INVALID_RESPONSE;

    *dev = sensor;
    err = write_reg(dev, PAGE, 0xf0, ms);
    // Even a timed-out reset may have reached the device.
    xiaotai_delay_ms(16);
    for (size_t i = 0; !err && i < sizeof(mode) / sizeof(mode[0]); ++i)
        err = write_reg(dev, mode[i][0], mode[i][1], ms);
    if (!err)
        err = output(dev, false, ms);
    if (err) {
        // Keep the original error and retain ownership if rollback fails.
        dev->state = GC2145_RECOVER;
        (void)gc2145_close(dev, ms);
    }
    return err;
}

const gc2145_driver_t gc2145_driver = {"GC2145", open_sensor};

xiaotai_err_t gc2145_set_stream(gc2145_t *dev, bool enable, uint32_t ms)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state != GC2145_STANDBY && dev->state != GC2145_RUNNING)
        return XIAOTAI_ERR_INVALID_STATE;
    if (enable == (dev->state == GC2145_RUNNING))
        return XIAOTAI_OK;
    return output(dev, enable, ms);
}

xiaotai_err_t gc2145_close(gc2145_t *dev, uint32_t ms)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == GC2145_RUNNING || dev->state == GC2145_RECOVER) {
        xiaotai_err_t err = output(dev, false, ms);
        if (err)
            return err;
    }
    *dev = (gc2145_t){0};
    return XIAOTAI_OK;
}

/*

                                 Apache License
                           Version 2.0, January 2004
                        http://www.apache.org/licenses/

   TERMS AND CONDITIONS FOR USE, REPRODUCTION, AND DISTRIBUTION

   1. Definitions.

      "License" shall mean the terms and conditions for use, reproduction,
      and distribution as defined by Sections 1 through 9 of this document.

      "Licensor" shall mean the copyright owner or entity authorized by
      the copyright owner that is granting the License.

      "Legal Entity" shall mean the union of the acting entity and all
      other entities that control, are controlled by, or are under common
      control with that entity. For the purposes of this definition,
      "control" means (i) the power, direct or indirect, to cause the
      direction or management of such entity, whether by contract or
      otherwise, or (ii) ownership of fifty percent (50%) or more of the
      outstanding shares, or (iii) beneficial ownership of such entity.

      "You" (or "Your") shall mean an individual or Legal Entity
      exercising permissions granted by this License.

      "Source" form shall mean the preferred form for making modifications,
      including but not limited to software source code, documentation
      source, and configuration files.

      "Object" form shall mean any form resulting from mechanical
      transformation or translation of a Source form, including but
      not limited to compiled object code, generated documentation,
      and conversions to other media types.

      "Work" shall mean the work of authorship, whether in Source or
      Object form, made available under the License, as indicated by a
      copyright notice that is included in or attached to the work
      (an example is provided in the Appendix below).

      "Derivative Works" shall mean any work, whether in Source or Object
      form, that is based on (or derived from) the Work and for which the
      editorial revisions, annotations, elaborations, or other modifications
      represent, as a whole, an original work of authorship. For the purposes
      of this License, Derivative Works shall not include works that remain
      separable from, or merely link (or bind by name) to the interfaces of,
      the Work and Derivative Works thereof.

      "Contribution" shall mean any work of authorship, including
      the original version of the Work and any modifications or additions
      to that Work or Derivative Works thereof, that is intentionally
      submitted to Licensor for inclusion in the Work by the copyright owner
      or by an individual or Legal Entity authorized to submit on behalf of
      the copyright owner. For the purposes of this definition, "submitted"
      means any form of electronic, verbal, or written communication sent
      to the Licensor or its representatives, including but not limited to
      communication on electronic mailing lists, source code control systems,
      and issue tracking systems that are managed by, or on behalf of, the
      Licensor for the purpose of discussing and improving the Work, but
      excluding communication that is conspicuously marked or otherwise
      designated in writing by the copyright owner as "Not a Contribution."

      "Contributor" shall mean Licensor and any individual or Legal Entity
      on behalf of whom a Contribution has been received by Licensor and
      subsequently incorporated within the Work.

   2. Grant of Copyright License. Subject to the terms and conditions of
      this License, each Contributor hereby grants to You a perpetual,
      worldwide, non-exclusive, no-charge, royalty-free, irrevocable
      copyright license to reproduce, prepare Derivative Works of,
      publicly display, publicly perform, sublicense, and distribute the
      Work and such Derivative Works in Source or Object form.

   3. Grant of Patent License. Subject to the terms and conditions of
      this License, each Contributor hereby grants to You a perpetual,
      worldwide, non-exclusive, no-charge, royalty-free, irrevocable
      (except as stated in this section) patent license to make, have made,
      use, offer to sell, sell, import, and otherwise transfer the Work,
      where such license applies only to those patent claims licensable
      by such Contributor that are necessarily infringed by their
      Contribution(s) alone or by combination of their Contribution(s)
      with the Work to which such Contribution(s) was submitted. If You
      institute patent litigation against any entity (including a
      cross-claim or counterclaim in a lawsuit) alleging that the Work
      or a Contribution incorporated within the Work constitutes direct
      or contributory patent infringement, then any patent licenses
      granted to You under this License for that Work shall terminate
      as of the date such litigation is filed.

   4. Redistribution. You may reproduce and distribute copies of the
      Work or Derivative Works thereof in any medium, with or without
      modifications, and in Source or Object form, provided that You
      meet the following conditions:

      (a) You must give any other recipients of the Work or
          Derivative Works a copy of this License; and

      (b) You must cause any modified files to carry prominent notices
          stating that You changed the files; and

      (c) You must retain, in the Source form of any Derivative Works
          that You distribute, all copyright, patent, trademark, and
          attribution notices from the Source form of the Work,
          excluding those notices that do not pertain to any part of
          the Derivative Works; and

      (d) If the Work includes a "NOTICE" text file as part of its
          distribution, then any Derivative Works that You distribute must
          include a readable copy of the attribution notices contained
          within such NOTICE file, excluding those notices that do not
          pertain to any part of the Derivative Works, in at least one
          of the following places: within a NOTICE text file distributed
          as part of the Derivative Works; within the Source form or
          documentation, if provided along with the Derivative Works; or,
          within a display generated by the Derivative Works, if and
          wherever such third-party notices normally appear. The contents
          of the NOTICE file are for informational purposes only and
          do not modify the License. You may add Your own attribution
          notices within Derivative Works that You distribute, alongside
          or as an addendum to the NOTICE text from the Work, provided
          that such additional attribution notices cannot be construed
          as modifying the License.

      You may add Your own copyright statement to Your modifications and
      may provide additional or different license terms and conditions
      for use, reproduction, or distribution of Your modifications, or
      for any such Derivative Works as a whole, provided Your use,
      reproduction, and distribution of the Work otherwise complies with
      the conditions stated in this License.

   5. Submission of Contributions. Unless You explicitly state otherwise,
      any Contribution intentionally submitted for inclusion in the Work
      by You to the Licensor shall be under the terms and conditions of
      this License, without any additional terms or conditions.
      Notwithstanding the above, nothing herein shall supersede or modify
      the terms of any separate license agreement you may have executed
      with Licensor regarding such Contributions.

   6. Trademarks. This License does not grant permission to use the trade
      names, trademarks, service marks, or product names of the Licensor,
      except as required for reasonable and customary use in describing the
      origin of the Work and reproducing the content of the NOTICE file.

   7. Disclaimer of Warranty. Unless required by applicable law or
      agreed to in writing, Licensor provides the Work (and each
      Contributor provides its Contributions) on an "AS IS" BASIS,
      WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or
      implied, including, without limitation, any warranties or conditions
      of TITLE, NON-INFRINGEMENT, MERCHANTABILITY, or FITNESS FOR A
      PARTICULAR PURPOSE. You are solely responsible for determining the
      appropriateness of using or redistributing the Work and assume any
      risks associated with Your exercise of permissions under this License.

   8. Limitation of Liability. In no event and under no legal theory,
      whether in tort (including negligence), contract, or otherwise,
      unless required by applicable law (such as deliberate and grossly
      negligent acts) or agreed to in writing, shall any Contributor be
      liable to You for damages, including any direct, indirect, special,
      incidental, or consequential damages of any character arising as a
      result of this License or out of the use or inability to use the
      Work (including but not limited to damages for loss of goodwill,
      work stoppage, computer failure or malfunction, or any and all
      other commercial damages or losses), even if such Contributor
      has been advised of the possibility of such damages.

   9. Accepting Warranty or Additional Liability. While redistributing
      the Work or Derivative Works thereof, You may choose to offer,
      and charge a fee for, acceptance of support, warranty, indemnity,
      or other liability obligations and/or rights consistent with this
      License. However, in accepting such obligations, You may act only
      on Your own behalf and on Your sole responsibility, not on behalf
      of any other Contributor, and only if You agree to indemnify,
      defend, and hold each Contributor harmless for any liability
      incurred by, or claims asserted against, such Contributor by reason
      of your accepting any such warranty or additional liability.

   END OF TERMS AND CONDITIONS

   APPENDIX: How to apply the Apache License to your work.

      To apply the Apache License to your work, attach the following
      boilerplate notice, with the fields enclosed by brackets "[]"
      replaced with your own identifying information. (Don't include
      the brackets!)  The text should be enclosed in the appropriate
      comment syntax for the file format. We also recommend that a
      file or class name and description of purpose be included on the
      same "printed page" as the copyright notice for easier
      identification within third-party archives.

   Copyright [yyyy] [name of copyright owner]

   Licensed under the Apache License, Version 2.0 (the "License");
   you may not use this file except in compliance with the License.
   You may obtain a copy of the License at

       http://www.apache.org/licenses/LICENSE-2.0

   Unless required by applicable law or agreed to in writing, software
   distributed under the License is distributed on an "AS IS" BASIS,
   WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
   See the License for the specific language governing permissions and
   limitations under the License.
*/
