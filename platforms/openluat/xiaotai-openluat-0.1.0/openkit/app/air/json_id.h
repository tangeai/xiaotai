#ifndef AIR_JSON_ID_H
#define AIR_JSON_ID_H
#include <stddef.h>

/* Decimal representation of a signed JSON safe integer. Returns length,
 * or zero with an empty buffer when invalid or too large. */
int air_json_id(char *out, size_t capacity, double value);
double air_json_number(const char *text, char **end);
#endif
