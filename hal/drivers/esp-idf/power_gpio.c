// SPDX-License-Identifier: MIT
/* ESP-IDF: xiaotai/drivers/power_gpio.h. The ramp is an LEDC PWM channel; the
 * pin goes back to the GPIO matrix at the on level before the channel stops. */
#include "xiaotai/drivers/power_gpio.h"

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define RAMP_BITS LEDC_TIMER_8_BIT
#define RAMP_FULL ((1u << 8) - 1u)
#define RAMP_STEP_MS 2u

static xiaotai_err_t from_esp(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return XIAOTAI_OK;
    case ESP_ERR_INVALID_ARG: return XIAOTAI_ERR_INVALID_ARG;
    case ESP_ERR_INVALID_STATE: return XIAOTAI_ERR_INVALID_STATE;
    default: return XIAOTAI_FAIL;
    }
}

static esp_err_t drive(const xiaotai_power_gpio_config_t *c, bool on)
{
    const gpio_config_t pin = {.pin_bit_mask = 1ull << c->pin, .mode = GPIO_MODE_OUTPUT};
    /* The level first, so the pin comes out of the matrix already there. */
    esp_err_t err = gpio_set_level(c->pin, on != c->active_low);
    if (err == ESP_OK) err = gpio_config(&pin);
    if (err == ESP_OK) err = gpio_set_level(c->pin, on != c->active_low);
    return err;
}

static esp_err_t ramp(const xiaotai_power_gpio_config_t *c)
{
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = RAMP_BITS, .timer_num = c->ramp_timer,
        .freq_hz = c->ramp_hz, .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t channel = {
        .gpio_num = c->pin, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = c->ramp_channel,
        .timer_sel = c->ramp_timer, .duty = 0, .flags.output_invert = c->active_low,
    };
    esp_err_t err = ledc_timer_config(&timer);
    if (err == ESP_OK) err = ledc_channel_config(&channel);
    const uint32_t steps = c->ramp_ms / RAMP_STEP_MS ? c->ramp_ms / RAMP_STEP_MS : 1u;
    for (uint32_t i = 1; err == ESP_OK && i <= steps; ++i) {
        err = ledc_set_duty(LEDC_LOW_SPEED_MODE, c->ramp_channel, RAMP_FULL * i / steps);
        if (err == ESP_OK) err = ledc_update_duty(LEDC_LOW_SPEED_MODE, c->ramp_channel);
        vTaskDelay(pdMS_TO_TICKS(RAMP_STEP_MS) ? pdMS_TO_TICKS(RAMP_STEP_MS) : 1);
    }
    const esp_err_t pin = drive(c, err == ESP_OK);
    const esp_err_t stop = ledc_stop(LEDC_LOW_SPEED_MODE, c->ramp_channel, err == ESP_OK ? !c->active_low : c->active_low);
    if (err == ESP_OK) err = pin != ESP_OK ? pin : stop;
    return err;
}

xiaotai_err_t xiaotai_power_gpio_on(const xiaotai_power_gpio_config_t *config)
{
    if (!config || config->pin < 0 || (config->ramp_ms && !config->ramp_hz)) return XIAOTAI_ERR_INVALID_ARG;
    return from_esp(config->ramp_ms ? ramp(config) : drive(config, true));
}

xiaotai_err_t xiaotai_power_gpio_off(const xiaotai_power_gpio_config_t *config)
{
    if (!config || config->pin < 0) return XIAOTAI_ERR_INVALID_ARG;
    return from_esp(drive(config, false));
}
