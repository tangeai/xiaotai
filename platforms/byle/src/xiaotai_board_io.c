/* ACE86S baseboard main key: PB1 floats when released, grounds when pressed.
 * Keep the bootloader's PB1 upgrade entry: do not hold this key at power/reset.
 * Other keys and the indicator have no confirmed hardware mapping. */
#include "board_indicator.h"
#include "board_button.h"

#include "byle_compat.h"
#include "xiaotai_log.h"
#include "asm/gpio.h"

#define TAG "xiaotai_board_io"

int xiaotai_board_indicator_init(void)
{
    BK_LOGW(TAG, "indicator GPIO not registered; LED disabled (TODO)\n");
    return 0;
}

int xiaotai_board_indicator_set(bool red, bool green)
{
    (void)red;
    (void)green;
    return 0;
}

int xiaotai_board_button_init(void)
{
    gpio_set_direction(IO_PORTB_01, 1);
    gpio_set_die(IO_PORTB_01, 1);
    gpio_set_pull_down(IO_PORTB_01, 0);
    gpio_set_pull_up(IO_PORTB_01, 1);
    BK_LOGI(TAG, "main key PB1 input/pull-up, active-low; do not hold at power/reset\n");
    return 0;
}

bool xiaotai_board_key_released(unsigned index)
{
    if (index != 0) return true;
    return gpio_read(IO_PORTB_01) != 0;
}
