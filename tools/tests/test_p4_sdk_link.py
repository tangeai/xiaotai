#!/usr/bin/env python3
"""Configure the actual P4 SDK component and validate the linked archive."""
from pathlib import Path
import hashlib
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
project = root / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c"
packages = root / "platforms/esp-idf/third_party/tirtc/esp32p4"
sdk = packages / "rev-lt3-idf6.1.1"
assert hashlib.sha256((packages / "rev3-idf6.0.3/lib/libTiRTC.a").read_bytes()).hexdigest() == "1d4d75787aec508417279b9bd651d9ed44f47a634804893dc700ea4394a35623"
component = project / "components/tirtc_sdk"
expected = "1bc51b44c562b764d94f9a8451fa567a62b99aeb3c656adf68b9051abc6bfe85"
assert hashlib.sha256((sdk / "lib/libTiRTC.a").read_bytes()).hexdigest() == expected, "P4 SDK candidate not installed"
for profile, needs_b in [("rev-lt3-idf6.1.1", False), ("rev3-idf6.0.3", True)]:
    attributes = subprocess.check_output(
        ["readelf", "-A", str(packages / profile / "lib/libTiRTC.a")], text=True)
    architectures = re.findall(r'Tag_RISCV_arch: "([^"]+)"', attributes)
    assert architectures and all(
        bool(re.search(r"_(?:b|zba|zbb|zbs)\d", arch)) == needs_b
        for arch in architectures), f"wrong instruction set in {profile}"
assert "LIBC=newlib" in (sdk / "manifest/build-contract.env").read_text()

with tempfile.TemporaryDirectory(prefix="p4-sdk-link-") as directory:
    p = Path(directory)
    (p / "dummy.c").write_text("int sdk_link_test;\n")
    (p / "CMakeLists.txt").write_text(f'''cmake_minimum_required(VERSION 3.16)
project(p4_sdk_link C)
set(IDF_TARGET esp32p4)
set(IDF_VERSION_MAJOR 6)
set(IDF_VERSION_MINOR 1)
set(IDF_VERSION_PATCH 1)
set(CONFIG_LIBC_NEWLIB ON)
set(CONFIG_ESP32P4_SELECTS_REV_LESS_V3 ON)
set(CONFIG_FREERTOS_HZ 1000)
set(CONFIG_MBEDTLS_CERTIFICATE_BUNDLE ON)
set(CONFIG_LWIP_MAX_SOCKETS 10)
function(idf_component_register)
  add_library(sdk_component STATIC "${{CMAKE_SOURCE_DIR}}/dummy.c")
  set(COMPONENT_LIB sdk_component PARENT_SCOPE)
endfunction()
foreach(name __idf_freertos __idf_esp_timer __idf_heap __idf_vfs __idf_pthread __idf_esp_libc __idf_esp_netif __idf_lwip __idf_mbedtls mbedcrypto mbedtls mbedx509 everest p256m __idf_hal __idf_soc)
  add_library(${{name}} STATIC "${{CMAKE_SOURCE_DIR}}/dummy.c")
endforeach()
include("{component}/CMakeLists.txt")
get_target_property(archive tirtc_single_prebuilt IMPORTED_LOCATION)
file(WRITE "${{CMAKE_BINARY_DIR}}/sdk-archive.txt" "${{archive}}")
''')
    result = subprocess.run(["cmake", "-S", str(p), "-B", str(p / "build")], capture_output=True, text=True)
    assert result.returncode == 0, result.stdout + result.stderr
    archive = Path((p / "build/sdk-archive.txt").read_text())
    assert archive.resolve() == (sdk / "lib/libTiRTC.a").resolve()
    data = archive.read_bytes()
    assert b"v2.6.3\x00" in data and b'"tirtc":"v2.6.3-' in data
    with (p / "member.o").open("wb") as output:
        subprocess.run(["ar", "p", str(archive), "crc32.o"], stdout=output, check=True)
    assert "RISC-V" in subprocess.check_output(["readelf", "-h", str(p / "member.o")], text=True)
    # A stale application socket count must not silently pass the new ABI gate.
    cmake = p / "CMakeLists.txt"
    valid_config = cmake.read_text()
    cmake.write_text(valid_config.replace("set(CONFIG_LWIP_MAX_SOCKETS 10)",
                                          "set(CONFIG_LWIP_MAX_SOCKETS 16)"))
    result = subprocess.run(["cmake", "-S", str(p), "-B", str(p / "old-sockets")],
                            capture_output=True, text=True)
    assert result.returncode != 0 and "10 application sockets" in result.stderr
    cmake.write_text(valid_config.replace("set(CONFIG_ESP32P4_SELECTS_REV_LESS_V3 ON)",
                                          "set(CONFIG_ESP32P4_SELECTS_REV_LESS_V3 OFF)"))
    result = subprocess.run(["cmake", "-S", str(p), "-B", str(p / "wrong-rev")],
                            capture_output=True, text=True)
    assert result.returncode != 0 and "silicon" in result.stderr, result.stderr
    cmake.write_text(valid_config)
    # The application baseline is deliberately upgraded; incompatible IDF
    # versions remain rejected rather than bypassing the component gate.
    cmake = p / "CMakeLists.txt"
    cmake.write_text(cmake.read_text().replace("set(IDF_VERSION_PATCH 1)",
                                             "set(IDF_VERSION_PATCH 4)"))
    result = subprocess.run(["cmake", "-S", str(p), "-B", str(p / "old-idf")],
                            capture_output=True, text=True)
    assert result.returncode != 0 and "requires ESP-IDF 6.1.1" in result.stderr
print("PASS: actual P4 component selects the supplied RISC-V TiRTC 2.6.3 archive")
