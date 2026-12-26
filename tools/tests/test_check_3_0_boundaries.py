"""3.0 分层边界检查（PRD v2.1 七层与模块依赖矩阵）：当前仓库原例全绿，逐条越界反例必须被拦下并报出层与规则。"""

import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import check_3_0_boundaries as boundaries  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
OFFICIAL_TIRTC_RELEASE = json.loads((REPO / "net/rtc/sources.json").read_text(encoding="utf-8"))["release"]

SKILL_TEXT = """---
name: layer-l2-core
description: ② 业务检查。
---

# ② 业务检查

> **推荐指南**：不按本指南的 PR 打回。

## 输出

## ② 业务检查结论：通过 / 打回 / 待验证
"""

OVERVIEW_TEXT = """# Skill 清单

| Skill | 负责层级 | 触发时机 | 输入 | 输出 | 产出物 | 拦截规则 |
|---|---|---|---|---|---|---|
| [layer-l2-core](../../skills/layer-l2-core/SKILL.md) | ② 业务 | 改 core/ | 改动 | C1～C12 结论 | 结论表 | 出现 C++ |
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
    write(root, "app/contract/include/xiaotai/ui_contract.h", "#pragma once\n")
    write(root, "net/api/include/xiaotai/cloud_service.h", "#pragma once\n")
    write(root, "core/call.c", '#include "xiaotai/cloud_service.h"\n#include "core/media/include/xt_media.h"\n#include <string.h>\n')
    write(root, "core/media/pipe.c", '#include "hal/include/xt_audio.h"\n')
    write(root, "app/view.c", '#include "app/contract/include/xiaotai/ui_contract.h"\n#include "lvgl.h"\n')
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

    def test_exception_ledger_is_protected_and_registered(self):
        import github_guardrails as gates

        self.assertTrue(gates.is_protected_path(boundaries.EXCEPTION_LEDGER))
        owners = (REPO / ".github" / "CODEOWNERS").read_text(encoding="utf-8")
        self.assertRegex(owners, r"(?m)^/tools/3_0_boundary_exceptions\.json\s+@tangeai-60\s*$")
        check_sh = (REPO / "tools" / "check.sh").read_text(encoding="utf-8")
        self.assertIn("tools/check_3_0_boundaries.py", check_sh)
        self.assertIn("tools/tests/test_p0_boundary_matrix.py", check_sh)


class FixedViolationAndCleanupTest(unittest.TestCase):
    """固定违规夹具按（规则、源文件、行号）精确匹配，并验证清除后通过，不绑定实仓存量。"""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        make_tree(self.root)
        write(self.root, "net/api/include/xiaotai/api.h", "#pragma once\n")
        write(self.root, "core/cloud/include/xiaotai/cloud.h", "#pragma once\n")

    def tearDown(self):
        self.tmp.cleanup()

    def test_exact_rule_file_line_and_cleanup_passes(self):
        cloud_h = write(self.root, "core/cloud/include/xiaotai/cloud.h", '#pragma once\n#include "xiaotai/api.h"\n')
        desk_c = write(self.root, "app/desk_console/src/desk_console.c", '#include "xiaotai/cloud.h"\n')
        live_c = write(
            self.root,
            "firmware/esp-idf/common/xiaotai_esp_app/src/live_ai.c",
            'const char *u = "/v1/call/request";\nvoid f(void) { xiaotai_api_session(0); }\n',
        )
        screen_c = write(
            self.root,
            "firmware/esp-idf/common/xiaotai_esp_app/src/status_screen.c",
            "void r(void) { xiaotai_hal_display(0); }\n",
        )
        drv_c = write(self.root, "hal/drivers/esp-idf/audio_es8311.c", '#include "esp_codec_dev.h"\n')
        board_c = write(self.root, "boards/demo/board/board.c", "void board_init(void) {}\n")

        raw = boundaries.run_checks(self.root, use_exceptions=False)
        triples = {(f.rule, f.path, f.line) for f in raw}
        expected = {
            ("CR-01", "core/cloud/include/xiaotai/cloud.h", 2),
            ("CR-01", "app/desk_console/src/desk_console.c", 1),
            ("CR-03", "firmware/esp-idf/common/xiaotai_esp_app/src/live_ai.c", 1),
            ("CR-03", "firmware/esp-idf/common/xiaotai_esp_app/src/live_ai.c", 2),
            ("CR-06", "firmware/esp-idf/common/xiaotai_esp_app/src/status_screen.c", 1),
            ("CR-05", "hal/drivers/esp-idf/audio_es8311.c", 1),
            ("CR-05", "boards/demo/board/board.c", 0),
        }
        self.assertTrue(expected <= triples, triples)

        # 只清除 cloud.h:2 后，cloud.h 不再报出，即使 desk_console.c 诊断说明里仍含 cloud.h 字样
        cloud_h.write_text("#pragma once\n", encoding="utf-8")
        after_cloud = {(f.rule, f.path, f.line) for f in boundaries.run_checks(self.root, use_exceptions=False)}
        self.assertNotIn(("CR-01", "core/cloud/include/xiaotai/cloud.h", 2), after_cloud)
        self.assertIn(("CR-01", "app/desk_console/src/desk_console.c", 1), after_cloud)

        # 全部清除后，检查器返回 0
        for fpath in (desk_c, live_c, screen_c, drv_c, board_c):
            fpath.unlink()
        code, out = run(self.root)
        self.assertEqual(code, 0, out)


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
        self.assertRejected("LAYOUT", "⑤ 外设抽象", "hal")

    def test_missing_layer_readme(self):
        (self.root / "port" / "README.md").unlink()
        self.assertRejected("LAYOUT", "⑦ 芯片接口", "port/README.md")

    def test_lower_layer_includes_upper_layer(self):
        write(self.root, "net/http.c", '#include "core/include/xt_core.h"\n')
        out = self.assertRejected("CR-01", "④a 云服务与传输", "net/http.c:1")
        self.assertIn("模块依赖矩阵", out)

    def test_app_skips_contract_and_calls_network(self):
        write(self.root, "app/page.c", '#include <stdio.h>\n#include "net/include/xt_http.h"\n')
        self.assertRejected("CR-01", "① 界面与交互", "app/page.c:2")

    def test_new_layer_includes_legacy_directory(self):
        write(self.root, "core/room.c", '#include "../product/include/xiaotai_room.h"\n')
        self.assertRejected("CR-01", "② 业务", "core/room.c:1")

    def test_core_rejects_cpp_file(self):
        write(self.root, "core/session.cpp", "int x;\n")
        self.assertRejected("CORE-C", "② 业务", "core/session.cpp")

    def test_core_rejects_cpp_standard_header(self):
        write(self.root, "core/session.h", "#include <vector>\n")
        self.assertRejected("CORE-C", "② 业务", "core/session.h:1")

    def test_core_rejects_vendor_header(self):
        write(self.root, "core/heap.c", '#include "esp_heap_caps.h"\n')
        self.assertRejected("CR-02", "② 业务", "core/heap.c:1")

    def test_hal_interface_rejects_vendor_header(self):
        write(self.root, "hal/include/xt_audio.h", '#include "driver/i2s_std.h"\n')
        self.assertRejected("CR-05", "⑤ 外设抽象", "hal/include/xt_audio.h:1")

    def test_hal_driver_rejects_vendor_and_hal_headers(self):
        write(self.root, "hal/drivers/es8311/es8311.c", '#include "driver/i2c_master.h"\n#include "hal/include/xt_audio.h"\n')
        out = self.assertRejected("CR-05", "⑥ 跨芯片外设驱动", "hal/drivers/es8311/es8311.c:1")
        self.assertIn("[CR-01] ⑥ 跨芯片外设驱动 hal/drivers/es8311/es8311.c:2", out)

    def test_tirtc_header_outside_rtc(self):
        write(self.root, "net/esp-idf/client.c", '#include "tirtc/tirtc.h"\n')
        self.assertRejected("CR-04", "④a 云服务与传输", "net/esp-idf/client.c:1")

    def test_tirtc_header_only_in_the_tirtc_backend(self):
        write(self.root, "net/rtc/src/session.c", '#include "tirtc/tiRTC.h"\n')
        self.assertRejected("CR-04", "④a 音视频传输", "net/rtc/src/session.c:1")
        write(self.root, "net/rtc/src/session.c", '#include "basedef.h"\n#include "tgtrp.h"\n')
        self.assertRejected("CR-04", "④a 音视频传输", "net/rtc/src/session.c:2")
        write(self.root, "net/rtc/src/session.c", '#include "freertos/FreeRTOS.h"\n')
        self.assertRejected("CR-05", "④a 音视频传输", "net/rtc/src/session.c:1")

    def test_tirtc_backend_may_use_tirtc_and_rtos_headers(self):
        write(self.root, "net/rtc/tirtc/src/rtc_tirtc.c", '#include "tirtc/tiRTC.h"\n')
        write(self.root, "net/rtc/tirtc/esp/tirtc_abi.c", '#include "freertos/FreeRTOS.h"\n')
        write(self.root, "net/rtc/src/session.c", '#include "xiaotai/rtc_tirtc.h"\n')
        write(self.root, "net/rtc/tirtc/include/xiaotai/rtc_tirtc.h", "#pragma once\n")
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_core_rejects_lvgl(self):
        write(self.root, "core/view_model.c", '#include "lvgl.h"\n')
        self.assertRejected("CR-01", "② 业务", "core/view_model.c:1")

    def test_rtc_binary_without_manifest(self):
        write(self.root, "net/rtc/esp32s3/lib/libTiRTC.a", "binary")
        out = self.assertRejected("RTC", "④a 云服务与传输", "net/rtc/esp32s3/lib/libTiRTC.a")
        self.assertIn("官网来源说明", out)
        self.assertIn("SHA256SUMS", out)

    def test_rtc_binary_hash_mismatch(self):
        write(self.root, "net/rtc/esp32s3/lib/libTiRTC.a", "binary")
        write(self.root, "net/rtc/esp32s3/SOURCE.md", f"下载地址：{OFFICIAL_TIRTC_RELEASE}/tirtc.zip\n")
        write(self.root, "net/rtc/esp32s3/SHA256SUMS.txt", "0" * 64 + "  lib/libTiRTC.a\n")
        out = self.assertRejected("RTC", "④a 云服务与传输", "net/rtc/esp32s3/lib/libTiRTC.a")
        self.assertIn("不一致", out)

    def test_rtc_binary_with_matching_manifest_passes(self):
        write(self.root, "net/rtc/esp32s3/lib/libTiRTC.a", "binary")
        write(self.root, "net/rtc/esp32s3/SOURCE.md", f"下载地址：{OFFICIAL_TIRTC_RELEASE}/tirtc.zip\n")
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
        self.assertRejected("BOARD", "⑤ 板级", "boards/demo/board/board.json")

    def test_board_rejects_product_field(self):
        for field in ("applications", "required_features", "optional_features"):
            with self.subTest(field=field):
                self.write_board(**{field: ["doorbell"]})
                self.assertRejected("BOARD", "⑤ 板级", "boards/demo/board/board.json")

    def test_board_accepts_amp_enable_wiring(self):
        amp = {"kind": "enable_gpio", "enable_pin": 12, "enable_active_low": True, "shared_power_pin": -1}
        self.write_board(sdk_managed={"audio": {"amp": amp}})
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_board_rejects_toggles_inside_amp(self):
        for field in ("enable_ai_talk", "enable_wechat", "disable_cloud", "feature_enabled", "enable_pin_feature"):
            with self.subTest(field=field):
                self.write_board(sdk_managed={"audio": {"amp": {field: True}}})
                out = self.assertRejected("BOARD", "⑤ 板级", "boards/demo/board/board.json")
                self.assertIn(f"sdk_managed.audio.amp.{field}", out)

    def test_board_rejects_feature_toggle(self):
        self.write_board(enable_wechat=True)
        self.assertRejected("BOARD", "⑤ 板级", "boards/demo/board/board.json")

    def test_schema2_board_rejects_variant_interaction(self):
        self.write_board(variants=[{"name": "default", "default": True, "interaction_profile": "touch-full"}])
        out = self.assertRejected("BOARD", "⑤ 板级", "boards/demo/board/board.json")
        self.assertIn("interaction_profile", out)

    def test_product_rejects_pin(self):
        self.write_product(speaker={"pa_pin": 46})
        out = self.assertRejected("PRODUCT", "① 产品清单", "products/doorbell/product.json")
        self.assertIn("speaker.pa_pin", out)

    def test_product_rejects_chip_name(self):
        self.write_product(optional_features=["call", "esp32s3-camera"])
        self.assertRejected("PRODUCT", "① 产品清单", "products/doorbell/product.json")

    def test_product_rejects_board(self):
        self.write_product(board="no-such-board")
        out = self.assertRejected("PRODUCT", "① 产品清单", "products/doorbell/product.json")
        self.assertIn("P2 board", out)

    def test_product_rejects_registered_board_in_values(self):
        self.write_product(applications=["doorbell", "demo-board"])
        self.assertRejected("PRODUCT", "① 产品清单", "products/doorbell/product.json")

    def test_product_rejects_hardware_in_matching_id_and_directory(self):
        for name in ("doorbell-esp32s3", "demo-board", "waveshare-bell"):
            path = f"products/{name}/product.json"
            write(self.root, path, json.dumps(dict(PRODUCT, id=name)))
            self.assertRejected("PRODUCT", "① 产品清单", path)

    def test_product_rejects_tier(self):
        self.write_product(tier="T3")
        out = self.assertRejected("PRODUCT", "① 产品清单", "products/doorbell/product.json")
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
        out = self.assertRejected("CR-01", "② 业务", "core/session.c:1")
        self.assertIn("① 界面与交互", out)

    def test_common_rejects_core_header_found_by_location(self):
        write(self.root, "core/include/xiaotai/call.h", "#pragma once\n")
        write(self.root, "common/src/log.c", '#include "xiaotai/call.h"\n')
        out = self.assertRejected("CR-01", "公共基础", "common/src/log.c:1")
        self.assertIn("core/include/xiaotai/call.h", out)

    def test_port_rejects_common_header(self):
        write(self.root, "port/host/os.c", '#include "xiaotai/framework.h"\n')
        self.assertRejected("CR-01", "⑦ 芯片移植实现", "port/host/os.c:1")

    def test_relative_include_stays_in_own_layer(self):
        write(self.root, "port/common/rules.h", "#pragma once\n")
        write(self.root, "port/host/http.c", '#include "../common/rules.h"\n')
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_relative_include_into_other_layer_is_checked(self):
        write(self.root, "common/framework/src/view.h", "#pragma once\n")
        write(self.root, "port/host/os.c", '#include "../../common/framework/src/view.h"\n')
        self.assertRejected("CR-01", "⑦ 芯片移植实现", "port/host/os.c:1")

    def test_unregistered_xiaotai_header(self):
        write(self.root, "core/room.c", '#include "xiaotai/mystery.h"\n')
        out = self.assertRejected("CR-01", "② 业务", "core/room.c:1")
        self.assertIn("没有登记", out)

    def test_port_internal_header_is_private(self):
        write(self.root, "port/host/include/xiaotai/os_host.h", "#pragma once\n")
        write(self.root, "core/timer.c", '#include "xiaotai/os_host.h"\n')
        out = self.assertRejected("CR-01", "② 业务", "core/timer.c:1")
        self.assertIn("内部实现", out)

    def test_network_port_headers_only_for_net(self):
        write(self.root, "app/weather.c", '#include "xiaotai/port/http.h"\n')
        self.assertRejected("CR-03", "① 界面与交互", "app/weather.c:1")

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

    def test_core_allows_net_api_cloud_service_but_rejects_api_h_and_low_level_net(self):
        write(self.root, "net/api/include/xiaotai/cloud_service.h", "#pragma once\n")
        write(self.root, "net/api/include/xiaotai/api.h", "#pragma once\n")
        write(self.root, "net/include/xiaotai/net.h", "#pragma once\n")
        write(self.root, "net/signaling/include/xiaotai/presence.h", "#pragma once\n")
        write(self.root, "net/discovery/include/xiaotai/discovery.h", "#pragma once\n")

        write(self.root, "core/cloud/src/ok.c", '#include "xiaotai/cloud_service.h"\n')
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

        for bad in ("xiaotai/api.h", "xiaotai/net.h", "xiaotai/presence.h", "xiaotai/discovery.h"):
            with self.subTest(header=bad):
                p = write(self.root, "core/cloud/src/bad.c", f'#include "{bad}"\n')
                try:
                    self.assertRejected("CR-01", "② 业务", "core/cloud/src/bad.c:1")
                finally:
                    p.unlink()

    def test_tests_skip_scope_only_matches_module_level_tests(self):
        write(self.root, "hal/include/xiaotai/hal.h", "#pragma once\n")
        write(self.root, "core/call/include/xiaotai/call.h", "#pragma once\n")

        # 模块级 tests/ 目录暂跳过（待裁定）
        write(self.root, "core/call/tests/fake.c", '#include "xiaotai/hal.h"\n')
        write(self.root, "net/tests/fake.c", '#include "xiaotai/call.h"\n')
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

        # src/tests/、firmware/**/tests/、boards/**/tests/ 绝不跳过
        for bad_path, inc, layer in (
            ("core/call/src/tests/evil.c", "xiaotai/hal.h", "② 业务"),
            ("firmware/demo/tests/evil.c", "xiaotai/call.h", "⑦ 启动装配"),
            ("boards/demo/tests/evil.c", "xiaotai/call.h", "⑤ 板级"),
        ):
            with self.subTest(path=bad_path):
                p = write(self.root, bad_path, f'#include "{inc}"\n')
                try:
                    self.assertRejected("CR-01", layer, f"{bad_path}:1")
                finally:
                    p.unlink()


class LedgerBootstrapGuardTest(unittest.TestCase):
    """首次引入台账的防漏洞护栏：未匹配受保护指纹不得私建台账，退役删除后不得重引入。"""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        make_tree(self.root)
        self.git("init", "-q", "-b", "candidate")
        self.git("add", ".")
        self.git("commit", "-q", "-m", "base")
        self.git("update-ref", "refs/remotes/origin/3.0", self.git("rev-parse", "HEAD"))

    def tearDown(self):
        self.tmp.cleanup()

    def git(self, *args: str) -> str:
        env = {
            "PATH": os.environ["PATH"],
            "HOME": str(self.root),
            "GIT_CONFIG_NOSYSTEM": "1",
            "GIT_CONFIG_GLOBAL": os.devnull,
            "GIT_CEILING_DIRECTORIES": str(self.root.parent),
        }
        return subprocess.check_output(
            [
                "git", "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid",
                "-c", "core.hooksPath=/dev/null", "-c", "commit.gpgSign=false", *args,
            ],
            cwd=self.root,
            env=env,
            text=True,
        ).strip()

    def test_arbitrary_ledger_rejected_when_origin_has_none(self):
        write(self.root, "net/api/include/xiaotai/api.h", "#pragma once\n")
        write(self.root, "core/cloud/include/xiaotai/cloud.h", '#include "xiaotai/api.h"\n')
        fake_entry = [{
            "rule": "CR-01",
            "path": "core/cloud/include/xiaotai/cloud.h",
            "target": "xiaotai/api.h",
            "count": 1,
            "issue": 170,
            "reason": "企图私自新建台账",
            "remove_when": "无",
        }]
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(fake_entry))
        code, out = run(self.root)
        self.assertEqual(code, 1, out)
        self.assertIn("[LEDGER]", out)
        self.assertIn("不允许私自新增例外台账", out)

    def test_retired_deleted_ledger_cannot_reintroduce_entries(self):
        write(self.root, "net/api/include/xiaotai/api.h", "#pragma once\n")
        write(self.root, "core/cloud/include/xiaotai/cloud.h", '#include "xiaotai/api.h"\n')
        entry = [{
            "rule": "CR-01",
            "path": "core/cloud/include/xiaotai/cloud.h",
            "target": "xiaotai/api.h",
            "count": 1,
            "issue": 170,
            "reason": "历史存量",
            "remove_when": "迁出后删除",
        }]
        # 模拟历史上曾有台账，后因清零在 origin/3.0 上被删除
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(entry))
        self.git("add", boundaries.EXCEPTION_LEDGER)
        self.git("commit", "-q", "-m", "add ledger")
        (self.root / boundaries.EXCEPTION_LEDGER).unlink()
        self.git("rm", "-q", boundaries.EXCEPTION_LEDGER)
        self.git("commit", "-q", "-m", "retire ledger")
        self.git("update-ref", "refs/remotes/origin/3.0", self.git("rev-parse", "HEAD"))

        # 候选分支试图重新引入该条目：必须拒绝
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(entry))
        code, out = run(self.root)
        self.assertEqual(code, 1, out)
        self.assertIn("[LEDGER]", out)
        self.assertIn("禁止新增、替换或重新引入", out)

    def test_directory_entry_matches_only_own_rule_and_rejects_dormant(self):
        d = "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/"
        write(self.root, "core/call/include/xiaotai/call.h", "#pragma once\n")
        write(self.root, d + "main/a.c", '#include "xiaotai/call.h"\nvoid f(void) { TiRtcUninit(); }\n')
        cr01_only = [{
            "rule": "CR-01",
            "path": d,
            "issue": 160,
            "reason": "旧工程 CR-01",
            "remove_when": "迁入共享工程",
        }]
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(cr01_only))
        self.git("add", boundaries.EXCEPTION_LEDGER)
        self.git("commit", "-q", "-m", "baseline dir cr01")
        self.git("update-ref", "refs/remotes/origin/3.0", self.git("rev-parse", "HEAD"))

        # CR-01 目录条目不得跨规则屏蔽 CR-04
        code, out = run(self.root)
        self.assertEqual(code, 1, out)
        self.assertIn("[CR-04]", out)
        self.assertNotIn("[CR-01]", out)

        # 零发现的休眠目录条目必须判过期
        dormant_dir = "firmware/esp-idf/esp32p4/waveshare-p4-xiaotai/"
        write(self.root, dormant_dir + "main/main.c", '#include "sdkconfig.h"\n')
        dormant = [{
            "rule": "CR-01",
            "path": dormant_dir,
            "issue": 159,
            "reason": "休眠条目",
            "remove_when": "删除",
        }]
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(dormant))
        self.git("add", boundaries.EXCEPTION_LEDGER)
        self.git("commit", "-q", "-m", "baseline dormant")
        self.git("update-ref", "refs/remotes/origin/3.0", self.git("rev-parse", "HEAD"))
        code, out = run(self.root)
        self.assertEqual(code, 1, out)
        self.assertIn("未匹配到任何同规则存量越界，视为过期", out)

    def test_non_bootstrap_rejects_pending_issue_and_metadata_mutation(self):
        write(self.root, "net/api/include/xiaotai/api.h", "#pragma once\n")
        write(self.root, "core/cloud/include/xiaotai/cloud.h", '#include "xiaotai/api.h"\n')
        # 非引导台账出现“待建”必须判失败
        pending = [{
            "rule": "CR-01",
            "path": "core/cloud/include/xiaotai/cloud.h",
            "target": "xiaotai/api.h",
            "count": 1,
            "issue": "待建",
            "reason": "旧引用",
            "remove_when": "迁出",
        }]
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(pending))
        self.git("add", boundaries.EXCEPTION_LEDGER)
        self.git("commit", "-q", "-m", "pending baseline")
        self.git("update-ref", "refs/remotes/origin/3.0", self.git("rev-parse", "HEAD"))
        code, out = run(self.root)
        self.assertEqual(code, 1, out)
        self.assertIn("非引导台账禁止使用“待建”", out)

        # 非删除类修改（篡改 issue / reason / remove_when）必须判失败
        base_entry = [{
            "rule": "CR-01",
            "path": "core/cloud/include/xiaotai/cloud.h",
            "target": "xiaotai/api.h",
            "count": 1,
            "issue": 170,
            "reason": "原理由",
            "remove_when": "原删除条件",
        }]
        write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(base_entry))
        self.git("add", boundaries.EXCEPTION_LEDGER)
        self.git("commit", "-q", "-m", "valid baseline")
        self.git("update-ref", "refs/remotes/origin/3.0", self.git("rev-parse", "HEAD"))
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

        for field, value in (("issue", 171), ("reason", "改理由"), ("remove_when", "改条件")):
            with self.subTest(mutated=field):
                mutated = [dict(base_entry[0], **{field: value})]
                write(self.root, boundaries.EXCEPTION_LEDGER, json.dumps(mutated))
                code, out = run(self.root)
                self.assertEqual(code, 1, out)
                self.assertIn(f"禁止修改基线台账条目的 {field}", out)


class FastGateTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def write(self, name, text):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def findings(self, rule):
        return {f.path for f in boundaries.check_sources(self.root) if f.rule == rule}

    def test_unassigned_sources(self):
        bad = {"products/demo/a.c", "unassigned/file.cpp", "new/include/x.h", "loose.c"}
        for name in bad | {"product/src/a.c", "tests/host/a.h", "core/src/a.c", "output/generated.c"}:
            self.write(name, "")
        self.assertEqual(self.findings("UNASSIGNED"), bad)

    def test_reverse_extern(self):
        self.write("app/src/display.c", "void paint_view(void) {}")
        self.write("core/src/a.c", "extern void\npaint_view(void);")
        self.write("common/framework/src/b.c", "extern int companion_ui_state;")
        self.write("net/api/src/c.c", "extern void xiaotai_ui_core_draw(void);")
        self.write("core/media/d.c", "extern void app_draw(void);")
        self.write("core/src/ok.c", 'extern int other(void); /* extern int app_fake; */')
        self.assertEqual(self.findings("UI-EXTERN"), {
            "core/src/a.c", "common/framework/src/b.c", "net/api/src/c.c", "core/media/d.c"})

    def test_extern_declarators_and_non_ui_names(self):
        self.write("app/src/view.c", "typedef void (*callback)(int);\nint paint(void) { return 0; }")
        self.write("app/ui_themes/demo/tests/helper.c", "void helper(void) {}")
        self.write("core/a.c", "extern int (paint)(void);")
        self.write("net/b.c", "extern int ok(void), paint(void);")
        self.write("core/c.c", "extern void (*companion_ui_draw)(int);")
        self.write("core/ok.c", """extern void (*callback)(int);
extern void helper(void);
extern int xiaotai_app_switch(void);
extern bool xiaotai_app_foreground(void);
extern int allowed(int paint, void (*app_notify)(int));""")
        self.assertEqual(self.findings("UI-EXTERN"), {"core/a.c", "net/b.c", "core/c.c"})

    def test_unassigned_git_ignore(self):
        subprocess.run(["git", "init", "-q"], cwd=self.root, check=True)
        self.write(".gitignore", "/tirtc-sdk/\nbuild-*/\nvenv/\nnode_modules/\n")
        for top in ("tirtc-sdk", "build-dev", "venv", "node_modules", "unknown"):
            self.write(top + "/demo.c", "")
        subprocess.run(["git", "add", "-f", "venv/demo.c"], cwd=self.root, check=True)
        self.assertEqual(self.findings("UNASSIGNED"), {"unknown/demo.c", "venv/demo.c"})

    def test_l1_hardware_tokens(self):
        self.write("app/a.c", "int use_ppa_blit;")
        self.write("app/b.h", "int DMA2D;")
        self.write("app/c.c", "int kappa; // dma2d")
        self.write("core/a.c", "int ppa_config;")
        self.write("common/framework/b.h", "int use_dma2d;")
        self.assertEqual(self.findings("CR-02"), {"app/a.c", "app/b.h", "core/a.c", "common/framework/b.h"})

    def test_portable_sources_and_tests(self):
        bad = {"tests/host/a.c": "pthread_barrier_t b;", "core/tests/b.c": "epoll_wait();",
               "net/c.c": "eventfd(0,0);", "hal/d.h": "timerfd_create();",
               "port/tests/e.cpp": "pthread_barrier_init();", "tools/tests/host.c": "eventfd(0,0);"}
        for name, text in bad.items():
            self.write(name, text)
        for name in ("port/linux/a.c", "net/linux/b.c"):
            self.write(name, "eventfd(0,0);")
        self.write("app/a.c", 'puts("epoll_wait"); /* eventfd */ int my_eventfd;')
        self.assertEqual(self.findings("POSIX"), set(bad))

    def test_existing_barrier_cannot_grow(self):
        name = "port/tests/mqtt_lifecycle_test.c"
        self.write(name, "pthread_barrier_wait(&gate);\n")
        for args in (["init", "-q"], ["add", "."], ["-c", "user.name=test", "-c",
                     "user.email=test@example.org", "commit", "-qm", "base"]):
            subprocess.run(["git", *args], cwd=self.root, check=True)
        self.assertFalse(boundaries.check_sources(self.root, baseline_ref="HEAD"))
        self.write(name, "pthread_barrier_wait(&gate);\npthread_barrier_wait(&gate);")
        self.assertEqual([f.line for f in boundaries.check_sources(self.root, baseline_ref="HEAD")], [2])

    def test_managed_hal_target(self):
        self.write("hal/src/scaler.c", "")
        self.write("hal/CMakeLists.txt", "")
        self.assertTrue(self.findings("HAL-CMAKE"))
        self.write("hal/tests/CMakeLists.txt", "xiaotai_host_test(hal_managed_cover SOURCES ../src/scaler.c)")
        self.assertFalse(self.findings("HAL-CMAKE"))

    def test_hal_registration_and_guards(self):
        self.write("hal/src/base.c", "")
        valid = """if(ESP_PLATFORM)
set(hal_priv_requires framework)
if(IDF_TARGET STREQUAL "esp32p4" OR IDF_TARGET STREQUAL "esp32s31")
  list(APPEND hal_priv_requires esp_driver_ppa)
endif()
idf_component_register(SRCS src/base.c PRIV_REQUIRES ${hal_priv_requires})
if(CONFIG_SOC_PPA_SUPPORTED)
  target_sources(${COMPONENT_LIB} PRIVATE ${aec_dir}/video_ppa.c)
endif()
return()
endif()
add_library(xiaotai_hal STATIC src/base.c)
"""
        targets = 'IDF_TARGET STREQUAL "esp32p4" OR IDF_TARGET STREQUAL "esp32s31"'
        reverse = " OR ".join(reversed(targets.split(" OR ")))
        nested = valid.replace("CONFIG_SOC_PPA_SUPPORTED", "(CONFIG_SOC_PPA_SUPPORTED)")
        for good in (valid, nested.replace(targets, reverse),
                     valid.replace("PPA", "JPEG_CODEC").replace("driver_ppa", "driver_jpeg")):
            with self.subTest(cmake=good):
                self.write("hal/CMakeLists.txt", good)
                self.assertFalse(self.findings("HAL-CMAKE"))
        for bad in (valid, nested):
            for guard in ('IDF_TARGET STREQUAL "esp32p4"', "CONFIG_SOC_PPA_SUPPORTED"):
                with self.subTest(cmake=bad, guard=guard):
                    self.write("hal/CMakeLists.txt", bad.replace(targets, guard))
                    self.assertTrue(self.findings("HAL-CMAKE"))
        registration = next(line for line in valid.splitlines() if line.startswith("idf_component_register"))
        late = valid.replace(registration, "").replace("if(IDF_TARGET", registration + "\nif(IDF_TARGET", 1)
        for broken in (late, valid.replace("src/base.c", "", 1), valid.replace("STATIC src/base.c", "STATIC"),
                       valid.replace("PPA_SUPPORTED", "OTHER_SUPPORTED", 1),
                       valid.replace("if(CONFIG_SOC_PPA_SUPPORTED)\n  target", "if(ESP_PLATFORM)\n  target"),
                       valid.replace("esp_driver_ppa", "other"), valid.replace("PRIV_REQUIRES", "REQUIRES")):
            with self.subTest(cmake=broken):
                self.write("hal/CMakeLists.txt", broken + "# src/base.c esp_driver_ppa")
                self.assertTrue(self.findings("HAL-CMAKE"))


if __name__ == "__main__":
    unittest.main()
