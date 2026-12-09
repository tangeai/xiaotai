#include "xiaotai_board_button.h"
#include <stddef.h>

#if XIAOTAI_S3_ACCESSORY_KEY
#include "board_config.h"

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

#endif

const xiaotai_board_button_adapter_t *xiaotai_board_button_adapter(void)
{
#if XIAOTAI_S3_ACCESSORY_KEY
    static const xiaotai_board_button_adapter_t adapter = {
        .name = "Port A G2 product key",
        .initialize = initialize,
        .read_pressed = read_pressed,
    };
    return &adapter;
#else
    /* GPIO0 belongs to I2S MCLK. Power and reset stay hardware controls. */
    return NULL;
#endif
}
