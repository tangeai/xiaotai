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

static void broad_object(unsigned offset_x, unsigned offset_y)
{
    memset(pixels, 12, sizeof(pixels));
    for (unsigned y = 0; y < 28; ++y) {
        for (unsigned x = 0; x < 42; ++x) {
            unsigned bright = (x / 3 + y / 5) % 2;
            if (bright) pixel(x + offset_x, y + offset_y, 245, 185, 60);
            else pixel(x + offset_x, y + offset_y, 204, 105, 22);
        }
    }
}

static float update(VisionFlame *flame)
{
    float value = vision_flame_update(flame, pixels, VISION_FLAME_COLUMNS, VISION_FLAME_ROWS);
    assert(value >= 0.0f && value <= 1.0f);
    assert(flame->candidate_score >= 0.0f && flame->candidate_score <= 1.0f);
    return value;
}

int main(void)
{
    VisionFlame flame;
    vision_flame_reset(&flame);
    warm_object(10, 8, 0, 12);
    for (unsigned frame = 0; frame < 8; ++frame) assert(update(&flame) == 0.0f);
    assert(flame.candidate_score > 0.0f);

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
    assert(flame.candidate_score == 0.0f);
    warm_object(10, 8, 1, 12);
    assert(update(&flame) == 0.0f);
    assert(vision_flame_update(&flame, pixels, 0, VISION_FLAME_ROWS) == 0.0f);
    assert(flame.activity == 0 && flame.width == 0 && flame.candidate_score == 0.0f);

    /* Close views may have no usable background. A warm object with texture
     * moving rigidly remains a spatial candidate but gives no temporal evidence. */
    for (unsigned frame = 0; frame < 8; ++frame) {
        broad_object(6 + 2 * (frame % 2), 10 + 3 * (frame % 2));
        assert(update(&flame) == 0.0f);
        assert(flame.broad && flame.candidate_score > 0.7f);
    }
    vision_flame_reset(&flame);
    for (unsigned frame = 0; frame < 8; ++frame) {
        broad_object(6 + 8 * (frame % 2), 10 + 5 * (frame % 2));
        assert(update(&flame) == 0.0f);
    }
    vision_flame_reset(&flame);
    for (unsigned frame = 0; frame < 8; ++frame) {
        broad_object(6, 10);
        assert(update(&flame) == 0.0f);
    }

    /* Distinct parts of a close region change brightness in both directions
     * while a central texture stays fixed. No single displacement explains it. */
    vision_flame_reset(&flame);
    for (unsigned frame = 0; frame < 8; ++frame) {
        broad_object(6, 10);
        if (frame % 2) {
            for (unsigned y = 10; y < 38; ++y) {
                for (unsigned x = 6; x < 30; ++x) {
                    unsigned bright = ((x - 6) / 3 + (y - 10) / 5) % 2;
                    if (bright) pixel(x, y, 204, 105, 22);
                    else pixel(x, y, 245, 185, 60);
                }
            }
        }
        float evidence = update(&flame);
        if (frame < 2) assert(evidence == 0.0f);
        else assert(evidence >= 0.55f);
    }
}
""", include_dirs=[PROJECT / "include"], sources=[PROJECT / "src/services/vision_flame.c"])


if __name__ == "__main__":
    unittest.main()
