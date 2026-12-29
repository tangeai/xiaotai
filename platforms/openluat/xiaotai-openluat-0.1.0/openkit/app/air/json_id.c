#include <stdint.h>
#include <stdlib.h>
#include "json_id.h"

/* The Air base's compact printf lacks long long and floating conversions.
 * Keep RPC IDs and incremental caption IDs exact without changing libc. */
int air_json_id(char *out, size_t capacity, double value)
{
    if (!out || !capacity) return 0;
    out[0] = 0;
    if (!(value >= -9007199254740991.0 && value <= 9007199254740991.0)) return 0;
    int64_t integer = (int64_t)value;
    if ((double)integer != value) return 0;

    uint64_t remainder = (uint64_t)(integer < 0 ? -integer : integer);
    char digits[17];
    size_t used = 0;
    do {
        digits[used++] = (char)('0' + remainder % 10u);
        remainder /= 10u;
    } while (remainder);
    if (integer < 0) digits[used++] = '-';
    if (used >= capacity) return 0;
    for (size_t i = 0; i < used; ++i) out[i] = digits[used - i - 1];
    out[used] = 0;
    return (int)used;
}

/* cJSON alone redirects strtod here. The CSDK big-number path can allocate
 * for inputs as short as a 16-digit ID. Read integers in a bounded register
 * instead. Leave fractions, exponents and larger inputs to the base. */
double air_json_number(const char *text, char **end)
{
    int negative = text[0] == '-';
    const char *start = text + negative, *cursor = start;
    uint64_t n = 0;
    while (*cursor >= '0' && *cursor <= '9' && cursor - start < 16) {
        n = n * 10u + (unsigned)(*cursor++ - '0');
    }
    if (*cursor || cursor == start) return strtod(text, end);
    if (end) *end = (char *)cursor;
    return negative ? -(double)n : (double)n;
}
