// SPDX-License-Identifier: MIT
/* Signaling envelope classifier: explicit verdicts for each case, and the
 * same verdict whatever the fragmentation (every cut, byte by byte). */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xiaotai/json.h"
#include "xiaotai/signal_scan.h"

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

enum { BAD, VALID, UNBIND };

typedef struct {
    const char *text;
    int verdict;
} case_t;

static int verdict(const xiaotai_signal_scan_t *scan)
{
    if (xiaotai_signal_scan_unbind(scan)) {
        CHECK(xiaotai_signal_scan_valid(scan));
        return UNBIND;
    }
    return xiaotai_signal_scan_valid(scan) ? VALID : BAD;
}

static int whole(const char *text, size_t size)
{
    xiaotai_signal_scan_t scan = {0};
    xiaotai_signal_scan_feed(&scan, text, size);
    return verdict(&scan);
}

/* The verdict of the whole text, after checking every fragmentation agrees. */
static int split(const char *text, size_t size)
{
    const int expected = whole(text, size);
    for (size_t cut = 0; cut <= size; ++cut) {
        xiaotai_signal_scan_t scan = {0};
        xiaotai_signal_scan_feed(&scan, text, cut);
        xiaotai_signal_scan_feed(&scan, text + cut, size - cut);
        CHECK(verdict(&scan) == expected);
    }
    xiaotai_signal_scan_t scan = {0};
    for (size_t i = 0; i < size; ++i) xiaotai_signal_scan_feed(&scan, text + i, 1);
    CHECK(verdict(&scan) == expected);
    return expected;
}

static const case_t CASES[] = {
    {"", BAD},
    {"{", BAD},
    {"{}", BAD},
    {"[]", BAD},
    {"false", BAD},
    {"{\"type\":\"\"}", VALID},
    {"{\"type\":\"call\",\"channel\":\"a\"}", VALID},
    {"{\"channel\":\"a\"}", BAD},
    {"{\"type\":5,\"type\":\"x\"}", BAD},
    {"{\"type\":\"ok\",\"type\":{},\"channel\":false}", VALID},
    {"{\"ty\\u0070e\":\"a\",\"ch\\u0061nnel\":\"\\ud8ab\\udc90\"}", VALID},
    {"{\"type\":\"x\",\"channel\":\"\\uD800a\"}", BAD},
    {"{\"type\":\"x\",\"channel\":\"\\uD800\\n\"}", BAD},
    {"{\"type\":\"x\",\"channel\":\"\\uD800\\u1111\"}", BAD},
    {"{\"type\":\"\\udcff\"}", BAD},
    {"{\"type\":\"x\",\"channel\":\"\\u0000\"}", BAD},
    {"{\"type\":\"x\\u0000\"}", BAD},
    {"{\"type\":\"x\",\"other\":\"\\u0000\\udaaa\"}", VALID},
    {"{\"type\":\"\\u123z\"}", BAD},
    {"{\"type\":\"x\",\"x\":[3,-1.23e+5,0.0,2E-9,true,null,false,{},[]]}", VALID},
    {"{\"type\":\"x\",\"x\":[01]}", BAD},
    {"{\"type\":\"x\",\"x\":[1.]}", BAD},
    {"{\"type\":\"x\",\"x\":[1E-]}", BAD},
    {"{\"type\":\"x\",\"x\":[1,]}", BAD},
    {"{\"type\":\"x\",\"x\":tru}", BAD},
    {"{\"type\":\"x\",}", BAD},
    {"{\"type\":\"x\"} {}", BAD},
    {"\xef\xbb\xbf\x01\t{\"type\":\"x\"}\x1f", VALID},
    {" \xef\xbb\xbf{\"type\":\"x\"}", BAD},
    {"{\x01\"type\":\"x\"}", BAD},
    {"{\"type\":\"x\"} \x07 ", VALID},
    {"{\"type\":\"x\"}\\", BAD},
    {"{\"type\":\"x\",\"longkeythatkeepsgoinganddoesnotmatch\":false}", VALID},
    {"{\"type\":\"unbind\"}", UNBIND},
    {"{\"ty\\u0070e\":\"\\u0075nbin\\u0064\"}", UNBIND},
    {"{\"type\":\"other\",\"nested\":{\"type\":\"unbind\"}}", VALID},
    {"{\"type\":\"unbind\",\"type\":\"other\"}", UNBIND},
    {"{\"type\":\"other\",\"type\":\"unbind\"}", VALID},
    {"{\"type\":\"unbind\",\"channel\":\"\\u0000\"}", BAD},
    {"{\"type\":\"unbind\"} junk", BAD},
    {"{\"type\":\"unbinde\"}", VALID},
    {"{\"type\":\"unbin\"}", VALID},
    {"{\"type\":\"unbin\\nd\"}", VALID},
    {"{\"Type\":\"unbind\"}", BAD},
};

int main(void)
{
    for (size_t i = 0; i < sizeof(CASES) / sizeof(CASES[0]); ++i) {
        const int got = split(CASES[i].text, strlen(CASES[i].text));
        if (got != CASES[i].verdict) {
            fprintf(stderr, "case %zu: got %d, expected %d\n", i, got, CASES[i].verdict);
            return 1;
        }
    }

    /* A NUL byte anywhere refuses the message. */
    static const char with_nul[] = "{\"type\":\"x\"}\0";
    CHECK(split(with_nul, sizeof(with_nul) - 1U) == BAD);

    /* The top-level object counts as one level: XIAOTAI_JSON_DEPTH_MAX - 1
     * nested arrays still fit, one more does not. */
    char deep[200] = "{\"type\":\"x\",\"nested\":";
    const size_t base = strlen(deep);
    for (size_t count = XIAOTAI_JSON_DEPTH_MAX - 2U; count <= XIAOTAI_JSON_DEPTH_MAX + 2U; ++count) {
        memset(deep + base, '[', count);
        memset(deep + base + count, ']', count);
        deep[base + 2U * count] = '}';
        const int expected = count <= XIAOTAI_JSON_DEPTH_MAX - 1U ? VALID : BAD;
        CHECK(split(deep, base + 2U * count + 1U) == expected);
    }

    /* Every byte of a valid envelope substituted (a literal NUL too): the
     * verdict never depends on where the message was cut. */
    char varied[] = "{\"type\":\"\\uD800\\udf01\",\"channel\":\"hello\",\"nest\":[true,0e2,{}]}";
    CHECK(split(varied, sizeof(varied) - 1U) == VALID);
    size_t valid_variants = 0;
    for (size_t i = 0; i < sizeof(varied) - 1U; ++i) {
        const char original = varied[i];
        for (unsigned j = 0; j <= 255; j += 7) {
            varied[i] = (char)j;
            if (split(varied, sizeof(varied) - 1U) != BAD) ++valid_variants;
        }
        varied[i] = original;
    }
    CHECK(valid_variants > 0);
    printf("signal scan: %zu cases, depth limit, %zu valid substitutions\n",
           sizeof(CASES) / sizeof(CASES[0]), valid_variants);
    return 0;
}
