#if XIAOTAI_S3_ACCESSORY_KEY
#include "board_config.h"
#include "xiaotai_board_button.h"

static int initialize(void *context)
{
    (void)context;
    const gpio_config_t pin = {
        .pin_bit_mask = 1ULL << BOARD_PORT_A_SDA,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    return gpio_config(&pin);
}

static bool read_pressed(void *context)
{
    (void)context;
    return gpio_get_level(BOARD_PORT_A_SDA) == 0;
}

const xiaotai_board_button_adapter_t *xiaotai_board_button_adapter(void)
{
    static const xiaotai_board_button_adapter_t adapter = {
        .name = "Port A G2 product key",
        .initialize = initialize,
        .read_pressed = read_pressed,
    };
    return &adapter;
}
#else
#include "starter_button.h"

/* Touch-only product: GPIO0 is I2S MCLK; power/RST stay hardware controls.
 * Satisfy the optional controls startup without creating a polling task. */
esp_err_t starter_button_start(void)
{
    return ESP_OK;
}
#endif
