"""Exercise the fixed-camera RGB flame fallback with deterministic frames."""
import unittest

from test_s3_product_regressions import ROOT, run_c


PROJECT = ROOT / "firmware/rk/rv1106/luckfox-pico-ultra-w"


class VisionFlameTest(unittest.TestCase):
    def test_warm_regions_need_consistent_spatial_and_temporal_evidence(self):
        run_c(r"""
#include "vision_flame.h"
#include <assert.h>
#include <string.h>

static uint8_t pixels[3 * VISION_FLAME_CELLS];

static void pixel(unsigned x, unsigned y, unsigned r, unsigned g, unsigned b)
{
    uint8_t *p = pixels + 3 * (y * VISION_FLAME_COLUMNS + x);
    p[0] = r;
    p[1] = g;
    p[2] = b;
}

static void warm_object(unsigned x, unsigned y, unsigned flicker, unsigned background)
{
    memset(pixels, background, sizeof(pixels));
    for (unsigned col = x; col < x + 4; ++col) {
        for (unsigned row = y; row < y + 4; ++row) {
            if (col == x) pixel(col, row, 211, 110, 34);
            else pixel(col, row, 245, 175, 41);
        }
    }
    if (flicker) {
        pixel(x + 4, y + 1, 208, 105, 25);
        pixel(x + 4, y + 2, 234, 151, 25);
        pixel(x + 4, y + 3, 211, 113, 32);
    }
}

static float update(VisionFlame *flame)
{
    float value = vision_flame_update(flame, pixels, VISION_FLAME_COLUMNS, VISION_FLAME_ROWS);
    assert(value >= 0.0f && value <= 1.0f);
    return value;
}

int main(void)
{
    VisionFlame flame;
    vision_flame_reset(&flame);
    warm_object(10, 8, 0, 12);
    for (unsigned frame = 0; frame < 8; ++frame) assert(update(&flame) == 0.0f);

    /* Translation of a flat object should not masquerade as flame flicker. */
    for (unsigned frame = 0; frame < 8; ++frame) {
        warm_object(10 + frame % 2, 8, 0, 12);
        assert(update(&flame) == 0.0f);
    }
    vision_flame_reset(&flame);
    warm_object(10, 8, 0, 12);
    assert(update(&flame) == 0.0f);
    warm_object(10, 8, 1, 12);
    assert(update(&flame) == 0.0f);
    warm_object(10, 8, 0, 12);
    assert(update(&flame) >= 0.55f);
    warm_object(10, 8, 1, 12);
    assert(update(&flame) >= 0.55f);

    /* A changed scene, lost source, or invalid image destroys prior evidence. */
    warm_object(10, 8, 0, 160);
    assert(update(&flame) == 0.0f);
    memset(pixels, 0, sizeof(pixels));
    assert(update(&flame) == 0.0f);
    warm_object(10, 8, 1, 12);
    assert(update(&flame) == 0.0f);
    assert(vision_flame_update(&flame, pixels, 0, VISION_FLAME_ROWS) == 0.0f);
    assert(flame.activity == 0 && flame.width == 0);
}
""", include_dirs=[PROJECT / "include"], sources=[PROJECT / "src/services/vision_flame.c"])


if __name__ == "__main__":
    unittest.main()
