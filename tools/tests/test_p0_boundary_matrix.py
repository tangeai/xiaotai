"""PRD v2.1 §1.4、§6 静态门禁。固定夹具独立于仓库当前的存量数量。"""

import hashlib
import json
import os
import shutil
import subprocess
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_check_3_0_boundaries import BOARD, PRODUCT, PROFILES, REPO, boundaries, add_legacy_policy, policy_fixture, write  # noqa: E402

# 用真实目录和公开头路径建最小工程。仅构造空头，避免引入传递依赖或改写归属表。
# Exercise every remaining assembly header until the last one is retired.
ASSEMBLY_STEMS = tuple(sorted(p.stem for p in (REPO / "common/framework/include/xiaotai").glob("*_assembly.h")))
HEADERS = {
    "esp_app": "firmware/esp-idf/common/xiaotai_esp_app",
    "app_start": "common/framework", **dict.fromkeys(ASSEMBLY_STEMS, "common/framework"),
    "view": "common/framework", "framework": "common/framework",
    "eventlog": "common/eventlog", "json": "common/json",
    "touch_ui": "app/status_panel", "call": "core/call", "media": "core/media",
    "api": "net/api", "net": "net", "rtc_backend": "net/rtc",
    "hal": "hal", "board_ops": "hal", "drivers/button_gpio": "hal/drivers",
    **{"port/" + key: "port" for key in ("clock", "sys", "mem", "kv", "log", "http", "mqtt")},
}
APP = "app/status_panel/src/panel.c"
CORE = "core/call/src/call.c"
ARB = "common/framework/src/framework.c"
NET = "net/api/src/api.c"
MEDIA = "core/media/src/bridge.c"
HAL = "hal/src/audio.c"
DRIVER = "hal/drivers/esp-idf/button_gpio.c"
PORT = "port/esp-idf/src/system.c"
BASE = "common/eventlog/src/eventlog.c"
BOOT = "firmware/esp-idf/app/main/main.c"
GLUE = "firmware/esp-idf/common/xiaotai_esp_app/src/"
ADAPTER = "net/rtc/tirtc/src/rtc_tirtc.c"

# 各行依次列出调用方、允许的头、禁止的头。同目录下的不同职责也要区分。
ROWS = (
    (APP, "view eventlog", "call api media hal drivers/button_gpio"),
    (CORE, "media eventlog", "touch_ui rtc_backend hal drivers/button_gpio port/http port/mqtt"),
    (ARB, "eventlog", "touch_ui call api media hal drivers/button_gpio"),
    (NET, "eventlog port/http port/mqtt port/sys port/kv", "touch_ui call drivers/button_gpio"),
    (MEDIA, "hal eventlog port/sys port/mem", "touch_ui call drivers/button_gpio net port/http port/mqtt"),
    (HAL, "drivers/button_gpio port/sys eventlog", "touch_ui call api media"),
    (DRIVER, "port/sys", "touch_ui call api media hal json port/kv"),
    (PORT, "port/sys", "touch_ui call api media hal drivers/button_gpio eventlog"),
    (BASE, "port/sys port/mem port/clock port/kv port/log", "touch_ui call api media hal drivers/button_gpio"),
)


class PublicMediaSurface(unittest.TestCase):
    def check_value_headers(self, compiler, standard, language):
        def check(header, code):
            return subprocess.run([compiler, standard, "-Wall", "-Werror", "-fsyntax-only",
                                   "-I", str(REPO / "core/media/include"), "-x", language, "-"],
                                  input=f'#include "xiaotai/{header}.h"\n' * 2 + code,
                                  capture_output=True, text=True)

        for header in ("media_observation", "media_analysis"):
            with self.subTest(header=header):
                ok = check(header, "xiaotai_media_observation_t event;")
                self.assertEqual(ok.returncode, 0, ok.stderr)
                denied = check(header, "void f(void) { (void)xiaotai_media_stop(1, 0); }")
                self.assertNotEqual(denied.returncode, 0)
                self.assertIn("xiaotai_media_stop", denied.stderr)

    @unittest.skipUnless(shutil.which("cc"), "requires a host C compiler")
    def test_image_header_exposes_values_but_no_control(self):
        self.check_value_headers("cc", "-std=c11", "c")

    @unittest.skipUnless(shutil.which("c++"), "requires a host C++ compiler")
    def test_image_header_exposes_values_but_no_control_cpp(self):
        self.check_value_headers("c++", "-std=c++17", "c++")


class Fixture(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        policy_fixture(self.root)
        for name, owner in HEADERS.items():
            path = f"{owner}/include/xiaotai/{name}.h"
            write(self.root, path)

    def probe(self, path, code, allowed=False, *, line=2, rule=None):
        # 每次只有一处待测语句。其他文件、其他行的诊断不能代替本例。
        with self.subTest(path=path, code=code, allowed=allowed):
            prefix = "" if code.startswith("/* Generated") else "\n"
            file = write(self.root, path, prefix + code + "\n")
            try:
                hits = [f for f in boundaries.check_sources(self.root) if f.path == path]
                if allowed:
                    self.assertEqual([], hits)
                elif rule:
                    self.assertIn((line, rule), [(f.line, f.rule) for f in hits])
                else:
                    self.assertTrue(any(f.line == line and f.rule and f.message for f in hits), hits)
            finally:
                file.unlink()


class AssemblyBoundary(Fixture):
    @unittest.skipUnless(shutil.which("cmake"), "requires CMake")
    def test_assembly_compiles_with_public_headers_only(self):
        build = self.root / "build"
        subprocess.run(["cmake", "-S", REPO / "assembly", "-B", build], check=True)
        subprocess.run(["cmake", "--build", build, "--target", "assembly_providers_test"], check=True)
        subprocess.run(["ctest", "-R", "^assembly_providers$", "--output-on-failure"], cwd=build, check=True)

    def test_cloud_wiring(self):
        write(self.root, "core/cloud/include/xiaotai/cloud_live.h")
        write(self.root, "core/cloud/src/private.h")
        self.probe("assembly/root.c", '#include "xiaotai/cloud_live.h"', True)
        self.probe("assembly/root.c", '#include "../core/cloud/src/private.h"', rule="CR-01")

    def test_public_wiring(self):
        for key, owner in {
            "ui_live": "app/status_panel", "console_live": "app/desk_console",
            "business_live": "core/desk", "net_live": "net", "net_api_live": "net/api",
            "media_live": "core/media", "hal_live": "hal", "resource_lease": "common/framework",
        }.items():
            write(self.root, f"{owner}/include/xiaotai/{key}.h")
            self.probe("assembly/root.c", f'#include "xiaotai/{key}.h"', True)
        for header in ("stdint.h", "xiaotai_product_config.h", "xiaotai/framework.h", "xiaotai/port/sys.h"):
            self.probe("assembly/root.c", f'#include <{header}>', True)
        self.probe(CORE, '#include "xiaotai/net_live.h"')
        write(self.root, "assembly/private.h")
        self.probe("assembly/root.c", '#include "private.h"', True)
        self.probe(CORE, '#include "../../../assembly/private.h"')

    def test_root_is_closed_by_default(self):
        for key in ("drivers/button_gpio", "port/kv", "api", "net", "rtc_backend", "hal",
                    *ASSEMBLY_STEMS, "touch_ui", "media", "board_ops"):
            self.probe("assembly/root.c", f'#include "xiaotai/{key}.h"')
        for code in ('#include "../net/src/store.h"', '#include "unknown.h"', '#include HEADER',
                     'extern void hidden(void);', '__attribute__((weak)) void hidden(void) {}'):
            self.probe("assembly/root.c", code)
        self.probe("assembly/CMakeLists.txt", "target_include_directories(root PRIVATE ../net/src)", line=0)

    def test_root_linkage(self):
        self.probe("assembly/root.h", 'extern "C" {\n#include "xiaotai/framework.h"\n}', True)
        self.probe("assembly/root.h", 'extern "C" void hidden(void);')
        self.probe("core/call/CMakeLists.txt", "target_sources(call PRIVATE $<TARGET_OBJECTS:xiaotai_assembly>)", line=0)

    def test_root_build_isolation(self):
        for arg in ("../hal/drivers/include", "../port/host/include", "../core/live/src"):
            self.probe("assembly/CMakeLists.txt", f"target_include_directories(root PRIVATE {arg})", line=0)
        self.probe("core/call/CMakeLists.txt", "target_link_libraries(call PRIVATE xiaotai_assembly)", line=0)

    def test_root_isolation(self):
        for rule, code in (("CR-02", "esp32s3"), ("CR-02", "esp_restart();"), ("CR-02", '#include "freertos/FreeRTOS.h"'),
                           ("CR-03", '#include "xiaotai/port/http.h"'), ("CR-03", '"/v1/data"'),
                           ("CR-03", '"device/id/cmd"'), ("CR-03", "xiaotai_mqtt_publish();"),
                           ("CR-04", '#include "tirtc/tiRTC.h"'), ("CR-04", "TiRtcStart();")):
            with self.subTest(code=code):
                write(self.root, "assembly/root.c", code)
                self.assertIn(rule, {f.rule for f in boundaries.check_sources(self.root)
                                     if f.path == "assembly/root.c"})


class BoundaryMatrix(Fixture):
    def test_resource_lease_is_arbitration_not_shared_common(self):
        header = "xiaotai/resource_lease.h"
        full = f"common/framework/include/{header}"
        write(self.root, full, '#include "xiaotai/framework.h"\n')
        for path in (CORE, ARB, "common/framework/tests/resource_lease_contract.c",
                     APP, MEDIA, NET, "net/src/net.c", ADAPTER, HAL, DRIVER, PORT, BASE):
            allowed = path == CORE or path.startswith("common/framework/")
            relative = Path(os.path.relpath(full, Path(path).parent)).as_posix()
            for include in (header, full, relative, "./xiaotai/./resource_lease.h"):
                self.probe(path, f'#include "{include}"', allowed)
        self.probe(APP, '#include "xiaotai/framework.h"', True)
        self.assertEqual(boundaries.header_index(self.root)[header].module, "arb")

    def test_cloud_media_bridge_visibility(self):
        header = "xiaotai/cloud_media_bridge.h"
        full = f"net/api/include/{header}"
        write(self.root, full, '#include "xiaotai/media_frame.h"\n')
        write(self.root, "core/media/include/xiaotai/media_frame.h")
        write(self.root, "net/api/include/xiaotai/cloud_service.h")
        self.probe(CORE, '#include "xiaotai/cloud_service.h"', True)
        for path in (CORE, APP, MEDIA, NET, "net/rtc/src/transport.c", "net/src/transport.c"):
            for include in (header, full, f"./{header}", f"./{full}",
                            "xiaotai/./cloud_media_bridge.h", "xiaotai/sub/../cloud_media_bridge.h",
                            "net/api/include/./xiaotai/cloud_media_bridge.h",
                            "net/api/src/../include/xiaotai/cloud_media_bridge.h",
                            Path(os.path.relpath(full, Path(path).parent)).as_posix()):
                with self.subTest(path=path, include=include):
                    file = write(self.root, path, f'#include "{include}"\n')
                    hits = [(f.rule, f.line) for f in boundaries.check_sources(self.root) if f.path == path]
                    file.unlink()
                    self.assertEqual(hits, [] if path.startswith("net/") else [("CR-01", 1)])
        table = json.loads((REPO / boundaries.HEADER_TABLE).read_text(encoding="utf-8"))
        self.assertEqual(table["headers"].get(header), "net_api")

    def test_bridge_include_search_fallback(self):
        header = "xiaotai/cloud_media_bridge.h"
        write(self.root, f"net/api/include/{header}")
        for path in ("app/desk_console/src/desk.c", CORE, NET):
            for include in (f"../include/{header}", f"./../include/./{header}",
                            f"../include/xiaotai/../{header}", f"../../api/include/{header}"):
                for left, right in (('"', '"'), ("<", ">")):
                    with self.subTest(path=path, include=include, delimiter=left):
                        file = write(self.root, path, f"#include {left}{include}{right}\n")
                        hits = [(f.rule, f.line) for f in boundaries.check_sources(self.root) if f.path == path]
                        file.unlink()
                        self.assertEqual(hits, [] if path == NET else [("CR-01", 1)])

    def test_bridge_quoted_local_file_has_priority(self):
        write(self.root, "net/api/include/xiaotai/cloud_media_bridge.h")
        write(self.root, "core/call/include/xiaotai/cloud_media_bridge.h")
        self.probe(CORE, '#include "../include/xiaotai/cloud_media_bridge.h"', True)
        self.probe(CORE, '#include <../include/xiaotai/cloud_media_bridge.h>')

    def check_hal_media_header(self, header, extra_callers=()):
        full = f"hal/include/{header}"
        write(self.root, full)
        for path in (MEDIA, HAL, APP, CORE, ARB, NET, "net/src/link.c", "net/rtc/src/link.c",
                     ADAPTER, DRIVER, PORT, BASE, BOOT, *extra_callers):
            for include in (header, full, f"./{header}", f"hal/include/./{header}"):
                self.probe(path, f'#include "{include}"', path in (MEDIA, HAL))
        table = json.loads((REPO / boundaries.HEADER_TABLE).read_text(encoding="utf-8"))
        self.assertEqual(table["headers"].get(header), "hal")

    def test_hal_tensor_visibility(self):
        self.check_hal_media_header("xiaotai/hal_tensor.h", ("boards/example/board_hooks.c",))

    def test_hal_tensor_include_search_fallback(self):
        full = "hal/include/xiaotai/hal_tensor.h"
        write(self.root, full)
        for path in (NET, "net/src/link.c", "net/rtc/src/link.c", ADAPTER, "boards/example/board_hooks.c"):
            for include in (f'"../../{full}"', f"<../../{full}>"):
                with self.subTest(path=path, include=include):
                    file = write(self.root, path, f"#include {include}\n")
                    hits = [(f.rule, f.line, f.target) for f in boundaries.check_sources(self.root)
                            if f.path == path]
                    file.unlink()
                    self.assertEqual(hits, [("CR-01", 1, full)])

    def test_hal_video_encoder_visibility(self):
        self.check_hal_media_header("xiaotai/hal_video_encoder.h")

    def test_hal_video_decoder_visibility(self):
        self.check_hal_media_header("xiaotai/hal_video_decoder.h", ("boards/example/board_hooks.c",))

    def test_hal_video_decoder_include_search_fallback(self):
        full = "hal/include/xiaotai/hal_video_decoder.h"
        write(self.root, full)
        for path in (NET, CORE, "boards/example/board_hooks.c"):
            for include in (f'"../../{full}"', f"<../../{full}>"):
                with self.subTest(path=path, include=include):
                    file = write(self.root, path, f"#include {include}\n")
                    hits = [(f.rule, f.line, f.target) for f in boundaries.check_sources(self.root)
                            if f.path == path]
                    file.unlink()
                    self.assertEqual(hits, [("CR-01", 1, full)])

    def test_hal_audio_aec_visibility(self):
        self.check_hal_media_header("xiaotai/hal_audio_aec.h", ("boards/example/board_hooks.c",))

    def test_hal_audio_aec_include_search_fallback(self):
        full = "hal/include/xiaotai/hal_audio_aec.h"
        write(self.root, full)
        # 从调用方 src/ 解析会落到不存在的同层路径，从 -Ihal/include 才命中真实头。
        for path in (NET, CORE):
            for include in (f'"../../{full}"', f"<../../{full}>"):
                with self.subTest(path=path, include=include):
                    file = write(self.root, path, f"#include {include}\n")
                    hits = [(f.rule, f.line, f.target) for f in boundaries.check_sources(self.root)
                            if f.path == path]
                    file.unlink()
                    self.assertEqual(hits, [("CR-01", 1, full)])

    def test_ui_surface_contract_visibility(self):
        header = "xiaotai/ui_surface.h"
        full = f"common/framework/include/{header}"
        write(self.root, full)
        for path, allowed in (
            (APP, True),
            (HAL, True),
            (CORE, True),
            (NET, True),
            (PORT, False),
            (DRIVER, False),
        ):
            for include in (header, full, f"./{header}"):
                with self.subTest(path=path, include=include):
                    file = write(self.root, path, f'#include "{include}"\n')
                    hits = [f for f in boundaries.check_sources(self.root) if f.path == path]
                    file.unlink()
                    expected = [] if allowed else [("CR-01", 1)]
                    self.assertEqual([(f.rule, f.line) for f in hits], expected)
        table = json.loads((REPO / boundaries.HEADER_TABLE).read_text(encoding="utf-8"))
        self.assertEqual(table["headers"].get(header), "common")

    def test_media_contract_visibility(self):
        for name in ("media_frame", "media_control"):
            header = f"xiaotai/{name}.h"
            full = f"core/media/include/{header}"
            write(self.root, full)
            for path, allowed in (
                (MEDIA, True),
                (APP, False),
                (ARB, False),
                (HAL, False),
                (DRIVER, False),
                (PORT, False),
                (NET, name == "media_frame"),
                (CORE, name == "media_control"),
                ("net/rtc/src/transport.c", name == "media_frame"),
                ("net/src/transport.c", name == "media_frame"),
                (ADAPTER, name == "media_frame"),
            ):
                for include in (header, full, f"./{header}", f"./{full}",
                                f"core/media/include/xiaotai/./{name}.h",
                                f"xiaotai//./{name}.h"):
                    with self.subTest(path=path, include=include):
                        file = write(self.root, path, f'#include "{include}"\n')
                        hits = [f for f in boundaries.check_sources(self.root) if f.path == path]
                        file.unlink()
                        expected = [] if allowed else [("CR-01", 1)]
                        self.assertEqual([(f.rule, f.line) for f in hits], expected)

    def test_analysis_and_observation_visibility(self):
        plugin = "core/media_plugins/demo/src/worker.c"
        for name in ("media_analysis", "media_observation"):
            header = f"xiaotai/{name}.h"
            full = f"core/media/include/{header}"
            write(self.root, full)
            # The plugin receives values through the analysis header only.
            # Business code can consume observations but cannot borrow pixels.
            for path in (APP, CORE, ARB, NET, MEDIA, HAL, DRIVER, PORT, BASE, BOOT, ADAPTER, plugin):
                allowed = path == MEDIA or path == (plugin if name == "media_analysis" else CORE)
                for include in (f'"{header}"', f'<{header}>', f'"{full}"', f'<{full}>'):
                    self.probe(path, f"#include {include}", allowed)
        for include in ('"../../media/include/xiaotai/media_analysis.h"',
                        '"../media/include/xiaotai/media_analysis.h"',
                        '<include/../../media/include/xiaotai/media_analysis.h>'):
            self.probe("core/desk/src/worker.c", f"#include {include}")

    def test_media_include_cannot_escape_managed_prefix(self):
        for path, name in ((CORE, "media_frame"), (NET, "media_control")):
            write(self.root, f"core/media/include/xiaotai/{name}.h")
            for prefix in ("xiaotai/", "./xiaotai/"):
                header = f"{prefix}../../include/xiaotai/{name}.h"
                with self.subTest(path=path, header=header):
                    file = write(self.root, path, f'#include "{header}"\n')
                    hits = [f for f in boundaries.check_sources(self.root) if f.path == path]
                    file.unlink()
                    self.assertEqual([(f.rule, f.line) for f in hits], [("CR-01", 1)])

    def test_relative_local_header_precedes_include_search(self):
        write(self.root, "core/media/include/xiaotai/media_frame.h")
        write(self.root, "core/call/src/xiaotai/media_frame.h")
        self.probe(CORE, '#include "./xiaotai/media_frame.h"', True)
        self.probe(MEDIA, '#include "../include/xiaotai/./media_frame.h"', True)

    def test_cr01_matrix(self):
        for path, good, bad in ROWS:
            for names, allowed in ((good, True), (bad, False)):
                for name in names.split():
                    self.probe(path, f'#include "xiaotai/{name}.h"', allowed)
        self.probe(APP, '#include "lvgl.h"', True)
        self.probe(NET, '#include "xiaotai/api.h"', True)
        self.probe(MEDIA, '#include "xiaotai/media.h"', True)
        self.probe(MEDIA, 'void encode(void) { xiaotai_media_alaw_encode_sample(0); }', True)
        self.probe(PORT, '#include "esp_heap_caps.h"', True)
        self.probe("hal/include/xiaotai/display.h", "typedef esp_lcd_panel_handle_t display_t;")
        self.probe(CORE, '#include "../../../hal/include/xiaotai/hal.h"')

    def test_cr01_boot(self):
        self.probe(BOOT, '#include "sdkconfig.h"', True)
        self.probe(BOOT, '#include "xiaotai/port/sys.h"', True)
        self.probe(BOOT, '#include "xiaotai/board_ops.h"\n#include "xiaotai/call.h"', line=3)
        self.probe(GLUE + "live_ai.c", '#include "xiaotai/board_ops.h"')
        for path in (BOOT, GLUE + "esp_app.c", "firmware/linux/sample/main.c"):
            for name in ("touch_ui", "call", "media", "api", "eventlog", "hal", "drivers/button_gpio"):
                self.probe(path, f'#include "xiaotai/{name}.h"')

    def test_cr02_sources(self):
        for path in (APP, CORE, ARB):
            for token in ("esp32s3", "BK7258", "FreeRTOS", "ES8311", "ST7789", "PCA9557"):
                self.probe(path, f'const char *name = "{token}";')
            self.probe(path, "int available(void) { return heap_caps_get_free_size(0); }")
            self.probe(path, '#include "esp_heap_caps.h"')
            self.probe(path, 'const char *name = "speaker";', True)

    def test_cr02_product(self):
        write(self.root, "product/interaction/profiles.json", json.dumps(PROFILES))
        path = "products/doorbell/product.json"
        for name in ("speaker", "esp32s3", "bk7258", "es8311", "pca9557", "freertos", "esp_heap_caps"):
            with self.subTest(application=name):
                write(self.root, path, json.dumps(dict(PRODUCT, applications=["doorbell", name])))
                hits = []
                boundaries.check_products(self.root, {}, hits)
                self.assertEqual(name != "speaker", any(f.path == path for f in hits), hits)

    def test_cr03_cloud(self):
        for path in (NET, CORE, BOOT, GLUE + "live_ai.c", MEDIA, APP):
            for code in ('#include "xiaotai/port/http.h"', '#include "xiaotai/port/mqtt.h"',
                         'const char *url = "/v1/call/request";', 'const char *topic = "device/%s/up";',
                         'void send(void) { xiaotai_http_perform(client, req, reply); }',
                         'void send(void) { xiaotai_mqtt_publish(client, topic, body, n, qos, flags, id); }',
                         r'void send(void) { xiaotai_api_session(api, base, path, bearer, "{\"mac\":\"x\"}", 11, &size, reply); }'):
                self.probe(path, code, path == NET)
        self.probe(CORE, 'const char *label = "call/request";', True)

    def test_cr04_tirtc(self):
        for path in (ADAPTER, "net/rtc/tirtc_copy/src/sdk.c", NET, APP, CORE, ARB, MEDIA, HAL, DRIVER, PORT, BASE, BOOT):
            self.probe(path, '#include "tirtc/tiRTC.h"', path == ADAPTER)
            self.probe(path, "void stop(void) { TiRtcUninit(); }", path == ADAPTER)

    def test_cr04_package(self):
        base = self.root / "net/rtc"
        lib = write(base, "tirtc/lib.a", "fixture")
        digest = hashlib.sha256(lib.read_bytes()).hexdigest()
        official = json.loads((REPO / "net/rtc/sources.json").read_text())["release"]
        for source, sha, allowed in ((official, digest, True), ("", digest, False),
                                     ("https://example.invalid", digest, False),
                                     (official, "0" * 64, False), (official, "", False)):
            with self.subTest(source=source, sha=sha):
                write(base, "SOURCE.md", source)
                write(base, "SHA256SUMS", f"{sha}  tirtc/lib.a\n")
                hits = boundaries.check_rtc_package(self.root, base, "RTC", "L3")
                self.assertEqual(not allowed, any(f.path == "net/rtc/tirtc/lib.a" for f in hits), hits)

    def test_cr05_driver(self):
        for path in (DRIVER, "hal/drivers/src/audio.c", "hal/drivers/vendor/nested/src/audio.c"):
            for header in ("driver/gpio.h", "esp_heap_caps.h", "freertos/FreeRTOS.h", "nvs_flash.h"):
                self.probe(path, f'#include "{header}"')
            self.probe(path, '#include <stdint.h>', True)

    def test_cr06_ui(self):
        self.probe(APP, '#include "xiaotai/hal.h"')
        for code in ("xiaotai_net_provision_status(&status)",
                     'fopen("prefs", "r")', "socket(AF_INET, SOCK_STREAM, 0)"):
            self.probe(APP, "void render(void) { " + code + "; }")

    @unittest.skip("Lua 越权改由主机 Lua 沙箱测试覆盖，静态文本无法验证运行时能力")
    def test_pending_lua(self):
        lua = "app/status_panel/src/view.lua"
        self.probe(lua, 'return "Ready"', True)
        for code in ('io.open("prefs")', 'os.execute("true")', 'package.loadlib("x", "y")',
                     'require("socket")', 'require("ffi")', "xiaotai_hal_display(0)"):
            self.probe(lua, code)

    def test_cr01_framework(self):
        for path in (APP, CORE, ARB, NET, MEDIA, HAL, DRIVER, PORT, BASE):
            self.probe(path, '#include "xiaotai/framework.h"', path not in (DRIVER, PORT))
        for path in (APP, NET):
            self.probe(path, '#include "xiaotai/framework.h"\nvoid listen(void) { xiaotai_event_subscribe("call", handler, NULL); }', True)

    @unittest.skip("framework.h 归公共基础，整头判层无法区分其中的③仲裁误用，待拆出独立头")
    def test_pending_arbitration(self):
        self.probe(APP, '#include "xiaotai/framework.h"\nbool busy(void) { return xiaotai_activity_active(); }', line=3)

    def test_cr01_mixed_headers(self):
        self.probe(CORE, '#include "xiaotai/api.h"')
        self.probe(NET, '#include "xiaotai/media.h"')
        self.probe(CORE, '#include "xiaotai/api.h"\nxiaotai_api_result_t result;')
        self.probe(NET, '#include "xiaotai/media.h"\nunsigned frame = XIAOTAI_MEDIA_NET_FRAME;')

    def test_linux_app_start(self):
        include = '#include "xiaotai/app_start.h"'
        self.probe("firmware/linux/app/main.c", include, True)
        self.probe("firmware/linux/app/main.c", '#include "xiaotai/esp_app.h"', rule="CR-01")
        for path in ("firmware/linux/app/other.c", "firmware/linux/tests/main.c",
                     "firmware/linux/app/tests/main.c", "firmware/demo/app/main.c"):
            self.probe(path, include, rule="CR-01")
        self.assertIsNone(boundaries.MAIN_ENTRY_RE.match("core/cloud/assembly/live_start.c"))

    def test_cr01_app_start(self):
        self.probe(BOOT, '#include "xiaotai/app_start.h"', True)
        self.probe(GLUE + "live_ai.c", '#include "xiaotai/app_start.h"')
        self.probe("firmware/demo/main.c", '#include "xiaotai/app_start.h"')
        for key in ASSEMBLY_STEMS:
            self.probe(BOOT, f'#include "xiaotai/{key}.h"')

    def test_cr01_assembly(self):
        self.probe(BOOT, '#include "xiaotai/board_ops.h"')
        self.probe(BOOT, '#include "xiaotai/esp_app.h"', True)  # 过渡启动口，拆分后删除
        self.probe(GLUE + "live_ai.c", '#include "xiaotai/esp_app.h"')
        generated = "firmware/demo/generated/xiaotai_board_gen.c"
        banner = "/* Generated by tools/generate_3_0_config.py. Edit board.json, not this file. */"
        for name in ("board_ops", "drivers/button_gpio", "hal", "call", "esp_app", "port/sys"):
            code = f'{banner}\n#include "xiaotai/{name}.h"'
            self.probe(generated, code, name in ("board_ops", "drivers/button_gpio"), line=2)
        self.probe(generated, '#include "xiaotai/board_ops.h"')
        self.probe(generated, '/* generated */\n#include "xiaotai/board_ops.h"', line=3)
        for path in ("firmware/demo/generated/other.c", "firmware/demo/xiaotai_board_gen.c"):
            self.probe(path, banner + '\n#include "xiaotai/board_ops.h"', line=2)

    def test_policy_driver_log(self):
        self.probe(DRIVER, '#include "xiaotai/port/log.h"', True)

    def test_policy_net_hal(self):
        self.probe("net/src/link.c", '#include "xiaotai/hal.h"', True)
        self.probe(NET, '#include "xiaotai/hal.h"')

    def test_policy_port_basics(self):
        self.probe(APP, '#include "xiaotai/port/kv.h"')
        self.probe(APP, '#include "xiaotai/port/sys.h"', True)
        self.probe(CORE, '#include "xiaotai/port/sys.h"', True)
        self.probe(CORE, '#include "xiaotai/port/clock.h"', True)

    @unittest.skip("模块 tests/ 下主机替身和测试代码的扫描范围待裁")
    def test_pending_test_scope(self):
        self.probe("core/call/tests/fake.c", '#include "xiaotai/hal.h"')

    @unittest.skip("公共只读查询归属与独立公开头尚未确定，不按符号放行混合头")
    def test_pending_public_query(self):
        self.probe(APP, '#include "xiaotai/framework.h"\nbool ready(void) { return xiaotai_module_present("call"); }')


class ReviewEvidence(Fixture):
    """冻结评审中的越界形态。修复、删除真实文件都不改变测试输入。"""

    def setUp(self):
        super().setUp()
        for name, owner in (("status_panel", "app/status_panel"), ("ai_chat", "core/ai_chat"),
                            ("rtc_tirtc", "net/rtc/tirtc"), ("drivers/echo_canceller", "hal/drivers")):
            write(self.root, f"{owner}/include/xiaotai/{name}.h")
        self.screen = GLUE + "status_screen.c"
        self.live = GLUE + "live_ai.c"

    def test_review_dependencies(self):
        for path, names in ((self.screen, "hal net touch_ui status_panel"),
                            (self.live, "ai_chat hal drivers/echo_canceller rtc_tirtc media")):
            for name in names.split():
                self.probe(path, f'#include "xiaotai/{name}.h"')

    @unittest.skip("带 ESP-IDF 标识的抽象句柄是否泄露原厂概念待裁，显式 SDK 类型仍必测")
    def test_pending_native_handles(self):
        self.probe("hal/include/xiaotai/display_handles.h",
                   "/* ESP-IDF esp_lcd */ typedef struct xiaotai_display_handles { void *panel; void *panel_io; } xiaotai_display_handles_t;")

    def test_review_cloud(self):
        for suffix in ("group/device/presence", "group/device/join", "group/device/assignment",
                       "group/device/create", "group/device/connect-token", "device/info", "request",
                       "reject", "group/device/leave", "cancel", "hangup"):
            self.probe(self.live, f'const char *url = "/v1/call/{suffix}";')
        self.probe(self.live, "void run(void) { xiaotai_api_session(api, base, path, bearer, json, n, &size, reply); }")
        for topic in ("up", "cmd", "notify", "ack"):
            self.probe(GLUE + "live_check.c", f'const char *topic = "device/%s/{topic}";')

    def test_review_drivers(self):
        for unit, header in (
            ("audio_es8311", "esp_codec_dev.h"), ("button_gpio", "driver/gpio.h"),
            ("display_co5300", "driver/spi_master.h"), ("display_spi_lcd", "freertos/semphr.h"),
            ("display_st7789", "esp_lcd_panel_st7789.h"), ("display_st7796", "esp_lcd_st7796.h"),
            ("echo_canceller_sr", "esp_aec.h"), ("i2c_bus", "driver/i2c_master.h"),
            ("network_wifi", "nvs_flash.h"), ("power_gpio", "freertos/FreeRTOS.h"),
            ("camera/camera_csi", "esp_video_device.h"), ("camera/camera_dvp", "esp_camera.h"),
            ("camera/h264_hw", "esp_h264_enc_single_hw.h"), ("camera/jpeg_sw", "esp_jpeg_enc.h"),
            ("hosted/coprocessor_hosted", "eh_host_sys.h"),
        ):
            folder, _, name = unit.rpartition("/")
            path = Path("hal/drivers") / folder / "esp-idf" / f"{name}.c"
            self.probe(path.as_posix(), f'#include "{header}"')

    def test_review_boards(self):
        for board in ("lckfb/szpi-esp32s3", "espressif/esp-mosaico-v3"):
            base = f"boards/{board}/"
            manifest = base + "board.json"
            write(self.root, manifest, json.dumps(dict(BOARD, id=board.split("/")[-1])))
            source = write(self.root, base + "board.c", "void board_init(void) {}\n")
            with self.subTest(board=board, state="manual"):
                hits = boundaries.run_checks(self.root)
                self.assertTrue(any(f.path == base + "board.c" or
                                    (f.path == manifest and "board.c" in f.message) for f in hits))
            source.unlink()
            with self.subTest(board=board, state="removed"):
                self.assertFalse([f for f in boundaries.run_checks(self.root) if f.path.startswith(base)])

    def test_review_ui(self):
        for expr in ("xiaotai_hal_display(0)", "xiaotai_hal_input(0)", "xiaotai_net_provision_status(&portal)"):
            self.probe(self.screen, "void run(void) { " + expr + "; }")

    def test_review_cleanup(self):
        # 在同一工程内先扫描违规，再替换或删除文件。清除后不能残留诊断。
        for path, bad in ((self.live, 'const char *url = "/v1/call/request";'),
                          (self.screen, '#include "xiaotai/touch_ui.h"'),
                          (DRIVER, '#include "driver/gpio.h"')):
            file = write(self.root, path, bad)
            boundaries.check_sources(self.root)  # 原始违规由上面的固定反例独立断言
            file.write_text("#include <stdint.h>\n")
            with self.subTest(path=path, state="clean"):
                self.assertFalse([f for f in boundaries.check_sources(self.root) if f.path == path])
            file.unlink()
            with self.subTest(path=path, state="removed"):
                self.assertFalse([f for f in boundaries.check_sources(self.root) if f.path == path])


# 目录例外只适用于已登记的旧工程和旧板适配。新工程不能继承相似前缀的权限。
class ExceptionPolicy(Fixture):
    """仅在隔离 Git 仓库构造目标分支和候选版本。台账文件名和 JSON 字段拼写待对接。"""

    manifest = "tools/3_0_boundary_exceptions.json"
    cloud = dict(rule="CR-01", path="core/cloud/include/xiaotai/cloud.h", target="xiaotai/api.h",
                 count=1, issue=170, reason="云服务尚含透传口", remove_when="拆分云服务公开头")
    symbol = dict(rule="CR-03", path=GLUE + "live_ai.c", target="xiaotai_api_session",
                  count=1, issue=170, reason="旧会话仍使用透传", remove_when="改用云服务接口")
    include = '#include "xiaotai/api.h"\n'

    def git(self, *args):
        # 不继承调用方的索引、对象库、工作树或钩子配置。
        env = {"PATH": os.environ["PATH"], "HOME": str(self.root), "GIT_CONFIG_NOSYSTEM": "1",
               "GIT_CONFIG_GLOBAL": os.devnull, "GIT_CEILING_DIRECTORIES": str(self.root.parent)}
        return subprocess.check_output(
            ["git", "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid",
             "-c", "core.hooksPath=/dev/null", "-c", "commit.gpgSign=false", *args],
            cwd=self.root, env=env, text=True).strip()

    def setUp(self):
        super().setUp()
        self.assertEqual(Path(self.git("rev-parse", "--show-toplevel")).resolve(), self.root.resolve())

    def version(self, entries):
        write(self.root, self.manifest, json.dumps(entries))
        self.git("add", "--", self.manifest)
        self.git("commit", "-q", "--allow-empty", "-m", "fixture")
        return self.git("rev-parse", "HEAD")

    def baseline(self, entries):
        self.git("update-ref", "refs/remotes/origin/3.1", self.version(entries))
        self.assertEqual(entries, json.loads(self.git("show", "origin/3.1:" + self.manifest)))

    def scan(self, entries, *paths):
        write(self.root, self.manifest, json.dumps(entries))
        return [f for f in boundaries.run_checks(self.root) if f.path in (self.manifest, *paths)]

    def rejected(self, entries):
        hits = self.scan(entries)
        self.assertTrue(any(f.rule and f.message for f in hits), "台账未报错")

    def test_origin(self):
        self.baseline([])
        write(self.root, self.cloud["path"], "\n" * 22 + self.include)
        # 候选 HEAD、索引、工作树和伪造的同级基线均同意新增，只有目标分支拒绝。
        candidate = self.version([self.cloud])
        self.assertNotEqual(candidate, self.git("rev-parse", "origin/3.1"))
        write(self.root, "tools/3_0_boundary_exceptions.base.json", json.dumps([self.cloud]))
        with self.subTest(state="candidate-only"):
            self.rejected([self.cloud])

    def test_identity(self):
        path = self.cloud["path"]
        self.baseline([self.cloud])
        for n in (22, 30):
            write(self.root, path, "\n" * n + self.include)
            with self.subTest(state="same-target", line=n + 1):
                self.assertEqual([], self.scan([self.cloud], path))
        with self.subTest(state="revoked"):
            self.assertTrue(any(f.path == path and f.line == 31 for f in self.scan([], path)))
        write(self.root, path, self.include * 2)
        with self.subTest(state="extra-use"):
            self.assertTrue(self.scan([self.cloud], path))
        with self.subTest(state="count-growth"):
            self.rejected([dict(self.cloud, count=2)])
        with self.subTest(state="duplicate"):
            self.rejected([self.cloud, self.cloud])
        write(self.root, path, "")
        with self.subTest(state="stale"):
            self.rejected([self.cloud])
        with self.subTest(state="removed"):
            self.assertEqual([], self.scan([], path))
        self.baseline([])
        write(self.root, path, self.include)
        with self.subTest(state="reintroduced"):
            self.rejected([self.cloud])

    def test_count_reduction(self):
        path = self.cloud["path"]
        two = [dict(self.cloud, count=2)]
        self.baseline(two)
        write(self.root, path, self.include * 2)
        with self.subTest(state="exact-count"):
            self.assertEqual([], self.scan(two, path))
        write(self.root, path, self.include)
        with self.subTest(state="stale-count"):
            self.rejected(two)
        with self.subTest(state="reduced"):
            self.assertEqual([], self.scan([self.cloud], path))

    def test_no_assembly_record(self):
        entry = dict(self.cloud, path=BOOT, target="xiaotai/esp_app.h", issue=172,
                     reason="过渡启动口", remove_when="拆分后删除")
        self.baseline([entry])
        write(self.root, BOOT, '#include "xiaotai/esp_app.h"\n')
        with self.subTest(state="assembly-in-ledger"):
            self.rejected([entry])

    def test_metadata(self):
        write(self.root, self.cloud["path"], self.include)
        for key, bad in (("reason", None), ("reason", " "), ("issue", None), ("issue", 0),
                         ("remove_when", None), ("remove_when", " "), ("count", 0),
                         ("path", "core/**"), ("target", "*"), ("rule", "*")):
            entry = dict(self.cloud, **{key: bad})
            if bad is None:
                del entry[key]
            # 即使基线已有不完整记录，也不应继续放行。
            self.baseline([entry])
            with self.subTest(field=key, value=bad):
                self.rejected([entry])

    def test_replacement(self):
        self.baseline([self.cloud])
        for key, target in (("rule", "CR-03"), ("target", "xiaotai/hal.h"), ("path", CORE)):
            entry = dict(self.cloud, **{key: target})
            file = write(self.root, entry["path"], f'#include "{entry["target"]}"\n')
            with self.subTest(replaced=key):
                self.rejected([entry])
            file.unlink()

    def test_symbol(self):
        path = self.symbol["path"]
        self.baseline([self.symbol])
        call = "void run(void) { xiaotai_api_session(api, base, path, bearer, json, n, &size, reply); }\n"
        write(self.root, path, call)
        with self.subTest(state="tracked"):
            self.assertEqual([], self.scan([self.symbol], path))
        with self.subTest(state="revoked"):
            self.assertTrue(any(f.path == path for f in self.scan([], path)))
        write(self.root, path, call + call.replace("run(", "again("))
        with self.subTest(state="growth"):
            self.assertTrue(self.scan([self.symbol], path))

    def test_retired_legacy_directory_is_rejected_even_with_old_ledger(self):
        path = "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/"
        entries = [dict(rule="CR-01", path=path, issue=160, reason="旧工程", remove_when="迁入共享工程")]
        self.baseline(entries)
        write(self.root, path + "src/adapter.c", '#include "xiaotai/call.h"')
        self.rejected(entries)

    def test_retired_cores3_directory(self):
        entries = [dict(rule="CR-05", path="boards/m5stack/cores3-lite/", issue=158,
                        reason="旧板级适配", remove_when="迁入共享工程")]
        self.baseline(entries)
        write(self.root, entries[0]["path"] + "board_audio.c", '#include "driver/gpio.h"')
        self.rejected(entries)

    def test_legacy_directories(self):
        directories = [(1165, "boards/example/legacy/")]
        add_legacy_policy(self.root, directories[0][1])
        entries = [dict(rule="CR-05" if path.startswith("boards/") else "CR-01",
                        path=path, issue=i, reason="旧工程或板级适配", remove_when="迁入共享工程")
                   for i, path in directories]
        self.baseline(entries)
        for entry in entries:
            sample = '#include "driver/gpio.h"\n' if entry["rule"] == "CR-05" else '#include "xiaotai/call.h"\n'
            for name in ("board_audio.c", "src/adapter.c"):
                write(self.root, entry["path"] + name, sample)
        for i, entry in enumerate(entries):
            path = entry["path"]
            files = [path + name for name in ("board_audio.c", "src/adapter.c")]
            others = entries[:i] + entries[i + 1:]
            with self.subTest(directory=path, state="tracked"):
                self.assertEqual([], self.scan(entries, *files))
            with self.subTest(directory=path, state="revoked"):
                hits = self.scan(others, *files)
                self.assertTrue(any(f.path in files for f in hits), hits)
            with self.subTest(directory=path, state="wrong-issue"):
                self.rejected(others + [dict(entry, issue=169)])
        sibling = entries[0]["path"].rstrip("/") + "-copy/main.c"
        write(self.root, sibling, '#include "driver/gpio.h"\n')
        with self.subTest(state="prefix"):
            self.assertTrue(any(f.path == sibling for f in self.scan(entries, sibling)))

    def test_board_files(self):
        entries = []
        for board, issue in (("lckfb/szpi-esp32s3", 157), ("espressif/esp-mosaico-v3", 155)):
            path = f"boards/{board}/board.c"
            write(self.root, path, "void board_init(void) {}\n")
            write(self.root, f"boards/{board}/board.json", json.dumps(dict(BOARD, id=board.split("/")[-1])))
            entries.append(dict(rule="CR-05", path=path, target="board.c", count=1, issue=issue,
                                reason="手写板级实现", remove_when="清单支持板级钩子后移除整板实现"))
        self.baseline(entries)
        for entry in entries:
            path = entry["path"]
            manifest = path[:-1] + "json"
            with self.subTest(board=path, state="tracked"):
                self.assertEqual([], self.scan(entries, path, manifest))
            with self.subTest(board=path, state="revoked"):
                hits = self.scan([e for e in entries if e != entry], path, manifest)
                self.assertTrue(any(f.path in (path, manifest) for f in hits), hits)


if __name__ == "__main__":
    unittest.main()
