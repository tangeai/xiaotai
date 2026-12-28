"""3.0 静态门禁。源码检查复用边界扫描已剥离注释的逻辑行和物理行号。"""
from __future__ import annotations

import json
import posixpath
import re

import github_guardrails


def classify_repo_path(rel_path: str) -> str | None:
    """R1：按仓库相对路径把文件或头文件归到七层对应模块。"""
    norm = rel_path.replace("\\", "/").lstrip("/")
    parts = [p for p in norm.split("/") if p not in ("", ".")]
    if not parts:
        return None
    top = parts[0]
    if top == "assembly":
        return top
    if top == "app":
        if len(parts) >= 2 and parts[1] == "contract":
            return "contract"
        return "app"
    if top == "core":
        if len(parts) >= 2 and parts[1] == "media_plugins":
            return "media_plugin"
        if len(parts) >= 2 and parts[1] == "media":
            return "media"
        return "core"
    if top == "common":
        if norm == "common/framework/include/xiaotai/resource_lease.h":
            return "arb"
        return "common"
    if top == "net":
        if len(parts) >= 3 and parts[1] == "rtc" and parts[2] == "tirtc":
            return "tirtc"
        if len(parts) >= 2 and parts[1] == "rtc":
            return "net_rtc"
        if len(parts) >= 2 and parts[1] == "api":
            return "net_api"
        return "net"
    if top == "hal":
        if len(parts) >= 2 and parts[1] == "drivers":
            return "drivers"
        return "hal"
    if top == "port":
        if len(parts) >= 2 and parts[1] == "include":
            return "port_public"
        return "port"
    if top == "firmware":
        return "firmware"
    if top in ("boards", "products"):
        return top
    return None


MODULE_TEST_TOP_DIRS = frozenset({"app", "core", "net", "hal", "port", "common"})


def is_module_test_file(rel_path: str) -> bool:
    """模块可多级嵌套，但生产目录下的 tests 和插件组件不享受豁免。"""
    parts = rel_path.replace("\\", "/").split("/")
    if parts[0] not in MODULE_TEST_TOP_DIRS or parts[:2] == ["core", "media_plugins"]:
        return False
    for part in parts[1:-1]:
        if part in ("src", "include", "internal", "private"):
            return False
        if part == "tests":
            return True
    return False


ATOMIC = re.compile(r"\b__(?:atomic|sync)_\w*")
SDK = re.compile(
    r"\b(?:esp_lcd_|esp_codec_dev_|esp_wifi_|esp_http_client_|i2s_new_|i2s_channel_|bk_aud_|bk_wifi_|bk_lcd_|armino_)\w+"
)
I2S = re.compile(r'^\s*#\s*include\s*[<"]driver/i2s(?:_\w+)?\.h[>"]')
BLOCKING = re.compile(
    r"\b(?:xiaotai_http_(?:perform|request|get|post)|(?:lwip_)?(?:connect|recv|send|recvfrom|sendto|accept))"
    r"\b(?=\s*\()"
)


def atomic_hits(lines, literal):
    for line, raw in lines:
        if "__atomic_" in raw or "__sync_" in raw:
            code = literal.sub(" ", raw).strip()
            for _ in ATOMIC.finditer(code):
                yield "BR28-ATOMIC", line, code


def sdk_exceptions(root):
    # 只有当前台账中仍登记的文件可过渡；台账自身另有可信基线和残留校验。
    try:
        entries = json.loads((root / "tools/3_0_boundary_exceptions.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return set()
    if not isinstance(entries, list):
        return set()
    return {e["path"] for e in entries if isinstance(e, dict) and e.get("rule") == "CR-05"
            and isinstance(e.get("path"), str)}


def source_hits(name, lines, literal, exceptions):
    if name.startswith(("app/", "core/", "common/", "hal/src/", "hal/include/", "hal/adapters/", "hal/drivers/")) \
            and name not in exceptions:
        for line, raw in lines:
            if I2S.match(raw):
                yield "SDK-API", line, "driver/i2s"
            if SDK.search(raw):
                for match in SDK.finditer(literal.sub(" ", raw)):
                    yield "SDK-API", line, match[0]
    if name.startswith("core/live/src/"):
        code = "\n".join(literal.sub(" ", raw) for _, raw in lines)
        for match in BLOCKING.finditer(code):
            if not code[:match.start()].rstrip().endswith((".", "->")):
                yield "LIVE-BLOCKING", lines[code.count("\n", 0, match.start())][0], match[0]


def protected_anchors(root):
    path = root / "tools/3_0_dual_track_ledger.json"
    if not path.is_file():
        return
    entries = json.loads(path.read_text(encoding="utf-8"))
    for entry in entries:
        for anchor in [entry.get("file"), *entry.get("markers", {})]:
            if isinstance(anchor, str) and github_guardrails.is_public_header(
                    posixpath.normpath(anchor.replace("\\", "/")).lstrip("/")):
                yield anchor


CONFIG = re.compile(r"\b(CONFIG_(?:XIAOTAI|ESP|BT)_\w+)(?:\s*=\s*([yn])\b|\s+is not set\b)")
CHIP = re.compile(
    r"^\s*(?:[-*|]\s*)?(?:芯片|主控|处理器|chip|soc|processor|target)(?:与平台|和系统| and platform| / [^|]+)?"
    r"\s*[|:：]\s*[\x60*]*(?:Beken\s+)?(ESP32(?:-?[A-Z]\d+)?|BK\d+|RV\d+)\b", re.I
)


PROVISION = re.compile(r"(默认启用|默认未启用|未启用)(热点网页|网页|串口)(?:和(串口|网页))?配网")


def config_claims(raw):
    for match in CONFIG.finditer(raw):
        yield match[1], match[2] or "n", match[0]
    for match in PROVISION.finditer(raw):
        for channel in filter(None, match.groups()[1:]):
            suffix = "SERIAL" if channel == "串口" else "PORTAL"
            yield "CONFIG_XIAOTAI_NET_PROVISION_" + suffix, "y" if match[1] == "默认启用" else "n", match[0]


def board_conflicts(root, manifest, board):
    target = board.get("target")
    board_id = board.get("id")
    if not all(isinstance(value, str) and re.fullmatch(r"[\w-]+", value) for value in (target, board_id)):
        return
    folder = manifest.parent
    project = board.get("project_dir")
    defaults = []
    if project == "firmware/esp-idf/app":
        defaults.append(root / "firmware/esp-idf/common/chips" / target / "sdkconfig.defaults")
    if isinstance(project, str) and not project.startswith("/") and ".." not in project.split("/"):
        defaults.append(root / project / "sdkconfig.defaults")
    defaults.append(folder / "sdkconfig.defaults")
    settings = {}
    for path in defaults:
        if path.is_file():
            for raw in path.read_text(encoding="utf-8").splitlines():
                line = raw.strip()
                if line.startswith("#") and not line.endswith(" is not set"):
                    continue
                match = CONFIG.fullmatch(line.removeprefix("# "))
                if match:
                    settings[match[1]] = match[2] or "n"
    docs = root / "docs/boards" / board_id
    for path in sorted([*folder.glob("README*.md"), *docs.rglob("*.md")]):
        if not path.is_file():
            continue
        for line, raw in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            chip = CHIP.match(raw)
            if chip and chip[1].lower().replace("-", "") != target.lower().replace("-", ""):
                yield path, line, f"{chip[1]} 与 board.json 的 target={target} 不符"
            for key, value, claim in config_claims(raw):
                if key in settings and settings[key] != value:
                    yield path, line, f"{claim} 与 sdkconfig.defaults 的 {key}={settings[key]} 不符"
