#!/usr/bin/env python3
"""小钛 3.0 分层边界检查（PRD v2.1 七层与模块依赖矩阵）。

依据 docs/framework/architecture/prd-framework-architecture.md（PRD v2.1 §1.4、§6）：

  POLICY     分层许可只能从受信基线删除
  HEADER     公开头登记与实际目录一致
  PRIVATE    禁止新增跨模块私有头依赖
  PREFIX     公共头禁止新增其他层前缀函数
  WEAK       禁止新增弱符号
  LAYOUT     七层对应目录与公共基础目录存在，每个目录有 README.md
  CR-01      模块依赖矩阵（头文件判层、相对路径解析、取消 firmware/ 整体豁免、混合头裁定）
  CR-02      组装根、①②③ 源码与 product.json 严禁出现芯片名、器件型号、RTOS 名或原厂 API
  CR-03      ④a 之外严禁引用 port/http、port/mqtt、云端 REST 路径、MQTT Topic 与裸透传符号
  CR-04      全仓仅 net/rtc/tirtc/ 可引用 TiRTC 头与 TiRtc* 符号；预编译包须为官网来源且哈希一致
  CR-05      ⑥ hal/drivers/ 任意子目录严禁原厂 SDK/RTOS 头；boards/ 严禁手写整板 board.c
  CR-06      ① 严禁直接操作外设、网络、文件（fopen/socket/xiaotai_hal_*/xiaotai_net_*）
  FR-HAL-03  ⑤ hal/include/ 与 ⑦ port/include/ 公开头严禁泄露原厂 SDK 类型名
  UNASSIGNED 未登记模块不得新增生产源码
  UI-EXTERN  ②③④ 不得通过 extern 引用界面实现
  POSIX      可移植代码与宿主测试禁止新增 Linux 专用 API
  HAL-CMAKE  HAL 源文件注册与条件私有依赖一致性
  CORE-C     ② core/ 只收原生 C
  RTC        net/rtc/ 二进制库来源与 SHA-256 清单核验
  BOARD      board.json 只写硬件事实
  PRODUCT    product.json 只写产品选择
  M-PROD-1   共享底座不得新增单产品分支和品牌常量
  M-PROD-2   产品与特性宏必须有生产消费者
  SKILL      skills/*/SKILL.md 结构齐全，并在 Skill 清单登记负责层、输入、输出
  DOCS       公开 3.0 文档不含本机路径、内部链接与非规范占位
  LEDGER     存量例外台账（tools/3_0_boundary_exceptions.json）受信基线与只减不增校验

已知挂起缺口（规则待裁定，本检查器暂不判）：
  - Lua 运行时越权（由主机 Lua 沙箱测试覆盖，静态文本无法验证运行时能力）
  - framework.h 内 ③ 仲裁误用与公共只读查询（framework.h 维持归公共基础，待拆出独立头）
  - 模块 tests/ 目录内主机替身与测试代码的扫描范围待裁定
  - ⑤ hal.h 中以 void* 承载原厂句柄（非显式原厂类型名）的判据待裁定

只用 Python 3 标准库；Windows 与 Linux 都能直接运行。
2.x 存量目录（product/、platforms/）不参与拦截，用 --audit-legacy 只统计迁移待办。
"""

from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from dataclasses import dataclass
import hashlib
import json
import os
import posixpath
from pathlib import Path
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_3_0_static_gates as static_gates  # noqa: E402
from check_3_0_static_gates import classify_repo_path, is_module_test_file  # noqa: E402
from firmware import board_registry, board_smoke  # noqa: E402
from firmware.product_registry import CHIP_VALUE_RE, load_interaction_registry, validate_product  # noqa: E402

REPO_ROOT = Path(__file__).resolve().parents[1]

# 3.0 顶层目录与七层对应显示标签（①②③④a④b⑤⑥⑦ + 公共基础）
LAYERS = {
    "app": "① 界面与交互",
    "assembly": "组装根",
    "core": "② 业务",
    "net": "④a 云服务与传输",
    "hal": "⑤ 外设抽象",
    "port": "⑦ 芯片接口",
    "firmware": "⑦ 启动装配",
    "common": "公共基础",
}
MODULE_LABELS = {
    "assembly": "组装根",
    "contract": "界面契约",
    "app": "① 界面与交互",
    "core": "② 业务",
    "arb": "③ 资源仲裁",
    "net": "④a 云服务与传输",
    "net_api": "④a 云服务接口",
    "net_rtc": "④a 音视频传输",
    "tirtc": "④a TiRTC薄适配",
    "media": "④b 独立媒体管线",
    "media_plugin": "④b 图像分析插件",
    "hal": "⑤ 外设抽象",
    "drivers": "⑥ 跨芯片外设驱动",
    "port_public": "⑦ 公开芯片接口",
    "port": "⑦ 芯片移植实现",
    "firmware": "⑦ 启动装配",
    "boards": "⑤ 板级",
    "common": "公共基础",
}
LAYER_DIRS_WITH_README = ("app", "core", "net", "hal", "port", "common", "products")
EXTRA_DIRS = ("boards", "products", "skills")
LEGACY_DIRS = ("product", "platforms")

# R2：按 PRD §1.4 依赖矩阵做白名单判定（自身模块隐式允许；未列出即禁止）。
# 说明：
# - ②(core) 仅允许使用 ④a 云服务接口（net/api/ 下公开头，如 cloud_service.h），
#   禁止引用 ④a 底层头（net.h、presence.h、discovery.h、signal_scan.h、net/rtc/ 等）。
# - 混合头按头按层裁定：xiaotai/media.h（属 ④b）允许 ② 使用、禁止 ④a 使用；
#   xiaotai/api.h（属 net/api/）按头级裁定禁止 ② 使用。
NET_MODULES = frozenset({"net", "net_api", "net_rtc", "tirtc"})
ALLOWED_MODULE_DEPS: dict[str, set[str]] = {
    "assembly": {"common", "contract", "port_public", "app", "core", "arb", "net", "net_api", "media", "hal"},
    "contract": {"common", "port_public"},
    "app": {"contract", "common", "port_public"},
    "arb": {"common", "port_public"},
    "core": {"arb", "media", "net_api", "common", "port_public"},  # 仅允许 net/api/ 云服务接口（排除头级禁用的 xiaotai/api.h）
    "media": {"hal", "common", "port_public"},
    "media_plugin": {"media", "port_public"},  # 仅分析契约与内存分配，见 check_include
    "net": {"net_api", "net_rtc", "tirtc", "common", "port_public"},
    "net_api": {"net", "net_rtc", "tirtc", "common", "port_public"},
    "net_rtc": {"net", "net_api", "tirtc", "common", "port_public"},
    "tirtc": {"net", "net_api", "net_rtc", "common", "port_public"},
    "hal": {"drivers", "common", "port_public"},
    "drivers": {"port_public"},  # ⑥ 仅依赖 ⑦ 总线/系统/延时契约，禁止 common、hal
    "port_public": {"port_public"},
    "port": {"port_public"},
    "common": {"port_public"},
    "boards": {"hal", "drivers", "port_public"},
    "firmware": {"port_public"},  # 启动装配按路径模式额外许可，不整体豁免
}
AEC_HEADERS = frozenset({"xiaotai/hal_audio_aec.h", "hal/include/xiaotai/hal_audio_aec.h"})
VIDEO_DECODER_HEADERS = frozenset({"xiaotai/hal_video_decoder.h", "hal/include/xiaotai/hal_video_decoder.h"})
TENSOR_HEADERS = frozenset({"xiaotai/hal_tensor.h", "hal/include/xiaotai/hal_tensor.h"})
FORBIDDEN_CALLER_HEADERS: dict[str, frozenset[str]] = {
    "boards": AEC_HEADERS | VIDEO_DECODER_HEADERS | TENSOR_HEADERS,  # 板级装配不参与媒体处理或张量推理。
    "core": frozenset({
        "xiaotai/api.h", "net/api/include/xiaotai/api.h",
        "xiaotai/cloud_media_bridge.h", "net/api/include/xiaotai/cloud_media_bridge.h",
    }),
}

PORT_NET_ONLY = frozenset({"xiaotai/port/http.h", "xiaotai/port/mqtt.h"})
# ⑥ 驱动严禁引用的 ⑦ 公开头（kv/http/mqtt/console 非总线/系统/延时/日志契约）
DRIVER_FORBIDDEN_PORT_HEADERS = frozenset({
    "xiaotai/port/log.h",  # 只有政策的 header_dependency 可以授予日志入口。
    "xiaotai/port/kv.h",
    "xiaotai/port/http.h",
    "xiaotai/port/mqtt.h",
    "xiaotai/port/console.h",
})

# R4：启动装配路径模式与横幅
GENERATED_BOARD_BANNER = "/* Generated by tools/generate_3_0_config.py. Edit board.json, not this file. */"
GENERATED_BOARD_RE = re.compile(r"^firmware/.+/generated/xiaotai_board_gen\.c$")
MAIN_ENTRY_RE = re.compile(r"^firmware/(?:.+/main/main|(?P<linux_app>linux/app/main))\.c\Z")
BOOT_ENTRY_HEADERS = ("xiaotai/esp_app.h", "xiaotai/app_start.h")

HEADER_TABLE = "tools/3_0_header_layers.json"
EXCEPTION_LEDGER = "tools/3_0_boundary_exceptions.json"
LEDGER_BASELINE_REF = "origin/3.0"
# 首次引入台账 PR 的一次性受控基线指纹：仅当 origin/3.0 历史上从未存在过台账文件时，
# 才允许与本指纹完全一致的初始台账建立基线；合入 3.0 后本指纹不再启用，即使未来台账退役删除也不可复用。
BOOTSTRAP_LEDGER_SHA256 = "12b878f278029d652b07ca08abbc7185b5e130e0e924d87747bb944516fea6ed"

VALID_LEDGER_RULES = frozenset({"CR-01", "CR-02", "CR-03", "CR-04", "CR-05", "CR-06", "FR-HAL-03"})

COMMON_PORT_SERVICES = {"xiaotai/port/kv.h", "xiaotai/port/console.h", "xiaotai/port/sleep.h"}
POLICY_FILE = "tools/3_0_policy.json"
PRODUCT_LEDGER = "tools/3_0_product_policy.json"
PRODUCT_BOOTSTRAP_SHA256 = "de2ee1f4fc993353cb0dc79219d580a76d9b81db4a6957bc8ffb794b9db89dc0"
PORT_BASE = frozenset(
    f"xiaotai/{stem}.h" for stem in (
        "port/mem", "port/os", "port/err", "port/log", "port/atomic", "port/clock", "port/sys",
        "config", "needs", "codec",
    )
)


def changed_grant_fields(item, base, *, file_entry=False):
    """Only ownership and (separately checked) file counts may change."""
    fields = set(item) | set(base)
    fields.discard("issue")
    if file_entry:
        fields.discard("count")
    # JSON comparison keeps booleans, integers and floats distinct even in nested scopes.
    return sorted(k for k in fields if k not in item or k not in base or
                  json.dumps(item[k], sort_keys=True) != json.dumps(base[k], sort_keys=True))


def load_policy(root, baseline_ref, found):
    """Only existing grants can survive, possibly with a new owner issue."""
    try:
        current = json.loads(read_text(root / POLICY_FILE))
        old = _git_run(root, "show", f"{baseline_ref}:{POLICY_FILE}")
        if old.returncode:
            raise ValueError(f"无法读取受信基线 {baseline_ref}")
        trusted = json.loads(old.stdout)
        if not isinstance(current, list) or not isinstance(trusted, list):
            raise ValueError("政策必须是数组")
        remaining = {item["id"]: item for item in trusted}
        grants = defaultdict(list)
        for item in current:
            key = item["id"]
            base = remaining.pop(key, None)
            issue = item.get("issue")
            if type(issue) is not int or issue <= 0 or issue == 169:
                raise ValueError(f"许可 {key} 的迁移 issue 必须为正整数且非 169")
            if base is None or changed_grant_fields(item, base):
                raise ValueError(f"许可 {key} 新增、重复或已变更，只允许删除或转挂 issue")
            grants[item["category"]].append(item)
        return grants
    except (OSError, ValueError, TypeError, KeyError) as exc:
        found.append(Finding("POLICY", "规则", POLICY_FILE, 0, str(exc)))
        return {}


def policy_scopes(policy, category):
    return (item["scope"] for item in policy.get(category, ()))


HEADER_SUFFIXES = {".h", ".hpp", ".hh", ".hxx", ".h++"}
SOURCE_SUFFIXES = HEADER_SUFFIXES | {".c", ".cc", ".cpp", ".cxx", ".inc", ".c++"}
CPP_SUFFIXES = {".cc", ".cpp", ".cxx", ".c++", ".hpp", ".hh", ".hxx", ".h++"}
CPP_STD_HEADERS = {
    "iostream", "string", "vector", "map", "memory", "functional", "thread",
    "mutex", "atomic", "algorithm", "unordered_map", "optional", "array",
}
BINARY_SUFFIXES = {".a", ".so", ".lib", ".dll", ".dylib", ".o", ".bin"}

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]')
VENDOR_RE = re.compile(
    r"^(esp_|esp32|freertos/|FreeRTOS\.h|driver/|soc/|rom/|sdkconfig\.h|nvs|"
    r"lwip/|mbedtls/|bk_|armino|os/|components/|eh_host_|es8311_codec\.h|es7210_adc\.h|"
    r"linux/videodev2\.h|tinyusb|hal/[a-z0-9_]+_(ll|hal|types)\.h)",
    re.IGNORECASE,
)
TIRTC_RE = re.compile(r"tirtc", re.IGNORECASE)  # 2.x 存量统计：名字里带 TiRTC 的都算
# TiRTC SDK 自己的头文件（tirtc/tiRTC.h、basedef.h 同目录引用的 tgtrp.h 等）；
# xiaotai/rtc_tirtc.h 这类不含 TiRTC 类型的契约头不算。
TIRTC_HEADER_RE = re.compile(r"(^|/)(tirtc/|tirtc[^/]*\.h$|tgtrp\.h$|ticloudstorage\.h$)", re.IGNORECASE)
TIRTC_SYMBOL_RE = re.compile(r"\b(TiRtc[A-Za-z0-9_]*)\b")
TIRTC_DIR = "net/rtc/tirtc/"
LVGL_RE = re.compile(r"^(lvgl\.h|lvgl/|lv_)")

# CR-02：①②③ 源码与 product.json 严禁芯片名、器件型号、RTOS 名、原厂 API
CR02_SOURCE_RE = re.compile(
    r"(?<![A-Za-z0-9_])("
    r"esp32[a-z0-9]*|bk7\d{3}[a-z]?|sf32[a-z0-9]*|rv11\d\d|"
    r"freertos|armino|esp[_-]idf|"
    r"es8311|es7210|st7789|st7796|st7701|co5300|ssd1306|ili9\d{3}[a-z]?|gc9d01|"
    r"pca9557|axp2101|aw88298|inmp441|max98357a|ft6336|ft5x06|gt911|cst816|cst92[a-z0-9]+|"
    r"gc0308|gc2145|ov5640|ov5647|"
    r"heap_caps_[a-z0-9_]+|esp_heap_caps[a-z0-9_]*|xTaskCreate[a-z0-9_]*|vTaskDelay[a-z0-9_]*"
    r")(?![A-Za-z0-9_])",
    re.IGNORECASE,
)
CR02_PRODUCT_EXTRA_RE = re.compile(
    r"(?<![a-z0-9])(?:pca9557|axp2101|inmp441|max98357a|st7796|st7701|co5300|ssd1306|"
    r"ft6336|ft5x06|gt911|cst816|cst92\d+|gc9d01|freertos|armino|esp_heap_caps|heap_caps|"
    r"esp_lcd|sf32[a-z0-9]*)(?![a-z0-9])",
    re.IGNORECASE,
)

# CR-03：④a 之外严禁云端 REST 路径、MQTT Topic 字面量与裸透传/底层传输符号
CR03_PATH_RE = re.compile(r'"(/v\d+/[A-Za-z0-9_/%.-]+)"')
CR03_TOPIC_RE = re.compile(
    r'"(device/[^"\s]+/(?:up|cmd|notify|ack|status|event|presence|call|msg|reply|resp|down)[^"]*)"'
)
CR03_PASSTHROUGH_SYM_RE = re.compile(r"\b(xiaotai_api_session)\b")
CR03_TRANSPORT_SYM_RE = re.compile(r"\b(xiaotai_http_perform|xiaotai_mqtt_publish)\b")

# CR-06：①（以及 firmware 中非生成界面胶水）严禁直接操作文件、网络或 HAL/NET 接口
CR06_FS_NET_SYM_RE = re.compile(r"\b(fopen|freopen|socket)\s*\(")
CR06_DIRECT_API_RE = re.compile(r"\b(xiaotai_hal_[a-z0-9_]+|xiaotai_net_[a-z0-9_]+)\s*\(")

# FR-HAL-03：⑤ hal/include/ 与 ⑦ port/include/ 公开头严禁泄露原厂 SDK 类型名
HAL_PORT_VENDOR_TYPE_RE = re.compile(
    r"\b("
    r"esp_[a-z0-9_]+_t|TaskHandle_t|SemaphoreHandle_t|QueueHandle_t|TimerHandle_t|"
    r"EventGroupHandle_t|BaseType_t|UBaseType_t|TickType_t|StaticTask_t|StaticSemaphore_t|"
    r"gpio_num_t|i2c_port_t|spi_host_device_t|i2s_chan_handle_t|bk_err_t|"
    r"beken_thread_t|beken_semaphore_t|beken_mutex_t|beken_queue_t|camera_fb_t|httpd_handle_t"
    r")\b"
)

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
    "README.md", "README.en.md",
    "ARCHITECTURE.md", "ARCHITECTURE.en.md",
    "CONTRIBUTING.md", "CONTRIBUTING.en.md",
    "AGENTS.md",
    "docs/README*.md",
    "docs/collaboration.md",
    "docs/licensing*.md",
    "docs/architecture/*.md",
    "docs/framework/**/*.md",
    "docs/skills/*.md",
    "docs/ROADMAP.draft.md",
    "skills/*/SKILL.md",
    ".github/CODEOWNERS",
    ".github/pull_request_template.md",
    ".github/release_notes_template.md",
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
    target: str = ""

    def render(self) -> str:
        where = f"{self.path}:{self.line}" if self.line else self.path
        return f"[{self.rule}] {self.layer} {where} {self.message}"


def rel(root: Path, path: Path) -> str:
    return path.relative_to(root).as_posix()


def read_text(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def strip_c_comments(text: str) -> list[tuple[int, str]]:
    """逐行剥离 C/C++ 注释，保留行号和字符串字面量。"""
    out: list[tuple[int, str]] = []
    in_block = False
    # C 翻译阶段先拼接反斜杠续行，注释和预处理指令以逻辑行为单位。
    physical = iter(enumerate(text.splitlines(), 1))
    for lineno, line in physical:
        while line.endswith("\\"):
            following = next(physical, None)
            if following is None:
                break
            line = line[:-1] + following[1]
        buf: list[str] = []
        i = 0
        n = len(line)
        in_str = False
        str_ch = ""
        while i < n:
            if in_block:
                end = line.find("*/", i)
                if end == -1:
                    break
                in_block = False
                i = end + 2
                continue
            ch = line[i]
            if in_str:
                buf.append(ch)
                if ch == "\\" and i + 1 < n:
                    buf.append(line[i + 1])
                    i += 2
                    continue
                if ch == str_ch:
                    in_str = False
                i += 1
                continue
            if ch in ('"', "'"):
                in_str = True
                str_ch = ch
                buf.append(ch)
                i += 1
            elif ch == "<" and buf and re.fullmatch(r"\s*#\s*include\s*", "".join(buf)):
                # 尖括号中的 // 是头文件路径的一部分。继续处理 > 之后的注释。
                end = line.find(">", i + 1)
                if end == -1:
                    buf.append(ch)
                    i += 1
                else:
                    buf.append(line[i:end + 1])
                    i = end + 1
            elif line.startswith("//", i):
                break
            elif line.startswith("/*", i):
                buf.append(" ")
                in_block = True
                i += 2
            else:
                buf.append(ch)
                i += 1
        out.append((lineno, "".join(buf)))
    return out


def source_files(root: Path, top: str):
    base = root / top
    if not base.is_dir():
        return
    for path in sorted(base.rglob("*")):
        if path.is_file() and path.suffix.lower() in SOURCE_SUFFIXES:
            yield path


def include_target_dir(header: str) -> str | None:
    """返回 #include 路径指向的仓库顶层目录（3.0 目录或 2.x 目录），否则 None。"""
    parts = [p for p in header.replace("\\", "/").split("/") if p not in ("", ".")]
    while parts and parts[0] == "..":
        parts.pop(0)
    if len(parts) < 2:
        return None
    head = parts[0]
    if head == "hal" and parts[1] != "include" and VENDOR_RE.match(header):
        return None  # ESP-IDF 自带的 hal/xxx_ll.h，不是本仓的 ⑤
    if head in LAYERS or head in LEGACY_DIRS or head in ("boards", "products"):
        return head
    return None


@dataclass(frozen=True)
class HeaderOwner:
    module: str
    public: bool
    where: str


def header_index(root: Path, found=None) -> dict[str, HeaderOwner]:
    """Always derive ownership from the tree. The registry never grants access."""
    index = {}
    public = {}
    for top in (*LAYERS, "boards"):
        for path in source_files(root, top):
            if path.suffix.lower() not in HEADER_SUFFIXES:
                continue
            name = rel(root, path)
            if name.startswith(PLUGIN_ROOT) or is_module_test_file(name):
                continue
            parts = path.relative_to(root).parts
            for cut in ("include", "internal"):
                if cut not in parts:
                    continue
                position = len(parts) - 1 - parts[::-1].index(cut)
                key = "/".join(parts[position + 1:])
                module = classify_repo_path(name)
                owner = HeaderOwner(module, cut == "include" and module != "port", name)
                if owner.public:
                    if key in public and found is not None:
                        found.append(Finding("HEADER", "规则", name, 0, f"公开头重复：{key}"))
                    public[key] = module
                if owner.public or key not in index:
                    index[key] = owner
                break
    if found is not None:
        try:
            registered = json.loads(read_text(root / HEADER_TABLE))["headers"]
            if not isinstance(registered, dict):
                raise ValueError("headers 必须是对象")
        except (ValueError, OSError, KeyError, TypeError) as exc:
            found.append(Finding("HEADER", "规则", HEADER_TABLE, 0, str(exc)))
            registered = {}
        for key in sorted(public.keys() | registered.keys()):
            if key not in public or public[key] != registered.get(key):
                found.append(Finding("HEADER", "规则", HEADER_TABLE, 0,
                                     f"{key} 登记层 {registered.get(key, '未登记')}，实际层 {public.get(key, '不存在')}"))
    return index


def vendor_allowed(rel_path: str, policy) -> bool:
    parts = rel_path.split("/")
    if parts[0] == "port" and len(parts) >= 3 and parts[1] not in ("include", "common", "tests"):
        return True
    if rel_path.startswith(TIRTC_DIR):
        return True  # TiRTC 薄适配按芯片 ABI 核对需 FreeRTOS 头
    for scope in policy_scopes(policy, "vendor_allowed"):
        prefixes = (scope["prefix"],) if "prefix" in scope else tuple(scope["prefixes"])
        if rel_path.startswith(prefixes) and not (
            "exclude_regex" in scope and re.search(scope["exclude_regex"], rel_path)
        ):
            return True
    return False


def has_generated_board_banner(text: str) -> bool:
    """R4：生成板表文件须在文件头部带有精确生成器横幅。"""
    for line in text.splitlines()[:4]:
        if line.strip() == GENERATED_BOARD_BANNER:
            return True
    return False


def boot_entry_headers(path: str) -> tuple[str, ...]:
    entry = MAIN_ENTRY_RE.match(path)
    if not entry:
        return ()
    return ("xiaotai/app_start.h",) if entry["linux_app"] else BOOT_ENTRY_HEADERS


def is_permitted_assembly_include(rel_path: str, text: str, header: str, owner: HeaderOwner | None) -> bool | None:
    """R4：对 firmware/ 文件执行启动装配路径模式判定。

    返回值：
      True  - 命中启动装配许可模式且该头在许可清单内；
      False - 命中启动装配文件（或普通 firmware/ 文件）且该头被禁止；
      None  - 非 firmware/ 文件，交由常规矩阵判定。
    """
    if not rel_path.startswith("firmware/"):
        return None
    if GENERATED_BOARD_RE.match(rel_path):
        if not has_generated_board_banner(text):
            return False
        if header == "xiaotai/board_ops.h":
            return True
        if owner is not None and owner.module == "drivers" and owner.public:
            return True
        return False
    if entry_headers := boot_entry_headers(rel_path):
        if header in entry_headers:
            return True
        if owner is not None and owner.module == "port_public" and header not in PORT_NET_ONLY:
            return True
        if header.startswith("port/include/") and header not in PORT_NET_ONLY:
            return True
        return False
    # 其他 firmware/ 文件（如 xiaotai_esp_app、generated/other.c 等）：只允许 ⑦ 公开非网络头
    if owner is not None and owner.module == "port_public" and header not in PORT_NET_ONLY:
        return True
    if header.startswith("port/include/") and header not in PORT_NET_ONLY:
        return True
    return False


def is_assembly_entry_forbidden_in_ledger(root: Path, entry: dict) -> bool:
    """R4 & R7：启动装配按路径模式许可，不得写入例外台账。"""
    path = entry.get("path", "")
    target = entry.get("target", "")
    if not isinstance(path, str) or not path.startswith("firmware/") or path.endswith("/"):
        return False
    if entry_headers := boot_entry_headers(path):
        if target in entry_headers:
            return True
        if isinstance(target, str) and target.startswith("xiaotai/port/") and target not in PORT_NET_ONLY:
            return True
    if GENERATED_BOARD_RE.match(path):
        if target == "xiaotai/board_ops.h" or (isinstance(target, str) and target.startswith("xiaotai/drivers/")):
            full = root / path
            if not full.is_file() or has_generated_board_banner(read_text(full)):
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


def escapes_managed_prefix(header: str) -> bool:
    """不能让 .. 把受管头改写成矩阵无法识别的路径。"""
    if ".." not in header.split("/"):
        return False
    prefix = next((part for part in header.split("/") if part not in ("", ".")), "")
    if prefix != "xiaotai" and prefix != include_target_dir(header):
        return False
    return not posixpath.normpath(header).startswith(prefix + "/")


def resolve_relative(root: Path, path: Path, header: str) -> str:
    """R3：相对路径 #include 按引用者目录解析为仓库相对路径后再判层。"""
    normalized = posixpath.normpath(header)
    if not header.startswith(("./", "../")):
        return normalized
    target = (path.parent / header).resolve()
    # ./ 前缀不排除 -I 搜索。仅在本地没有同名文件时回退到公开头或仓库路径。
    if (normalized.startswith("xiaotai/") or include_target_dir(normalized)) and not target.is_file():
        return normalized
    resolved_root = root.resolve()
    try:
        return target.relative_to(resolved_root).as_posix()
    except ValueError:
        return header


PLUGIN_ROOT = "core/media_plugins/"
ANALYSIS_HEADER = "core/media/include/xiaotai/media_analysis.h"
PLUGIN_PUBLIC = {ANALYSIS_HEADER, "port/include/xiaotai/port/mem.h"}
PLUGIN_SYMBOLS = frozenset({
    "xiaotai_media_status_t", "xiaotai_media_observation_t", "xiaotai_media_region_t",
    "xiaotai_media_analyzer_t", "xiaotai_media_image_analyzer", "xiaotai_media_image_model_t",
    "xiaotai_media_image_grid_t", "xiaotai_media_image_model_open",
    "xiaotai_media_image_model_run", "xiaotai_media_image_model_close", "xiaotai_media_image_model",
    # port/mem.h 的公开类型与函数。不接受宿主机注入函数或未登记的同名前缀。
    "xiaotai_err_t", "xiaotai_port_write_fn_t", "xiaotai_mem_kind_t", "xiaotai_mem_alloc",
    "xiaotai_mem_calloc", "xiaotai_mem_aligned", "xiaotai_mem_free", "xiaotai_mem_has_external",
    "xiaotai_mem_is_external", "xiaotai_mem_stats", "xiaotai_mem_stats_t", "xiaotai_mem_sample",
    "xiaotai_mem_watermarks_start", "xiaotai_mem_rtc_stats", "xiaotai_mem_rtc_stats_t",
    "xiaotai_mem_failure", "xiaotai_mem_failure_t", "xiaotai_mem_trace_start",
    "xiaotai_mem_trace_stop", "xiaotai_mem_trace_dump",
})
PLUGIN_STD = frozenset("""
    assert.h complex.h ctype.h errno.h fenv.h float.h inttypes.h iso646.h limits.h
    locale.h math.h setjmp.h stdalign.h stdarg.h stdatomic.h stdbool.h
    stddef.h stdint.h stdio.h stdlib.h stdnoreturn.h string.h tgmath.h
    time.h uchar.h wchar.h wctype.h
""".split())


# Only the restricted public analysis header has fixed -I spellings.
# A plugin's private names never become search keys for unrelated sources.
ANALYSIS_INCLUDES = {ANALYSIS_HEADER[i + 1:] for i, ch in enumerate(ANALYSIS_HEADER) if ch == "/"}
SYSTEM_HEADERS = PLUGIN_STD | frozenset("""
    signal.h threads.h pthread.h sched.h unistd.h dirent.h dlfcn.h poll.h fcntl.h
    strings.h memory.h malloc.h semaphore.h termios.h netdb.h
    syslog.h getopt.h windows.h cstdlib cstddef cstdint cstdio cstring
""".split())
PLUGIN_IO = frozenset("""
    fopen freopen fclose fdopen fmemopen fflush fread fwrite fputs puts putchar fputc fgetc getc
    putc getchar gets fgets ungetc printf fprintf vprintf vfprintf scanf fscanf vscanf vfscanf
    fseek ftell rewind fgetpos fsetpos feof ferror clearerr setbuf setvbuf perror stdin stdout stderr
    fgetwc fputwc fgetws fputws wprintf wscanf fwprintf fwscanf vwprintf vfwprintf
    tmpfile tmpnam remove rename unlink mkdir rmdir open openat creat read write close lseek
    stat fstat ioctl mmap munmap opendir readdir closedir socket socketpair connect listen
    accept bind send sendto sendmsg recv recvfrom recvmsg shutdown setsockopt getsockopt
    getaddrinfo select poll system popen pclose fork vfork execv execve execvp execl execlp
    execle posix_spawn exit _Exit _exit abort atexit quick_exit getenv putenv setenv unsetenv
    dlopen dlsym dlclose dlerror signal raise
""".split())


# A small C declaration scan, not a linker. Classify names in declarators
# separately from references, and never export a private module's static data.
PLUGIN_QUALIFIERS = frozenset(
    "extern static inline const volatile restrict auto register _Noreturn _Thread_local".split()
)
PLUGIN_NOT_TYPE = frozenset(
    "if for while do else return break continue goto switch case default sizeof _Static_assert".split()
)


def plugin_parts(words):
    """Split a declaration or parameter list at top-level commas only."""
    start = depth = 0
    for i, token in enumerate(words):
        if token in ("(", "["):
            depth += 1
        elif token in (")", "]"):
            depth -= 1
        elif token == "," and not depth:
            yield words[start:i]
            start = i + 1
    yield words[start:]


def plugin_after(words, start):
    """Index after a balanced group, or the end for incomplete input."""
    depth = 0
    for i in range(start, len(words)):
        if words[i] in ("(", "[", "{"):
            depth += 1
        elif words[i] in (")", "]", "}"):
            depth -= 1
            if not depth:
                return i + 1
    return len(words)


def plugin_body_end(words, start):
    """Limit an initializer's scope to the loop's controlled statement."""
    i = start
    while i < len(words):
        token = words[i]
        if token in ("if", "while", "for", "switch") and words[i+1:i+2] == ["("]:
            i = plugin_body_end(words, plugin_after(words, i + 1))
            if token == "if" and words[i:i+1] == ["else"]:
                return plugin_body_end(words, i + 1)
            return i
        if token == "{":
            return plugin_after(words, i)
        if token in (";", "}"):
            return i + 1
        i = plugin_after(words, i) if token in ("(", "[") else i + 1
    return i


def plugin_declarator(part):
    """The operator closest to the name distinguishes (*cb)(int) from (*fn(int))."""
    i = 0
    while i < len(part) and part[i] in ("*", "const", "restrict", "volatile", "_Atomic"):
        i += 1
    pointer = "*" in part[:i]
    if i == len(part):
        return None
    if part[i] == "(":
        stop = plugin_after(part, i)
        inner = plugin_declarator(part[i+1:stop-1])
        if not inner:
            return None
        name, kind, args = inner
        i = stop
    elif part[i].isidentifier():
        name, kind, args = part[i], "", []
        i += 1
    else:
        return None
    while i < len(part) and part[i] in ("(", "["):
        stop = plugin_after(part, i)
        if part[i] == "(":
            kind = kind or "function"
            args.extend(plugin_parts(part[i+1:stop-1]))
        else:
            kind = kind or "array"
        i = stop
    if i < len(part) and part[i] not in ("=", ":", "__attribute__"):
        return None
    return name, kind or ("pointer" if pointer else ""), args


def plugin_bindings(words):
    """Classify ordinary declarators, parameters and their own storage specifiers."""
    if not words or words[0] in PLUGIN_NOT_TYPE or not words[0].isidentifier():
        return
    start = 0
    typed = False
    while start < len(words):
        token = words[start]
        if token in ("alignas", "_Alignas", "__attribute__", "_Atomic") and words[start+1:start+2] == ["("]:
            typed |= token == "_Atomic"
            start = plugin_after(words, start + 1)
        elif token in PLUGIN_QUALIFIERS or token in ("typedef", "_Atomic"):
            start += 1
        elif token in ("struct", "enum", "union"):
            typed = True
            start += 2
        elif token in ("long", "short", "int", "char", "double", "signed", "unsigned"):
            typed = True
            start += 1
        elif not typed and token.isidentifier():
            typed = True  # other builtins or a typedef name
            start += 1
        else:
            break
    if not typed:
        return
    # Do not turn a call like visit(read) into a parenthesized local.
    if (start == 1 and words[1:2] == ["("] and plugin_after(words, 1) == len(words)
            and words[0] not in ("void", "int", "char", "float", "double", "long", "short", "unsigned", "signed", "_Bool")
            and not words[0].endswith("_t") and words[2:3] != ["*"]):
        return
    storage = set(words[:start])
    # Validate the first declarator before considering any comma. In
    # particular, x++, name and x, name do not introduce a local name.
    for part in plugin_parts(words[start:]):
        result = plugin_declarator(part)
        if not result:
            return
        symbol, kind, args = result
        yield symbol, kind == "function", "=" in part, args, storage


def check_plugin_bindings(name, lines, layer, definitions, declarations, found):
    """Keep only definitions with external linkage visible to sibling .c files."""
    scopes = [set()]
    file_scope = [True]
    statement = []

    def consume(end):
        words = [word for _, word in statement]
        params = set()
        declared = set()
        linkage = end == "{" and words == ["extern"]  # extern "C" after literal stripping
        for symbol, function, initialized, args, storage in plugin_bindings(words):
            body = function and end == "{"
            if "static" not in storage and "typedef" not in storage:
                if (function and not body) or ("extern" in storage and not initialized):
                    declarations.append((name, statement[0][0], symbol))
                elif file_scope[-1] and name.endswith(".c"):
                    definitions[name.split("/")[2]].add(symbol)
            declared.add(symbol)
            for arg in args:
                params.update(item[0] for item in plugin_bindings(arg))
        if "extern" in words and not linkage and not declared:
            found.append(Finding("CR-01", layer, name, statement[0][0], "插件的 extern 声明未能确认归属"))
        scopes[-1].update(declared)
        for i, (line, symbol) in enumerate(statement):
            if symbol not in PLUGIN_IO or symbol in params or any(symbol in scope for scope in scopes):
                continue
            if (i and words[i-1] in (".", "->", "goto", "struct", "union", "enum")) or (
                    i == 0 and words[1:2] == [":"]):
                continue
            found.append(Finding("CR-06", layer, name, line,
                                 f"图像分析插件不能使用 I/O 或进程原语 {symbol}", target=symbol))
        if end == "{":
            scopes.append(params)
            file_scope.append(file_scope[-1] and linkage)

    tokens = []
    for line, code in lines:
        if INCLUDE_RE.match(code):
            continue
        words = re.findall(r"->|\w+|[^\s]", C_LITERAL.sub(" ", code))
        if words[:1] == ["#"]:
            if words[1:2] == ["define"]:
                # Whitespace before '(' makes an object-like macro, not a parameter list.
                start = 3
                params = set()
                if re.match(r"\s*#\s*define\s+\w+\(", code):
                    start = plugin_after(words, 3)
                    params.update(words[4:start-1])
                for i in range(start, len(words)):
                    token = words[i]
                    if (token in PLUGIN_IO and token not in params
                            and words[i-1] not in (".", "->", "struct", "union", "enum")):
                        found.append(Finding("CR-06", layer, name, line,
                                             f"图像分析插件不得重命名 I/O 或进程原语 {token}", target=token))
            continue
        tokens.extend((line, word) for word in words)
    words = [word for _, word in tokens]
    loops = []
    for i, (line, token) in enumerate(tokens):
        if token == "for" and words[i+1:i+2] == ["("]:
            stop = plugin_after(words, i + 1)
            init = words[i+2:stop-1]
            if ";" in init:
                init = init[:init.index(";")]
                scopes.append({item[0] for item in plugin_bindings(init)})
                file_scope.append(False)
                loops.append(plugin_body_end(words, stop))
        if token in (";", "{", "}"):
            consume(token)
            statement.clear()
            if token == "}" and len(scopes) > 1:
                scopes.pop()
                file_scope.pop()
        else:
            statement.append((line, token))
        while loops and i + 1 >= loops[-1]:
            loops.pop()
            if len(scopes) > 1:
                scopes.pop()
                file_scope.pop()
    if statement:
        consume("")


def plugin_shadow(name: str, index: dict[str, HeaderOwner]) -> bool:
    """Check only the private file itself; its spelling must not reserve names globally."""
    parts = name.split("/")
    for i in range(3, len(parts)):
        key = "/".join(parts[i:])
        if (key in index or key in SYSTEM_HEADERS or key in CPP_STD_HEADERS or
                key in {"xiaotai/media_analysis.h", "xiaotai/media_observation.h", "xiaotai/port/mem.h"} or
                key.startswith(("sys/", "arpa/", "netinet/", "linux/")) or
                VENDOR_RE.match(key) or LVGL_RE.match(key) or TIRTC_HEADER_RE.search(key)):
            return True
    return False


def actual_header(root: Path, candidate: Path) -> str | None:
    if not candidate.is_file():
        return None
    try:
        return candidate.resolve().relative_to(root.resolve()).as_posix()
    except (OSError, RuntimeError, ValueError):
        return "<external>"


def analysis_include(root: Path, path: Path, raw: str, quoted: bool, header: str,
                     index: dict[str, HeaderOwner], plugin: bool, linked_roots, shadows) -> str:
    """Keep the normal layer checks. Resolve private roots only inside their owner."""
    raw = raw.replace("\\", "/")
    key = posixpath.normpath(raw)
    local = actual_header(root, path.parent / raw) if quoted else None
    owner = index.get(key)
    if local and path.relative_to(root).parts[0] == "assembly":
        return local
    if not plugin:
        if local:
            return local if local.startswith(PLUGIN_ROOT) or local == ANALYSIS_HEADER else header
        # A directory symlink or an indexed header may have a different physical owner.
        if owner and owner.where != HEADER_TABLE:
            actual = actual_header(root, root / owner.where)
            if actual and (actual.startswith(PLUGIN_ROOT) or actual == ANALYSIS_HEADER):
                return actual
            return header
        # rglob does not descend into a linked include directory. Resolve the
        # actual file, without adding its basename to the global header index.
        for directory in linked_roots:
            actual = actual_header(root, directory / raw)
            if actual and (actual.startswith(PLUGIN_ROOT) or actual == ANALYSIS_HEADER):
                return actual
        suffix = key
        while suffix.startswith("../"):
            suffix = suffix[3:]
        if suffix.startswith(PLUGIN_ROOT):
            return suffix
        if suffix.startswith("media_plugins/"):
            return "core/" + suffix
        if suffix == ANALYSIS_HEADER or suffix in ANALYSIS_INCLUDES:
            return ANALYSIS_HEADER
        return header

    # Never infer an angle include from a plugin's private search roots.
    parts = path.relative_to(root).parts
    if not quoted:
        if key in shadows.get(parts[2], ()):
            return "<shadowed>/" + key
        if raw in PLUGIN_STD:
            return raw
        if key in PLUGIN_PUBLIC:
            return actual_header(root, root / raw) or "<unresolved>/" + raw
        if key in {"xiaotai/media_analysis.h", "xiaotai/port/mem.h"} and owner and owner.where in PLUGIN_PUBLIC:
            return actual_header(root, root / owner.where) or "<unresolved>/" + raw
        return "<unresolved>/" + raw
    own = root.joinpath(*parts[:3])
    for directory in (own / "include", own / "internal", own):
        if local:
            break
        local = actual_header(root, directory / raw)
    if local:
        if local.startswith(PLUGIN_ROOT) and (plugin_shadow(local, index) or owner or key in SYSTEM_HEADERS):
            return "<shadowed>/" + key
        return local
    if owner and owner.where != HEADER_TABLE:
        return actual_header(root, root / owner.where) or "<unresolved>/" + raw
    if key.startswith(PLUGIN_ROOT) or key in PLUGIN_PUBLIC:
        return actual_header(root, root / raw) or "<unresolved>/" + raw
    if raw in PLUGIN_STD:
        return raw
    return "<unresolved>/" + raw


# ADR 0006: ownership alone does not make a runtime API a wiring contract.
ASSEMBLY_HEADERS = {
    "app": {"xiaotai/ui_live.h", "xiaotai/console_live.h"},
    "core": {"xiaotai/business_live.h", "xiaotai/cloud_live.h"},
    "arb": {"xiaotai/resource_lease.h"},
    "net": {"xiaotai/net_live.h"},
    "net_api": {"xiaotai/net_api_live.h"},
    "media": {"xiaotai/media_live.h"},
    "hal": {"xiaotai/hal_live.h"},
    "port_public": PORT_BASE,
}
ASSEMBLY_STD = PLUGIN_STD | {"signal.h", "threads.h"}


def check_include(
    caller_mod: str,
    rel_path: str,
    text: str,
    header: str,
    index: dict[str, HeaderOwner],
    policy,
) -> tuple[str, str] | None:
    """返回 (rule, message)；合规或与分层无关时返回 None。"""
    top_dir = include_target_dir(header)
    owner: HeaderOwner | None = None
    target_mod: str | None = None
    public = "port/include/" in header.replace("\\", "/")

    if top_dir in LEGACY_DIRS:
        return ("CR-01", f"引用了 2.x 目录 {top_dir}/：先把被依赖的部分迁入 3.0 对应层")

    if top_dir is not None:
        target_mod = classify_repo_path(header)
    elif header.startswith("xiaotai/") or (header in index and index[header].public):
        owner = index.get(header)
        if owner is None:
            return ("CR-01", f"{header} 没有登记归层：请在对应层提供公开头并登记到 {HEADER_TABLE}")
        target_mod, public = owner.module, owner.public

    # 先检查 CR-03：port/http.h、port/mqtt.h 仅限 ④a（及 port 自身）
    if (header in PORT_NET_ONLY or header.endswith("/xiaotai/port/http.h") or header.endswith("/xiaotai/port/mqtt.h")):
        if caller_mod not in NET_MODULES and caller_mod not in ("port", "port_public"):
            return ("CR-03", f"{header} 是底层网络协议接口，仅限 ④a 云服务与传输使用")

    if caller_mod == "assembly":
        if header in ASSEMBLY_STD or header == "xiaotai_product_config.h":
            return None
        if target_mod == "assembly":
            return None
        if owner and owner.public and target_mod in ALLOWED_MODULE_DEPS["assembly"]:
            if target_mod in ("common", "contract") and header not in (
                    "xiaotai/live_assembly.h", "xiaotai/desk_assembly.h"):
                return None
            if header in ASSEMBLY_HEADERS.get(target_mod, ()):
                return None
        return ("CR-01", f"组装根只允许公开装配契约和基础原语，禁止引用 {header}")

    # 图像和模型输出只在 ④b 内同步借用。② 仍只订阅数值观测事件。
    actual = owner.where if owner else header
    if (actual == ANALYSIS_HEADER or header == "xiaotai/media_analysis.h") and caller_mod not in ("media", "media_plugin"):
        return ("CR-01", f"{header} 仅限 ④b 媒体管线和图像分析插件")
    if caller_mod == "media_plugin":
        if target_mod == "media_plugin":
            if rel_path.split("/")[:3] != actual.split("/")[:3]:
                return ("CR-01", f"图像分析插件不能引用其他插件的私有头 {actual}")
        elif actual not in PLUGIN_PUBLIC and actual not in PLUGIN_STD:
            return ("CR-01", f"图像分析插件只允许使用公开分析契约和内存接口，禁止引用 {header}")
    elif target_mod == "media_plugin":
        return ("CR-01", f"不能反向引用图像分析插件的私有头 {actual}")

    # R4：firmware/ 启动装配按路径模式判定
    if caller_mod == "firmware":
        if target_mod is None:
            return None
        permitted = is_permitted_assembly_include(rel_path, text, header, owner)
        if permitted:
            return None
        where = f"（{owner.where}）" if owner else f"（{header}）"
        if GENERATED_BOARD_RE.match(rel_path):
            if not has_generated_board_banner(text):
                return ("CR-01", f"生成板表缺少标准生成器横幅，禁止引用 {header}{where}")
            return ("CR-01", f"生成板表仅允许引用 board_ops.h 与 hal/drivers 公开头，禁止 {header}{where}")
        if entry_headers := boot_entry_headers(rel_path):
            return ("CR-01", f"main 入口仅允许引用 SDK 头、⑦ 公开非网络头与 {'、'.join(entry_headers)}，禁止 {header}{where}")
        return ("CR-01", f"firmware/ 启动装配外禁止引用上层或外设头 {header}{where}")

    if target_mod is None or target_mod == caller_mod:
        return None

    # 仲裁实现仍在 common/framework/，不能将整个 common/ 放入 ③ 的调用方。
    if target_mod == "arb" and rel_path.startswith("common/framework/"):
        return None

    # PRD §1.4、§5.5：④a 仅能交换标准帧，② 仍通过媒体控制口操作管线。
    if target_mod == "media" and header in (
        "xiaotai/media_frame.h", "core/media/include/xiaotai/media_frame.h",
    ):
        if caller_mod in NET_MODULES:
            return None
        return ("CR-01", f"{header} 仅限 ④a 传输与 ④b 媒体管线交换标准帧")

    # port 私有实现头严禁跨层引用
    if target_mod == "port" and caller_mod not in ("port", "port_public"):
        return ("CR-01", f"{header} 是 ⑦ 的内部实现，只能使用 port/include/ 的公开头")

    canonical = header.removeprefix("port/include/")
    if target_mod == "port_public" and canonical not in PORT_BASE:
        if caller_mod in ("app", "contract", "core", "arb", "media") or rel_path.startswith("common/framework/"):
            return ("CR-01", f"{header} 属于 port_hw_net，仅允许 port_base")
        if caller_mod == "common" and canonical not in COMMON_PORT_SERVICES:
            return ("CR-01", f"公共基础不能引用 {header}，仅允许 port_base、KV、控制台和休眠契约")

    for scope in policy_scopes(policy, "module_dependency"):
        if (caller_mod in scope["callers"] and target_mod == scope["target"]
                and (public or actual.startswith(scope["target"] + "/include/"))
                and header not in scope["exclude_headers"] and actual not in scope["exclude_headers"]):
            return None

    # ⑥ 驱动使用 ⑦ 公开头的限制（禁止 kv/http/mqtt/console）
    if caller_mod == "drivers" and target_mod == "port_public":
        if any(scope["caller"] == caller_mod and scope["header"] == canonical
               for scope in policy_scopes(policy, "header_dependency")):
            return None
        if header in DRIVER_FORBIDDEN_PORT_HEADERS or any(header.endswith("/" + h) for h in DRIVER_FORBIDDEN_PORT_HEADERS):
            return ("CR-01", f"⑥ 外设驱动不能引用 {header}：仅允许 ⑦ 总线、系统/延时契约与日志")
        return None

    # 头级混合头禁用裁定（例如 ② 禁止 xiaotai/api.h，但放行 net/api/ 下其他云服务公开头）
    forbidden_headers = FORBIDDEN_CALLER_HEADERS.get(caller_mod, frozenset())
    if header in forbidden_headers or (owner is not None and owner.where in forbidden_headers):
        caller_label = MODULE_LABELS.get(caller_mod, caller_mod)
        where = f"（{owner.where}）" if owner else f"（{header}）"
        return ("CR-01", f"{caller_label} 禁止引用混合头 {header}{where}：按头级裁定禁用")

    # R2 白名单依赖矩阵判定
    allowed = ALLOWED_MODULE_DEPS.get(caller_mod, set())
    if target_mod not in allowed:
        caller_label = MODULE_LABELS.get(caller_mod, caller_mod)
        target_label = MODULE_LABELS.get(target_mod, target_mod)
        where = f"（{owner.where}）" if owner else f"（{top_dir}/）"
        return ("CR-01", f"{caller_label} 不能引用 {target_label} 的 {header}{where}：违反 PRD §1.4 模块依赖矩阵")

    return None


LINUX_API = re.compile(r"\b(?:pthread_barrier(?:attr)?_\w+|epoll_\w+|eventfd(?:_read|_write|_t)?|"
                       r"timerfd_\w+|signalfd|inotify_\w+)\b")
L1_HARDWARE = re.compile(r"(?<![a-z0-9])(ppa|dma2d)(?![a-z0-9])", re.I)
C_LITERAL = re.compile(r""" "(?:\\.|[^"\\])*" | '(?:\\.|[^'\\])*' """, re.X)
UI_PREFIX = re.compile(r"app_|xiaotai_ui_|(?:xiaotai_)?(?:companion_ui|ui_core)_")


# 仅这三个宿主测试仍使用屏障。逐行与受信基线比对，删除后不可重引入。
BARRIER_TESTS = {"net/tests/maintenance_test.c", "port/byle/tests/log_test.c",
                 "port/tests/mqtt_lifecycle_test.c"}


# 这两类接口在 macOS 上缺失。#735 用非 Apple 分支保留 POSIX 实现。
HOST_API = re.compile(r"\b(?:pthread_condattr_setclock|sigtimedwait)\b")


def portability_hits(name, lines):
    # Only a branch that implies the guard is safe. An OR expression does not.
    guards = []
    for lineno, code in lines:
        directive = re.match(r"\s*#\s*(ifdef|ifndef|if|elif|else|endif)\b(.*)", code)
        if directive:
            op, expr = directive.groups()
            expr = re.sub(r"\bdefined\s+(\w+)", r"defined(\1)", expr)
            expr = re.sub(r"\s+", "", expr)
            if op == "endif":
                if guards:
                    guards.pop()
                continue
            if op == "else":
                if guards:
                    guards[-1] = (guards[-1][1], None)
                continue
            if op == "elif" and guards:
                guards.pop()
            guard = (None, None)
            for macro, platform in (("__linux__", "linux"), ("__APPLE__", "apple")):
                forms = (macro, f"defined({macro})")
                if (op == "ifndef" and expr == macro) or (expr.startswith("!") and expr[1:] in forms):
                    guard = (None, "linux") if platform == "linux" else ("non_apple", None)
                elif expr in forms:
                    guard = ("linux", None) if platform == "linux" else (None, "non_apple")
            guards.append(guard)
            continue
        active = {active for active, _ in guards}
        if "linux" in active:
            continue
        clean = C_LITERAL.sub("", code)
        match = LINUX_API.search(clean)
        if not match and "non_apple" not in active:
            match = HOST_API.search(clean)
        if match:
            yield lineno, code.strip(), match[0]


def check_portability(name, lines, layer, found, existing):
    if name.startswith(("port/linux/", "net/linux/", "firmware/linux/")):
        return
    for lineno, code, symbol in portability_hits(name, lines):
        if existing[code]:
            existing[code] -= 1
        else:
            found.append(Finding("POSIX", layer, name, lineno,
                                 f"跨平台代码不可使用未受保护的 API：{symbol}"))


C_TYPES = frozenset("void bool int char long double float short signed unsigned xiaotai_err_t".split())


# 只索引文件作用域的函数、变量和公开声明。跳过 extern 本身，防止声明为自己授权。
GLOBAL_SYMBOL = re.compile(
    r"^(?!(?:static|extern|return|typedef)\b)(?!(?:struct|union|enum)\s+\w+\s*;)"
    r"(?:\w+[\t *]+)+(\w+)\s*(?=\(|=|;|\[)", re.M
)


def collect_externs(name, lines, layer, owners, uses):
    module = classify_repo_path(name)
    code = "\n".join(C_LITERAL.sub(" ", line) for _, line in lines)
    for token in GLOBAL_SYMBOL.findall(code):
        if token not in C_TYPES and (module == "app" or token.startswith("xiaotai_")):
            owners[token].add(module)
    for decl in re.finditer(r"\bextern\b\s*([^;{}]+);", code):
        words = re.findall(r"\w+|[^\s]", decl[0][:-1])
        for token, *_ in plugin_bindings(words):
            uses.append((name, lines[code.count("\n", 0, decl.start())][0], layer, module, token))


def check_externs(owners, uses, found):
    # 界面公开声明仅用于识别反向引用，不能覆盖已索引的跨层定义为自身授权。
    app_exports = {token for name, _, _, module, token in uses if module == "app" and "/include/" in name}
    for name, line, layer, module, token in uses:
        if module == "assembly":
            continue
        targets = owners.get(token, {"app"} if token in app_exports else set())
        if module != "app" and (UI_PREFIX.match(token) or "app" in targets):
            found.append(Finding("UI-EXTERN", layer, name, line, f"禁止手写 extern 反向引用界面符号：{token}"))
        elif token.startswith("xiaotai_"):
            # 插件按具名契约与本插件定义单独核验，不能借用其他插件的全局索引。
            if module == "media_plugin":
                continue
            allowed = ALLOWED_MODULE_DEPS.get(module, set()) | {module}
            # 芯片能力查询由各 port 后端实现，按统一芯片入口判层。
            if token == "xiaotai_chip_query":
                targets = {"port_public"}
            if module == "media" and token in PLUGIN_SYMBOLS:
                allowed.add("media_plugin")
            if not targets and (name.endswith(".c") or token.startswith(
                    ("xiaotai_core_", "xiaotai_live_", "xiaotai_net_", "xiaotai_hal_", "xiaotai_media_"))):
                found.append(Finding("LAYER-EXTERN", layer, name, line,
                                     f"无法确认 extern 符号 {token} 的归属，请包含所属模块的公开头"))
            elif targets and targets.isdisjoint(allowed):
                found.append(Finding("LAYER-EXTERN", layer, name, line,
                                     f"禁止手写 extern 越层引用 {token}（{', '.join(sorted(targets))}）"))


# ESP-IDF 早期依赖展开阶段还不能读取 Kconfig，只能按 IDF_TARGET 选驱动。
SOC_DRIVERS = {
    "CONFIG_SOC_PPA_SUPPORTED": ("esp_driver_ppa", {"esp32p4", "esp32s31"}),
    "CONFIG_SOC_JPEG_DECODE_SUPPORTED": ("esp_driver_jpeg", {"esp32p4", "esp32s31"}),
    "CONFIG_SOC_JPEG_ENCODE_SUPPORTED": ("esp_driver_jpeg", {"esp32p4", "esp32s31"}),
    "CONFIG_SOC_JPEG_CODEC_SUPPORTED": ("esp_driver_jpeg", {"esp32p4", "esp32s31"}),
}


def cmake_commands(text):
    """保留嵌套条件，忽略注释和引号内的括号。"""
    tokens = re.finditer(r'"(?:\\.|[^"\\])*"|#[^\n]*|[()]|[^\s()#"]+', text)
    depth = 0
    command = ""
    args = []
    for match in tokens:
        token = match[0]
        if token.startswith("#"):
            continue
        if token == "(":
            depth += 1
        elif token == ")":
            depth -= 1
            if depth == 0:
                yield command, args
                args = []
        elif depth:
            args.append(token.strip('"').removeprefix("${CMAKE_CURRENT_LIST_DIR}/"))
        else:
            command = token.lower()


def idf_targets(guards):
    if len(guards) != 2 or guards[0] != "ESP_PLATFORM":
        return set()
    targets = set()
    for term in guards[1].split(" OR "):
        match = re.fullmatch(r"IDF_TARGET STREQUAL (\w+)", term)
        if not match:
            return set()
        targets.add(match[1])
    return targets


def check_hal_cmake(root: Path) -> list[Finding]:
    """按 HAL 现用的组件注册、目标源文件与私有依赖语法核对条件。"""
    path = root / "hal/CMakeLists.txt"
    sources = {"src/" + p.name for p in (root / "hal/src").glob("*.c")}
    if not path.exists() and not sources:
        return []
    text = read_text(path) if path.exists() else ""
    guards = []
    registered = {"host": set(), "ESP": set()}
    dependencies = defaultdict(set)
    component_registered = False
    required = []
    found = []

    def error(message):
        found.append(Finding("HAL-CMAKE", "⑤ HAL", "hal/CMakeLists.txt", 0, message))

    for cmd, args in cmake_commands(text):
        if cmd == "if":
            guards.append(" ".join(args))
        elif cmd == "endif" and guards:
            guards.pop()
        elif cmd in ("else", "elseif") and guards:
            guards[-1] = " ".join(args) if cmd == "elseif" else "NOT " + guards[-1]
        elif cmd == "list" and not component_registered and args[:2] == ["APPEND", "hal_priv_requires"]:
            for dep in args[2:]:
                dependencies[dep].update(idf_targets(guards))
        elif cmd == "idf_component_register" and guards == ["ESP_PLATFORM"]:
            component_registered = True
            if "SRCS" in args:
                for arg in args[args.index("SRCS") + 1:]:
                    if arg.isupper():
                        break
                    registered["ESP"].add(arg)
            if not any(args[i:i+2] == ["PRIV_REQUIRES", "${hal_priv_requires}"] for i in range(len(args))):
                error("组件须通过 PRIV_REQUIRES 引用 hal_priv_requires")
        elif cmd == "add_library" and args[:1] == ["xiaotai_hal"] and not guards:
            registered["host"].update(args[1:])
        elif cmd == "target_sources" and args[:1] == ["${COMPONENT_LIB}"]:
            for guard in guards:
                for macro in re.findall(r"\bCONFIG_SOC_\w+_SUPPORTED\b", guard):
                    if macro not in SOC_DRIVERS:
                        error(f"{macro} 未登记驱动和目标集合")
                        continue
                    dep, targets = SOC_DRIVERS[macro]
                    required.append((dep, targets, args[-1]))

    # 集成装配专用源文件只进入对应的条件目标。
    tests = root / "hal/tests/CMakeLists.txt"
    test_text = re.sub(r"#.*", "", read_text(tests)) if tests.exists() else ""
    for target, optional in {
        "hal_managed_cover": {"src/scaler.c"},
        "hal_managed_streams": {"src/integrated_av.c", "src/integrated_entry.c",
                                "src/panel.c", "src/surface.c"},
    }.items():
        block = re.search(r"xiaotai_host_test\(\s*" + target + r"\s+SOURCES\s+([^)]*)\)", test_text)
        for source in sources & optional:
            if not block or "../" + source not in block[1].split():
                error(f"{target} 未登记 {source}")
        sources -= optional
    for target, files in registered.items():
        for missing in sorted(sources - files):
            error(f"{target} 未登记 {missing}")
    for dep in dependencies:
        if dep.startswith("esp_driver_") and not any(item[0] == dep for item in required):
            error(f"{dep} 缺少对应的 CONFIG_SOC 条件源文件")
    for dep, targets, source in required:
        if dependencies[dep] != targets:
            error(f"{source} 的私有依赖 {dep} 应按 IDF_TARGET 选择 {sorted(targets)}，实际 {sorted(dependencies[dep])}")
    return found


def check_growth(root, ref, name, layer, hits, scan_old, found):
    """Count exact occurrences per file and rule. Removed debt never carries forward."""
    if not hits:
        return
    old = _git_run(root, "show", f"{ref}:{name}")
    if (root / name).is_symlink() and old.returncode == 0 and old.stdout == os.readlink(root / name):
        target = posixpath.normpath(posixpath.join(posixpath.dirname(name), old.stdout))
        old = _git_run(root, "show", f"{ref}:{target}")
    remaining = Counter((rule, key) for rule, _, key in scan_old(old.stdout)) if old.returncode == 0 else Counter()
    for rule, line, key in hits:
        if remaining[rule, key]:
            remaining[rule, key] -= 1
        else:
            reason = "BR28 禁止新增原子内建调用或别名" if rule == "BR28-ATOMIC" else "禁止新增跨模块依赖或弱定义"
            found.append(Finding(rule, layer, name, line, f"{reason}：{key}"))


def foreign_private(name, target):
    parts = target.split("/")
    # An include root exposing a whole module or platform is private too.
    if name.endswith("/CMakeLists.txt") and parts[0] in (*LAYERS, "boards"):
        component = posixpath.dirname(name)
        external = target != component and not target.startswith(component + "/")
        if name.startswith("assembly/") and classify_repo_path(target) in (
                "drivers", "firmware", "boards", "net_rtc", "tirtc", "media_plugin"):
            return True
        if external and ("include" not in parts or classify_repo_path(target) == "port"):
            return True
    for i, part in enumerate(parts):
        if part in ("src", "internal", "private"):
            return i > 0 and not name.startswith("/".join(parts[:i]) + "/")
    return False


def cmake_private(name, text):
    variables = {}
    for command, args in cmake_commands(text):
        if command == "set" and len(args) == 2:
            variables[args[0]] = args[1]
        if not name.startswith("assembly/") and (
                (command == "target_link_libraries" and "xiaotai_assembly" in args[1:])
                or any("$<TARGET_OBJECTS:xiaotai_assembly>" in arg for arg in args)):
            yield "CR-01", 0, "禁止反向链接组装根 xiaotai_assembly"
        if command not in ("target_include_directories", "include_directories", "idf_component_register"):
            continue
        enabled = command != "idf_component_register"
        owner = args[0] if command == "target_include_directories" and args else ""
        for arg in args[1:] if owner else args:
            if arg in ("PRIVATE", "INTERFACE", "PUBLIC", "SYSTEM", "BEFORE", "AFTER"):
                continue
            if command == "idf_component_register" and arg.isupper() and arg.isidentifier():
                enabled = arg in ("INCLUDE_DIRS", "PRIV_INCLUDE_DIRS")
            if not enabled:
                continue
            value = re.sub(r"\$\{(\w+)\}", lambda m: variables.get(m[1], m[0]), arg)
            value = value.replace("\\", "/").removeprefix("${CMAKE_CURRENT_SOURCE_DIR}/")
            value = re.sub(r"^\$\{\w*ROOT\}/", "", value)
            relative = value.split("/", 1)[0] in (".", "..")
            if value.startswith("${") or (not relative and include_target_dir(value)):
                target = posixpath.normpath(value)
            else:
                target = posixpath.normpath(posixpath.join(posixpath.dirname(name), value))
            if foreign_private(name, target):
                yield "PRIVATE", 0, f"{command} {owner} {target}"


FOREIGN_FUNCTION = re.compile(r"\bxiaotai_(?:hal|net|media|ui)_\w+\s*\([^;{}]*\)\s*[;{]")
WEAK_PRAGMA = re.compile(C_LITERAL.pattern + r'|(?P<pragma>\b_Pragma\s*\(\s*"\s*weak\b[^"]*"\s*\))', re.X)
WEAK = re.compile(r"\b__attribute__\s*\(|^[ \t]*#[ \t]*pragma[ \t]+weak\b[^\n]*", re.M)


def weak_declaration(body, match):
    if match[0].lstrip().startswith("#"):
        return match[0]
    depth = 1
    for pos in range(match.end(), len(body)):
        depth += (body[pos] == "(") - (body[pos] == ")")
        if not depth:
            if not re.search(r"\b(?:weak|__weak__)\b", body[match.end():pos]):
                return None
            # Include the declarator on either side, but never a preceding directive.
            prefix = re.split(r"[;{}]|^[ \t]*#[^\n]*", body[:match.start()], flags=re.M)[-1]
            suffix = re.split(r"[;{}]|^[ \t]*#", body[pos + 1:], maxsplit=1, flags=re.M)[0]
            return prefix + body[match.start():pos + 1] + suffix
    return None


# #733 身份与框架存储的 KV 直接依赖，只减不增。
EXISTING_KV = {"core/identity/src/identity_internal.h", "core/identity/include/xiaotai/preferences.h",
               "common/framework/src/framework.c", "common/framework/src/settings.c"}
# #156 旧相机策略头的两个使用方，只减不增。
LEGACY_CAMERA_USERS = {
    "boards/lckfb/esp32s3/board_adapter.c",
    "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/tools/test_camera_sensor_policy.c",
}
# #935 仅 live_display.c 仍直接引用 PPA 私有头，只减不增。
PPA_BACKEND = "port/esp-idf/ppa_internal.h"


ASSEMBLY_VENDOR_API = re.compile(r"\b(?:esp_|bk_|rtos_)[a-zA-Z0-9_]+\b", re.I)


def source_edges(name, lines, private_headers, *, baseline=False):
    # #934 BR28 PCM 的四处存量按原行和次数只减不增，其他文件不授予基线豁免。
    if name.startswith("port/byle/") and (not baseline or name == "port/byle/pcm.c"):
        yield from static_gates.atomic_hits(lines, C_LITERAL)
    if name.startswith("assembly/"):
        for lineno, code in lines:
            tokens = C_LITERAL.sub("", re.sub(r'^\s*extern\s+"C"\s*\{', "", code))
            if re.search(r"\bextern\b", tokens):
                yield "CR-01", lineno, "组装根不得手写 extern 声明"
            for symbol in ASSEMBLY_VENDOR_API.findall(tokens):
                yield "CR-02", lineno, symbol
    public = name.startswith("common/") and "/include/" in name and Path(name).suffix.lower() in HEADER_SUFFIXES
    if public or any("__attribute__" in code or "pragma" in code or "_Pragma" in code for _, code in lines):
        raw_body = "\n".join(code for _, code in lines)
        for pragma in WEAK_PRAGMA.finditer(raw_body):
            if pragma["pragma"]:
                start = raw_body.count("\n", 0, pragma.start())
                yield "WEAK", lines[start][0], " ".join(pragma[0].split())
        body = C_LITERAL.sub("", raw_body)
        for rule, pattern in (("PREFIX", FOREIGN_FUNCTION), ("WEAK", WEAK)):
            if rule == "PREFIX" and not public:
                continue
            for match in pattern.finditer(body):
                if (rule == "PREFIX" and name == "common/framework/include/xiaotai/ui_contract.h"
                        and match[0].startswith("xiaotai_ui_")):
                    continue
                start = body.count("\n", 0, match.start())
                declaration = weak_declaration(body, match) if rule == "WEAK" else match[0]
                if declaration is None:
                    continue
                yield rule, lines[start][0], " ".join(declaration.split())
    for lineno, code in lines:
        match = INCLUDE_RE.match(code)
        if not match:
            continue
        raw = match[1].replace("\\", "/")
        target = posixpath.normpath(posixpath.join(posixpath.dirname(name), raw))
        if name in LEGACY_CAMERA_USERS and raw == "starter_media_camera_policy.h":
            yield "CR-01", lineno, raw
        elif name in EXISTING_KV and raw == "xiaotai/port/kv.h":
            yield "CR-01", lineno, raw
        elif name == "hal/src/live_display.c" and (raw == "../../" + PPA_BACKEND or
                                                   (baseline and raw == "ppa_internal.h")):
            # The same HAL target compiles ppa_idf.c. Only migrate its existing edge to an explicit path.
            yield "PRIVATE", lineno, PPA_BACKEND
        elif ".." in raw.split("/") and foreign_private(name, target):
            yield "PRIVATE", lineno, target
        elif posixpath.normpath(raw) in private_headers:
            raw = posixpath.normpath(raw)
            owners = private_headers[raw]
            if target not in owners and all(classify_repo_path(name) != classify_repo_path(p)
                                            or foreign_private(name, p) for p in owners):
                yield "PRIVATE", lineno, raw


def source_search_paths(root, baseline_ref, index, found):
    linked_roots = set()
    shadows = defaultdict(set)
    excluded = {"product", "platforms", "third_party", "docs", "skills", "tools", "build", "output", "build-artifacts"}
    known = {*LAYERS, "boards", "tests", *excluded}
    if (root / ".git").exists():
        files = subprocess.check_output(
            ["git", "-C", str(root), "ls-files", "-z", "--cached", "--others", "--exclude-standard"])
        candidates = (Path(os.fsdecode(name)) for name in files.split(b"\0") if name)
    else:
        candidates = (path.relative_to(root) for path in root.rglob("*") if path.is_file() or path.is_symlink())
    private_headers = defaultdict(set)
    for path in candidates:
        parts = path.parts
        name = path.as_posix()
        if parts[0] in (*LAYERS, "boards") and not is_module_test_file(name):
            if path.name == "CMakeLists.txt" and (root / path).is_file():
                hits = list(cmake_private(name, read_text(root / path)))
                check_growth(root, baseline_ref, name, "构建", hits, lambda old: cmake_private(name, old), found)
            # Plugins have isolated include roots, checked separately by analysis_include.
            if (not name.startswith(PLUGIN_ROOT) and path.suffix.lower() in HEADER_SUFFIXES
                    and ("include" not in parts or classify_repo_path(name) == "port")):
                # A private search root can expose any suffix, e.g. esp-idf/ppa_internal.h.
                for offset in range(1, len(parts)):
                    private_headers["/".join(parts[offset:])].add(name)
        if parts[:2] == ("core", "media_plugins") and len(parts) >= 4:
            if plugin_shadow(path.as_posix(), index):
                shadows[parts[2]].update("/".join(parts[i:]) for i in range(3, len(parts)))
        elif parts[0] in LAYERS and ("include" in parts or "internal" in parts) and (root / path).is_symlink():
            for i, component in enumerate(parts):
                if component in ("include", "internal"):
                    linked_roots.add(root.joinpath(*parts[:i+1]))
        if (path.parts[0] not in known and not path.parts[0].startswith(".")
                and path.suffix.lower() in SOURCE_SUFFIXES):
            found.append(Finding("UNASSIGNED", "未归层", path.as_posix(), 0, "生产源码须先登记所属模块"))

    return linked_roots, shadows, private_headers


def check_sources(root: Path, *, policy=None, index=None, baseline_ref: str = LEDGER_BASELINE_REF) -> list[Finding]:
    found: list[Finding] = []
    if index is None:
        index = header_index(root)
    if policy is None:
        policy = load_policy(root, baseline_ref, found) if (root / POLICY_FILE).exists() else {}
    # 用仓库已登记的头位置还原 -I 搜索根，避免把不存在的同层路径当成已解析。
    include_dirs = sorted({owner.where[:-len(key)] for key, owner in index.items()
                           if owner.where.endswith("/include/" + key)})
    found.extend(check_hal_cmake(root))
    owners, uses = defaultdict(set), []
    sdk_exceptions = static_gates.sdk_exceptions(root)
    definitions = defaultdict(set)
    declarations = []
    linked_roots, shadows, private_headers = source_search_paths(root, baseline_ref, index, found)
    for top in [*LAYERS, "boards", "tests", "tools/tests"]:
        for path in source_files(root, top):
            name = rel(root, path)
            host_test = top in ("tests", "tools/tests")
            if host_test and any(p.startswith(".") for p in path.relative_to(root).parts):
                continue
            caller_mod = classify_repo_path(name)
            layer_label = MODULE_LABELS.get(caller_mod, LAYERS.get(top, top))
            text = read_text(path)
            is_test = host_test or is_module_test_file(name)
            portable_check = any(token in text for token in ("pthread_barrier", "epoll_", "eventfd",
                                                             "timerfd_", "signalfd", "inotify_",
                                                             "sigtimedwait", "pthread_condattr_setclock"))
            if is_test and not portable_check:
                continue
            lines = strip_c_comments(text)
            if portable_check:
                existing = Counter()
                if name in BARRIER_TESTS:
                    old = _git_run(root, "show", f"{baseline_ref}:{name}")
                    if old.returncode == 0:
                        existing.update(code for _, code, symbol in portability_hits(name, strip_c_comments(old.stdout))
                                        if symbol.startswith("pthread_barrier"))
                check_portability(name, lines, layer_label, found, existing)
            if is_test:
                continue
            hits = list(source_edges(name, lines, private_headers))
            check_growth(root, baseline_ref, name, layer_label, hits,
                         lambda old: source_edges(name, strip_c_comments(old), private_headers, baseline=True), found)
            if top == "app" or "extern" in text or "xiaotai_" in text:
                collect_externs(name, lines, layer_label, owners, uses)
            if not vendor_allowed(name, policy):
                for rule, line, symbol in static_gates.source_hits(name, lines, C_LITERAL, sdk_exceptions):
                    found.append(Finding(rule, layer_label, name, line, f"禁止直接使用 {symbol}"))

            plugin = caller_mod == "media_plugin"
            if plugin:
                parts = name.split("/")
                check_plugin_bindings(name, lines, layer_label, definitions, declarations, found)
                if path.suffix.lower() in {".h", ".hh", ".hpp", ".hxx", ".inc"} and plugin_shadow(name, index):
                    found.append(Finding("CR-01", layer_label, name, 0, "插件私有头不能遮蔽公共、系统或第三方头"))
                if (len(parts) < 4 or parts[2] in {"tests", "include", "internal", "src"} or
                        not re.fullmatch(r"[a-z][a-z0-9_-]*", parts[2])):
                    found.append(Finding("CR-01", layer_label, name, 0, "图像分析插件必须位于 core/media_plugins/<name>/ 下"))

            # CORE-C：② core/（含 core/media/）只收原生 C
            if top == "core" and path.suffix.lower() in CPP_SUFFIXES:
                found.append(Finding("CORE-C", layer_label, name, 0, "② 业务层只收原生 C，不收 C++ 文件"))

            # 1) 逐行扫描 #include
            for lineno, line in lines:
                match = INCLUDE_RE.match(line)
                if not match:
                    if (plugin or caller_mod == "assembly") and re.match(r"^\s*#\s*include(?:_next)?\b", line):
                        found.append(Finding("CR-01", layer_label, name, lineno, "需要可解析的直接头文件路径"))
                    continue
                raw_header = match.group(1).replace("\\", "/")
                header = analysis_include(root, path, raw_header, not match[0].endswith(">"),
                                          resolve_relative(root, path, raw_header), index, plugin,
                                          linked_roots, shadows)
                top_dir = include_target_dir(header)
                target_id = header

                # CR-04：TiRTC 头文件全仓仅限 net/rtc/tirtc/
                if TIRTC_HEADER_RE.search(header) and not name.startswith(TIRTC_DIR):
                    found.append(Finding(
                        "CR-04", layer_label, name, lineno,
                        f"TiRTC 头文件 {raw_header} 只能出现在 {TIRTC_DIR}",
                        target=raw_header,
                    ))
                    continue

                # CR-01 / CR-03：依赖矩阵与启动装配检查
                if (name in LEGACY_CAMERA_USERS and header == raw_header == "starter_media_camera_policy.h"
                        and header in index and index[header].module == "firmware"):
                    continue  # counted by source_edges against the trusted branch
                if (name in EXISTING_KV and header == raw_header == "xiaotai/port/kv.h") or (
                    name == "hal/src/live_display.c" and header == PPA_BACKEND and raw_header == "../../" + PPA_BACKEND
                ):
                    problem = None  # counted by source_edges against the trusted branch
                elif escapes_managed_prefix(raw_header):
                    problem = ("CR-01", f"{raw_header} 通过 .. 逸出受管头文件目录")
                else:
                    problem = check_include(caller_mod, name, text, header, index, policy)
                    # 引号优先取实际存在的本地头，尖括号直接搜索包含目录。
                    # 保留原路径检查，补查 -I 能命中的真实仓库路径（含头级禁用）。
                    if not problem and raw_header.startswith(("./", "../")) and (
                        match[0].endswith(">") or not (path.parent / raw_header).is_file()
                    ):
                        for directory in include_dirs:
                            candidate = posixpath.normpath(posixpath.join(directory, raw_header))
                            if candidate == header or candidate.startswith("../") or not (root / candidate).is_file():
                                continue
                            problem = check_include(caller_mod, name, text, candidate, index, policy)
                            if problem:
                                target_id = candidate
                                break
                if problem:
                    rule, msg = problem
                    found.append(Finding(rule, layer_label, name, lineno, msg, target=target_id))

                # CORE-C：C++ 标准库头
                if top == "core" and header in CPP_STD_HEADERS:
                    found.append(Finding(
                        "CORE-C", layer_label, name, lineno,
                        f"引用了 C++ 标准库 <{header}>",
                        target=header,
                    ))

                # VENDOR / CR-02 / CR-05：原厂 SDK / RTOS 头文件检查
                if VENDOR_RE.match(header) and top_dir is None:
                    if caller_mod == "drivers":
                        found.append(Finding(
                            "CR-05", layer_label, name, lineno,
                            f"⑥ 外设驱动禁止引用原厂 SDK 或 RTOS 头文件 {raw_header}",
                            target=raw_header,
                        ))
                    elif not vendor_allowed(name, policy):
                        rule = "CR-02" if caller_mod in ("assembly", "app", "core") or name.startswith("common/framework/") else "CR-05"
                        found.append(Finding(
                            rule, layer_label, name, lineno,
                            f"公开层禁止引用原厂头文件 {raw_header}：放到按芯片实现的子目录",
                            target=raw_header,
                        ))
                    elif caller_mod == "firmware" and GENERATED_BOARD_RE.match(name):
                        found.append(Finding(
                            "CR-01", layer_label, name, lineno,
                            f"生成板表禁止引用原厂头文件 {raw_header}",
                            target=raw_header,
                        ))

                # LVGL 仅属于 ① 界面与交互
                if caller_mod not in ("app", "contract", "firmware") and LVGL_RE.match(header):
                    found.append(Finding(
                        "CR-01", layer_label, name, lineno,
                        f"界面库 {raw_header} 只属于 ① 界面与交互",
                        target=raw_header,
                    ))

            # 2) 剥离注释后逐行扫描符号与字面量（CR-02 / CR-03 / CR-04 / CR-06 / FR-HAL-03）
            in_cr02_scope = caller_mod in ("assembly", "app", "core", "media_plugin") or name.startswith("common/framework/")
            in_cr03_scope = caller_mod not in NET_MODULES and caller_mod not in ("port", "port_public")
            in_hal_port_public = (
                path.suffix.lower() == ".h"
                and (name.startswith("hal/include/") or name.startswith("port/include/"))
            )
            in_cr06_ui_scope = caller_mod == "app"
            in_cr06_fw_api_scope = (
                caller_mod == "firmware"
                and not GENERATED_BOARD_RE.match(name)
            )

            scan_hardware = in_cr02_scope and ("ppa" in text.lower() or "dma2d" in text.lower())
            for lineno, code in lines:
                if scan_hardware:
                    for match in L1_HARDWARE.finditer(code):
                        found.append(Finding("CR-02", layer_label, name, lineno,
                                             f"禁止硬件私有词：{match[1]}", target=match[1]))
                if not code.strip():
                    continue
                is_include_line = INCLUDE_RE.match(code) is not None

                if plugin and not is_include_line:
                    tokens = C_LITERAL.sub(" ", code)
                    for symbol in re.findall(r"\bxiaotai_\w+", tokens):
                        if symbol not in PLUGIN_SYMBOLS:
                            found.append(Finding("CR-01", layer_label, name, lineno,
                                                 f"图像分析插件不得使用契约外符号 {symbol}", target=symbol))
                    for match in re.finditer(r"\b(?:thrd_|pthread_)\w+", tokens):
                        found.append(Finding("CR-01", layer_label, name, lineno,
                                             f"图像分析插件不能使用线程原语 {match[0]}", target=match[0]))

                # CR-02：①②③ 芯片名、器件型号、RTOS、原厂 API（#include 行已在上面扫描）
                if in_cr02_scope and not is_include_line:
                    for m in CR02_SOURCE_RE.finditer(code):
                        tok = m.group(1)
                        found.append(Finding(
                            "CR-02", layer_label, name, lineno,
                            f"源码严禁出现芯片、器件型号、RTOS 或原厂 API：{tok}",
                            target=tok,
                        ))

                # CR-03：④a 之外严禁云端 REST 路径、MQTT Topic 与裸透传/底层传输符号
                if in_cr03_scope and not is_include_line:
                    for m in CR03_PATH_RE.finditer(code):
                        val = m.group(1)
                        found.append(Finding(
                            "CR-03", layer_label, name, lineno,
                            f"④a 之外严禁拼接云端 HTTP 路径 {val}",
                            target=val,
                        ))
                    for m in CR03_TOPIC_RE.finditer(code):
                        val = m.group(1)
                        found.append(Finding(
                            "CR-03", layer_label, name, lineno,
                            f"④a 之外严禁拼接 MQTT Topic {val}",
                            target=val,
                        ))
                    for m in CR03_PASSTHROUGH_SYM_RE.finditer(code):
                        sym = m.group(1)
                        found.append(Finding(
                            "CR-03", layer_label, name, lineno,
                            f"④a 之外严禁调用裸透传符号 {sym}",
                            target=sym,
                        ))
                    for m in CR03_TRANSPORT_SYM_RE.finditer(code):
                        sym = m.group(1)
                        found.append(Finding(
                            "CR-03", layer_label, name, lineno,
                            f"④a 之外严禁直接调用底层传输符号 {sym}",
                            target=sym,
                        ))

                # CR-04：全仓仅 net/rtc/tirtc/ 可调用 TiRtc* 符号
                if not name.startswith(TIRTC_DIR) and not is_include_line:
                    for m in TIRTC_SYMBOL_RE.finditer(code):
                        sym = m.group(1)
                        found.append(Finding(
                            "CR-04", layer_label, name, lineno,
                            f"TiRTC 符号 {sym} 只能出现在 {TIRTC_DIR}",
                            target=sym,
                        ))

                # CR-06：① 严禁直接操作文件、网络、HAL/NET
                if in_cr06_ui_scope and not is_include_line:
                    for m in CR06_FS_NET_SYM_RE.finditer(code):
                        sym = m.group(1)
                        found.append(Finding(
                            "CR-06", layer_label, name, lineno,
                            f"① 界面与交互严禁直接调用文件或网络原语 {sym}()",
                            target=sym,
                        ))
                    for m in CR06_DIRECT_API_RE.finditer(code):
                        sym = m.group(1)
                        found.append(Finding(
                            "CR-06", layer_label, name, lineno,
                            f"① 界面与交互严禁直接调用外设或网络接口 {sym}()",
                            target=sym,
                        ))
                elif in_cr06_fw_api_scope and not is_include_line:
                    for m in CR06_DIRECT_API_RE.finditer(code):
                        sym = m.group(1)
                        found.append(Finding(
                            "CR-06", layer_label, name, lineno,
                            f"启动装配外严禁直接调用外设或网络接口 {sym}()",
                            target=sym,
                        ))

                # FR-HAL-03：⑤ 与 ⑦ 公开头严禁原厂 SDK 类型名
                if in_hal_port_public and not is_include_line:
                    for m in HAL_PORT_VENDOR_TYPE_RE.finditer(code):
                        tname = m.group(1)
                        found.append(Finding(
                            "FR-HAL-03", layer_label, name, lineno,
                            f"⑤/⑦ 公开头严禁泄露原厂 SDK 类型 {tname}",
                            target=tname,
                        ))

    check_externs(owners, uses, found)
    # Resolve after every .c in the plugin has contributed its external definitions.
    for name, line, symbol in declarations:
        if symbol not in PLUGIN_SYMBOLS and symbol not in definitions[name.split("/")[2]]:
            found.append(Finding("CR-01", MODULE_LABELS["media_plugin"], name, line,
                                 f"插件引用了未在本插件或公开契约定义的符号 {symbol}", target=symbol))
    return found


def official_tirtc_prefixes(root: Path) -> tuple[str, ...]:
    """从 net/rtc/sources.json 读取官方 TiRTC 下载源前缀。"""
    for candidate in (root / "net" / "rtc" / "sources.json", REPO_ROOT / "net" / "rtc" / "sources.json"):
        if candidate.is_file():
            try:
                data = json.loads(candidate.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                continue
            prefixes = tuple(
                value.strip()
                for key in ("release", "component")
                if isinstance(value := data.get(key), str) and value.strip().startswith("https://")
            )
            if prefixes:
                return prefixes
    return (
        "https://repo-sdk.tange-ai.com/repository/tirtc-sdks/releases",
        "https://github.com/tangeai/tirtc-esp-component",
    )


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
    allowed_prefixes = official_tirtc_prefixes(root)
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
                if source_note is None and note.is_file():
                    note_text = read_text(note)
                    if any(prefix in note_text for prefix in allowed_prefixes):
                        source_note = note
            if directory == base:
                break
            directory = directory.parent
        if source_note is None:
            found.append(Finding(
                rule, layer, name, 0,
                "二进制库缺官网来源说明（SOURCE.md、VERSION.md 或 sources.json，须含官方 TiRTC 下载源）",
                target=name,
            ))
        if sums_entry is None:
            found.append(Finding(rule, layer, name, 0, "二进制库没有登记在 SHA256SUMS.txt 里", target=name))
        else:
            actual = hashlib.sha256(path.read_bytes()).hexdigest()
            if actual != sums_entry[1]:
                found.append(Finding(
                    rule, layer, name, 0,
                    f"SHA-256 与 {rel(root, sums_entry[0])} 登记的不一致",
                    target=name,
                ))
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
    boards_dir = root / "boards"
    if not boards_dir.is_dir():
        return boards
    for path in sorted(boards_dir.glob("*/*/board.json")):
        data = load_json(root, path, "BOARD", "⑤ 板级", found)
        if not isinstance(data, dict):
            continue
        name = rel(root, path)
        for doc, line, message in static_gates.board_conflicts(root, path, data):
            found.append(Finding("BOARD-DOC", "⑤ 板级", rel(root, doc), line, message))
        version = data.get("schema_version")
        if "wiring" in data or data.get("project_dir") == board_registry.GENERIC_APP:
            try:
                board_registry.validate_manifest(root, path, data, {}, {})
                if path.with_name("board.c").exists():
                    raise ValueError("wiring replaces board.c; only explicit board_hooks.c is allowed")
                if path.with_name("board_hooks.c").exists() and not data["wiring"].get("hooks"):
                    raise ValueError("board_hooks.c requires wiring.hooks")
            except ValueError as exc:
                found.append(Finding("BOARD", "⑤ 板级", name, 0, str(exc)))
        # CR-05：boards/*/*/board.c 属手写整板实现，禁止（特殊硬件走 wiring.hooks + board_hooks.c）
        board_c = path.with_name("board.c")
        if board_c.is_file():
            found.append(Finding(
                "CR-05", "⑤ 板级", rel(root, board_c), 0,
                "禁止手写整板 board.c；新板只填 board.json（特殊电路走 wiring.hooks + board_hooks.c）",
                target="board.c",
            ))
        for trail, key, _ in walk_keys(data):
            top_level = "." not in trail and "[" not in trail
            if key in LEGACY_VARIANT_PRODUCT_KEYS:
                if not (isinstance(version, int) and version <= 1 and trail.startswith("variants[")):
                    found.append(Finding("BOARD", "⑤ 板级", name, 0,
                                         f"{trail} 是产品选择，3.0 清单要写进 product.json"))
            elif key in BOARD_PRODUCT_KEYS and (top_level or not trail.startswith("variants[")):
                found.append(Finding("BOARD", "⑤ 板级", name, 0,
                                     f"{trail} 是产品字段，board.json 只写硬件事实"))
            elif key and BOARD_TOGGLE_RE.search(key) and trail not in {
                "sdk_managed.audio.amp.enable_pin", "sdk_managed.audio.amp.enable_active_low",
            }:
                found.append(Finding("BOARD", "⑤ 板级", name, 0,
                                     f"{trail} 像业务功能开关，应写进 product.json"))
        tier = data.get("tier")
        if tier is not None and tier not in TIER_ORDER:
            found.append(Finding("BOARD", "⑤ 板级", name, 0, f"tier 只能是 T1、T2、T3，实际是 {tier!r}"))
        if isinstance(data.get("id"), str):
            if data["id"] in boards:
                found.append(Finding("BOARD", "⑤ 板级", name, 0, f"板卡 ID {data['id']} 重复"))
            boards[data["id"]] = data
    return boards


def check_products(root: Path, boards: dict[str, dict], found: list[Finding]) -> None:
    registry = load_interaction_registry(root)
    names = {value.lower() for board in boards.values() for field in ("id", "vendor", "model", "target")
             if isinstance(value := board.get(field), str) and value}
    hardware = re.compile(r"(?<![a-z0-9])(?:" + "|".join(map(re.escape, sorted(names))) + r")(?![a-z0-9])",
                          re.IGNORECASE) if names else None
    products_dir = root / "products"
    if not products_dir.is_dir():
        return
    for path in sorted(products_dir.rglob("*.json")):
        name = rel(root, path)
        if path.name != "product.json" or path.parent.parent != products_dir:
            found.append(Finding("PRODUCT", "① 产品清单", name, 0, "产品清单必须位于 products/<id>/product.json"))
            continue
        prior = len(found)
        data = load_json(root, path, "PRODUCT", "① 产品清单", found)
        if len(found) != prior:
            continue
        if CHIP_VALUE_RE.search(path.parent.name) or CR02_PRODUCT_EXTRA_RE.search(path.parent.name):
            found.append(Finding("PRODUCT", "① 产品清单", name, 0, "P2 产品目录不能含硬件名"))
        for trail, key, value in walk_keys(data):
            if hardware and any(isinstance(text, str) and hardware.search(text) for text in (key, value)):
                found.append(Finding("PRODUCT", "① 产品清单", name, 0, f"P2 {trail} 含已登记的板卡、厂商或芯片名"))
            if any(isinstance(text, str) and CR02_PRODUCT_EXTRA_RE.search(text) for text in (key, value)):
                found.append(Finding("CR-02", "① 产品清单", name, 0, f"P2 {trail} 含芯片、器件型号、RTOS 或原厂 API 名"))
        for message in validate_product(data, path.parent.name, registry):
            found.append(Finding("PRODUCT", "① 产品清单", name, 0, message))


GENERATOR = "tools/generate_3_0_config.py"
SHARED_PRODUCT_PATHS = ("common/", "core/", "net/", "app/ui_core/", "app/status_panel/",
                        "app/lua_ui/", "assembly/", "firmware/", "hal/", "port/", "tools/firmware/")
PRODUCT_MACRO = re.compile(r"\bXIAOTAI_(?:PRODUCT|FEATURE)_[A-Z0-9_]+\b")
PRODUCT_BRAND = re.compile(r"""(?i:xiaotai\.chat|ep-open\.tangeopen\.com)|XiaoTai-|["']小钛["']|小钛""" + "伴侣")
PRODUCT_FIELD = (r"""(?:\b(?:home|home_app|product_id|XIAOTAI_PRODUCT_(?:ID|HOME))\b|\[['"](?:id|home)['"]\]|"""
                 r"""\.get\(\s*['"](?:id|home)['"]\s*\)|"\$\{XIAOTAI_PRODUCT_(?:ID|HOME)\}")""")
PRODUCT_NAME = r"""['"][a-z][a-z0-9_-]*['"]"""
PRODUCT_COMPARISON = re.compile(
    rf"{PRODUCT_FIELD}\s*(?:==|!=|~=|STREQUAL)\s*{PRODUCT_NAME}|"
    rf"{PRODUCT_NAME}\s*(?:==|!=|~=|STREQUAL)\s*[\w.>\-]*{PRODUCT_FIELD}|"
    rf"\b(?:str(?:case)?cmp|strcmpi)\s*\(\s*(?:[\w.>\-]*{PRODUCT_FIELD}\s*,\s*{PRODUCT_NAME}|"
    rf"{PRODUCT_NAME}\s*,\s*[\w.>\-]*{PRODUCT_FIELD})", re.I)


def generated_product_macros(root):
    """Union actual emitted names and literal keys from optional/standalone branches."""
    macros = set()
    for name in (GENERATOR, "tools/firmware/product_build.py"):
        if not (root / name).is_file():
            continue
        source = read_text(root / name)
        macros.update("XIAOTAI_" + key for key in re.findall(
            r"""\(\s*["']((?:PRODUCT|FEATURE)_[A-Z0-9_]+)["']\s*,""", source))
        macros.update(re.findall(r"(?:#define\s+|set\()(XIAOTAI_(?:PRODUCT|FEATURE)_[A-Z0-9_]+)\b", source))
    if (root / GENERATOR).is_file() and (root / "VERSION").is_file():
        import generate_3_0_config as gen

        for _, board, product, _ in gen.all_jobs(root, check=True):
            files = gen.render(root, board, product)
            for key in (gen.HEADER_NAME, gen.CMAKE_NAME):
                macros.update(re.findall(r"(?:#define\s+|set\()(XIAOTAI_(?:PRODUCT|FEATURE)_[A-Z0-9_]+)\b",
                                         files[key].decode()))
    return macros - {"XIAOTAI_PRODUCT_CONFIG_H"}


CMAKE_TOKENS = re.compile(
    r'"(?:\\.|[^"\\])*"|#?\[(=*)\[.*?\]\1\]|#[^\n]*|(?i:\bset\s*\(\s*XIAOTAI_\w+)', re.S)


def cmake_token_reads(match):
    # Quoted strings may contain both '#' and variable references. Bracket
    # arguments, comments and set() destinations contribute no reads.
    if not match[0].startswith('"'):
        return " "
    return " " + " ".join(re.findall(r"\\.|\$\{(XIAOTAI_\w+)\}", match[0])) + " "


def product_consumers(source, cmake):
    if cmake:
        code = CMAKE_TOKENS.sub(cmake_token_reads, source)
    else:
        code = "\n".join(line for _, line in strip_c_comments(source))
        code = re.sub(r'(?m)"(?:\\.|[^"\\])*"|^\s*#\s*(?:define|undef)\s+\w+', "", code)
    return PRODUCT_MACRO.findall(code)


def product_violations(root):
    import generate_3_0_config as gen

    # These checked-in files are product data, verified byte for byte by --all --check.
    generated_policy = {root / out / gen.POLICY_NAME for _, _, out in gen.TARGETS}
    used = set()
    paths = [root / GENERATOR]
    for top in (*LAYERS, "tools/firmware"):
        paths.extend((root / top).rglob("*"))
    for path in sorted(paths):
        name = rel(root, path)
        is_c = path.suffix.lower() in SOURCE_SUFFIXES
        cmake = path.name == "CMakeLists.txt" or path.suffix == ".cmake"
        if not (is_c or cmake or path.suffix in {".py", ".lua"} or path.name.startswith("Kconfig")):
            continue
        parts = path.relative_to(root).parts
        if (not path.is_file() or path in generated_policy or is_module_test_file(name)
                or (parts[0] in ("assembly", "firmware", "tools") and "tests" in parts)
                or path.stem.endswith("_test") or path.stem.startswith("test_")):
            continue
        source = read_text(path)
        shared = name == GENERATOR or name.startswith(SHARED_PRODUCT_PATHS)
        if shared and (PRODUCT_BRAND.search(source) or PRODUCT_COMPARISON.search(source)):
            if is_c:
                source = "\n".join(line for _, line in strip_c_comments(source))
            lines = source.splitlines()
            for regex in (PRODUCT_BRAND, PRODUCT_COMPARISON):
                for match in regex.finditer(source):
                    index = source.count("\n", 0, match.start())
                    code = " ".join(lines[index:index + 1 + match.group().count("\n")])
                    yield Finding("M-PROD-1", "共享底座", name, index + 1, code.strip())
        if (is_c or cmake) and "generated" not in parts and PRODUCT_MACRO.search(source):
            used.update(product_consumers(source, cmake))
    for macro in sorted(generated_product_macros(root) - used):
        yield Finding("M-PROD-2", "产品生成器", GENERATOR, 0, macro)


def check_product_policy(root, baseline_ref):
    """Match each legacy line or macro once. Moving, duplicating or retiring a hit requires review."""
    path = root / PRODUCT_LEDGER
    issues = []
    grants = Counter()
    try:
        if path.exists():
            raw = path.read_bytes()
            trusted, _, error = _load_trusted_baseline(root, raw, baseline_ref, ledger=PRODUCT_LEDGER,
                                                       bootstrap=PRODUCT_BOOTSTRAP_SHA256)
            if error:
                raise ValueError(error)
            rows = json.loads(raw)
            if not isinstance(rows, list):
                raise ValueError("产品台账必须是数组")
            remaining = {(item["rule"], item["path"], item["match"]) for item in trusted}
            for row in rows:
                if not isinstance(row, dict) or set(row) != {"rule", "path", "match", "issue"}:
                    raise ValueError(f"产品台账字段不合法：{row}")
                if type(row["issue"]) is not int or row["issue"] <= 0:
                    raise ValueError(f"产品台账 issue 必须为正整数：{row}")
                key = row["rule"], row["path"], row["match"]
                if key not in remaining:
                    raise ValueError(f"产品台账只允许删除或转挂 issue，禁止新增、替换或重复登记：{row}")
                remaining.remove(key)
                grants[key] += 1
    except (ValueError, TypeError, KeyError, OSError) as exc:
        issues.append(Finding("POLICY", "产品台账", PRODUCT_LEDGER, 0, str(exc)))
    try:
        for hit in product_violations(root):
            key = (hit.rule, hit.path, hit.message)
            if grants[key]:
                grants[key] -= 1
            else:
                issues.append(hit)
    except (ValueError, OSError) as exc:
        issues.append(Finding("M-PROD-2", "产品生成器", GENERATOR, 0, str(exc)))
    for rule, name, match in grants.elements():
        issues.append(Finding(rule, "产品台账", PRODUCT_LEDGER, 0, f"请删除已清理的存量：{name} {match}"))
    return issues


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


# ---------------------------------------------------------------------------
# R7：存量例外台账（tools/3_0_boundary_exceptions.json）与受信基线校验
# ---------------------------------------------------------------------------

def _has_wildcard(value: str) -> bool:
    return any(ch in value for ch in ("*", "?", "["))


def _ledger_entry_key(entry: dict) -> tuple[str, ...]:
    path = entry.get("path", "")
    if isinstance(path, str) and path.endswith("/"):
        return ("dir", str(entry.get("rule", "")), path)
    return ("file", str(entry.get("rule", "")), str(path), str(entry.get("target", "")))


def _validate_ledger_entry(
    root: Path,
    idx: int,
    entry: object,
    *,
    legacy_dirs: dict[str, int],
    allow_pending_issue: bool = False,
) -> list[str]:
    errors: list[str] = []
    if not isinstance(entry, dict):
        return [f"第 {idx} 项必须是 JSON 对象"]

    rule = entry.get("rule")
    if not isinstance(rule, str) or _has_wildcard(rule) or rule not in VALID_LEDGER_RULES:
        errors.append(f"第 {idx} 项 rule 非法（{rule!r}），禁止通配")

    path = entry.get("path")
    if not isinstance(path, str) or not path.strip() or _has_wildcard(path) or path.startswith("/") or ".." in path.split("/"):
        errors.append(f"第 {idx} 项 path 非法（{path!r}），禁止通配或相对穿越")
        is_dir = False
    else:
        is_dir = path.endswith("/")

    reason = entry.get("reason")
    if not isinstance(reason, str) or not reason.strip():
        errors.append(f"第 {idx} 项缺少非空 reason")

    remove_when = entry.get("remove_when")
    if not isinstance(remove_when, str) or not remove_when.strip():
        errors.append(f"第 {idx} 项缺少非空 remove_when")

    issue = entry.get("issue")
    if isinstance(issue, bool):
        errors.append(f"第 {idx} 项 issue 不能是布尔值")
    elif isinstance(issue, int):
        if issue <= 0 or issue == 169:
            errors.append(f"第 {idx} 项 issue 非法（{issue!r}），迁移 issue 不能为 0 或 169")
    elif issue == "待建":
        if not allow_pending_issue:
            errors.append(f"第 {idx} 项非引导台账禁止使用“待建”，请填写有效正整数迁移 issue（非 169）")
    else:
        errors.append(f"第 {idx} 项 issue 必须是正整数迁移 issue（非 169），实际 {issue!r}")

    if is_dir:
        if path not in legacy_dirs:
            errors.append(f"第 {idx} 项目录条目 {path} 不在允许按目录登记的 2.x 存量清单中")
        elif isinstance(issue, int) and issue != legacy_dirs[path]:
            errors.append(f"第 {idx} 项目录条目 {path} 的迁移 issue 应为 #{legacy_dirs[path]}，实际 #{issue}")
        if "target" in entry and (not isinstance(entry["target"], str) or _has_wildcard(entry["target"])):
            errors.append(f"第 {idx} 项 target 非法")
    else:
        target = entry.get("target")
        if not isinstance(target, str) or not target.strip() or _has_wildcard(target):
            errors.append(f"第 {idx} 项缺少非空且无通配符的 target（{target!r}）")
        count = entry.get("count")
        if type(count) is not int or count < 1:
            errors.append(f"第 {idx} 项 count 必须是正整数，实际 {count!r}")
        if is_assembly_entry_forbidden_in_ledger(root, entry):
            errors.append(f"第 {idx} 项 {path} ({target}) 属于启动装配路径许可范围，不得写入台账")

    return errors


def _git_run(root: Path, *args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        ["git", "-C", str(root), *args],
        capture_output=True,
        text=True,
        encoding="utf-8",
        check=False,
    )


def _resolve_trusted_baseline_ref(root: Path, baseline_ref: str) -> str | None:
    """解析目标分支的受信基线 ref；在 CI 浅克隆缺失 origin/3.0 时尝试只读拉取到 FETCH_HEAD。"""
    check = _git_run(root, "rev-parse", "--verify", "--quiet", baseline_ref)
    if check.returncode == 0:
        return baseline_ref
    if baseline_ref == LEDGER_BASELINE_REF:
        remote = _git_run(root, "remote", "get-url", "origin")
        if remote.returncode == 0 and remote.stdout.strip():
            fetched = _git_run(root, "fetch", "--no-tags", "--depth=1", "origin", "3.0")
            if fetched.returncode == 0:
                return "FETCH_HEAD"
        if os.environ.get("GITHUB_REF") == "refs/heads/3.0":
            head = _git_run(root, "rev-parse", "--verify", "--quiet", "HEAD")
            if head.returncode == 0:
                return "HEAD"
    return None


def _load_trusted_baseline(
    root: Path,
    ledger_bytes: bytes,
    baseline_ref: str = LEDGER_BASELINE_REF,
    *,
    ledger: str = EXCEPTION_LEDGER,
    bootstrap: str = BOOTSTRAP_LEDGER_SHA256,
) -> tuple[list[dict] | None, bool, str | None]:
    """读取目标分支（origin/3.0）上的受信台账基线。

    返回 (baseline_entries, is_bootstrap, error_message)：
    - 若目标分支已有台账，返回其解析结果（is_bootstrap=False）；
    - 若目标分支历史上曾有台账但已删除，视为退役（返回 [], False, None）；
    - 若目标分支从未存在台账且当前台账 SHA-256 精确匹配受保护的 BOOTSTRAP_LEDGER_SHA256，
      则允许首个引入 PR 建立初始基线（is_bootstrap=True）；否则拒绝。
    """
    ref = _resolve_trusted_baseline_ref(root, baseline_ref)
    if ref is None:
        return None, False, f"无法解析受信基线 {baseline_ref}，拒绝信任工作区台账"

    shown = _git_run(root, "show", f"{ref}:{ledger}")
    if shown.returncode == 0:
        try:
            data = json.loads(shown.stdout)
        except ValueError as exc:
            return None, False, f"受信基线 {ref}:{ledger} 不是合法 JSON：{exc}"
        if not isinstance(data, list):
            return None, False, f"受信基线 {ref}:{ledger} 根节点必须是列表"
        return data, False, None

    # 目标分支当前没有台账：核对历史上是否曾存在（防止全量退役删除后借首次引导漏洞重新引入）
    hist = _git_run(root, "log", "-n", "1", "--format=%H", ref, "--", ledger)
    if hist.returncode:
        return None, False, f"无法检查 {ref}:{ledger} 的退役记录"
    if hist.stdout.strip():
        return [], False, None

    # 目标分支从未存在台账：仅放行 SHA-256 与受保护代码常量精确一致的首个引导台账
    actual_sha = hashlib.sha256(ledger_bytes).hexdigest()
    if bootstrap and actual_sha == bootstrap:
        try:
            data = json.loads(ledger_bytes.decode("utf-8"))
        except ValueError as exc:
            return None, False, f"引导台账 JSON 非法：{exc}"
        if not isinstance(data, list):
            return None, False, "引导台账根节点必须是列表"
        return data, True, None

    return None, False, (
        f"受信基线 {baseline_ref} 上不存在 {ledger}，"
        "不允许私自新增例外台账（仅受保护的首个基线 PR 可建立初始台账）"
    )


def apply_exception_ledger(
    root: Path,
    raw_findings: list[Finding],
    policy,
    baseline_ref: str = LEDGER_BASELINE_REF,
) -> list[Finding]:
    """R7：按受信基线校验台账并过滤已登记存量，未同步删除或超量使用均判失败。"""
    ledger_path = root / EXCEPTION_LEDGER
    if not ledger_path.is_file():
        return list(raw_findings)

    ledger_findings: list[Finding] = []
    try:
        ledger_bytes = ledger_path.read_bytes()
        entries = json.loads(ledger_bytes.decode("utf-8"))
    except (OSError, ValueError) as exc:
        ledger_findings.append(Finding("LEDGER", "规则", EXCEPTION_LEDGER, 0, f"台账不是合法 JSON：{exc}"))
        return ledger_findings + list(raw_findings)

    if not isinstance(entries, list):
        ledger_findings.append(Finding("LEDGER", "规则", EXCEPTION_LEDGER, 0, "台账根节点必须是 JSON 数组"))
        return ledger_findings + list(raw_findings)

    # 1) 读取并校验受信基线（origin/3.0）
    baseline_entries, is_bootstrap, base_err = _load_trusted_baseline(root, ledger_bytes, baseline_ref=baseline_ref)

    # 2) 校验当前台账元数据与重复键（非引导台账禁止“待建”）
    legacy_dirs = {item["scope"]["path"]: item["issue"] for item in policy.get("legacy_dir", ())}
    seen_keys: set[tuple[str, ...]] = set()
    valid_entries: list[dict] = []
    for idx, entry in enumerate(entries, 1):
        errs = _validate_ledger_entry(root, idx, entry, legacy_dirs=legacy_dirs, allow_pending_issue=is_bootstrap)
        if errs:
            for msg in errs:
                ledger_findings.append(Finding("LEDGER", "规则", EXCEPTION_LEDGER, 0, msg))
            continue
        key = _ledger_entry_key(entry)
        if key in seen_keys:
            ledger_findings.append(Finding("LEDGER", "规则", EXCEPTION_LEDGER, 0, f"台账存在重复条目：{key}"))
            continue
        seen_keys.add(key)
        valid_entries.append(entry)

    if base_err is not None:
        ledger_findings.append(Finding("LEDGER", "规则", EXCEPTION_LEDGER, 0, base_err))
        return ledger_findings + list(raw_findings)

    baseline_map: dict[tuple[str, ...], dict] = {}
    for item in baseline_entries or []:
        if isinstance(item, dict):
            baseline_map[_ledger_entry_key(item)] = item

    # 3) 只许删不许增，不许增长 count，不许等量替换，不许重引入，仅允许转挂合法 issue 和下调文件 count
    approved_entries: list[dict] = []
    for entry in valid_entries:
        key = _ledger_entry_key(entry)
        base_entry = baseline_map.get(key)
        if base_entry is None:
            ledger_findings.append(Finding(
                "LEDGER", "规则", EXCEPTION_LEDGER, 0,
                f"禁止新增、替换或重新引入已退役的台账条目（基线 {baseline_ref} 无此项）：{key}",
            ))
            continue
        file_entry = not entry["path"].endswith("/")
        changed = changed_grant_fields(entry, base_entry, file_entry=file_entry)
        if changed:
            ledger_findings.append(Finding(
                "LEDGER", "规则", EXCEPTION_LEDGER, 0,
                f"禁止修改基线台账条目的 {', '.join(changed)}：{key}",
            ))
            continue
        if file_entry:
            base_count = base_entry.get("count")
            if type(base_count) is not int or entry["count"] > base_count:
                ledger_findings.append(Finding(
                    "LEDGER", "规则", EXCEPTION_LEDGER, 0,
                    f"台账条目 {entry['path']} ({entry['target']}) 次数禁止增长：{base_count} -> {entry['count']}",
                ))
                continue
        approved_entries.append(entry)

    # 4) 匹配并过滤存量越界，同时检查存量清除/减少后是否同步更新台账
    suppressed_indices: set[int] = set()

    # 4a) 目录条目：严格按登记的 rule 匹配，不做跨规则豁免；未匹配到任何同规则发现即判过期
    for entry in approved_entries:
        if not entry["path"].endswith("/"):
            continue
        dir_prefix = entry["path"]
        dir_rule = entry["rule"]
        matched_any = False
        for i, f in enumerate(raw_findings):
            if f.rule == dir_rule and f.path.startswith(dir_prefix):
                suppressed_indices.add(i)
                matched_any = True
        if not matched_any:
            ledger_findings.append(Finding(
                "LEDGER", "规则", EXCEPTION_LEDGER, 0,
                f"目录条目 {dir_rule} {dir_prefix} 未匹配到任何同规则存量越界，视为过期，请同步删除",
            ))

    # 4b) 文件条目（rule + path + target + count）
    by_key: dict[tuple[str, str, str], list[int]] = defaultdict(list)
    for i, f in enumerate(raw_findings):
        if i in suppressed_indices:
            continue
        by_key[(f.rule, f.path, f.target)].append(i)

    for entry in approved_entries:
        if entry["path"].endswith("/"):
            continue
        fkey = (entry["rule"], entry["path"], entry["target"])
        indices = by_key.get(fkey, [])
        actual = len(indices)
        expected = entry["count"]
        if actual == 0:
            ledger_findings.append(Finding(
                "LEDGER", "规则", EXCEPTION_LEDGER, 0,
                f"存量越界已清除，请同步删除台账条目：{entry['rule']} {entry['path']} ({entry['target']})",
            ))
        elif actual < expected:
            ledger_findings.append(Finding(
                "LEDGER", "规则", EXCEPTION_LEDGER, 0,
                f"存量越界次数已降至 {actual}（台账登记 {expected}），请同步下调台账 count：{entry['rule']} {entry['path']} ({entry['target']})",
            ))
            for idx in indices:
                suppressed_indices.add(idx)
        else:
            # actual >= expected：只豁免登记的 expected 处；超出部分（actual > expected）保持报出
            for idx in indices[:expected]:
                suppressed_indices.add(idx)

    remaining = [f for i, f in enumerate(raw_findings) if i not in suppressed_indices]
    return ledger_findings + remaining


def run_checks(root: Path, *, use_exceptions: bool = True, baseline_ref: str = LEDGER_BASELINE_REF) -> list[Finding]:
    found = check_layout(root)
    if (root / ".git").exists():
        baseline_ref = _resolve_trusted_baseline_ref(root, baseline_ref) or baseline_ref
    policy = load_policy(root, baseline_ref, found)
    index = header_index(root, found)
    found += check_sources(root, baseline_ref=baseline_ref, policy=policy, index=index)
    found += check_rtc_package(root, root / "net" / "rtc", "RTC", "④a 云服务与传输")
    boards = load_board_manifests(root, found)
    check_products(root, boards, found)
    found += check_product_policy(root, baseline_ref)
    try:
        for anchor in static_gates.protected_anchors(root):
            found.append(Finding("RETIREMENT-HEADER", "规则", "tools/3_0_dual_track_ledger.json", 0,
                                 f"双轨退役不得锚定受保护公开头：{anchor}"))
    except (ValueError, TypeError, AttributeError) as exc:
        found.append(Finding("RETIREMENT-HEADER", "规则", "tools/3_0_dual_track_ledger.json", 0, str(exc)))
    found += check_skills(root)
    found += check_docs(root)
    if use_exceptions:
        return apply_exception_ledger(root, found, policy, baseline_ref=baseline_ref)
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
        rtc += check_rtc_package(root, base, "RTC", "④a 云服务与传输")
    lines.append(f"platforms/*/third_party/tirtc 按 net/rtc 规则缺来源或哈希 {len(rtc)} 项" + ("：" if rtc else ""))
    lines += [f"  {item.path} {item.message}" for item in rtc]
    return lines


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="小钛 3.0 分层边界检查（PRD v2.1 七层与模块依赖矩阵）")
    parser.add_argument("--root", type=Path, default=REPO_ROOT,
                        help="仓库根目录（默认是本脚本所在仓库）")
    parser.add_argument("--audit-legacy", action="store_true",
                        help="另外统计 2.x 存量目录的迁移待办，只报告、不影响结果")
    parser.add_argument("--no-exceptions", action="store_true",
                        help="忽略例外台账，报告全部原始存量越界")
    parser.add_argument("--baseline-ref", default=LEDGER_BASELINE_REF,
                        help=f"例外台账受信基线 Git 引用（默认 {LEDGER_BASELINE_REF}）")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    findings = run_checks(root, use_exceptions=not args.no_exceptions, baseline_ref=args.baseline_ref)
    if root == REPO_ROOT and not findings and not args.no_exceptions:
        try:
            board_smoke.smoke(root)
        except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
            findings.append(Finding("BOARD", "⑤ 板级", "boards", 0, f"声明式新板编译失败: {exc}"))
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
