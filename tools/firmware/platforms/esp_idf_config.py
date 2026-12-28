# SPDX-License-Identifier: MIT
"""ESP-IDF component checks and SDK defaults for the selected assembly."""
from __future__ import annotations

import re
from pathlib import Path
from typing import Any

from .. import board_codegen, board_registry
from ._common import ConfigError, PlatformConfig
from .esp_idf import P4_REVISION_CPU_MHZ

# Chip profiles of the shared ESP-IDF app, relative to firmware/esp-idf; tools/build_3_0.py stages them.
ESP_IDF_PROFILES = {
    "esp32c3": "common/chips/esp32c3",
    "esp32c6": "common/chips/esp32c6",
    "esp32p4": "common/chips/esp32p4",
    "esp32s3": "common/chips/esp32s3",
    "esp32s31": "common/chips/esp32s31",
}
HOSTED_BUS_KCONFIG = {
    "sdio": "CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_SDIO=y\n",
    "spi": "CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_SPI=y\n",
    "spi-hd": "CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_SPI_HD=y\n",
    "uart": "CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_UART=y\n",
}
_VERSION_SPEC_RE = re.compile(
    r"^(?:==|~=|>=|\^|~)?\s*([0-9]+)\.([0-9]+)(?:\.[0-9]+)?(?:[~+-][A-Za-z0-9._-]+)?\Z"
)


def _strip_yaml_comment(text: str) -> str:
    """Strip an unquoted trailing # comment from a single YAML value line."""
    in_single = False
    in_double = False
    for idx, ch in enumerate(text):
        if ch == "'" and not in_double:
            in_single = not in_single
        elif ch == '"' and not in_single:
            in_double = not in_double
        elif ch == "#" and not in_single and not in_double:
            if idx == 0 or text[idx - 1].isspace():
                return text[:idx].strip()
    return text.strip()


def _unquote_yaml_scalar(value: str) -> str:
    text = _strip_yaml_comment(value)
    if len(text) >= 2 and text[0] == text[-1] and text[0] in ("'", '"'):
        return text[1:-1].strip()
    return text


def parse_esp_hosted_version(yml_path: Path) -> str:
    """Extract the espressif/esp_hosted version constraint from an idf_component.yml."""
    try:
        lines = yml_path.read_text(encoding="utf-8").splitlines()
    except OSError as exc:
        raise ConfigError(f"{yml_path}: 读不到 idf_component.yml：{exc.strerror}") from None
    in_deps = False
    deps_indent = -1
    in_hosted = False
    hosted_indent = -1
    for raw in lines:
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        indent = len(raw) - len(raw.lstrip(" "))
        if in_hosted:
            if indent <= hosted_indent:
                in_hosted = False
            else:
                match = re.match(r"^(?:version|'version'|\"version\")\s*:\s*(.*)$", stripped)
                if match:
                    val = _unquote_yaml_scalar(match.group(1))
                    if val:
                        return val
                    raise ConfigError(f"{yml_path}: espressif/esp_hosted 的 version 为空")
                continue
        if in_deps and indent <= deps_indent:
            in_deps = False
        if not in_deps:
            if re.match(r"^(?:dependencies|'dependencies'|\"dependencies\")\s*:\s*(?:#.*)?$", stripped):
                in_deps = True
                deps_indent = indent
            continue
        match = re.match(
            r"^(?:espressif/esp_hosted|'espressif/esp_hosted'|\"espressif/esp_hosted\")\s*:\s*(.*)$",
            stripped,
        )
        if not match:
            continue
        rest = _strip_yaml_comment(match.group(1))
        if not rest:
            in_hosted = True
            hosted_indent = indent
            continue
        if rest.startswith("{") and rest.endswith("}"):
            flow = re.search(
                r"""(?:^|[{,\s])(?:version|'version'|"version")\s*:\s*([^,}]+)""",
                rest,
            )
            if flow:
                val = _unquote_yaml_scalar(flow.group(1))
                if val:
                    return val
            raise ConfigError(f"{yml_path}: espressif/esp_hosted 映射缺少 version 字段")
        val = _unquote_yaml_scalar(rest)
        if val:
            return val
        raise ConfigError(f"{yml_path}: espressif/esp_hosted 版本约束为空")
    raise ConfigError(f"{yml_path}: 未找到 espressif/esp_hosted 依赖声明")


def parse_major_minor(spec: str) -> tuple[int, int]:
    """Parse major.minor from an ESP-IDF component version constraint (==, ^, ~, >=, bare)."""
    clauses = [item.strip() for item in spec.split(",") if item.strip()]
    for clause in clauses:
        if clause.startswith("<"):
            continue
        match = _VERSION_SPEC_RE.fullmatch(clause)
        if match:
            return int(match.group(1)), int(match.group(2))
    raise ConfigError(f"无法从 espressif/esp_hosted 版本约束 {spec!r} 解析主/次版本（major.minor）")


def _resolve_idf_component_yml(root: Path, board: dict[str, Any]) -> Path:
    project_dir = board["project_dir"]
    candidate = root / project_dir / "main" / "idf_component.yml"
    if candidate.is_file():
        return candidate
    if project_dir == board_registry.GENERIC_APP:
        profile = ESP_IDF_PROFILES.get(board["target"])
        if profile:
            fallback = root / "firmware/esp-idf" / profile / "main" / "idf_component.yml"
            if fallback.is_file():
                return fallback
    raise ConfigError(f"找不到工程 {project_dir} 对应的 main/idf_component.yml，无法校验 esp_hosted 协议版本")


def validate_config(root: Path, board: dict[str, Any]) -> None:
    """Enforce build-time major.minor parity between board manifest and idf_component.yml."""
    declared: list[tuple[str, str]] = []
    coprocessors = board.get("coprocessors")
    if isinstance(coprocessors, dict):
        for key in sorted(coprocessors):
            fw = coprocessors[key].get("firmware", {})
            if fw.get("stack") == "esp-hosted":
                declared.append((f"coprocessors.{key}.firmware.protocol_version", fw["protocol_version"]))
    if "wiring" in board:
        sdio = board["wiring"].get("buses", {}).get("sdio")
        if isinstance(sdio, dict) and "slave_version" in sdio:
            declared.append(("wiring.buses.sdio.slave_version", sdio["slave_version"]))
    if not declared:
        return
    yml_path = _resolve_idf_component_yml(root, board)
    idf_spec = parse_esp_hosted_version(yml_path)
    idf_mm = parse_major_minor(idf_spec)
    try:
        rel_yml = yml_path.resolve().relative_to(root.resolve()).as_posix()
    except ValueError:
        rel_yml = str(yml_path)
    for source_label, version in declared:
        board_mm = parse_major_minor(version)
        if board_mm != idf_mm:
            raise ConfigError(
                f"ESP-Hosted 协议版本不一致：{source_label}={version} "
                f"(major.minor={board_mm[0]}.{board_mm[1]})，但 {rel_yml} 声明 "
                f"espressif/esp_hosted={idf_spec} (major.minor={idf_mm[0]}.{idf_mm[1]})"
            )


def _select_hosted_coprocessor(board: dict[str, Any]) -> tuple[str, dict[str, Any]] | None:
    coprocessors = board.get("coprocessors")
    if not isinstance(coprocessors, dict) or not coprocessors:
        return None
    if "wiring" in board:
        ref = board["wiring"].get("devices", {}).get("network", {}).get("coprocessor")
        if isinstance(ref, str) and ref in coprocessors:
            if coprocessors[ref].get("firmware", {}).get("stack") == "esp-hosted":
                return ref, coprocessors[ref]
    for key in sorted(coprocessors):
        if coprocessors[key].get("firmware", {}).get("stack") == "esp-hosted":
            return key, coprocessors[key]
    return None


def _hosted_defaults(board, output):
    bus = board["wiring"]["buses"].get("sdio")
    hosted_co = _select_hosted_coprocessor(board)
    if bus or hosted_co is not None:
        hosted_lines: list[str] = []
        if bus:
            # Hosted consumes its pins and reset polarity via Kconfig, not the network factory.
            pins = {"RESET_GPIO": bus["reset_pin"], "SDIO_PIN_CLK": bus["clk_pin"], "SDIO_PIN_CMD": bus["cmd_pin"]}
            pins.update({f"SDIO_PIN_D{i}": pin for i, pin in enumerate(bus["data_pins"])})
            hosted_lines.extend(f"CONFIG_ESP_HOSTED_HOST_{key}={value}\n" for key, value in pins.items())
            polarity = bus.get("reset_active_level")
            if polarity == "high":
                hosted_lines.append("# CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_LOW is not set\n")
                hosted_lines.append("CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH=y\n")
            elif polarity == "low":
                hosted_lines.append("CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_LOW=y\n")
                hosted_lines.append("# CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH is not set\n")
        if hosted_co is not None:
            _, hco = hosted_co
            target_upper = hco["target"].upper()
            hosted_lines.append(f"CONFIG_SLAVE_IDF_TARGET_{target_upper}=y\n")
            hosted_lines.append(f"CONFIG_ESP_HOSTED_CP_TARGET_{target_upper}=y\n")
            transport = hco["transport"]
            bus_line = HOSTED_BUS_KCONFIG.get(transport["bus"])
            if bus_line:
                hosted_lines.append(bus_line)
            if transport["bus"] == "sdio":
                if "bus_width" in transport:
                    if transport["bus_width"] == 4:
                        hosted_lines.append("# CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_1 is not set\n")
                        hosted_lines.append("CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_4=y\n")
                    else:
                        hosted_lines.append("CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_1=y\n")
                        hosted_lines.append("# CONFIG_ESP_HOSTED_HOST_SDIO_BUS_WIDTH_4 is not set\n")
                if "clock_khz" in transport:
                    hosted_lines.append(f'CONFIG_ESP_HOSTED_HOST_SDIO_CLK_KHZ={transport["clock_khz"]}\n')
                if "mode" in transport:
                    if transport["mode"] == "streaming":
                        hosted_lines.append("# CONFIG_ESP_HOSTED_HOST_SDIO_RX_NONE is not set\n")
                        hosted_lines.append("# CONFIG_ESP_HOSTED_HOST_SDIO_RX_MAX_SIZE is not set\n")
                        hosted_lines.append("CONFIG_ESP_HOSTED_HOST_SDIO_RX_STREAMING_MODE=y\n")
                    else:
                        hosted_lines.append("# CONFIG_ESP_HOSTED_HOST_SDIO_RX_NONE is not set\n")
                        hosted_lines.append("CONFIG_ESP_HOSTED_HOST_SDIO_RX_MAX_SIZE=y\n")
                        hosted_lines.append("# CONFIG_ESP_HOSTED_HOST_SDIO_RX_STREAMING_MODE is not set\n")
        output.files["xiaotai_hosted.defaults"] = "".join(hosted_lines).encode("ascii")
        if bus and "slave_version" in bus:
            output.sdk_cmake.append(f'set(XIAOTAI_HOSTED_SLAVE_VERSION "{bus["slave_version"]}")')


def _p4_defaults(board, output):
    p4 = board["wiring"].get("p4")
    has_dsi = "dsi" in board["wiring"]["buses"]
    if p4 or has_dsi:
        p4_lines: list[str] = []
        if p4:
            rev = p4["revision_min"]
            if rev not in P4_REVISION_CPU_MHZ:
                raise ConfigError(f"unsupported esp32p4 revision_min: {rev}")
            cpu = p4["cpu_mhz"]
            expected_cpu = P4_REVISION_CPU_MHZ[rev]
            if cpu != expected_cpu:
                raise ConfigError(f"esp32p4 revision_min {rev} requires {expected_cpu} MHz")
            if rev == 100:
                p4_lines.extend([
                    "CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y\n",
                    "# CONFIG_ESP32P4_REV_MIN_300 is not set\n",
                    "# CONFIG_ESP32P4_REV_MIN_301 is not set\n",
                    "CONFIG_ESP32P4_REV_MIN_100=y\n",
                ])
            elif rev == 300:
                p4_lines.extend([
                    "# CONFIG_ESP32P4_SELECTS_REV_LESS_V3 is not set\n",
                    "# CONFIG_ESP32P4_REV_MIN_100 is not set\n",
                    "CONFIG_ESP32P4_REV_MIN_300=y\n",
                    "# CONFIG_ESP32P4_REV_MIN_301 is not set\n",
                ])
            elif rev == 301:
                p4_lines.extend([
                    "# CONFIG_ESP32P4_SELECTS_REV_LESS_V3 is not set\n",
                    "# CONFIG_ESP32P4_REV_MIN_100 is not set\n",
                    "# CONFIG_ESP32P4_REV_MIN_300 is not set\n",
                    "CONFIG_ESP32P4_REV_MIN_301=y\n",
                ])
            if cpu == 360:
                p4_lines.extend([
                    "CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_360=y\n",
                    "# CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400 is not set\n",
                ])
            elif cpu == 400:
                p4_lines.extend([
                    "# CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_360 is not set\n",
                    "CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400=y\n",
                ])
            flash = board.get("resources", {}).get("flash_bytes")
            if flash in {n * (1 << 20) for n in (4, 8, 16, 32, 64, 128)}:
                size = f"{flash // (1 << 20)}MB"
                if size != "16MB":
                    p4_lines.append("# CONFIG_ESPTOOLPY_FLASHSIZE_16MB is not set\n")
                p4_lines.append(f"CONFIG_ESPTOOLPY_FLASHSIZE_{size}=y\n")
                p4_lines.append(f'CONFIG_ESPTOOLPY_FLASHSIZE="{size}"\n')
            if "partition_layout" in p4:
                p4_lines.append("CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y\n")
                output.sdk_cmake.append(f'set(XIAOTAI_P4_PARTITION_LAYOUT "{p4["partition_layout"]}")')
            output.sdk_cmake.append(f"set(XIAOTAI_P4_REVISION_MIN {rev})")
            output.sdk_cmake.append(f"set(XIAOTAI_P4_CPU_MHZ {cpu})")
        if has_dsi:
            p4_lines.append("CONFIG_LCD_DSI_ISR_CACHE_SAFE=y\n")
            output.sdk_cmake.append("set(XIAOTAI_APP_DSI ON)")
        if board["wiring"]["devices"].get("camera", {}).get("driver") == "csi":
            p4_lines.append("CONFIG_CAM_CTLR_MIPI_CSI_ISR_CACHE_SAFE=y\n")
        output.files["xiaotai_p4.defaults"] = "".join(p4_lines).encode("ascii")
        output.sdk_cmake.append("set(XIAOTAI_APP_P4_DEFAULTS ON)")


def board_title(board):
    chip = board["target"].upper()
    return f"{board['vendor']} {chip[5:] if chip.startswith('ESP32') and len(chip) > 5 else chip}"


def shared_components(caps, network):
    return ("xiaotai_esp_app",) if "display" in caps and network else ()


def standalone_requires(selected):
    # IDF must register link dependencies even when a capability is absent.
    required = {"xiaotai_hal_drivers"}
    if selected & {"xiaotai_call", "xiaotai_intercom"}:
        # Intercom shares the call worker. Both require the full cloud API.
        required.update(("xiaotai_call", "xiaotai_media", "xiaotai_rtc", "xiaotai_api",
                         "xiaotai_json", "xiaotai_discovery", "xiaotai_signaling"))
    if selected & {"xiaotai_ai_chat", "xiaotai_contacts"}:
        required.add("xiaotai_json")
    return required


def render_config(board, quote):
    output = PlatformConfig()
    for cap, name in (("camera-h264", "H264"), ("camera-mjpeg", "MJPEG"),
                      ("wifi-hosted", "HOSTED"), ("usb-cdc", "USB_CDC")):
        if cap in board["capabilities"]:
            output.board_cmake.append(f"set(XIAOTAI_APP_{name} ON)")
    if "wiring" not in board:
        return output
    output.files["xiaotai_board_gen.c"] = board_codegen.render(board, quote)
    output.board_cmake.append("set(XIAOTAI_GENERATED_BOARD ON)")
    sdio = board["wiring"]["buses"].get("sdio")
    if sdio and "slave_version" in sdio:
        output.header_values.append(("HOSTED_SLAVE_VERSION", quote(sdio["slave_version"])))
    _hosted_defaults(board, output)
    _p4_defaults(board, output)
    s3 = board["wiring"].get("s3")
    if s3:
        output.files["xiaotai_s3.defaults"] = b"CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y\n"
        output.sdk_cmake.append(f'set(XIAOTAI_S3_PARTITION_LAYOUT "{s3["partition_layout"]}")')
    if board["wiring"].get("hooks"):
        output.sdk_cmake.append("set(XIAOTAI_BOARD_HOOKS ON)")
    return output
