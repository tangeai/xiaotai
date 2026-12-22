#ifndef XIAOTAI_COMPAT_BOARD_INDICATOR_H
#define XIAOTAI_COMPAT_BOARD_INDICATOR_H

#include <stdbool.h>

int xiaotai_board_indicator_init(void);
int xiaotai_board_indicator_set(bool red, bool green);

#endif
