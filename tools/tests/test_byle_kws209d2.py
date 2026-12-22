"""Exercise the JL701N post-binding recovery policy without SDK hardware."""
import unittest
from test_s3_product_regressions import ROOT, run_c

R = ROOT / "platforms/byle/runtime"


class KwsHealth(unittest.TestCase):
    def test_idle_only_and_bounded(self):
        run_c(r"""
#include <assert.h>
#include "xiaotai_kws_health.h"
int main(void) {
    struct kws209_health s = {0};
    struct kws209_counts c = {0};
    /* An interrupted quiet window cannot count towards a restart. */
    assert(!kws209_step(&s, 0, 1, 1, c));
    assert(!kws209_step(&s, 1100, 0, 1, c));
    assert(!kws209_step(&s, 1200, 1, 1, c));
    assert(!kws209_step(&s, 2300, 1, 1, c));
    assert(kws209_step(&s, 2400, 1, 1, c) == KWS209_BIND);
    kws209_attempted(&s, KWS209_BIND);
    /* A running recognizer needs no hit to be healthy, even across wrap. */
    assert(!kws209_step(&s, UINT32_MAX - 900, 1, 0, c));
    for (unsigned i = 1; i <= 30; ++i) {
        c.adc++; c.ans++; c.feed++; c.run++;
        assert(!kws209_step(&s, i * 2000 - 901, 1, 0, c));
    }
    c.adc++; c.gate++;
    assert(!kws209_step(&s, 62000, 1, 0, c));
    c.adc++; c.gate++;
    assert(!kws209_step(&s, 64000, 1, 0, c));
    c.adc++; c.ans++; c.feed++;
    assert(!kws209_step(&s, 66000, 1, 0, c));
    c.adc++; c.ans++; c.feed++;
    assert(kws209_step(&s, 68000, 1, 0, c) == KWS209_PROCESS);
    kws209_attempted(&s, KWS209_PROCESS);
    for (unsigned i = 1; i <= 100; ++i)
        assert(!kws209_step(&s, 68000 + i * 2000, 1, 0, c));
    s = (struct kws209_health){0};
    assert(!kws209_step(&s, 100, 1, 0, c));
    assert(!kws209_step(&s, 2100, 1, 0, c));
    assert(!kws209_step(&s, 4100, 0, 0, c));
    assert(!kws209_step(&s, 6100, 1, 0, c));
    assert(!kws209_step(&s, 8100, 1, 0, c));
    assert(kws209_step(&s, 10100, 1, 0, c) == KWS209_ADC);
    return 0;
}
""", include_dirs=[R / "include"])
