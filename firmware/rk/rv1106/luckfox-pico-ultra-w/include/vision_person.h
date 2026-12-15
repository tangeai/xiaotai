#ifndef VISION_PERSON_H
#define VISION_PERSON_H
#include "vision_rules.h"
#include <stdint.h>

#define VISION_MAX_PEOPLE 12
typedef struct VisionPerson VisionPerson;
int vision_person_open(VisionPerson **out, const char *path);
int vision_person_run(VisionPerson *model, const uint8_t *rgb,
                      unsigned width, unsigned height, VisionBox out[VISION_MAX_PEOPLE]);
void vision_person_close(VisionPerson *model);
#endif
