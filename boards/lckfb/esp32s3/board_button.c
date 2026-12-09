#include "xiaotai_board_button.h"
#include "starter_product.h"
#include <stddef.h>

#include "board_config.h"
#include "driver/gpio.h"

#if XIAOTAI_S3_ACCESSORY_KEY
#define PRODUCT_BUTTON_GPIO BOARD_ACCESSORY_BUTTON_GPIO
#define PRODUCT_BUTTON_NAME "expansion GPIO10 product key"
#else
#define PRODUCT_BUTTON_GPIO BOARD_AI_BUTTON_GPIO
#define PRODUCT_BUTTON_NAME "BOOT GPIO0"
#endif

static int initialize(void *context)
{
    (void)context;
    const gpio_config_t config = {
        .pin_bit_mask = 1ULL << PRODUCT_BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    return gpio_config(&config);
}

static bool read_pressed(void *context)
{
    (void)context;
    return gpio_get_level(PRODUCT_BUTTON_GPIO) == 0;
}

static const xiaotai_board_button_adapter_t s_adapter = {
    .context = NULL,
    .name = PRODUCT_BUTTON_NAME,
    .initialize = initialize,
    .read_pressed = read_pressed,
};

const xiaotai_board_button_adapter_t *xiaotai_board_button_adapter(void)
{
#if XIAOTAI_S3_ACCESSORY_KEY
    return &s_adapter;
#else
    /* Keep the existing LCD SKU mapping. Reduced variants reserve BOOT. */
    return starter_product_full_ui_available() ? &s_adapter : NULL;
#endif
}
