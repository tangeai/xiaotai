#ifndef XT_INPUT_H
#define XT_INPUT_H
#include <stdint.h>
/* Native coordinates, before panel rotation. A read returns 1 for contact,
 * 0 for release, -1 if no new sample, <=-2 for a controller error. */
int xt_input_init(uint16_t *width, uint16_t *height);
int xt_input_read(uint16_t *x, uint16_t *y);
#endif
