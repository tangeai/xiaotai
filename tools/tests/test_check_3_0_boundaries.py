"""3.0 分层边界检查：当前仓库原例全绿，逐条越界反例必须被拦下并报出层与规则。"""

import contextlib
import hashlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import check_3_0_boundaries as boundaries  # noqa: E402

REPO = Path(__file__).resolve().parents[2]

SKILL_TEXT = """---
name: layer-l2-core
description: L2 检查。
---

# L2 检查

> **推荐指南**：不按本指南的 PR 打回。

## 输出

## L2 检查结论：通过 / 打回 / 待验证
"""

OVERVIEW_TEXT = """# Skill 清单

| Skill | 负责层级 | 触发时机 | 输入 | 输出 | 产出物 | 拦截规则 |
|---|---|---|---|---|---|---|
| [layer-l2-core](../../skills/layer-l2-core/SKILL.md) | L2 核心业务层 | 改 core/ | 改动 | C1～C12 结论 | 结论表 | 出现 C++ |
"""

BOARD = {
    "schema_version": 2,
    "id": "demo-board",
    "platform": "esp-idf",
    "target": "esp32s3",
    "tier": "T2",
    "capabilities": ["audio", "display", "touch"],
    "variants": [{"name": "default", "default": True}],
}

PRODUCT = {
    "schema_version": 2,
    "id": "doorbell",
    "applications": ["doorbell"],
    "home": "doorbell",
    "required_features": ["call"], "optional_features": [],
    "interaction": {"profile": "touch-full", "layout": "compact"},
}

PROFILES = {
    "schema_version": 1,
    "profiles": {"touch-full": {"required_capabilities": ["display", "touch"]},
                 "headless-key": {"required_capabilities": []}},
    "layouts": {"none": {"required_capabilities": []},
                "compact": {"required_capabilities": ["display"]}},
}


HEADER_TABLE = {
    "xiaotai/ui.h": "app",
    "xiaotai/framework.h": "common",
    "xiaotai/port/os.h": "port",
    "xiaotai/port/http.h": "port",
}


def write(root: Path, name: str, text: str = "") -> Path:
    path = root / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")
    return path


def make_tree(root: Path) -> None:
    for layer in ("app", "core", "net", "hal", "port", "common", "products"):
        write(root, f"{layer}/README.md", f"# {layer}\n")
    (root / "firmware").mkdir()
    write(root, "skills/layer-l2-core/SKILL.md", SKILL_TEXT)
    write(root, boundaries.SKILL_OVERVIEW, OVERVIEW_TEXT)
    write(root, "boards/demo/board/board.json", json.dumps(BOARD))
    write(root, "product/interaction/profiles.json", json.dumps(PROFILES))
    write(root, boundaries.HEADER_TABLE, json.dumps({"headers": HEADER_TABLE}))
    write(root, "products/doorbell/product.json", json.dumps(PRODUCT))
    write(root, "core/call.c", '#include "net/include/xt_net.h"\n#include "hal/include/xt_audio.h"\n#include <string.h>\n')
    write(root, "app/view.c", '#include "core/include/xt_core.h"\n#include "lvgl.h"\n')
    write(root, "port/esp-idf/task.c", '#include "freertos/FreeRTOS.h"\n')


def run(root: Path, *extra: str):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        code = boundaries.main(["--root", str(root), *extra])
    return code, out.getvalue()


class RepositoryTest(unittest.TestCase):
    def test_current_repository_passes(self):
        code, out = run(REPO)
        self.assertEqual(code, 0, out)
        self.assertIn("3.0 边界检查通过", out)

    def test_legacy_audit_reports_without_failing(self):
        code, out = run(REPO, "--audit-legacy")
        self.assertEqual(code, 0, out)
        self.assertIn("2.x 存量迁移待办", out)
        self.assertIn("board.json 里待迁到 product.json", out)


class ViolationTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        make_tree(self.root)

    def tearDown(self):
        self.tmp.cleanup()

    def assertRejected(self, rule: str, layer: str, path: str):
        code, out = run(self.root)
        self.assertEqual(code, 1, out)
        expected = f"[{rule}] {layer} {path}"
        self.assertIn(expected, out)
        return out

    def test_fixture_passes(self):
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_missing_layer_directory(self):
        (self.root / "hal" / "README.md").unlink()
        (self.root / "hal").rmdir()
        self.assertRejected("LAYOUT", "L4", "hal")

    def test_missing_layer_readme(self):
        (self.root / "port" / "README.md").unlink()
        self.assertRejected("LAYOUT", "L5", "port/README.md")

    def test_lower_layer_includes_upper_layer(self):
        write(self.root, "net/http.c", '#include "core/include/xt_core.h"\n')
        out = self.assertRejected("INC", "L3", "net/http.c:1")
        self.assertIn("依赖只向下", out)

    def test_app_skips_core_and_calls_network(self):
        write(self.root, "app/page.c", '#include <stdio.h>\n#include "net/include/xt_http.h"\n')
        self.assertRejected("INC", "L1", "app/page.c:2")

    def test_new_layer_includes_legacy_directory(self):
        write(self.root, "core/room.c", '#include "../product/include/xiaotai_room.h"\n')
        self.assertRejected("INC", "L2", "core/room.c:1")

    def test_core_rejects_cpp_file(self):
        write(self.root, "core/session.cpp", "int x;\n")
        self.assertRejected("CORE-C", "L2", "core/session.cpp")

    def test_core_rejects_cpp_standard_header(self):
        write(self.root, "core/session.h", "#include <vector>\n")
        self.assertRejected("CORE-C", "L2", "core/session.h:1")

    def test_core_rejects_vendor_header(self):
        write(self.root, "core/heap.c", '#include "esp_heap_caps.h"\n')
        self.assertRejected("VENDOR", "L2", "core/heap.c:1")

    def test_hal_interface_rejects_vendor_header(self):
        write(self.root, "hal/include/xt_audio.h", '#include "driver/i2s_std.h"\n')
        self.assertRejected("VENDOR", "L4", "hal/include/xt_audio.h:1")

    def test_hal_driver_may_use_vendor_header(self):
        write(self.root, "hal/drivers/es8311/es8311.c", '#include "driver/i2c_master.h"\n#include "hal/include/xt_audio.h"\n')
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_tirtc_header_outside_rtc(self):
        write(self.root, "net/esp-idf/client.c", '#include "tirtc/tirtc.h"\n')
        self.assertRejected("VENDOR", "L3", "net/esp-idf/client.c:1")

    def test_tirtc_header_only_in_the_tirtc_backend(self):
        write(self.root, "net/rtc/src/session.c", '#include "tirtc/tiRTC.h"\n')
        self.assertRejected("VENDOR", "L3", "net/rtc/src/session.c:1")
        write(self.root, "net/rtc/src/session.c", '#include "basedef.h"\n#include "tgtrp.h"\n')
        self.assertRejected("VENDOR", "L3", "net/rtc/src/session.c:2")
        write(self.root, "net/rtc/src/session.c", '#include "freertos/FreeRTOS.h"\n')
        self.assertRejected("VENDOR", "L3", "net/rtc/src/session.c:1")

    def test_tirtc_backend_may_use_tirtc_and_rtos_headers(self):
        write(self.root, "net/rtc/tirtc/src/rtc_tirtc.c", '#include "tirtc/tiRTC.h"\n')
        write(self.root, "net/rtc/tirtc/esp/tirtc_abi.c", '#include "freertos/FreeRTOS.h"\n')
        write(self.root, "core/call/call.c", '#include "xiaotai/rtc_tirtc.h"\n')
        write(self.root, "net/rtc/tirtc/include/xiaotai/rtc_tirtc.h", "#pragma once\n")
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_core_rejects_lvgl(self):
        write(self.root, "core/view_model.c", '#include "lvgl.h"\n')
        self.assertRejected("VENDOR", "L2", "core/view_model.c:1")

    def test_rtc_binary_without_manifest(self):
        write(self.root, "net/rtc/esp32s3/lib/libTiRTC.a", "binary")
        out = self.assertRejected("RTC", "L3", "net/rtc/esp32s3/lib/libTiRTC.a")
        self.assertIn("官网来源说明", out)
        self.assertIn("SHA256SUMS", out)

    def test_rtc_binary_hash_mismatch(self):
        write(self.root, "net/rtc/esp32s3/lib/libTiRTC.a", "binary")
        write(self.root, "net/rtc/esp32s3/SOURCE.md", "下载地址：https://example.invalid/tirtc.zip\n")
        write(self.root, "net/rtc/esp32s3/SHA256SUMS.txt", "0" * 64 + "  lib/libTiRTC.a\n")
        out = self.assertRejected("RTC", "L3", "net/rtc/esp32s3/lib/libTiRTC.a")
        self.assertIn("不一致", out)

    def test_rtc_binary_with_matching_manifest_passes(self):
        write(self.root, "net/rtc/esp32s3/lib/libTiRTC.a", "binary")
        write(self.root, "net/rtc/esp32s3/SOURCE.md", "下载地址：https://example.invalid/tirtc.zip\n")
        digest = hashlib.sha256(b"binary").hexdigest()
        write(self.root, "net/rtc/esp32s3/SHA256SUMS.txt", f"{digest}  lib/libTiRTC.a\n")
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def write_board(self, **changes):
        data = dict(BOARD, **changes)
        write(self.root, "boards/demo/board/board.json", json.dumps(data))

    def write_product(self, **changes):
        data = dict(PRODUCT, **changes)
        write(self.root, "products/doorbell/product.json", json.dumps(data))

    def test_board_rejects_incomplete_declarative_board(self):
        self.write_board(wiring={"devices": {}, "buses": {}})
        self.assertRejected("BOARD", "L4", "boards/demo/board/board.json")

    def test_board_rejects_product_field(self):
        for field in ("applications", "required_features", "optional_features"):
            with self.subTest(field=field):
                self.write_board(**{field: ["doorbell"]})
                self.assertRejected("BOARD", "L4", "boards/demo/board/board.json")

    def test_board_rejects_feature_toggle(self):
        self.write_board(enable_wechat=True)
        self.assertRejected("BOARD", "L4", "boards/demo/board/board.json")

    def test_schema2_board_rejects_variant_interaction(self):
        self.write_board(variants=[{"name": "default", "default": True, "interaction_profile": "touch-full"}])
        out = self.assertRejected("BOARD", "L4", "boards/demo/board/board.json")
        self.assertIn("interaction_profile", out)

    def test_product_rejects_pin(self):
        self.write_product(speaker={"pa_pin": 46})
        out = self.assertRejected("PRODUCT", "L1", "products/doorbell/product.json")
        self.assertIn("speaker.pa_pin", out)

    def test_product_rejects_chip_name(self):
        self.write_product(optional_features=["call", "esp32s3-camera"])
        self.assertRejected("PRODUCT", "L1", "products/doorbell/product.json")

    def test_product_rejects_board(self):
        self.write_product(board="no-such-board")
        out = self.assertRejected("PRODUCT", "L1", "products/doorbell/product.json")
        self.assertIn("P2 board", out)

    def test_product_rejects_registered_board_in_values(self):
        self.write_product(applications=["doorbell", "demo-board"])
        self.assertRejected("PRODUCT", "L1", "products/doorbell/product.json")

    def test_product_rejects_hardware_in_matching_id_and_directory(self):
        for name in ("doorbell-esp32s3", "demo-board", "waveshare-bell"):
            path = f"products/{name}/product.json"
            write(self.root, path, json.dumps(dict(PRODUCT, id=name)))
            self.assertRejected("PRODUCT", "L1", path)

    def test_product_rejects_tier(self):
        self.write_product(tier="T3")
        out = self.assertRejected("PRODUCT", "L1", "products/doorbell/product.json")
        self.assertIn("P2 tier", out)

    def test_skill_without_output_section(self):
        write(self.root, "skills/layer-l2-core/SKILL.md", SKILL_TEXT.replace("## 输出\n", ""))
        self.assertRejected("SKILL", "规则", "skills/layer-l2-core/SKILL.md")

    def test_skill_name_mismatch(self):
        write(self.root, "skills/layer-l2-core/SKILL.md", SKILL_TEXT.replace("name: layer-l2-core", "name: other"))
        self.assertRejected("SKILL", "规则", "skills/layer-l2-core/SKILL.md:1")

    def test_skill_not_registered(self):
        write(self.root, "skills/layer-l3-net/SKILL.md", SKILL_TEXT.replace("layer-l2-core", "layer-l3-net"))
        out = self.assertRejected("SKILL", "规则", "skills/layer-l3-net/SKILL.md")
        self.assertIn("没有登记", out)

    def test_skill_registered_without_input(self):
        write(self.root, boundaries.SKILL_OVERVIEW, OVERVIEW_TEXT.replace("| 改动 |", "|  |"))
        self.assertRejected("SKILL", "规则", boundaries.SKILL_OVERVIEW)

    def test_docs_reject_internal_wording(self):
        write(self.root, "docs/ROADMAP.draft.md", "| 3.0 | [待填写] |\n")
        self.assertRejected("DOCS", "规则", "docs/ROADMAP.draft.md:1")

    def test_docs_reject_local_path_and_internal_link(self):
        write(self.root, "core/README.md", "# core\n见 C:\\Users\\dev\\core\n见 https://example.feishu.cn/docx/abc\n")
        out = self.assertRejected("DOCS", "规则", "core/README.md:2")
        self.assertIn("core/README.md:3", out)

    # 头文件归层索引：xiaotai/... 写法按登记表与实际位置判层。
    def test_core_rejects_registered_ui_header(self):
        write(self.root, "core/session.c", '#include "xiaotai/ui.h"\n')
        out = self.assertRejected("INC", "L2", "core/session.c:1")
        self.assertIn("L1", out)

    def test_common_rejects_core_header_found_by_location(self):
        write(self.root, "core/include/xiaotai/call.h", "#pragma once\n")
        write(self.root, "common/src/log.c", '#include "xiaotai/call.h"\n')
        out = self.assertRejected("INC", "公共能力", "common/src/log.c:1")
        self.assertIn("core/include/xiaotai/call.h", out)

    def test_port_rejects_common_header(self):
        write(self.root, "port/host/os.c", '#include "xiaotai/framework.h"\n')
        self.assertRejected("INC", "L5", "port/host/os.c:1")

    def test_relative_include_stays_in_own_layer(self):
        write(self.root, "port/common/rules.h", "#pragma once\n")
        write(self.root, "port/host/http.c", '#include "../common/rules.h"\n')
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_relative_include_into_other_layer_is_checked(self):
        write(self.root, "common/framework/src/view.h", "#pragma once\n")
        write(self.root, "port/host/os.c", '#include "../../common/framework/src/view.h"\n')
        self.assertRejected("INC", "L5", "port/host/os.c:1")

    def test_unregistered_xiaotai_header(self):
        write(self.root, "core/room.c", '#include "xiaotai/mystery.h"\n')
        out = self.assertRejected("INC", "L2", "core/room.c:1")
        self.assertIn("没有登记", out)

    def test_port_internal_header_is_private(self):
        write(self.root, "port/host/include/xiaotai/os_host.h", "#pragma once\n")
        write(self.root, "core/timer.c", '#include "xiaotai/os_host.h"\n')
        out = self.assertRejected("INC", "L2", "core/timer.c:1")
        self.assertIn("内部实现", out)

    def test_network_port_headers_only_for_net(self):
        write(self.root, "app/weather.c", '#include "xiaotai/port/http.h"\n')
        self.assertRejected("INC", "L1", "app/weather.c:1")

    def test_layers_may_use_port_public_headers_and_common(self):
        write(self.root, "core/task.c", '#include "xiaotai/port/os.h"\n#include "xiaotai/framework.h"\n')
        write(self.root, "app/page2.c", '#include "xiaotai/port/os.h"\n#include "xiaotai/framework.h"\n')
        write(self.root, "net/fetch.c", '#include "xiaotai/port/http.h"\n')
        write(self.root, "common/include/xiaotai/json.h", "#pragma once\n")
        write(self.root, "common/src/framework.c", '#include "xiaotai/port/os.h"\n#include "xiaotai/json.h"\n')
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_neutral_placeholders_are_allowed(self):
        write(self.root, "docs/ROADMAP.draft.md", "| 3.0 | [待排期] |\n| 虚拟板 | [待维护方确认是否纳入及版本] |\n")
        code, out = run(self.root)
        self.assertEqual(code, 0, out)


if __name__ == "__main__":
    unittest.main()
