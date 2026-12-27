// SPDX-License-Identifier: MIT
#include <assert.h>
#include "driver/ledc.h"
#include "xiaotai/drivers/power_gpio.h"
#include "xiaotai/port/os.h"

static unsigned delays, writes, stops, updates;
static bool fail_update;
static uint32_t level;

esp_err_t ledc_timer_config(const ledc_timer_config_t *timer)
{
    assert(timer->freq_hz == 5000 && timer->duty_resolution == LEDC_TIMER_8_BIT);
    return ESP_OK;
}

esp_err_t ledc_channel_config(const ledc_channel_config_t *channel)
{
    assert(channel->gpio_num == 60 && channel->flags.output_invert && !channel->duty);
    return ESP_OK;
}

esp_err_t ledc_set_duty(int mode, int channel, uint32_t duty)
{
    assert(mode == LEDC_LOW_SPEED_MODE && channel == 1 && updates == delays);
    assert(duty == 255u * (updates + 1) / 25u);
    return ESP_OK;
}

esp_err_t ledc_update_duty(int mode, int channel)
{
    assert(mode == LEDC_LOW_SPEED_MODE && channel == 1);
    ++updates;
    return fail_update ? ESP_FAIL : ESP_OK;
}

void xiaotai_delay_ms(uint32_t ms)
{
    assert(ms == 2 && updates == delays + 1);
    ++delays;
}

esp_err_t gpio_set_level(int pin, uint32_t value)
{
    assert(pin == 60 && !stops && value == fail_update);
    level = value;
    ++writes;
    return ESP_OK;
}

esp_err_t gpio_config(const gpio_config_t *pin)
{
    assert(writes == 1 && pin->pin_bit_mask == (UINT64_C(1) << 60) && pin->mode == GPIO_MODE_OUTPUT);
    return ESP_OK;
}

esp_err_t ledc_stop(int mode, int channel, uint32_t idle)
{
    assert(mode == LEDC_LOW_SPEED_MODE && channel == 1 && writes == 2 && idle == level);
    ++stops;
    return ESP_OK;
}

int main(void)
{
    xiaotai_power_gpio_config_t rail = {.pin = 60, .active_low = true, .ramp_ms = 50, .ramp_channel = 1};
    assert(xiaotai_power_gpio_on(&rail) == XIAOTAI_ERR_INVALID_ARG);
    rail.ramp_hz = 5000;
    assert(xiaotai_power_gpio_on(&rail) == XIAOTAI_OK);
    assert(stops == 1 && delays == 25 && !level);
    delays = writes = stops = updates = 0;
    fail_update = true;
    assert(xiaotai_power_gpio_on(&rail) == XIAOTAI_FAIL);
    assert(stops == 1 && updates == 1 && level == 1);
    return 0;
}
