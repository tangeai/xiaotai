// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
typedef struct { float x0, y0, x1, y1, score; } XtPortBox;
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XT_PORT_PEOPLE 12
typedef struct VisionPerson VisionPerson;
int xt_port_person_open(VisionPerson **out);
int xt_port_person_run(VisionPerson *model, const uint8_t *rgb,
                      unsigned width, unsigned height, XtPortBox out[XT_PORT_PEOPLE]);
void xt_port_person_close(VisionPerson *model);

#ifdef __cplusplus
}
#endif
