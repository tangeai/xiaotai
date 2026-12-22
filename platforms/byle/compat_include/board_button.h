#ifndef XIAOTAI_COMPAT_BOARD_BUTTON_H
#define XIAOTAI_COMPAT_BOARD_BUTTON_H

#include <stdbool.h>

int xiaotai_board_button_init(void);
bool xiaotai_board_key_released(unsigned index);

#endif
