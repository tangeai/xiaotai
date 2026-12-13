"""Verify menu paint/input parity and the desktop's logical layout."""
import json
import unittest
from test_s3_product_regressions import ROOT, run_c


class SharedUiContract(unittest.TestCase):
    def test_shared_pages_have_both_adapters(self):
        common = ROOT / "platforms/common/include/xiaotai_lv_pages"
        esp = ROOT / "platforms/esp-idf/components/starter_product/src"
        desktop = ROOT / "firmware/desktop/xiaotai-desktop"
        sources = [((esp / "starter_product.c").read_text() +
                    (esp / "starter_aquarium_ui.inc").read_text()),
                   ((desktop / "desktop_lv_pages.h").read_text() +
                    (desktop / "desktop_lv_aquarium.h").read_text())]
        pages = list(common.glob("*.inc"))
        self.assertTrue(pages)
        for page in pages:
            with self.subTest(page=page.name):
                self.assertNotIn("CONFIG_IDF_TARGET_", page.read_text())
                for adapter in sources:
                    self.assertIn(f'#include "xiaotai_lv_pages/{page.name}"', adapter)

    def test_menu_geometry_and_intents(self):
        run_c(r'''
#include <assert.h>
#include "xiaotai_ui_menu.h"
int main(void) {
    const xt_control_t keys[] = { XT_AI, XT_CONTACTS, XT_ROOM, XT_PLAY, XT_SETTINGS, XT_DIAG, XT_DEBUG };
    for (int play = 0; play < 2; ++play) {
        unsigned count = 0;
        int map[240][320] = {{0}};
        for (unsigned k = 0; k < sizeof(keys)/sizeof(*keys); ++k) {
            if (!play && keys[k] == XT_PLAY) continue;
            const xt_button_t *b = xt_menu_at(count, play);
            assert(b && b->id == keys[k] && b->title && *b->title);
            assert(b->x >= 3 && b->y >= 41 && b->w > 0 && b->h > 0);
            assert(b->x+b->w <= 317 && b->y+b->h <= 237);
            ++count;
            for (int y=b->y-3; y<b->y+b->h+3; ++y)
                for (int x=b->x-3; x<b->x+b->w+3; ++x) {
                    assert(!map[y][x]);
                    map[y][x] = (int)count;
                }
        }
        assert(!xt_menu_at(count, play));
        for (int y=0; y<240; ++y)
            for (int x=0; x<320; ++x)
                assert(xt_menu_hit(x,y,play) == map[y][x]-1);
    }
}
''', include_dirs=[ROOT / 'product/include'])

    def test_desktop_uses_logical_panel_font(self):
        board = json.loads((ROOT / 'boards/tangeai/desktop/board.json').read_text())
        profiles = json.loads((ROOT / 'product/interaction/profiles.json').read_text())
        layout = board['variants'][0]['layout_profile']
        self.assertEqual(layout, 'compact')
        self.assertEqual(profiles['layouts'][layout]['font_size_px'], 16)
        desktop = ROOT / board['project_dir']
        for file in [desktop / 'main.c', *desktop.glob('desktop_lv*.h')]:
            self.assertNotRegex(file.read_text(), r'ui_font_cn_(16|24)', file.name)


if __name__ == '__main__':
    unittest.main()
