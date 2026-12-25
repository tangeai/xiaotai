// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One worker owns a model until close. run borrows tightly packed RGB888
 * and the caller's output array for this call, returning a box count up
 * to XT_PORT_PEOPLE or a negative errno. No SDK types cross this boundary. */
#define XT_PORT_PEOPLE 12
typedef struct { float x0, y0, x1, y1, score; } XtPortBox;
typedef struct VisionPerson VisionPerson;
int xt_port_person_open(VisionPerson **out);
int xt_port_person_run(VisionPerson *model, const uint8_t *rgb,
                      unsigned width, unsigned height, XtPortBox out[XT_PORT_PEOPLE]);
void xt_port_person_close(VisionPerson *model);

#ifdef __cplusplus
}
#endif
