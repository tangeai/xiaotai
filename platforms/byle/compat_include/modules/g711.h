#ifndef XIAOTAI_COMPAT_MODULES_G711_H
#define XIAOTAI_COMPAT_MODULES_G711_H

#include <stdint.h>

uint8_t linear2alaw(int16_t pcm);
int16_t alaw2linear(uint8_t alaw);

#endif
