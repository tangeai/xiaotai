import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from urllib.parse import unquote, urlparse


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from firmware.esp_image_identity import CHIP_IDS, validate_application  # noqa: E402
import package_validation_firmware as packages  # noqa: E402


class RepositoryLayoutTests(unittest.TestCase):
    def test_mgkfb_validation_media_links_resolve_to_headings(self):
        board = ROOT / "docs/boards/mgkfb-bk7258"
        validation = (board / "VALIDATION.md").read_text(encoding="utf-8")
        links = re.findall(r"\]\(([^)]+/MEDIA_CONTRACT\.md)#([^)]+)\)", validation)
        self.assertTrue(links)
        for path, fragment in links:
            media = (board / path).read_text(encoding="utf-8")
            headings = re.findall(r"^#+ (.+)$", media, re.MULTILINE)
            self.assertIn(unquote(fragment), [h.lower().replace(" ", "-") for h in headings])

    def test_waveshare_p4_hardware_ir_paths_stay_in_repository(self):
        board = ROOT / "docs/boards/waveshare-esp32p4-touch-lcd-43c-v10"
        ir = json.loads((board / "hardware-ir.json").read_text(encoding="utf-8"))
        locations = [source["location"] for source in ir["sources"]]
        locations.append(ir["toolchain"]["tirtc"]["sdk_path"])
        for location in locations:
            if urlparse(location).scheme:
                continue
            with self.subTest(location=location):
                local = location.startswith(".references/")
                target = ((ROOT if local else board) / location).resolve()
                self.assertIn(ROOT, target.parents)
                if not local:
                    self.assertTrue(target.exists(), target)

    def test_lckfb_board_ids_and_project_paths_use_public_names(self):
        expected = {
            "lckfb-esp32s3": (
                "boards/lckfb/esp32s3/board.json",
                "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai",
            ),
            "lckfb-bk7258": (
                "boards/lckfb/bk7258/board.json",
                "firmware/beken/app",
            ),
            "mgkfb-bk7258": (
                "boards/mgkfb/bk7258/board.json",
                "firmware/beken/app",
            ),
        }
        for board_id, (manifest_path, project_dir) in expected.items():
            manifest = json.loads(
                (ROOT / manifest_path).read_text(encoding="utf-8")
            )
            self.assertEqual(manifest["id"], board_id)
            self.assertEqual(manifest["project_dir"], project_dir)
            self.assertTrue((ROOT / project_dir).is_dir(), project_dir)
            self.assertTrue(
                (ROOT / "docs/boards" / board_id / "README.md").is_file(),
                board_id,
            )

        for obsolete_path in (
            "boards/lckfb/szpi-esp32s3-v3",
            "boards/lckfb/bk7258-touch",
            "docs/boards/lckfb-szpi-esp32s3-v101",
            "docs/boards/lckfb-bk7258-touch",
            "firmware/esp-idf/esp32s3/lckfb-szpi",
            "firmware/beken/bk7258/lckfb-bk7258-xiaotai",
            "firmware/beken/bk7258/mgkfb-bk7258-xiaotai",
        ):
            self.assertFalse((ROOT / obsolete_path).exists(), obsolete_path)

        public_index = (
            (ROOT / "README.md").read_text(encoding="utf-8")
            + (ROOT / "docs/boards/README.md").read_text(encoding="utf-8")
        )
        for obsolete_id in (
            "lckfb-szpi-esp32s3-v101",
            "lckfb-bk7258-touch",
        ):
            self.assertNotIn(obsolete_id, public_index, obsolete_id)

        esp32s3_project = ROOT / expected["lckfb-esp32s3"][1]
        cmake = (esp32s3_project / "CMakeLists.txt").read_text(encoding="utf-8")
        project_readme = (esp32s3_project / "README.md").read_text(
            encoding="utf-8"
        )
        hardware_ir = json.loads(
            (esp32s3_project / "hardware-ir.json").read_text(encoding="utf-8")
        )
        self.assertIn("project(lckfb_esp32s3_xiaotai)", cmake)
        self.assertIn("# lckfb_esp32s3_xiaotai", project_readme)
        self.assertEqual(hardware_ir["board"]["id"], "lckfb_esp32s3")
        artifacts = hardware_ir["build_evidence"]["artifacts"]
        names = {Path(artifact["path"]).name for artifact in artifacts}
        self.assertTrue({"lckfb_esp32s3_xiaotai.bin",
                         "lckfb_esp32s3_xiaotai.elf"}.issubset(names))
        self.assertTrue(names.issubset({"lckfb_esp32s3_xiaotai.bin",
                                       "lckfb_esp32s3_xiaotai.elf",
                                       "bootloader.bin", "partition-table.bin"}))
        for artifact in artifacts:
            path = Path(artifact["path"])
            self.assertIn(path.parts[0], ("build", "artifacts"))
            self.assertNotIn("..", path.parts)

    def test_legacy_document_buckets_are_absent(self):
        for relative in (
            "docs/小钛产品文档",
            "docs/参考资料与代码",
            "docs/官网开发板目录",
            "docs/nihaoxiaotai",
        ):
            self.assertFalse((ROOT / relative).exists(), relative)

    def test_stable_document_entries_exist(self):
        required = (
            "README.md",
            "ARCHITECTURE.md",
            "CONTRIBUTING.md",
            "docs/product/README.md",
            "docs/product/MEDIA_CONTRACT.md",
            "tests/README.md",
            "docs/boards/README.md",
            "docs/glossary.md",
        )
        for relative in required:
            self.assertTrue((ROOT / relative).is_file(), relative)

    def test_root_documents_share_navigation(self):
        navigation = (
            "[快速体验](README.md) · "
            "[架构与二次开发](ARCHITECTURE.md) · "
            "[参与开发](CONTRIBUTING.md) · "
            "[完整文档](docs/README.md)"
        )
        for relative in ("README.md", "ARCHITECTURE.md", "CONTRIBUTING.md"):
            lines = (ROOT / relative).read_text(encoding="utf-8").splitlines()
            self.assertGreaterEqual(len(lines), 3, relative)
            self.assertEqual(lines[2], navigation, relative)

    def test_root_readme_features_released_boards_and_catalog_lists_every_board(self):
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        catalog = (ROOT / "docs/boards/README.md").read_text(encoding="utf-8")
        released = {
            "lckfb-bk7258",
            "lckfb-esp32s3",
            "waveshare-esp32p4-touch-lcd-43c-v10",
            "m5stack-cores3-lite",
            "mgkfb-bk7258",
        }
        legacy = released | {"luckfox-pico-ultra-w"}
        compat_id = "lckfb-esp32s3"
        current = (legacy - {compat_id}) | {
            "lckfb-szpi-esp32s3",
            "espressif-esp-mosaico-v3",
            "waveshare-esp32-c6-touch-amoled-1-8-v2",
            "waveshare-esp32-p4-wifi6-touch-lcd-3-5",
            "xmini-c3-v3",
        }
        featured = set()
        for manifest in (ROOT / "boards").glob("*/*/board.json"):
            board_id = json.loads(manifest.read_text(encoding="utf-8"))["id"]
            self.assertIn(board_id, catalog, board_id)
            if board_id in readme:
                featured.add(board_id)
        # The 3.0 table may still link to the 2.x download for the same S3.
        self.assertIn(featured, (legacy, current, current | {compat_id}))
        self.assertNotIn("byle", readme.lower())
        self.assertIn("[完整开发板目录](docs/boards/README.md)", readme)
        self.assertIn("docs/downloads.md#mgkfb-bk7258", readme)
        for language in ("", ".en"):
            downloads = (ROOT / f"docs/downloads{language}.md").read_text(encoding="utf-8")
            links = re.findall(
                r"https://github.com/tangeai/xiaotai/releases/download/([^/]+)/([^\s)]+)",
                downloads,
            )
            self.assertEqual(len(links), 5)
            for tag, filename in links:
                self.assertRegex(tag, r"^v[0-9]+\.[0-9]+\.[0-9]+(?:-beta\.[0-9]+)?$")
                self.assertTrue(filename.startswith(tag + "_"))
                self.assertTrue(filename.endswith("_all-app.bin" if "bk7258" in filename else "_merged.bin"))
            for board in released:
                self.assertTrue(any(board in filename for _, filename in links), board)
            for board in legacy - released:
                self.assertFalse(any(board in filename for _, filename in links), board)
            for variant in ("ili9342c",):
                self.assertTrue(any("m5stack-cores3-lite_" + variant in filename for _, filename in links))

    def test_root_documents_keep_reader_focused_section_order(self):
        expected_sections = {
            "README.md": (
                "## 选择开发板和固件",
                "## 烧录",
                "## 首次体验",
                "## 从源码编译",
                "## 下一步",
            ),
            "ARCHITECTURE.md": (
                "## 产品能力",
                "## 分层方式",
                "## 会话与媒体生命周期",
                "## 业务进入与会话优先级",
                "## 音视频合同",
                "## AEC 回声消除",
                "## 板卡、变体与证据",
                "## 二次开发路径",
                "## 验证方式",
                "## 继续阅读",
            ),
            "CONTRIBUTING.md": (
                "## 准备环境",
                "## 选择正确的开发方式",
                "## 手工开发与 AI 协作",
                "## 产品与媒体变更",
                "## 测试要求",
                "## 文档要求",
                "## 提交前检查",
            ),
        }
        for relative, sections in expected_sections.items():
            text = (ROOT / relative).read_text(encoding="utf-8")
            positions = [text.index(section) for section in sections]
            self.assertEqual(positions, sorted(positions), relative)

    def test_architecture_diagrams_stay_focused(self):
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        architecture = (ROOT / "ARCHITECTURE.md").read_text(encoding="utf-8")
        contributing = (ROOT / "CONTRIBUTING.md").read_text(encoding="utf-8")
        self.assertNotIn("```mermaid", readme)
        self.assertEqual(architecture.count("```mermaid"), 3)
        self.assertEqual(contributing.count("```mermaid"), 1)

    def test_product_session_admission_contract_is_explicit(self):
        architecture = (ROOT / "ARCHITECTURE.md").read_text(encoding="utf-8")
        product = (ROOT / "docs/product/PRODUCT_REQUIREMENTS.md").read_text(
            encoding="utf-8"
        )
        for text in (architecture, product):
            self.assertIn("H5", text)
            self.assertIn("多人对讲", text)
            self.assertIn("待接听", text)
            self.assertIn("用户", text)
            self.assertIn("媒体所有权", text)
        self.assertIn("不立即停止当前业务", architecture)
        self.assertIn("用户接听", product)

    def test_media_contract_keeps_required_protocol_details(self):
        contract = (ROOT / "docs/product/MEDIA_CONTRACT.md").read_text(encoding="utf-8")
        required_details = (
            "H5 实时查看与对讲",
            "音频 10、视频 11",
            "down_audio_streamid=14",
            "POST /v1/device/profile",
            "wx_room_type",
            "微信通话",
            "音频 0、视频 1",
            "PCM",
            "Opus",
            "AEC",
            "640×480",
            "1280×960",
            "starter_tirtc",
        )
        for detail in required_details:
            self.assertIn(detail, contract, detail)

    def test_product_prototype_matches_product_contract(self):
        product_index = (ROOT / "docs/product/README.md").read_text(encoding="utf-8")
        prototype_html = (ROOT / "docs/product/prototype.html").read_text(
            encoding="utf-8"
        )
        prototype_js = (ROOT / "docs/product/prototype.js").read_text(
            encoding="utf-8"
        )

        for product_shape in ("无屏设备", "有屏但无触摸", "小屏触摸设备", "大屏触摸设备"):
            self.assertIn(product_shape, product_index)
        self.assertIn("产品文档与交互原型", product_index)

        self.assertNotIn("P4 规划预览", prototype_html)
        self.assertNotIn("当前仓库：ESP32-S3", prototype_html)
        self.assertNotIn("quickWechatCall", prototype_js)
        self.assertIn("quickFirstContactCall", prototype_js)
        self.assertIn('aria-label="呼叫第一个微信联系人"', prototype_js)
        self.assertIn("roomLeaveConfirm", prototype_js)
        self.assertIn("确认退出房间？", prototype_js)
        self.assertIn("房间已保留，再次进入可连接", prototype_js)
        for stream_contract in (
            "音频 10、视频 11",
            "下行：音频 14",
            "音频 0、视频 1",
        ):
            self.assertIn(stream_contract, prototype_js)

    def test_every_board_has_a_user_guide(self):
        board_ids = (
            "lckfb-bk7258",
            "lckfb-esp32s3",
            "waveshare-esp32p4-touch-lcd-43c-v10",
        )
        for board_id in board_ids:
            guide = ROOT / "docs/boards" / board_id / "README.md"
            self.assertTrue(guide.is_file(), str(guide))

    def test_removed_p4_35_board_is_not_published(self):
        removed_paths = (
            "boards/waveshare/esp32p4-touch-lcd-35",
            "docs/boards/waveshare-esp32p4-touch-lcd-35",
            "firmware/esp-idf/esp32p4/waveshare-touch-lcd-35",
        )
        for relative in removed_paths:
            self.assertFalse((ROOT / relative).exists(), relative)

        public_indexes = (
            ROOT / "README.md",
            ROOT / "docs/boards/README.md",
        )
        for document in public_indexes:
            text = document.read_text(encoding="utf-8")
            self.assertNotIn("esp32p4-touch-lcd-35", text, str(document))

    def test_every_board_guide_separates_runtime_status_from_evidence_todos(self):
        board_ids = (
            "lckfb-bk7258",
            "lckfb-esp32s3",
            "waveshare-esp32p4-touch-lcd-43c-v10",
        )
        for board_id in board_ids:
            guide = ROOT / "docs/boards" / board_id / "README.md"
            text = guide.read_text(encoding="utf-8")
            self.assertIn("实板", text, str(guide))
            self.assertIn("TODO", text, str(guide))

    def test_every_board_guide_has_required_user_sections(self):
        required_sections = (
            "## 烧录",
            "## 首次使用",
            "## 规格",
            "## 音视频参数",
            "## 环境与依赖",
            "## 原理图与硬件资料",
            "## 开发",
            "## 编译",
            "## 测试",
            "## 排查",
            "## 验证状态与已知限制",
        )
        for manifest in (ROOT / "boards").glob("*/*/board.json"):
            document = json.loads(manifest.read_text(encoding="utf-8"))
            board_id = document["id"]
            guide = ROOT / "docs" / "boards" / board_id / "README.md"
            self.assertTrue(guide.is_file(), str(guide))
            text = guide.read_text(encoding="utf-8")
            for section in required_sections:
                self.assertIn(section, text, f"{guide}: missing {section}")
            positions = [text.index(section) for section in required_sections]
            self.assertEqual(
                positions,
                sorted(positions),
                f"{guide}: user experience must come before development",
            )

    def test_board_index_matches_manifest_memory(self):
        index = (ROOT / "docs/boards/README.md").read_text(encoding="utf-8")
        self.assertIn("32 MB Flash / 32 MB PSRAM", index)
        public_files = [ROOT / "README.md"]
        public_files.extend(
            path for path in (ROOT / "docs").rglob("*.md")
            if ".local" not in path.parts
        )
        boards = {}
        for path in (ROOT / "boards").glob("*/*/board.json"):
            board = json.loads(path.read_text(encoding="utf-8"))
            boards[board["id"]] = board
        for page in ((ROOT / "README.md").read_text(encoding="utf-8"), index):
            for row in page.splitlines():
                if not row.startswith("|"):
                    continue
                for board_id, board in boards.items():
                    # The S3 ID is a prefix of the S31 ID. Match complete board IDs.
                    if not re.search(rf"(?<![a-zA-Z0-9-]){re.escape(board_id)}(?![a-zA-Z0-9-])", row):
                        continue
                    for size, kind in re.findall(r"(?:(\d+)\s*Mi?B|无)\s*(Flash|PSRAM)", row, re.I):
                        expected = board["resources"][kind.lower() + "_bytes"] or 0
                        actual = int(size or 0) * 2**20
                        self.assertEqual(actual, expected, f"{board_id}: {row}")

        # Only the 4.3-inch board's own pages must exclude the registered 3.5-inch model.
        model = "ESP32-P4-WIFI6-Touch-LCD-3.5"
        registered = any(board.get("model") == model for board in boards.values())
        for path in public_files:
            strict = "waveshare-esp32p4-touch-lcd-43c-v10" in path.parts
            if registered and not strict:
                continue
            self.assertNotIn(
                model,
                path.read_text(encoding="utf-8"),
                f"obsolete public board model in {path.relative_to(ROOT)}",
            )

    def test_lckfb_esp32s3_identity_separates_board_module_and_revision(self):
        guide = ROOT / "docs/boards/lckfb-esp32s3/README.md"
        text = guide.read_text(encoding="utf-8")
        self.assertIn("# 立创·实战派 ESP32-S3", text)
        self.assertIn("ESP32-S3-WROOM-1-N16R8", text)
        self.assertIn("PCB V1.0.1", text)

        hardware_ir = json.loads((
            ROOT / "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/hardware-ir.json"
        ).read_text(encoding="utf-8"))
        self.assertEqual(
            hardware_ir["soc"]["module"], "ESP32-S3-WROOM-1-N16R8"
        )

    def test_product_name_uses_xiaotai_titanium_character(self):
        for path in (ROOT / "docs").rglob("*.md"):
            text = path.read_text(encoding="utf-8")
            self.assertNotIn("小泰", text, f"{path}: product name must be 小钛")

    def test_p4_43c_schematic_is_indexed_with_checksum(self):
        guide = ROOT / "docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md"
        text = guide.read_text(encoding="utf-8")
        self.assertIn(
            "https://docs.waveshare.net/ESP32-P4-WIFI6-Touch-LCD-4.3/",
            text,
        )
        self.assertIn("ESP32-P4-WIFI6-Touch-LCD-4.3-schematic.pdf", text)
        self.assertIn(
            "3697baa3ded0089446baf09705f437d13cf0324874031ccc57fd9b72cd9dfe53",
            text,
        )

    def test_local_only_directories_are_ignored_and_reference_payloads_are_untracked(self):
        ignore = (ROOT / ".gitignore").read_text(encoding="utf-8")
        self.assertIn("**/.local/", ignore)
        self.assertIn("/.references/", ignore)
        self.assertNotIn("/references/.local/", ignore)
        self.assertNotIn("/docs/.local/", ignore)
        self.assertNotIn("/tests/.local/", ignore)
        self.assertFalse((ROOT / "references").exists())

    def test_board_guides_are_self_contained_for_development(self):
        self.assertFalse((ROOT / "docs/development/toolchains.md").exists())
        self.assertFalse((ROOT / "docs/development/toolchains").exists())
        self.assertFalse((ROOT / "docs/development/board-dependencies.md").exists())

        expected = {
            "lckfb-esp32s3": (
                "051e4c4eb20346e043cdd47bc388fde75ff8af63",
                "xtensa-esp-elf-gcc 15.2.0",
                "d6c6176aa845df1153e02ff043d4f640e8e73e823e15b267631e14e639d35fe9",
            ),
            "waveshare-esp32p4-touch-lcd-43c-v10": (
                "051e4c4eb20346e043cdd47bc388fde75ff8af63",
                "riscv32-esp-elf-gcc 15.2.0",
                "6e3f319e83681be976d3bbb626f3a394878b6161af3a99be8a54f2011059523d",
            ),
            "lckfb-bk7258": (
                "398cab28b938e69ba2071a597daf00845dd080b6",
                "arm-none-eabi-gcc 10.3.1",
                "77b2b91c1d98cfd3035b61d3f453541deff0eacc3b7df34fada1d55abcc55478",
            ),
        }
        for board_id, facts in expected.items():
            board_guide = ROOT / "docs/boards" / board_id / "README.md"
            text = board_guide.read_text(encoding="utf-8")
            for heading in ("## 开发", "## 编译", "## 烧录", "## 测试", "## 排查"):
                self.assertIn(heading, text, f"{board_guide}: missing {heading}")
            for fact in facts:
                self.assertIn(fact, text, f"{board_guide}: missing {fact}")

    def test_esp_idf_setup_selects_one_chip_or_explicit_all(self):
        setup = (ROOT / "tools/setup_esp_idf.sh").read_text(encoding="utf-8")
        self.assertIn('esp32s3|esp32p4|all', setup)
        self.assertIn('install_targets="esp32s3,esp32p4"', setup)

        result = subprocess.run(
            # Relative path: on Windows, bash may be the WSL launcher, which cannot open D:\ paths.
            ["bash", "tools/setup_esp_idf.sh"],
            cwd=ROOT,
            text=True,
            encoding="utf-8",
            errors="replace",
            capture_output=True,
            check=False,
        )
        self.assertEqual(result.returncode, 2)
        self.assertIn("{esp32s3|esp32p4|all}", result.stderr)

    def test_local_test_reports_are_ignored(self):
        ignore = (ROOT / ".gitignore").read_text(encoding="utf-8")
        self.assertIn("**/.local/", ignore)
        self.assertFalse((ROOT / "capability-assessment.json").exists())
        self.assertFalse((ROOT / "doctor.json").exists())

    def test_default_check_enforces_product_coverage(self):
        check = (ROOT / "tools/check.sh").read_text(encoding="utf-8")
        coverage = (ROOT / "tools/product_coverage.py").read_text(
            encoding="utf-8"
        )
        contributing = (ROOT / "CONTRIBUTING.md").read_text(encoding="utf-8")
        self.assertIn('python3 "$repo_dir/tools/product_coverage.py"', check)
        self.assertIn('default=88.0', coverage)
        self.assertIn('default=57.0', coverage)
        self.assertIn('"xiaotai_runtime.c": (95.0, 65.0)', coverage)
        self.assertIn('"xiaotai_call_state.c": (95.0, 60.0)', coverage)
        self.assertIn('"xiaotai_room.c": (80.0, 50.0)', coverage)
        self.assertIn("测试驱动开发", contributing)

    def test_change_workflow_requires_test_evidence(self):
        agents = (ROOT / "AGENTS.md").read_text(encoding="utf-8")
        template_path = ROOT / ".github/pull_request_template.md"
        self.assertTrue(template_path.is_file())
        template = template_path.read_text(encoding="utf-8")

        for phrase in (
            "changing behavior",
            "fixing a defect",
            "fails before the implementation change",
            "tools/check.sh",
        ):
            self.assertIn(phrase, agents)
        for phrase in ("测试证据", "修改前失败", "完整检查", "实板验证"):
            self.assertIn(phrase, template)

    def test_local_work_notes_are_not_part_of_public_docs(self):
        ignore = (ROOT / ".gitignore").read_text(encoding="utf-8")
        index = (ROOT / "docs/README.md").read_text(encoding="utf-8")
        self.assertIn("**/.local/", ignore)
        self.assertNotIn("docs/.local", index)
        self.assertNotIn("history/README.md", index)
        self.assertNotIn("refactor-status-", index)

    def test_public_documents_do_not_have_wall_of_text_paragraphs(self):
        documents = [
            ROOT / "README.md",
            ROOT / "ARCHITECTURE.md",
            ROOT / "CONTRIBUTING.md",
        ]
        documents.extend((ROOT / "docs").glob("*.md"))
        for section in ("boards", "development", "product"):
            documents.extend((ROOT / "docs" / section).rglob("*.md"))
        documents.extend((ROOT / "boards").glob("*/*/README.md"))

        for document in documents:
            if ".local" in document.parts:
                continue
            paragraphs = []
            current = []
            in_code = False
            for line in document.read_text(encoding="utf-8").splitlines() + [""]:
                if line.startswith("```"):
                    in_code = not in_code
                    current = []
                    continue
                is_list = re.match(r"^\s*(?:[-*+]|\d+\.)\s+", line)
                is_boundary = (
                    not line.strip()
                    or line.startswith("#")
                    or line.startswith("|")
                    or line.startswith(">")
                    or is_list
                )
                if in_code:
                    continue
                if is_boundary:
                    if current:
                        paragraphs.append(" ".join(part.strip() for part in current))
                        current = []
                else:
                    current.append(line)

            for paragraph in paragraphs:
                self.assertLessEqual(
                    len(paragraph),
                    320,
                    f"{document}: split long paragraph ({len(paragraph)} characters)",
                )

    def test_public_document_local_links_exist(self):
        documents = [
            ROOT / "README.md",
            ROOT / "ARCHITECTURE.md",
            ROOT / "CONTRIBUTING.md",
        ]
        documents.extend((ROOT / "docs").rglob("*.md"))
        documents.extend((ROOT / "boards").glob("*/*/README.md"))

        for document in documents:
            if ".local" in document.parts:
                continue
            text = document.read_text(encoding="utf-8")
            for raw_target in re.findall(r"\[[^]]+\]\(([^)]+)\)", text):
                target = raw_target.strip().strip("<>")
                parsed = urlparse(target)
                if parsed.scheme or not parsed.path:
                    continue
                linked_path = (document.parent / unquote(parsed.path)).resolve()
                self.assertTrue(
                    linked_path.exists(),
                    f"{document}: missing local link target {raw_target}",
                )

    def test_documented_idf_commands_name_their_project(self):
        """仓库根没有 CMakeLists.txt：同一段里先跑了仓库根的脚本、又没有 cd，idf.py 就必须带 -C。"""
        tracked = subprocess.run(
            ["git", "ls-files", "-z", "*.md"], cwd=ROOT, capture_output=True, check=True,
        ).stdout.decode("utf-8").split("\0")
        checked = 0
        for name in filter(None, tracked):
            # ESP32-S31 的工程页由该板单独维护，这里不管。
            if "third_party" in name or "esp32s31" in name:
                continue
            in_code = at_root = False
            text = (ROOT / name).read_text(encoding="utf-8").replace("\\\n", " ")
            for line in map(str.strip, text.splitlines()):
                if line.startswith("```"):
                    in_code, at_root = not in_code, False
                elif not in_code:
                    # 正文里连着写的两条命令同样要能照抄。
                    self.assertFalse(
                        "`python3 tools/" in line and re.search(r"`idf\.py (?!-C )[^`]*\bbuild`", line),
                        f"{name}: idf.py needs -C <project>: {line[:80]}",
                    )
                elif line.startswith("cd "):
                    at_root = False
                elif re.match(r"(?:python3|bash|\.) tools/", line):
                    at_root = True
                elif at_root and line.startswith("idf.py ") and "--version" not in line:
                    checked += 1
                    project = re.search(r"\s-C (\S+)", line)
                    self.assertIsNotNone(project, f"{name}: idf.py needs -C <project>: {line}")
                    if project.group(1).startswith("firmware/"):
                        self.assertTrue((ROOT / project.group(1) / "CMakeLists.txt").is_file(), f"{name}: {line}")
        self.assertGreater(checked, 0)

    def test_documented_at_commands_exist_in_the_firmware(self):
        """板卡文档让人敲的 AT 命令必须是固件注册过的；at_diag.c 只给桌面样例用，不算。"""
        registered = set()
        for folder in ("common/at/src", "app/desk_console", "net/src", "core/cloud"):
            for source in (ROOT / folder).rglob("*.c"):
                if "tests" not in source.parts and source.name != "at_diag.c":
                    registered.update(re.findall(r'"(AT\+[A-Z]+)"', source.read_text(encoding="utf-8")))
        self.assertIn("AT+NET", registered)
        guides = [
            *(ROOT / "docs/boards").glob("*/README.md"),
            *(ROOT / "boards").glob("*/*/README.md"),
            *(ROOT / "firmware/esp-idf").glob("esp32*/*/README.md"),
        ]
        checked = 0
        for guide in guides:
            # ESP32-S31 的页面由该板单独维护，这里不管。
            if "esp32s31" in guide.as_posix() or "mosaico" in guide.as_posix():
                continue
            for line in guide.read_text(encoding="utf-8").splitlines():
                # “没有 `AT+HAL`”“`AT+HAL` 也不存在”是在说明没有这条命令。
                for command in re.findall(r"(?<!没有 )`(AT\+[A-Z]+)\b(?!` 也不存在)", line):
                    checked += 1
                    self.assertIn(command, registered, f"{guide.relative_to(ROOT)}: {line[:80]}")
        self.assertGreater(checked, 0)

    def test_packaging_docs_list_the_boards_the_packager_accepts(self):
        """文档列出的可打包板，必须正好是打包脚本认得版本号和芯片的那些。"""
        accepted = set()
        boards = packages.load_boards(ROOT)
        for manifest in (ROOT / "boards").glob("*/*/board.json"):
            board = json.loads(manifest.read_text(encoding="utf-8"))
            if board["platform"] == "byle":
                target = packages.find_board(boards, board["id"])
                with self.assertRaisesRegex(packages.PackageSelectionError, "diagnostic"):
                    packages.esp_build_dir([target], None)
                continue
            if board["platform"] == "linux":
                # A Linux application bundle has a separate command. Require
                # the image packager to reject it before creating any output.
                target = packages.find_board(boards, board["id"])
                with tempfile.TemporaryDirectory() as tmp:
                    out = Path(tmp) / "image"
                    with self.assertRaisesRegex(ValueError, r"tools/build_linux\.py --package"):
                        packages.package_boards(ROOT, [(target, out)], None)
                    self.assertFalse(out.exists())
                continue
            if board["platform"] == "esp-idf":
                missing = ROOT / "missing-build-output"
                with self.assertRaises(ValueError) as caught:
                    validate_application(
                        ROOT / board["project_dir"], missing, missing, {"project_version": None}, board["target"],
                    )
                if board["target"] not in CHIP_IDS or "invalid firmware version" in str(caught.exception):
                    continue
            accepted.add(board["id"])
        tools = (ROOT / "tools/README.md").read_text(encoding="utf-8")
        listed = tools.split("打包命令目前只支持", 1)[-1].split("打包读取并保留", 1)[0]
        self.assertEqual(accepted, set(re.findall(r"^- `([^`]+)`$", listed, re.MULTILINE)))
        for name, marker in (("CONTRIBUTING.md", "打包脚本目前只支持"), ("CONTRIBUTING.en.md", "currently supports only")):
            text = (ROOT / name).read_text(encoding="utf-8")
            self.assertIn(marker, text)
            sentence = re.split(r"。|\. ", text.split(marker, 1)[1], maxsplit=1)[0]
            self.assertEqual(accepted, set(re.findall(r"`([^`]+)`", sentence)), name)

    def test_ignore_rules_do_not_hide_repository_metadata(self):
        ignore = (ROOT / ".gitignore").read_text(encoding="utf-8")
        self.assertNotIn("\n*.json\n", f"\n{ignore}\n")
        self.assertNotIn("\n**/*.csv\n", f"\n{ignore}\n")
        self.assertNotIn("\n**/build*/\n", f"\n{ignore}\n")
        self.assertIn("**/build/", ignore)
        self.assertIn("**/build-*/", ignore)

    def test_third_party_checklist_tracks_current_asset_locations(self):
        checklist = (ROOT / "THIRD_PARTY.md").read_text(encoding="utf-8")
        for expected in (
            "platforms/**/third_party/tirtc/",
            "platforms/esp-idf/components/starter_voice/vendor/",
            "product/assets/models/nihaoxiaotai/",
            "main/ui/font/lv_font_cn_14.c",
            "product/assets/audio/",
        ):
            self.assertIn(expected, checklist)
        self.assertIn("ui_font_cn_16.c", checklist)
        self.assertIn("ui_font_cn_24.c", checklist)
        self.assertNotIn("TiRTC SDK 2.3.0", checklist)

    def test_hardware_ir_project_sources_are_repository_relative_and_exist(self):
        for hardware_ir in (ROOT / "firmware").rglob("hardware-ir.json"):
            document = json.loads(hardware_ir.read_text(encoding="utf-8"))
            for source in document.get("sources", []):
                if source.get("kind") != "project-source":
                    continue
                location = source.get("location", "")
                self.assertTrue(location, f"missing location in {hardware_ir}")
                self.assertFalse(
                    Path(location).is_absolute(),
                    f"project source must be repository-relative: {location}",
                )
                self.assertTrue(
                    (ROOT / location).is_file(),
                    f"missing project source referenced by {hardware_ir}: {location}",
                )


if __name__ == "__main__":
    unittest.main()
