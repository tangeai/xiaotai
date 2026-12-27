"""Verify P4 factory-dual-ota / legacy-dual-ota partition tables and flash redirect guards."""
import csv
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

from firmware import product_build  # noqa: E402


CMAKE_HARNESS = r'''
cmake_minimum_required(VERSION 3.22)
project(flash_factory_test NONE)

set(XIAOTAI_ROOT "@XIAOTAI_ROOT@")
set(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE ON)
set(CONFIG_SECURE_FLASH_ENC_ENABLED OFF)
if(DEFINED TEST_UPDATER_IMG)
    set(XIAOTAI_FACTORY_UPDATER_IMG "${TEST_UPDATER_IMG}")
endif()

add_custom_target(flash)
add_custom_target(app-flash)
add_custom_target(otadata-flash)
add_custom_target(merge-bin)

function(idf_build_get_property var prop)
    if(prop STREQUAL "PROJECT_BIN")
        set(${var} "xiaotai_app.bin" PARENT_SCOPE)
    elseif(prop STREQUAL "BUILD_DIR")
        set(${var} "${CMAKE_BINARY_DIR}" PARENT_SCOPE)
    elseif(prop STREQUAL "PYTHON")
        set(${var} "@PYTHON_EXE@" PARENT_SCOPE)
    endif()
endfunction()

function(partition_table_get_partition_info var query field)
    if(query STREQUAL "--partition-name ota_0" AND field STREQUAL "offset")
        set(${var} "0x200000" PARENT_SCOPE)
    elseif(query STREQUAL "--partition-name factory" AND field STREQUAL "offset")
        set(${var} "0x10000" PARENT_SCOPE)
    elseif(query STREQUAL "--partition-name factory" AND field STREQUAL "size")
        set(${var} "0x1f0000" PARENT_SCOPE)
    elseif(query STREQUAL "--partition-type data --partition-subtype ota" AND field STREQUAL "offset")
        set(${var} "0xd000" PARENT_SCOPE)
    elseif(query STREQUAL "--partition-type data --partition-subtype ota" AND field STREQUAL "size")
        set(${var} "0x2000" PARENT_SCOPE)
    endif()
endfunction()

function(esptool_py_flash_target_image target_name image_name offset image)
    file(RELATIVE_PATH rel "${CMAKE_BINARY_DIR}" "${image}")
    set_property(TARGET ${target_name} APPEND PROPERTY FLASH_FILE "\"${offset}\" : \"${rel}\"")
    set_property(TARGET ${target_name} APPEND PROPERTY FLASH_ENTRY
        "\"${image_name}\" : { \"offset\" : \"${offset}\", \"file\" : \"${rel}\", \"encrypted\" : \"false\" }")
    set_property(TARGET ${target_name} APPEND PROPERTY IMAGES "${offset} ${rel}")
endfunction()

function(esptool_py_flash_to_partition target_name partition_name binary_path)
    partition_table_get_partition_info(offset "--partition-name ${partition_name}" "offset")
    esptool_py_flash_target_image(${target_name} ${partition_name} "${offset}" "${binary_path}")
endfunction()

# Seed default IDF entries before flash_factory.cmake runs.
esptool_py_flash_target_image(flash bootloader "0x2000" "${CMAKE_BINARY_DIR}/bootloader/bootloader.bin")
esptool_py_flash_target_image(flash partition-table "0x8000" "${CMAKE_BINARY_DIR}/partition_table/partition-table.bin")
esptool_py_flash_target_image(flash otadata "0xd000" "${CMAKE_BINARY_DIR}/ota_data_initial.bin")
esptool_py_flash_target_image(flash app "0x10000" "${CMAKE_BINARY_DIR}/xiaotai_app.bin")
esptool_py_flash_target_image(app-flash app "0x10000" "${CMAKE_BINARY_DIR}/xiaotai_app.bin")
esptool_py_flash_target_image(otadata-flash otadata "0xd000" "${CMAKE_BINARY_DIR}/ota_data_initial.bin")

include("${XIAOTAI_ROOT}/firmware/esp-idf/app/flash_factory.cmake")

file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/flash_args"
     CONTENT "$<JOIN:$<TARGET_PROPERTY:flash,IMAGES>,\n>\n")
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/flash_app_args"
     CONTENT "$<JOIN:$<TARGET_PROPERTY:app-flash,IMAGES>,\n>\n")
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/otadata_flash_args"
     CONTENT "$<JOIN:$<TARGET_PROPERTY:otadata-flash,IMAGES>,\n>\n")
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/flasher_args.json"
     CONTENT "{\n  \"flash_files\" : {\n    $<JOIN:$<TARGET_PROPERTY:flash,FLASH_FILE>,\,\n    >\n  },\n  $<JOIN:$<TARGET_PROPERTY:flash,FLASH_ENTRY>,\,\n  >\n}\n")
'''


class FactoryRecovery(unittest.TestCase):
    def test_factory_and_legacy_ota_partitions(self):
        for layout, offsets in (
            ("legacy-dual-ota", [0x10000, 0x740000]),
            ("factory-dual-ota", [0x200000, 0x930000]),
        ):
            with self.subTest(layout=layout):
                rows = list(csv.reader(
                    line for line in product_build.P4_PARTITIONS[layout].splitlines()
                    if line.strip() and not line.startswith("#")
                ))
                regions = {row[0].strip(): (row[2].strip(), int(row[3], 0), int(row[4], 0))
                           for row in rows}
                for index, offset in enumerate(offsets):
                    slot = f"ota_{index}"
                    self.assertEqual(regions[slot], (slot, offset, 0x730000))
                if layout == "factory-dual-ota":
                    self.assertEqual(regions["factory"], ("factory", 0x10000, 0x1F0000))
                    self.assertEqual(regions["coredump"][1:], (0x1060000, 0x10000))
                    self.assertEqual(regions["storage"][1:], (0x1070000, 0x180000))

    def test_flash_factory_cmake_protects_factory_slot_and_rejects_flash_encryption(self):
        cmake = (ROOT / "firmware/esp-idf/app/flash_factory.cmake").read_text(encoding="utf-8")
        for token in (
            "CONFIG_SECURE_FLASH_ENC_ENABLED",
            "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE",
            "0x200000",
            "0x10000",
            "esptool_py_flash_target_image",
            "esptool_py_flash_to_partition",
        ):
            self.assertIn(token, cmake)

    def test_otadata_slot0_image_layout_and_crc32(self):
        from firmware import gen_otadata

        image = gen_otadata.build_otadata_image(slot=0, partition_size=0x2000)
        self.assertEqual(len(image), 8192)
        ota_seq, seq_label, ota_state, crc = struct.unpack_from("<I20sII", image, 0)
        expected_crc = zlib.crc32(struct.pack("<I", 1), 0xFFFFFFFF) & 0xFFFFFFFF
        self.assertEqual(ota_seq, 1)
        self.assertEqual(seq_label, b"\xff" * 20)
        self.assertEqual(ota_state, gen_otadata.ESP_OTA_IMG_VALID)
        self.assertEqual(crc, expected_crc)
        self.assertEqual(crc, 0x4743989A)
        self.assertEqual(image[32:4096], b"\xff" * (4096 - 32))
        self.assertEqual(image[4096:8192], b"\xff" * 4096)

        with tempfile.TemporaryDirectory() as tmp:
            out_path = Path(tmp) / "ota_data_ota0_initial.bin"
            res = subprocess.run(
                [sys.executable, str(ROOT / "tools/firmware/gen_otadata.py"),
                 "--slot", "0", "--size", "0x2000", "--output", str(out_path)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(out_path.read_bytes(), image)

            bad = subprocess.run(
                [sys.executable, str(ROOT / "tools/firmware/gen_otadata.py"),
                 "--slot", "16", "--size", "0x2000", "--output", str(out_path)],
                capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(bad.returncode, 0)

    def _run_flash_factory_cmake(self, work: Path, updater: Path | None) -> Path:
        src = work / "src"
        build = work / "build"
        src.mkdir(parents=True)
        (src / "CMakeLists.txt").write_text(
            CMAKE_HARNESS.replace("@XIAOTAI_ROOT@", ROOT.as_posix())
                         .replace("@PYTHON_EXE@", Path(sys.executable).as_posix()),
            encoding="utf-8",
        )
        cmd = ["cmake", "-S", str(src), "-B", str(build)]
        if updater is not None:
            cmd.append(f"-DTEST_UPDATER_IMG={updater.as_posix()}")
        res = subprocess.run(cmd, capture_output=True, text=True, check=False)
        self.assertEqual(res.returncode, 0, f"stdout:\n{res.stdout}\nstderr:\n{res.stderr}")
        return build

    def test_flash_factory_cmake_without_updater_points_otadata_to_ota0(self):
        with tempfile.TemporaryDirectory() as tmp:
            build = self._run_flash_factory_cmake(Path(tmp), updater=None)
            res = subprocess.run(["cmake", "--build", str(build), "--target", "xiaotai_ota0_otadata"],
                                 capture_output=True, text=True, check=False)
            self.assertEqual(res.returncode, 0, f"stdout:\n{res.stdout}\nstderr:\n{res.stderr}")

            flash_args = (build / "flash_args").read_text(encoding="utf-8").splitlines()
            app_args = (build / "flash_app_args").read_text(encoding="utf-8").splitlines()
            ota_args = (build / "otadata_flash_args").read_text(encoding="utf-8").splitlines()
            flasher = json.loads((build / "flasher_args.json").read_text(encoding="utf-8"))

            self.assertIn("0x200000 xiaotai_app.bin", flash_args)
            self.assertNotIn("0x10000 xiaotai_app.bin", flash_args)
            self.assertIn("0xd000 ota_data_ota0_initial.bin", flash_args)
            self.assertNotIn("0xd000 ota_data_initial.bin", flash_args)
            self.assertEqual(app_args, ["0x200000 xiaotai_app.bin"])
            self.assertEqual(ota_args, ["0xd000 ota_data_ota0_initial.bin"])
            self.assertEqual(flasher["flash_files"]["0xd000"], "ota_data_ota0_initial.bin")
            self.assertEqual(flasher["flash_files"]["0x200000"], "xiaotai_app.bin")
            self.assertNotIn("0x10000", flasher["flash_files"])
            self.assertEqual(flasher["otadata"]["file"], "ota_data_ota0_initial.bin")

            otadata_bin = (build / "ota_data_ota0_initial.bin").read_bytes()
            self.assertEqual(len(otadata_bin), 8192)
            ota_seq, _, ota_state, crc = struct.unpack_from("<I20sII", otadata_bin, 0)
            self.assertEqual((ota_seq, ota_state, crc), (1, 2, 0x4743989A))
            self.assertEqual(otadata_bin[4096:], b"\xff" * 4096)

    def test_flash_factory_cmake_with_updater_keeps_blank_otadata(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            updater = work / "c6-updater.img"
            updater.write_bytes(b"UPDATER" * 16)
            build = self._run_flash_factory_cmake(work, updater=updater)

            flash_args = (build / "flash_args").read_text(encoding="utf-8").splitlines()
            app_args = (build / "flash_app_args").read_text(encoding="utf-8").splitlines()
            ota_args = (build / "otadata_flash_args").read_text(encoding="utf-8").splitlines()
            flasher = json.loads((build / "flasher_args.json").read_text(encoding="utf-8"))

            self.assertIn("0x10000 c6-updater.img", flash_args)
            self.assertIn("0x200000 xiaotai_app.bin", flash_args)
            self.assertIn("0xd000 ota_data_initial.bin", flash_args)
            self.assertNotIn("0xd000 ota_data_ota0_initial.bin", flash_args)
            self.assertEqual(app_args, ["0x200000 xiaotai_app.bin"])
            self.assertEqual(ota_args, ["0xd000 ota_data_initial.bin"])
            self.assertEqual(flasher["flash_files"]["0xd000"], "ota_data_initial.bin")
            self.assertEqual(flasher["flash_files"]["0x10000"], "c6-updater.img")
            self.assertEqual(flasher["flash_files"]["0x200000"], "xiaotai_app.bin")
            self.assertEqual(flasher["otadata"]["file"], "ota_data_initial.bin")
            self.assertEqual((build / "c6-updater.img").read_bytes(), updater.read_bytes())

    def test_c6_updater_fsm_host_replay(self):
        fsm_dir = ROOT / "firmware/esp-idf/common/c6-factory-updater/host/main"
        test_src = ROOT / "tests/host/c6_factory_updater_fsm_test.c"
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "c6_factory_updater_fsm_test"
            subprocess.run(
                [
                    "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined",
                    "-I", str(fsm_dir),
                    str(test_src),
                    str(fsm_dir / "upgrade_fsm.c"),
                    "-o", str(out),
                ],
                check=True,
            )
            res = subprocess.run([str(out)], capture_output=True, text=True, check=False)
            self.assertEqual(res.returncode, 0, f"stdout:\n{res.stdout}\nstderr:\n{res.stderr}")
            self.assertIn("all assertions passed", res.stdout)

    def test_c6_updater_source_hardware_alignment_and_patch(self):
        updater_root = ROOT / "firmware/esp-idf/common/c6-factory-updater"
        host_defaults = (updater_root / "host/sdkconfig.defaults").read_text(encoding="utf-8")
        for token in (
            'CONFIG_IDF_TARGET="esp32p4"',
            "CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y",
            "CONFIG_ESP32P4_REV_MIN_100=y",
            "CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_LOW=y",
            "# CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH is not set",
            "CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE=54",
            "CONFIG_ESP_HOSTED_SDIO_PIN_CLK=18",
            "CONFIG_ESP_HOSTED_SDIO_PIN_CMD=19",
            "CONFIG_ESP_HOSTED_SDIO_PIN_D0=14",
            "CONFIG_ESP_HOSTED_SDIO_PIN_D1=15",
            "CONFIG_ESP_HOSTED_SDIO_PIN_D2=16",
            "CONFIG_ESP_HOSTED_SDIO_PIN_D3=17",
            "# CONFIG_SPIRAM is not set",
        ):
            self.assertIn(token, host_defaults)
        self.assertNotIn("CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH=y", host_defaults)

        patch_text = (updater_root / "host/patches/legacy-init.patch").read_text(encoding="utf-8")
        for token in (
            "xt_unversioned_c6",
            "xt_c6_init_fw_version",
            "ESP_PRIV_FIRMWARE_VERSION",
            "H_RESET_VAL_INACTIVE",
            "H_RESET_VAL_ACTIVE",
        ):
            self.assertIn(token, patch_text)

        upgrade_src = (updater_root / "host/main/upgrade.c").read_text(encoding="utf-8")
        self.assertNotIn("nvs_flash_deinit_partition", upgrade_src)
        slave_manifest = (updater_root / "slave/main/idf_component.yml").read_text(encoding="utf-8")
        host_manifest = (updater_root / "host/main/idf_component.yml").read_text(encoding="utf-8")
        self.assertIn('"==3.0.7"', slave_manifest)
        self.assertIn('"==2.13.1"', host_manifest)

    def test_build_c6_updater_validation_and_build_py_linkage(self):
        from firmware import build_c6_updater

        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            # 1) Size boundary: factory partition limit 0x1F0000 (strictly smaller required)
            valid_img = work / "valid.img"
            valid_img.write_bytes(b"\xe9" + b"\x00" * (build_c6_updater.FACTORY_PARTITION_BYTES - 2))
            size, digest = build_c6_updater.validate_esp_image(
                valid_img, label="updater", max_exclusive=build_c6_updater.FACTORY_PARTITION_BYTES
            )
            self.assertEqual(size, build_c6_updater.FACTORY_PARTITION_BYTES - 1)
            self.assertEqual(len(digest), 64)

            for bad_size in (
                0,
                build_c6_updater.FACTORY_PARTITION_BYTES,
                build_c6_updater.FACTORY_PARTITION_BYTES + 1,
            ):
                bad_img = work / f"bad_{bad_size}.img"
                bad_img.write_bytes((b"\xe9" + b"\x00" * (bad_size - 1)) if bad_size else b"")
                with self.assertRaises(build_c6_updater.BuildError):
                    build_c6_updater.validate_esp_image(
                        bad_img, label="updater", max_exclusive=build_c6_updater.FACTORY_PARTITION_BYTES
                    )

            bad_magic = work / "bad_magic.img"
            bad_magic.write_bytes(b"\x00" * 1024)
            with self.assertRaises(build_c6_updater.BuildError):
                build_c6_updater.validate_esp_image(
                    bad_magic, label="updater", max_exclusive=build_c6_updater.FACTORY_PARTITION_BYTES
                )

            # 2) Host sdkconfig drift guard (rejects ACTIVE_HIGH or missing pin)
            good_cfg = work / "good.sdkconfig"
            good_cfg.write_text("\n".join(build_c6_updater.REQUIRED_HOST_SDKCONFIG) + "\n", encoding="utf-8")
            build_c6_updater.validate_host_sdkconfig(good_cfg)

            bad_cfg = work / "bad.sdkconfig"
            bad_cfg.write_text(
                "\n".join(build_c6_updater.REQUIRED_HOST_SDKCONFIG).replace(
                    "# CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH is not set",
                    "CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH=y",
                ) + "\n",
                encoding="utf-8",
            )
            with self.assertRaises(build_c6_updater.BuildError):
                build_c6_updater.validate_host_sdkconfig(bad_cfg)

            # 3) Clean env -u IDF_PATH command wraps activate_esp_idf.sh
            cmd_no_idf = build_c6_updater.idf_command(["build"], root=ROOT, env={})
            self.assertEqual(cmd_no_idf[0], "bash")
            self.assertIn("activate_esp_idf.sh", " ".join(cmd_no_idf))

            # 4) Dry-run orchestration & tools/build.py --factory-updater linkage
            out_img = work / "out" / "c6-updater.img"
            dry = build_c6_updater.build_updater(
                output_path=out_img,
                build_dir=work / "build",
                dry_run=True,
                root=ROOT,
                env={},
            )
            self.assertEqual(dry["factory_partition_bytes"], 0x1F0000)

            staged_out = work / "staged_43c"
            res = subprocess.run(
                [
                    sys.executable, str(ROOT / "tools/build.py"),
                    "--board", "waveshare-esp32p4-touch-lcd-43c-v10",
                    "--factory-updater", str(valid_img),
                    "--dry-run",
                ],
                capture_output=True, encoding="utf-8", check=False,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertIn("--factory-updater", res.stdout)

            gen_res = subprocess.run(
                [
                    sys.executable, str(ROOT / "tools/build_3_0.py"),
                    "--board", str(ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"),
                    "--product", str(ROOT / "products/companion/product.json"),
                    "--out", str(staged_out),
                    "--factory-updater", str(valid_img),
                    "--generate-only",
                ],
                capture_output=True, encoding="utf-8", check=False,
            )
            self.assertEqual(gen_res.returncode, 0, gen_res.stderr)
            self.assertEqual(
                (staged_out / "project/factory/c6-updater.img").stat().st_size,
                valid_img.stat().st_size,
            )


if __name__ == "__main__":
    unittest.main()
