#include "xiaotai_board_button.h"

const xiaotai_board_button_adapter_t *xiaotai_board_button_adapter(void)
{
    /* GPIO0 belongs to I2S MCLK. Power and reset stay hardware controls. */
    return NULL;
}
