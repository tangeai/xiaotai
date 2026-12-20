#!/usr/bin/env python3
"""小钛 3.0 分层边界检查。

把 docs/architecture/ 与 skills/ 里写下的边界变成能跑、能拦错的检查：

  LAYOUT   六层目录与公共能力目录存在，每个目录有 README.md
  INC      3.0 新目录之间的 #include 只向下；不引用 2.x 目录
  VENDOR   原厂 SDK、TiRTC、LVGL 头文件只出现在允许的位置
  CORE-C   core/ 只收原生 C
  RTC      net/rtc/ 里的二进制库必须有官网来源说明和 SHA-256 清单
  BOARD    board.json 只写硬件事实
  PRODUCT  product.json 只写产品选择，产品标识和各字段均不得绑定板卡、芯片或厂商
  SKILL    skills/*/SKILL.md 结构齐全，并在 Skill 清单里登记负责层、输入、输出
  DOCS     公开的 3.0 文档里没有本机路径、内部链接和内部待办用语

只用 Python 3 标准库；Windows 与 Linux 都能直接运行。
2.x 存量目录（product/、platforms/）不参与拦截，用 --audit-legacy 只统计迁移待办。
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from firmware import board_registry, board_smoke  # noqa: E402
from firmware.product_registry import CHIP_VALUE_RE, load_interaction_registry, validate_product  # noqa: E402

LAYERS = {
    "app": "L1",
    "core": "L2",
    "net": "L3",
    "hal": "L4",
    "port": "L5",
    "firmware": "L6",
    "common": "公共能力",
}
LAYER_DIRS_WITH_README = ("app", "core", "net", "hal", "port", "common", "products")
EXTRA_DIRS = ("boards", "products", "skills")
LEGACY_DIRS = ("product", "platforms")

# 每个 3.0 目录可以 #include 的其他 3.0 目录（自身总是允许）。依赖只向下。
# L5 的公开头（port/include/）另算：除 port 自己以外，各层都可以用；
# 其中网络两件（http、mqtt）只给 L3。port 只依赖原厂，不反向依赖公共能力。
ALLOWED_DEPS = {
    "app": {"core", "common"},
    "core": {"net", "hal", "common"},
    "net": {"hal", "common"},
    "hal": {"common"},
    "port": {"firmware"},
    "common": set(),
    "firmware": set(LAYERS),
}
PORT_NET_ONLY = {"xiaotai/port/http.h", "xiaotai/port/mqtt.h"}
HEADER_TABLE = "tools/3_0_header_layers.json"

SOURCE_SUFFIXES = {".c", ".h", ".cc", ".cpp", ".cxx", ".hpp", ".hh", ".hxx", ".inc"}
CPP_SUFFIXES = {".cc", ".cpp", ".cxx", ".c++", ".hpp", ".hh", ".hxx", ".h++"}
CPP_STD_HEADERS = {
    "iostream", "string", "vector", "map", "memory", "functional", "thread",
    "mutex", "atomic", "algorithm", "unordered_map", "optional", "array",
}
BINARY_SUFFIXES = {".a", ".so", ".lib", ".dll", ".dylib", ".o", ".bin"}

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]')
VENDOR_RE = re.compile(
    r"^(esp_|esp32|freertos/|FreeRTOS\.h|driver/|soc/|rom/|sdkconfig\.h|nvs|"
    r"lwip/|mbedtls/|bk_|armino|os/|components/|hal/[a-z0-9_]+_(ll|hal|types)\.h)",
    re.IGNORECASE,
)
TIRTC_RE = re.compile(r"tirtc", re.IGNORECASE)  # 2.x 存量统计：名字里带 TiRTC 的都算
# TiRTC SDK 自己的头文件（tirtc/tiRTC.h、basedef.h 同目录引用的 tgtrp.h 等）；
# xiaotai/rtc_tirtc.h 这类不含 TiRTC 类型的契约头不算。
TIRTC_HEADER_RE = re.compile(r"(^|/)(tirtc/|tirtc[^/]*\.h$|tgtrp\.h$|ticloudstorage\.h$)", re.IGNORECASE)
TIRTC_DIR = "net/rtc/tirtc/"
LVGL_RE = re.compile(r"^(lvgl\.h|lvgl/|lv_)")

BOARD_PRODUCT_KEYS = {
    "applications", "home", "features", "required_features", "optional_features",
    "interaction", "arbitration", "plugins",
    "product", "products", "product_name", "marketing_name", "slogan",
    "greeting", "welcome_text", "wake_word",
}
BOARD_TOGGLE_RE = re.compile(r"^(enable|enabled|disable)_|_(enabled|disabled)$")
LEGACY_VARIANT_PRODUCT_KEYS = {"interaction_profile", "layout_profile"}

TIER_ORDER = {"T1": 1, "T2": 2, "T3": 3}

SKILL_OVERVIEW = "docs/skills/Skill清单与推荐指南总览.md"

PUBLIC_DOC_GLOBS = (
    "README.3.0.md",
    "docs/architecture/*.md",
    "docs/framework/*.md",
    "docs/skills/*.md",
    "docs/ROADMAP.draft.md",
    "skills/*/SKILL.md",
    ".github/CODEOWNERS",
    ".github/pull_request_template.md",
    ".github/ISSUE_TEMPLATE/*.yml",
    "app/README.md", "core/README.md", "net/README.md", "hal/README.md",
    "port/README.md", "common/README.md", "products/README.md",
)
DOC_FORBIDDEN = (
    ("Windows 本机路径", re.compile(r"\b[A-Za-z]:[\\/](Users|xiaotai|Program Files)", re.IGNORECASE)),
    ("WSL 或个人目录路径", re.compile(r"/mnt/[a-z]/|/home/[a-z0-9_]+/|/Users/[A-Za-z0-9_]+/")),
    ("内部协作链接", re.compile(r"feishu\.cn|larksuite\.com|applink\.feishu", re.IGNORECASE)),
    # 公开文档的方括号占位只用中性写法：[待排期]、[待维护方确认……]
    ("非规范占位", re.compile(r"\[待(?!排期\]|维护方确认)[^\]]*\]")),
    ("内部编排用语", re.compile(r"\bOrca\b|\bbot:|对话记忆|chat-scratch")),
    ("本机机器名", re.compile(r"\bTIC-[A-Z0-9]+\b|\bDESKTOP-[A-Z0-9]{5,}\b")),
)


@dataclass(frozen=True)
class Finding:
    rule: str
    layer: str
    path: str
    line: int
    message: str

    def render(self) -> str:
        where = f"{self.path}:{self.line}" if self.line else self.path
        return f"[{self.rule}] {self.layer} {where} {self.message}"


def rel(root: Path, path: Path) -> str:
    return path.relative_to(root).as_posix()


def read_text(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def layer_of(root: Path, path: Path) -> str | None:
    parts = path.relative_to(root).parts
    return parts[0] if parts and parts[0] in LAYERS else None


def source_files(root: Path, top: str):
    base = root / top
    if not base.is_dir():
        return
    for path in sorted(base.rglob("*")):
        if path.is_file() and path.suffix.lower() in SOURCE_SUFFIXES:
            yield path


def include_target_dir(header: str) -> str | None:
    """返回 #include 路径指向的仓库顶层目录（3.0 层或 2.x 目录），否则 None。"""
    parts = [p for p in header.replace("\\", "/").split("/") if p not in ("", ".")]
    while parts and parts[0] == "..":
        parts.pop(0)
    if len(parts) < 2:
        return None
    head = parts[0]
    if head == "hal" and not parts[1] == "include" and VENDOR_RE.match(header):
        return None  # ESP-IDF 自带的 hal/xxx_ll.h，不是本仓的 L4
    if head in LAYERS or head in LEGACY_DIRS:
        return head
    return None


@dataclass(frozen=True)
class HeaderOwner:
    layer: str
    public: bool  # 只对 port 有意义：是否在 port/include/ 下
    where: str


def header_index(root: Path) -> dict[str, HeaderOwner]:
    """xiaotai/... 头文件归哪层：先看登记表，再用仓库里的实际位置覆盖。"""
    index: dict[str, HeaderOwner] = {}
    table = root / HEADER_TABLE
    if table.is_file():
        for header, layer in json.loads(table.read_text(encoding="utf-8")).get("headers", {}).items():
            index[header] = HeaderOwner(layer, True, HEADER_TABLE)
    for top in LAYERS:
        base = root / top
        if not base.is_dir():
            continue
        for path in base.rglob("*.h"):
            parts = path.relative_to(root).parts
            for cut in ("include", "internal"):
                if cut in parts:
                    position = len(parts) - 1 - parts[::-1].index(cut)
                    key = "/".join(parts[position + 1:])
                    public = top != "port" or parts[1] == "include"
                    index[key] = HeaderOwner(top, public and cut == "include", rel(root, path))
                    break
    return index


def vendor_allowed(root: Path, path: Path) -> bool:
    """原厂头文件只允许在按芯片实现的子目录与 L6 出现。"""
    parts = path.relative_to(root).parts
    top = parts[0]
    if top == "firmware":
        return True
    if top in ("net", "port") and len(parts) >= 3 and parts[1] not in ("include", "rtc", "tests", "common"):
        return True  # net/<平台>/、port/<平台>/
    if top == "net" and len(parts) >= 4 and parts[1] == "rtc" and parts[2] == "tirtc":
        return True  # TiRTC 后端（按芯片的 ABI 核对要用 FreeRTOS 头）
    if top == "hal" and len(parts) >= 3 and parts[1] == "drivers":
        return True
    return False


def check_layout(root: Path) -> list[Finding]:
    found = []
    for name in tuple(LAYERS) + EXTRA_DIRS:
        if not (root / name).is_dir():
            found.append(Finding("LAYOUT", LAYERS.get(name, name), name, 0, "目录不存在"))
    for name in LAYER_DIRS_WITH_README:
        if (root / name).is_dir() and not (root / name / "README.md").is_file():
            found.append(Finding("LAYOUT", LAYERS.get(name, name), f"{name}/README.md", 0, "缺少本层说明"))
    return found


def resolve_relative(root: Path, path: Path, header: str) -> str:
    """"../x.h" 这类相对引用按引用者所在目录解析成仓库内路径，解析不到就原样返回。"""
    if not header.startswith(("./", "../")):
        return header
    target = (path.parent / header).resolve()
    try:
        return target.relative_to(root.resolve()).as_posix() if target.is_file() else header
    except ValueError:
        return header


def check_include(top: str, header: str, index: dict[str, HeaderOwner]) -> str | None:
    """返回违规说明；合规或与分层无关时返回 None。"""
    target = include_target_dir(header)
    public = "port/include/" in header.replace("\\", "/")
    owner = None
    if target is None and header.startswith("xiaotai/"):
        owner = index.get(header)
        if owner is None:
            return f"{header} 没有登记归层：先迁入对应层，或登记到 {HEADER_TABLE}"
        target, public = owner.layer, owner.public
    if target is None or target == top:
        return None
    if target in LEGACY_DIRS:
        return f"引用了 2.x 目录 {target}/：先把被依赖的部分迁入 3.0 对应层"
    if target == "port" and top != "firmware":
        if not public:
            return f"{header} 是 L5 的内部实现，只能用 port/include/ 的公开头"
        if header in PORT_NET_ONLY and top != "net":
            return f"{header} 是网络协议接口，只有 L3 能用"
        return None
    if target not in ALLOWED_DEPS[top]:
        where = f"（{owner.where}）" if owner else f"（{target}/）"
        return f"{LAYERS[top]} 不能引用 {LAYERS[target]} 的 {header}{where}：依赖只向下"
    return None


def check_sources(root: Path) -> list[Finding]:
    found = []
    index = header_index(root)
    for top, layer in LAYERS.items():
        if top == "firmware":
            continue  # L6 是原厂工程，可以引用任何东西
        for path in source_files(root, top):
            name = rel(root, path)
            if top == "core" and path.suffix.lower() in CPP_SUFFIXES:
                found.append(Finding("CORE-C", layer, name, 0, "核心业务层只收原生 C，不收 C++ 文件"))
            for lineno, line in enumerate(read_text(path).splitlines(), 1):
                match = INCLUDE_RE.match(line)
                if not match:
                    continue
                header = resolve_relative(root, path, match.group(1))
                target = include_target_dir(header)
                problem = check_include(top, header, index)
                if problem:
                    found.append(Finding("INC", layer, name, lineno, problem))
                if top == "core" and header in CPP_STD_HEADERS:
                    found.append(Finding("CORE-C", layer, name, lineno, f"引用了 C++ 标准库 <{header}>"))
                if TIRTC_HEADER_RE.search(header) and not rel(root, path).startswith(TIRTC_DIR):
                    found.append(Finding("VENDOR", layer, name, lineno,
                                         f"TiRTC 头文件只能出现在 {TIRTC_DIR}"))
                elif VENDOR_RE.match(header) and target is None and not vendor_allowed(root, path):
                    found.append(Finding("VENDOR", layer, name, lineno,
                                         f"公开层引用了原厂头文件 {header}：放到按芯片实现的子目录"))
                if top in ("core", "net", "hal", "port", "common") and LVGL_RE.match(header):
                    found.append(Finding("VENDOR", layer, name, lineno, "界面库只属于 L1 应用层"))
    return found


def parse_sha256sums(path: Path) -> dict[str, str]:
    sums = {}
    for line in read_text(path).splitlines():
        match = re.match(r"^([0-9a-fA-F]{64})\s+\*?(.+?)\s*$", line)
        if match:
            sums[match.group(2).replace("\\", "/")] = match.group(1).lower()
    return sums


def check_rtc_package(root: Path, base: Path, rule: str, layer: str) -> list[Finding]:
    found = []
    if not base.is_dir():
        return found
    for path in sorted(base.rglob("*")):
        if not path.is_file() or path.suffix.lower() not in BINARY_SUFFIXES:
            continue
        name = rel(root, path)
        sums_entry = None
        source_note = None
        directory = path.parent
        while True:
            for candidate in ("SHA256SUMS.txt", "SHA256SUMS"):
                sums_file = directory / candidate
                if sums_entry is None and sums_file.is_file():
                    sums = parse_sha256sums(sums_file)
                    key = path.relative_to(directory).as_posix()
                    if key in sums:
                        sums_entry = (sums_file, sums[key])
            for candidate in ("SOURCE.md", "VERSION.md", "sources.json"):
                note = directory / candidate
                if source_note is None and note.is_file() and re.search(r"https://", read_text(note)):
                    source_note = note
            if directory == base:
                break
            directory = directory.parent
        if source_note is None:
            found.append(Finding(rule, layer, name, 0, "二进制库缺官网来源说明（SOURCE.md、VERSION.md 或 sources.json，含 https 下载地址）"))
        if sums_entry is None:
            found.append(Finding(rule, layer, name, 0, "二进制库没有登记在 SHA256SUMS.txt 里"))
        else:
            actual = hashlib.sha256(path.read_bytes()).hexdigest()
            if actual != sums_entry[1]:
                found.append(Finding(rule, layer, name, 0,
                                     f"SHA-256 与 {rel(root, sums_entry[0])} 登记的不一致"))
    return found


def walk_keys(value, trail=""):
    if isinstance(value, dict):
        for key, item in value.items():
            path = f"{trail}.{key}" if trail else key
            yield path, key, item
            yield from walk_keys(item, path)
    elif isinstance(value, list):
        for index, item in enumerate(value):
            path = f"{trail}[{index}]"
            yield path, None, item  # 列表元素没有键名，只检查值
            yield from walk_keys(item, path)


def load_json(root: Path, path: Path, rule: str, layer: str, found: list[Finding]):
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        found.append(Finding(rule, layer, rel(root, path), 0, f"不是合法 JSON：{exc}"))
        return None


def load_board_manifests(root: Path, found: list[Finding]) -> dict[str, dict]:
    boards = {}
    for path in sorted((root / "boards").glob("*/*/board.json")):
        data = load_json(root, path, "BOARD", "L4", found)
        if not isinstance(data, dict):
            continue
        name = rel(root, path)
        version = data.get("schema_version")
        if "wiring" in data or data.get("project_dir") == board_registry.GENERIC_APP:
            try:
                board_registry.validate_manifest(root, path, data, {}, {})
                if path.with_name("board.c").exists():
                    raise ValueError("wiring replaces board.c; only explicit board_hooks.c is allowed")
                if path.with_name("board_hooks.c").exists() and not data["wiring"].get("hooks"):
                    raise ValueError("board_hooks.c requires wiring.hooks")
            except ValueError as exc:
                found.append(Finding("BOARD", "L4", name, 0, str(exc)))
        for trail, key, _ in walk_keys(data):
            top_level = "." not in trail and "[" not in trail
            if key in LEGACY_VARIANT_PRODUCT_KEYS:
                if not (isinstance(version, int) and version <= 1 and trail.startswith("variants[")):
                    found.append(Finding("BOARD", "L4", name, 0,
                                         f"{trail} 是产品选择，3.0 清单要写进 product.json"))
            elif key in BOARD_PRODUCT_KEYS and (top_level or not trail.startswith("variants[")):
                found.append(Finding("BOARD", "L4", name, 0,
                                     f"{trail} 是产品字段，board.json 只写硬件事实"))
            elif key and BOARD_TOGGLE_RE.search(key):
                found.append(Finding("BOARD", "L4", name, 0,
                                     f"{trail} 像业务功能开关，应写进 product.json"))
        tier = data.get("tier")
        if tier is not None and tier not in TIER_ORDER:
            found.append(Finding("BOARD", "L4", name, 0, f"tier 只能是 T1、T2、T3，实际是 {tier!r}"))
        if isinstance(data.get("id"), str):
            if data["id"] in boards:
                found.append(Finding("BOARD", "L4", name, 0, f"板卡 ID {data['id']} 重复"))
            boards[data["id"]] = data
    return boards


def check_products(root: Path, boards: dict[str, dict], found: list[Finding]) -> None:
    registry = load_interaction_registry(root)
    names = {value.lower() for board in boards.values() for field in ("id", "vendor", "model", "target")
             if isinstance(value := board.get(field), str) and value}
    hardware = re.compile(r"(?<![a-z0-9])(?:" + "|".join(map(re.escape, sorted(names))) + r")(?![a-z0-9])",
                          re.IGNORECASE) if names else None
    for path in sorted((root / "products").rglob("*.json")):
        name = rel(root, path)
        if path.name != "product.json" or path.parent.parent != root / "products":
            found.append(Finding("PRODUCT", "L1", name, 0, "产品清单必须位于 products/<id>/product.json"))
            continue
        prior = len(found)
        data = load_json(root, path, "PRODUCT", "L1", found)
        if len(found) != prior:
            continue
        if CHIP_VALUE_RE.search(path.parent.name):
            found.append(Finding("PRODUCT", "L1", name, 0, "P2 产品目录不能含硬件名"))
        for trail, key, value in walk_keys(data):
            if hardware and any(isinstance(text, str) and hardware.search(text) for text in (key, value)):
                found.append(Finding("PRODUCT", "L1", name, 0, f"P2 {trail} 含已登记的板卡、厂商或芯片名"))
        for message in validate_product(data, path.parent.name, registry):
            found.append(Finding("PRODUCT", "L1", name, 0, message))


def frontmatter(text: str) -> dict[str, str]:
    if not text.startswith("---"):
        return {}
    end = text.find("\n---", 3)
    if end < 0:
        return {}
    fields = {}
    for line in text[3:end].splitlines():
        if ":" in line:
            key, value = line.split(":", 1)
            fields[key.strip()] = value.strip()
    return fields


def skill_overview_rows(root: Path) -> dict[str, list[str]]:
    path = root / SKILL_OVERVIEW
    if not path.is_file():
        return {}
    lines = read_text(path).splitlines()
    header = None
    rows = {}
    for line in lines:
        if not line.startswith("|"):
            header = None if not line.strip() else header
            continue
        cells = [cell.strip() for cell in line.strip().strip("|").split("|")]
        if header is None:
            header = cells
            continue
        match = re.search(r"skills/([^/]+)/SKILL\.md", line)
        if match and "负责层级" in header:
            rows[match.group(1)] = [dict(zip(header, cells)).get(col, "") for col in ("负责层级", "输入", "输出")]
    return rows


def check_skills(root: Path) -> list[Finding]:
    found = []
    rows = skill_overview_rows(root)
    if not rows:
        found.append(Finding("SKILL", "规则", SKILL_OVERVIEW, 0, "Skill 清单缺失或没有“负责层级”表"))
    skills_dir = root / "skills"
    names = set()
    for skill_dir in sorted(p for p in skills_dir.iterdir() if p.is_dir()) if skills_dir.is_dir() else ():
        names.add(skill_dir.name)
        path = skill_dir / "SKILL.md"
        name = rel(root, path)
        if not path.is_file():
            found.append(Finding("SKILL", "规则", name, 0, "缺少 SKILL.md"))
            continue
        text = read_text(path)
        meta = frontmatter(text)
        if meta.get("name") != skill_dir.name:
            found.append(Finding("SKILL", "规则", name, 1, f"frontmatter 的 name 应为 {skill_dir.name}"))
        if not meta.get("description"):
            found.append(Finding("SKILL", "规则", name, 1, "frontmatter 缺少 description"))
        if "推荐指南" not in text:
            found.append(Finding("SKILL", "规则", name, 0, "缺少推荐指南声明（不按指南打回、可提 PR 改规则）"))
        if not re.search(r"^## 输出", text, re.MULTILINE):
            found.append(Finding("SKILL", "规则", name, 0, "缺少“## 输出”一节"))
        if not re.search(r"通过\s*/\s*打回\s*/\s*待验证", text):
            found.append(Finding("SKILL", "规则", name, 0, "缺少三种结论（通过 / 打回 / 待验证）"))
        row = rows.get(skill_dir.name)
        if rows and row is None:
            found.append(Finding("SKILL", "规则", name, 0, f"没有登记在 {SKILL_OVERVIEW}"))
        elif row and not all(row):
            found.append(Finding("SKILL", "规则", SKILL_OVERVIEW, 0,
                                 f"{skill_dir.name} 的负责层级、输入、输出有空项"))
    for listed in sorted(set(rows) - names):
        found.append(Finding("SKILL", "规则", SKILL_OVERVIEW, 0, f"登记了不存在的 Skill {listed}"))
    return found


def check_docs(root: Path) -> list[Finding]:
    found = []
    seen = set()
    for pattern in PUBLIC_DOC_GLOBS:
        for path in sorted(root.glob(pattern)):
            if path in seen or not path.is_file():
                continue
            seen.add(path)
            for lineno, line in enumerate(read_text(path).splitlines(), 1):
                for label, regex in DOC_FORBIDDEN:
                    if regex.search(line):
                        found.append(Finding("DOCS", "规则", rel(root, path), lineno, f"含{label}"))
    return found


def run_checks(root: Path) -> list[Finding]:
    found = check_layout(root)
    found += check_sources(root)
    found += check_rtc_package(root, root / "net" / "rtc", "RTC", "L3")
    boards = load_board_manifests(root, found)
    check_products(root, boards, found)
    found += check_skills(root)
    found += check_docs(root)
    return found


def audit_legacy(root: Path) -> list[str]:
    """统计 2.x 存量迁移待办；只报告，不让检查失败。"""
    lines = []
    product = root / "product"
    sources = list(source_files(root, "product")) if product.is_dir() else []
    cpp = [p for p in sources if p.suffix.lower() in CPP_SUFFIXES]
    vendor, platform_ifdefs = [], 0
    ifdef_re = re.compile(r"^\s*#\s*(if|ifdef|ifndef|elif)\b.*(ESP_PLATFORM|CONFIG_|__XTENSA__|BEKEN|ARMINO|BK7258|ESP32)")
    for path in sources:
        for lineno, line in enumerate(read_text(path).splitlines(), 1):
            match = INCLUDE_RE.match(line)
            if match and (VENDOR_RE.match(match.group(1)) or TIRTC_RE.search(match.group(1))):
                vendor.append(f"{rel(root, path)}:{lineno} {match.group(1)}")
            if ifdef_re.search(line):
                platform_ifdefs += 1
    lines.append(f"product/ C 与头文件 {len(sources)} 个，C++ 文件 {len(cpp)} 个")
    lines.append(f"product/ 引用原厂或 TiRTC 头文件 {len(vendor)} 处" + ("：" if vendor else ""))
    lines += [f"  {item}" for item in vendor]
    lines.append(f"product/ 按平台条件编译 {platform_ifdefs} 行（迁入 core/ 前要改成按能力或移到 port/）")
    upward = []
    for path in source_files(root, "platforms"):
        if "/common/" not in path.as_posix():
            continue
        for lineno, line in enumerate(read_text(path).splitlines(), 1):
            match = INCLUDE_RE.match(line)
            if match and match.group(1).startswith("xiaotai_"):
                upward.append(f"{rel(root, path)}:{lineno} {match.group(1)}")
    lines.append(f"platforms/common/ 反向引用 product/ 头文件 {len(upward)} 处" + ("：" if upward else ""))
    lines += [f"  {item}" for item in upward]
    legacy_variant = []
    for path in sorted((root / "boards").glob("*/*/board.json")):
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
        except ValueError:
            continue
        keys = sorted({key for _, key, _ in walk_keys(data.get("variants", [])) if key in LEGACY_VARIANT_PRODUCT_KEYS})
        if keys:
            legacy_variant.append(f"{rel(root, path)}（{'、'.join(keys)}）")
    lines.append(f"board.json 里待迁到 product.json 的交互与布局选项 {len(legacy_variant)} 份" + ("：" if legacy_variant else ""))
    lines += [f"  {item}" for item in legacy_variant]
    rtc = []
    for base in sorted(root.glob("platforms/*/third_party/tirtc")):
        rtc += check_rtc_package(root, base, "RTC", "L3")
    lines.append(f"platforms/*/third_party/tirtc 按 net/rtc 规则缺来源或哈希 {len(rtc)} 项" + ("：" if rtc else ""))
    lines += [f"  {item.path} {item.message}" for item in rtc]
    return lines


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="小钛 3.0 分层边界检查")
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1],
                        help="仓库根目录（默认是本脚本所在仓库）")
    parser.add_argument("--audit-legacy", action="store_true",
                        help="另外统计 2.x 存量目录的迁移待办，只报告、不影响结果")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    findings = run_checks(root)
    if root == Path(__file__).resolve().parents[1] and not findings:
        try:
            board_smoke.smoke(root)
        except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
            findings.append(Finding("BOARD", "L4", "boards", 0, f"声明式新板编译失败: {exc}"))
    for finding in findings:
        print(finding.render())
    if args.audit_legacy:
        print("== 2.x 存量迁移待办（只统计）")
        for line in audit_legacy(root):
            print(line)
    if findings:
        print(f"3.0 边界检查未通过：{len(findings)} 项")
        return 1
    print("3.0 边界检查通过")
    return 0


if __name__ == "__main__":
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main())
