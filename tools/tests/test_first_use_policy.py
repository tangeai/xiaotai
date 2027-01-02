# SPDX-License-Identifier: MIT
"""首次使用向导应从生成的产品策略回读界面选项。"""
import re
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "skills/first-use/scripts"))
import first_use  # noqa: E402


class FirstUsePolicyTest(unittest.TestCase):
    def test_check_reads_typed_ui_with_and_without_legacy_defines(self):
        catalog = first_use.catalog_module.build(ROOT)
        gen = first_use.catalog_module.load_tools(ROOT)
        plan = first_use.plans.start(catalog, "companion", "linux-virtual-v3")
        plan["interaction"]["display_content"] = "status"
        # 虚拟板把 large 解析为 compact。只在生成器自检后模拟两种回读结果。
        read = Path.read_text

        def read_header(path, *args, **kwargs):
            text = read(path, *args, **kwargs)
            if path.name == gen.HEADER_NAME:
                text = re.sub(r"^#define XIAOTAI_PRODUCT_(?:LAYOUT|DISPLAY_CONTENT) .*\n", "", text, flags=re.M)
                if legacy:
                    text += '#define XIAOTAI_PRODUCT_LAYOUT "compact"\n#define XIAOTAI_PRODUCT_DISPLAY_CONTENT "status"\n'
            if path.name == gen.POLICY_NAME and field:
                text = re.sub(rf"XIAOTAI_{field}_[A-Z_]+", replacement, text)
            return text

        for legacy in (True, False):
            for field, replacement in (("", ""), ("LAYOUT", "XIAOTAI_LAYOUT_LARGE"),
                                       ("DISPLAY_CONTENT", "XIAOTAI_DISPLAY_CONTENT_NONE")):
                with self.subTest(legacy=legacy, field=field), tempfile.TemporaryDirectory() as folder:
                    with patch.object(Path, "read_text", read_header):
                        code, lines = first_use.check(ROOT, catalog, plan, Path(folder))
                    self.assertEqual(code, int(bool(field)), lines[-3:])
                    if field:
                        self.assertIn(replacement, "\n".join(lines))


if __name__ == "__main__":
    unittest.main()
