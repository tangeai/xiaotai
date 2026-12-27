// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stddef.h>
#include "openkit_mono.h"
#include "liot_gpio2.h"
#include "liot_i2c.h"
#include "liot_lcd.h"
#include "liot_os.h"
#include "liot_sleep.h"

static int fault, addresses, phase, waits, commands, probes, pins;
static int clears, points, presents;

static int init(liot_lcd_handle_t device);
liot_hal_lcdDev_t liot_ssd1306_12864_dev = {{init}};

int Liot_AonPowerCtl(bool on)
{
    assert(phase++ == 0 && on);
    return 0;
}

int Liot_SetVoltage(int domain, int voltage)
{
    assert(phase++ == 1 && domain == L_DOMAIN_ALL && voltage == L_VOLT_3_30V);
    return 0;
}

int Liot_GpioInit(int pin, int direction, int value, liot_intcb_t *cb)
{
    assert(phase++ == 2 && pin == L_GPIO_25 && direction == L_IO_OUTPUT);
    assert(value == L_IO_HIGH && !cb);
    return 0;
}

void Liot_SleepSetMode(LiotSleepModeCfg_t *cfg)
{
    assert(phase++ == 3 && cfg->mode == LIOT_SLEEP_MODE_NORMAL);
}

void liot_rtos_task_sleep_ms(uint32_t ms)
{
    assert(ms == 300 && commands == waits && waits < 2);
    waits++;
}

int Liot_SetPinFunc(int pin, int fn)
{
    assert(pins++ % 2 == 0 ? (pin == 66 && fn == 2) : (pin == 57 && fn == 3));
    return 0;
}

int liot_I2cInit(int bus, int speed)
{
    assert(phase++ == 4 && pins == 2 && waits == 1);
    assert(bus == 1 && speed == LIOT_STANDARD_MODE);
    return fault == 1 ? -1 : 0;
}

int liot_I2cWrite(int bus, int addr, int reg, uint8_t *data, int len)
{
    assert(phase == 5 && bus == 1 && reg == 0 && len == 1 && data[0] == 0xae);
    assert(addr == 0x3c + probes && probes < 2);
    return (addresses & (1 << probes++)) ? 0 : -1;
}

void liot_I2cRelease(int bus)
{
    assert(phase++ == 5 && bus == 1 && probes == 2);
}

liot_lcd_handle_t liot_lcd_init(liot_lcd_config_t *cfg)
{
    assert(phase++ == 6 && pins == 4);
    assert(cfg->interface.type == LIOT_LCD_INTERFACE_I2C);
    assert(cfg->interface.i2c.num == 1 && cfg->interface.i2c.scl == 66);
    assert(cfg->interface.i2c.sda == 57 && cfg->interface.i2c.speed == LIOT_STANDARD_MODE);
    assert(cfg->interface.i2c.addr == ((addresses & 1) ? 0x3c : 0x3d));
    assert(cfg->lcdDev == &liot_ssd1306_12864_dev);
    return fault == 3 ? NULL : cfg->lcdDev;
}

static int init(liot_lcd_handle_t device)
{
    assert(phase++ == 7 && device == &liot_ssd1306_12864_dev && pins == 6);
    return fault == 5 ? -1 : 0;
}

int liot_lcd_send_cmd(liot_lcd_handle_t device, int cmd, void *data, int len)
{
    static const int sequence[] = {0xa5, 0xa4, 0xa7};
    assert(device == &liot_ssd1306_12864_dev && !len && !data);
    assert(phase == 8 && commands < 3 && cmd == sequence[commands]);
    assert(waits == (commands ? 2 : 1));
    commands++;
    /* This backend may acknowledge accepted commands with 1. */
    return 1;
}

void liot_lcd_draw_point(liot_lcd_handle_t device, uint32_t x, uint32_t y, int color)
{
    assert(device == &liot_ssd1306_12864_dev && x == 127 && y == 63 && color == WHITE);
    points++;
}

void liot_lcd_clear_screen(liot_lcd_handle_t device, int color)
{
    assert(device == &liot_ssd1306_12864_dev && color == BLACK && pins == 10);
    clears++;
}

void liot_lcd_refresh(liot_lcd_handle_t device)
{
    assert(device == &liot_ssd1306_12864_dev && pins == 12);
    presents++;
}

static void exercise(int error, int found)
{
    fault = error;
    addresses = found;
    phase = waits = commands = probes = pins = 0;
    clears = points = presents = 0;
    liot_ssd1306_12864_dev.func.init = error == 4 ? NULL : init;
    assert(openkit_mono_open() == -error);
    assert(openkit_mono_ready() == (error == 0));
    openkit_mono_clear();
    openkit_mono_point(127, 63);
    openkit_mono_present();
    if (error) assert(!clears && !points && !presents && !commands);
    else assert(clears == 1 && points == 1 && presents == 1 && commands == 3);
}

int main(void)
{
    assert(!openkit_mono_ready());
    /* Each failure must clear readiness from the previous session. */
    for (int e = 1; e <= 5; e++) {
        exercise(0, 3);
        exercise(e, e == 2 ? 0 : 1);
    }
    exercise(0, 2);
    exercise(0, 1);
    return 0;
}
