# SPDX-License-Identifier: MIT
"""从仓库现有事实里读出可选内容，供首次使用向导展示。

只读仓库，不写仓库。板表、产品、功能、形态、插件规则直接用仓库自己的 Python 模块；页面从固件源码的
页面枚举和绘制函数读出；人话说明来自 assets/copy.json。读到但没有说明的条目照样列出，并进入缺口清单。
"""
from __future__ import annotations

import base64
import hashlib
import importlib
import itertools
import json
import os
import re
import subprocess
import sys
from pathlib import Path
from typing import Any

sys.dont_write_bytecode = True

SKILL = Path(__file__).resolve().parents[1]
COPY = SKILL / "assets" / "copy.json"
MARKERS = ("tools/firmware/product_registry.py", "tools/generate_3_0_config.py", "products", "boards")

ESP_UI = "platforms/esp-idf/components/starter_product/src/starter_product.c"
LIVE = "app/status_panel/src/live_screen.c"
COMPANION = "app/companion_ui/src/companion_ui.c"
COMPANION_PAGES = "app/companion_ui/src/companion_pages_*.c"
UI_SCENE = "app/ui_core/src/ui_scene.c"
UI_COPY = "product/include/xiaotai_ui_copy.h"
SETTINGS = {"profile": "INTERACTION", "layout": "LAYOUT", "content": "DISPLAY_CONTENT", "home": "HOME",
            "ring": "RING_TIMEOUT_S", "plugins": "PLUGINS"}  # 界面里的设置 → 生成配置里的宏
CONTRACT = "common/framework/include/xiaotai/ui_contract.h"
CONSOLE = "app/desk_console/src/desk_console.c"
PROVISION = ["CONFIG_XIAOTAI_NET_PROVISION_PORTAL", "CONFIG_XIAOTAI_NET_PROVISION_SERIAL"]  # net/Kconfig 里默认开
STANDALONE = "tools/firmware/product_build.py"

STRING = r'"((?:[^"\\]|\\.)*)"'
HAN = re.compile(r"[一-鿿]")


class RepoError(RuntimeError):
    pass


def find_repo(start: Path | None = None) -> Path:
    """从给定目录或本 Skill 所在位置向上找仓库根，不依赖安装路径。"""
    for origin in ([start.resolve()] if start else [SKILL, Path.cwd().resolve()]):
        for folder in (origin, *origin.parents):
            if all((folder / marker).exists() for marker in MARKERS):
                return folder
    raise RepoError("找不到小钛 3.0 仓库根目录。请在仓库里运行，或用 --repo 指定。")


def load_tools(root: Path):
    """载入仓库自己的生成器与规则模块；规则只认它们，向导不另写一份。"""
    tools = str(root / "tools")
    if tools not in sys.path:
        sys.path.insert(0, tools)
    gen = importlib.import_module("generate_3_0_config")
    if Path(gen.__file__).resolve() != (root / "tools/generate_3_0_config.py").resolve():
        raise RepoError("已载入另一个仓库副本的生成器，请在新进程里运行。")
    return gen


def git(root: Path, *args: str) -> str | None:
    try:
        done = subprocess.run(["git", "-c", "core.quotepath=false", *args], cwd=root, capture_output=True,
                              text=True, encoding="utf-8", errors="replace", timeout=60)
    except (OSError, subprocess.SubprocessError):
        return None
    return done.stdout if done.returncode == 0 else None


def repo_files(root: Path) -> list[str]:
    """仓库文件清单。只有 git 根就是这个目录时才用 git，否则（解压的副本、放在别的仓库里）直接遍历。"""
    top = git(root, "rev-parse", "--show-toplevel")
    if top and Path(top.strip()).resolve() == root.resolve():
        listed = git(root, "ls-files", "--cached", "--others", "--exclude-standard")
        if listed is not None:
            return sorted(name for name in listed.splitlines() if (root / name).is_file())
    names = []
    for folder, children, files in os.walk(root):
        children[:] = [c for c in children if not c.startswith(".") and c not in ("build", "managed_components", "node_modules", "__pycache__")]
        base = Path(folder).relative_to(root)
        names += [(base / name).as_posix() for name in files]
    return sorted(names)


class Reader:
    """按相对路径读仓库文件，记下用过哪些文件，用来算内容指纹。"""

    def __init__(self, root: Path) -> None:
        self.root = root
        self.used: dict[str, bytes] = {}
        self.gaps: list[dict[str, str]] = []

    def gap(self, kind: str, source: str, detail: str) -> None:
        self.gaps.append({"kind": kind, "source": source, "detail": detail})

    def data(self, relative: str) -> bytes | None:
        if relative not in self.used:
            try:
                self.used[relative] = (self.root / relative).read_bytes()
            except OSError:
                return None
        return self.used[relative]

    def text(self, relative: str, *, needed: bool = True) -> str:
        raw = self.data(relative)
        if raw is None:
            if needed:
                self.gap("缺文件", relative, "仓库里读不到这个文件，相关条目没有列出")
            return ""
        return raw.decode("utf-8", errors="replace").replace("\r\n", "\n")

    def json(self, relative: str) -> Any:
        text = self.text(relative)
        if not text:
            return None
        try:
            return json.loads(text)
        except ValueError as exc:
            self.gap("无法识别", relative, f"不是合法 JSON：{exc}")
            return None

    def glob(self, pattern: str) -> list[str]:
        return sorted(p.relative_to(self.root).as_posix() for p in self.root.glob(pattern) if p.is_file())

    def fingerprint(self) -> str:
        digest = hashlib.sha256()
        for name in sorted(self.used):
            digest.update(name.encode() + b"\0" + self.used[name].replace(b"\r\n", b"\n") + b"\0")
        return digest.hexdigest()[:12]


def line_of(text: str, index: int) -> int:
    return text.count("\n", 0, index) + 1


def body_of(text: str, name: str) -> tuple[str, int, int]:
    """取一个 C 函数的函数体、函数所在行、函数体起始行；找不到时返回空。"""
    match = re.search(rf"^[^\n;{{}}=]*\b{re.escape(name)}\([^;{{}}]*\)\s*\n?\{{", text, re.M)
    if not match:
        return "", 0, 0
    end = text.find("\n}", match.end())
    return text[match.end():end if end > 0 else len(text)], line_of(text, match.start()), line_of(text, match.end())


def enum_items(text: str, first: str) -> list[dict[str, Any]]:
    """读 C 枚举，保留 #if 条件。"""
    at = re.search(rf"^\s*{re.escape(first)}\b", text, re.M)
    if not at:
        return []
    end = text.find("}", at.start())
    items, conditions = [], []
    offset = at.start()
    for line in text[at.start():end].splitlines(keepends=True):
        stripped = line.strip()
        if stripped.startswith("#if"):
            conditions.append(re.findall(r"\bCONFIG_\w+", stripped))
        elif stripped.startswith("#endif") and conditions:
            conditions.pop()
        else:
            match = re.match(r"([A-Z][A-Z0-9_]+)\s*(?:=\s*[^,]+)?,?", stripped)
            if match:
                items.append({"name": match.group(1), "line": line_of(text, offset + line.find(match.group(1))),
                              "when": [c for group in conditions for c in group]})
        offset += len(line)
    return items


def unescape(value: str) -> str:
    value = value.replace('\\"', '"').replace("\\n", " ").replace("\\\\", "\\")
    return re.sub(r"\b\d+(?:\.\d+){3}\b", "配网地址", value)  # 示意图不需要真实地址


# ---------------------------------------------------------------- 板子


def table_rows(text: str) -> list[list[str]]:
    return [[cell.strip() for cell in line.strip().strip("|").split("|")]
            for line in text.splitlines() if line.lstrip().startswith("|")]


def plain(markdown: str) -> str:
    text = re.sub(r"<br\s*/?>", "，", markdown)
    text = re.sub(r"<[^>]+>|\[([^\]]*)\]\([^)]*\)", lambda m: m.group(1) or "", text)
    return text.replace("`", "").strip(" ·，")


def board_docs(reader: Reader) -> dict[str, dict[str, Any]]:
    """从仓库文档读每块板的能力描述、实板记录和已发布版本。"""
    docs: dict[str, dict[str, Any]] = {}
    for row in table_rows(reader.text("docs/boards/README.md")):
        match = re.fullmatch(r"`([a-z0-9-]+)`", row[0]) if row else None
        if match and len(row) >= 6:
            docs.setdefault(match.group(1), {}).update(title=plain(row[1]), resources=plain(row[3]), record=plain(row[5]))
    for row in table_rows(reader.text("README.md")):
        for cell_index, cell in enumerate(row):
            match = re.search(r"`([a-z0-9]+(?:-[a-z0-9]+)+)`", cell)
            if match and cell_index + 1 < len(row) and "downloads.md" in row[-1]:
                docs.setdefault(match.group(1), {})["abilities"] = plain(row[cell_index + 1])
    downloads = reader.text("docs/downloads.md")
    for match in re.finditer(r'<a id="([a-z0-9-]+)"></a>(.*?)(?=<a id=|\Z)', downloads, re.S):
        version = re.search(r"`(\d+\.\d+\.\d+\+build\.\d+)`", match.group(2))
        link = re.search(r"\((https://github\.com/[^)\s]+/releases/download/[^)\s]+)\)", match.group(2))
        fits = re.search(r"^适用于.*?[。，]", match.group(2), re.M)
        docs.setdefault(match.group(1), {}).update(download=version.group(1) if version else "", link=link.group(1) if link else None,
                                                   fits="先核对型号，" + plain(fits.group(0).replace("**", "")).rstrip("，。") if fits else "")
    return docs


def cautions(reader: Reader, fits: str, guide: str | None) -> str:
    """刷入前要看的提醒：下载页写的适用型号，加上板卡说明里的备份或覆盖提醒。"""
    care = re.search(r"^(?:首次烧录前|完整镜像会覆盖).*", reader.text(guide), re.M) if guide else None
    return "。".join(part.rstrip("。") for part in (fits, plain(care.group(0)) if care else "") if part) + ("。" if fits or care else "")


def released(reader: Reader, words: list[str], abilities: str, guide: str | None) -> dict[str, Any]:
    """已发布固件带不带一项功能：先看板卡说明有没有写明不支持，再看能力表和说明里给用户看的部分。"""
    if not abilities:
        return {"listed": None, "denied": False, "proof": None}
    text = reader.text(guide) if guide else ""
    for match in re.finditer(r"不支持([^。；|]*)", text):
        if any(word in match.group(1) for word in words):
            return {"listed": False, "denied": True, "proof": f"{guide}:{line_of(text, match.start())}"}
    if any(word in abilities for word in words):
        return {"listed": True, "denied": False, "proof": "README.md"}
    head = re.split(r"^## 音视频参数.*?(?=^## )", text, maxsplit=1, flags=re.M | re.S)
    reach = len(text) - len(head[1]) if len(head) == 2 else 0  # 后面是开发、编译和测试，不能当作固件能力
    at = min((spot for spot in (text.find(word) for word in words) if 0 <= spot < reach), default=None)
    return {"listed": at is not None, "denied": False, "proof": f"{guide}:{line_of(text, at)}" if at is not None else None}


def video_way(reader: Reader, guide: str | None) -> dict[str, Any]:
    """已发布固件的视频通话能不能看到对方：只认板卡说明写明的方向。up 只上传，both 双向。"""
    text = reader.text(guide) if guide else ""
    for way, pattern in (("up", r"视频仅上行|down_video_mt=none|仅发送本机画面"), ("both", r"^\| 微信 VoIP \|[^|]*\|[^|]*解码")):
        found = re.search(pattern, text, re.M)
        if found:
            return {"way": way, "proof": f"{guide}:{line_of(text, found.start())}"}
    return {"way": None, "proof": None}


def titled(data: dict[str, Any], vendors: dict[str, str]) -> str:
    """型号里没有厂商名时补上，用户多半按厂商认板子。"""
    model, vendor = data.get("model", ""), vendors.get(data.get("vendor", ""), "")
    return model if vendor in model else f"{vendor} {model}"


def config_values(reader: Reader, folder: str) -> dict[str, bool]:
    text = reader.text(f"{folder}/sdkconfig.defaults", needed=False)
    return {**dict.fromkeys(PROVISION, True), **{name: value == "y" for name, value in re.findall(r"^(CONFIG_\w+)=(\S+)$", text, re.M)},
            **dict.fromkeys(re.findall(r"^# (CONFIG_\w+) is not set$", text, re.M), False)}


def picture(reader: Reader, board_id: str) -> str | None:
    for suffix, mime in ((".webp", "webp"), (".png", "png"), (".jpg", "jpeg")):
        raw = reader.data(f"docs/images/boards/{board_id}{suffix}")
        if raw:
            return f"data:image/{mime};base64," + base64.b64encode(raw).decode()
    return None


def budget_failures(gen, board: dict[str, Any], features: list[str], plugins: list[str], uis: list[dict]) -> dict[str, str]:
    """用仓库自己的预算估算找装不下的组合。估算随功能单调增加，最大组合放得下就不用逐个试。"""
    build, registry = gen.product_build, gen.product_registry
    failures: dict[str, str] = {}

    def test(chosen: list[str], extra: list[str], ui: dict) -> str | None:
        product = {"features": chosen, "plugins": extra, "interaction": ui}
        report = build.budget(build.select(board, product), product)
        messages = [item["message"] for item in build.errors(report)]
        return "；".join(messages) or None

    for ui in uis:
        fits = [f for f in features if not registry.feature_requirements(f, board, ui)[1]]
        if not test(fits, plugins, ui):
            continue
        for mask in range(1 << (len(fits) + len(plugins))):
            chosen = [f for i, f in enumerate(fits) if mask >> i & 1]
            extra = [p for i, p in enumerate(plugins) if mask >> (len(fits) + i) & 1]
            message = test(chosen, extra, ui)
            if message:
                key = "|".join((",".join(sorted(chosen)), ",".join(sorted(extra)), ui["profile"], str(int(ui["voice_control"]))))
                failures[key] = message
    return failures


def display_contents(gen) -> list[str]:
    """屏幕显示内容的登记值；旧版仓库没有这一项时为空。"""
    return list(getattr(gen.product_registry, "DISPLAY_CONTENT", ()))


def resolve_table(gen, board: dict[str, Any], registry: dict[str, Any], explain: list[dict[str, str]]) -> dict[str, Any]:
    """逐个形态组合调用仓库的 resolve_product，把真实结果存成表，页面里不重写规则。"""
    rules = gen.product_registry
    table: dict[str, Any] = {}
    for profile in registry["profiles"]:
        for layout in registry["layouts"]:
            for voice, content in itertools.product((True, False), (None, *display_contents(gen))):
                interaction = {"profile": profile, "layout": layout, "voice_control": voice}
                if content is not None:
                    interaction["display_content"] = content
                probe = {"required_features": [], "optional_features": [], "interaction": interaction, "plugins": []}
                key = f"{profile}|{layout}|{int(voice)}|{content or ''}"
                try:
                    ui = rules.resolve_product(probe, board, registry)["interaction"]
                    table[key] = [ui["profile"], ui["layout"], int(ui["voice_control"])]
                except ValueError as exc:
                    reason = str(exc)
                    table[key] = next((item["text"] for item in explain if item["contains"] in reason), reason)
    return table


def read_boards(reader: Reader, gen, copy: dict[str, Any], registry: dict[str, Any]) -> list[dict[str, Any]]:
    root, rules = reader.root, gen.product_registry
    docs = board_docs(reader)
    targets = {board: (product, out) for board, product, out in gen.TARGETS}
    # tools/build_3_0.py 的 PROFILES 决定哪些芯片能生成独立工程。
    try:
        profiles = importlib.import_module("build_3_0").PROFILES
    except Exception as exc:  # 工具缺失时仍可浏览，只是没有独立工程这条路
        profiles = {}
        reader.gap("工具不可用", "tools/build_3_0.py", str(exc))
    # 登记值写过两种：带芯片目录的完整路径，或只有工程名。找不到就报出来，不能当成“没有 TiRTC 构建”。
    homes = {}
    for chip, name in profiles.items():
        homes[chip] = next((f"firmware/esp-idf/{p}" for p in (name, f"{chip}/{name}") if reader.data(f"firmware/esp-idf/{p}/sdkconfig.defaults")), None)
        if homes[chip] is None:
            reader.gap("芯片配置找不到", "tools/build_3_0.py", f"{chip} 登记为 {name}，没有找到 sdkconfig.defaults")
    manifests = reader.glob("boards/*/*/board.json")
    manifests += [board for board in targets if board not in manifests]
    boards = []
    for manifest in manifests:
        data = reader.json(manifest)
        if not isinstance(data, dict):
            continue
        problem = None
        host = data.get("platform") == "host"
        try:
            if host:
                gen.validate_host_board(root, root / manifest, data)
            else:
                gen.board_registry.validate_manifest(root, root / manifest, data,
                                                     gen.board_registry.load_interaction_profiles(root),
                                                     gen.board_registry.load_layout_profiles(root))
        except (ValueError, KeyError, TypeError) as exc:
            problem = str(exc)
            reader.gap("板表不合格", manifest, problem)
        board_id = data.get("id", manifest)
        caps = list(data.get("capabilities") or [])
        if "network" not in caps and rules.has_capability(set(caps), "network"):
            caps.append("network")
        variants = data.get("variants") or []
        chosen = next((v for v in variants if v.get("default")), variants[0] if variants else {})
        parts = data.get("peripherals") or chosen.get("peripherals") or {}
        product_board = data.get("schema_version") == 2 and not problem
        wiring = "wiring" in data
        folder = data.get("project_dir", "")
        home = homes.get(data.get("target"))
        if home and not reader.text(f"{folder}/sdkconfig.defaults", needed=False):
            folder = home  # 共享工程沿用同芯片的默认配置
        config = config_values(reader, folder)
        info = docs.get(board_id, {})
        entry: dict[str, Any] = {
            "id": board_id, "manifest": manifest, "vendor": data.get("vendor", ""), "model": titled(data, copy["vendors"]),
            "revision": data.get("revision"), "platform": data.get("platform"), "target": data.get("target"),
            "tier": data.get("tier"), "status": data.get("status", "released"), "schema": data.get("schema_version"),
            "project": data.get("project_dir"), "capabilities": caps, "problem": problem,
            "resources": {k: v for k, v in (data.get("resources") or {}).items() if k.endswith("_bytes") and k != "reserved_bytes"},
            "variants": [{"name": v.get("name"), "default": bool(v.get("default")),
                          "profile": v.get("interaction_profile"), "layout": v.get("layout_profile")} for v in variants],
            "parts": [{"role": role, **spec} for role, spec in parts.items()],
            "keys": [k["name"] for k in data["keys"] if k.get("software_readable")] if "keys" in data else None,
            "features": {}, "plugins": {}, "image": picture(reader, board_id),
            "guide": next((p for p in (f"docs/boards/{board_id}/README.md",) if reader.data(p)), None),
            "record": info.get("record", ""), "abilities": info.get("abilities", ""), "download": info.get("download"), "link": info.get("link"),
            "before": cautions(reader, info.get("fits", ""), f"docs/boards/{board_id}/README.md" if reader.data(f"docs/boards/{board_id}/README.md") else None),
            "switches": sorted(name for name, on in config.items() if on and re.match(r"CONFIG_(STARTER|XIAOTAI)_", name)),
        }
        if problem:
            # 不用未通过校验的硬件字段推断功能，保留板表错误供向导展示。
            selected = {"capabilities": [], "peripherals": {}}
        else:
            selected = gen.board_registry.select_variant(data) if product_board else data
        for feature in rules.FEATURE_CAPABILITIES:
            needs, missing = rules.feature_requirements(feature, selected, {})
            words = copy["features"].get(feature, {}).get("readme", [])
            fact = {"needs": needs, "missing": missing, **released(reader, words, entry["abilities"], entry["guide"])}
            headless = rules.feature_requirements(feature, selected, {"profile": "headless-key"})
            if headless != (needs, missing):
                fact["headless"] = {"needs": headless[0], "missing": headless[1]}
            entry["features"][feature] = fact
        entry["video"] = video_way(reader, entry["guide"]) if entry["download"] else {"way": None, "proof": None}
        if (entry["features"].get("video_call") or {}).get("listed") and not entry["video"]["way"]:
            reader.gap("缺说明", entry["guide"] or board_id, "写有视频通话，但认不出是单向还是双向，页面会请用户先看说明")
        if product_board:
            facts = gen.BoardFacts(data)
            entry["resolve"] = resolve_table(gen, data, registry, copy["ui_errors"])
            entry["components"] = [name for name, wanted in gen.COMPONENTS if wanted(facts)]
            for plugin, rule in rules.PLUGIN_RULES.items():
                entry["plugins"][plugin] = (rules.TIER_ORDER[data["tier"]] >= rules.TIER_ORDER[rule["min_tier"]]
                                            and set(rule["capabilities"]) <= set(caps))
        target_product = targets.get(manifest)
        # 共享工程不在逐板登记表里，默认产品就是伴侣。
        registry_module = gen.board_registry
        shared = {getattr(registry_module, name, None) for name in ("GENERIC_APP", "BEKEN_APP")} - {None}
        default = target_product[0] if target_product else gen.COMPANION if data.get("project_dir") in shared else None
        entry["registered"] = {"product": default} if default else None
        entry["shared"] = data.get("project_dir") in shared
        if problem:
            entry["path"] = "broken"
        elif host:
            entry["path"] = "host"
        elif not product_board:
            entry["path"] = "fixed"
        elif data.get("platform") == "esp-idf" and data.get("target") in profiles and wiring:
            entry["path"] = "tailored"
        elif entry["registered"] and (data.get("target") in profiles or data.get("project_dir") in shared):
            entry["path"] = "recorded"
        else:
            entry["path"] = "config"
        if entry["path"] in ("tailored", "recorded") and home:
            entry["transport"] = reader.data(f"{home}/sdkconfig.tirtc") is not None
            entry["setup"] = any(config[key] for key in PROVISION)  # 默认配置有没有编入配网
        if entry["path"] == "tailored":
            seen = {tuple(v[::2]): {"profile": v[0], "layout": v[1], "voice_control": bool(v[2])}
                    for v in entry["resolve"].values() if isinstance(v, list)}
            entry["over_budget"] = budget_failures(gen, data, list(rules.FEATURE_CAPABILITIES),
                                                   [p for p, ok in entry["plugins"].items() if ok], list(seen.values()))
        entry["schemes"] = board_schemes(reader, entry, parts)
        entry["command"] = run_command(reader, entry)
        boards.append(entry)
    order = {"fixed": 0, "tailored": 1, "recorded": 2, "config": 3, "host": 4, "broken": 5}
    boards.sort(key=lambda b: (order[b["path"]], b["id"]))
    place = {}
    for number, entry in enumerate(boards):  # 同一块实物可以有两份板表：一份给已发布固件，一份给 3.0。只当一块板，排在一起
        same = [b["id"] for b in boards if (b["vendor"], b["model"]) == (entry["vendor"], entry["model"])]
        entry["twins"], entry["lead"] = [i for i in same if i != entry["id"]], same[0]
        place[entry["id"]] = number
    return sorted(boards, key=lambda b: (place[b["lead"]], place[b["id"]]))


def run_command(reader: Reader, entry: dict[str, Any]) -> str | None:
    """这块板直接能用的命令。虚拟板不在 build.py 的登记里，要找写着它标识的样例脚本。"""
    if entry["path"] == "host":
        script = next((name for name in reader.glob("tools/run_*_sample.py") if f'"{entry["id"]}"' in reader.text(name)), None)
        if not script:
            reader.gap("缺运行入口", entry["manifest"], "没有找到运行这块虚拟板的样例脚本")
        return script and f"python {script} --play"
    variant = next((v["name"] for v in entry["variants"] if v["default"]), None) if len(entry["variants"]) > 1 else None
    return f"python tools/build.py --board {entry['id']}{f' --variant {variant}' if variant else ''} --dry-run"


def mark_unread(root: Path, tracked: list[str], boards: list[dict[str, Any]]) -> None:
    """哪些设置只写进配置、还没有代码读取。以后接通了，重新生成就会自动消失。"""
    reads: dict[str, set[str]] = {}
    for name in tracked:
        if re.match(r"(app|core|common|net|hal|port|firmware|tools/firmware)/", name) and "/generated/" not in name \
                and name.endswith((".c", ".h", ".cmake", "CMakeLists.txt", "/product_build.py")):
            body = re.sub(rb"/\*.*?\*/|//[^\n]*", b"", (root / name).read_bytes(), flags=re.S)
            found = {m.decode() for m in re.findall(rb"\bXIAOTAI_PRODUCT_(\w+)", body)}
            if found:
                reads[name] = found
    shared = set().union(*(found for name, found in reads.items() if not name.startswith(("firmware/", "tools/"))))
    for board in boards:
        folder = "tools/firmware/" if board["path"] == "tailored" else (board["project"] or "-") + "/"
        used = shared.union(*(found for name, found in reads.items() if name.startswith(folder)))
        board["unread"] = [key for key, macro in SETTINGS.items() if macro not in used]


def board_schemes(reader: Reader, entry: dict[str, Any], parts: dict[str, Any]) -> list[str]:
    """这块板现在的固件用哪套界面：按工程引用的组件和板表屏幕判断，不按芯片名猜。"""
    if entry["path"] == "host":
        return ["console"]
    if entry["path"] == "fixed":
        link = reader.text(f"{entry['project']}/components/starter_product/CMakeLists.txt", needed=False)
        return ["esp-touch"] if "platforms/esp-idf/components/starter_product" in link else []
    if entry["path"] == "broken" or "display" not in entry["capabilities"]:
        return []
    display = parts.get("display", {})
    eyes = display.get("count") == 2
    return ["live-eyes" if eyes else "live-oled" if display.get("kind") == "text-oled" else "live-touch"]


# ---------------------------------------------------------------- 页面


def widgets(body: str, macros: dict[str, str]) -> list[dict[str, Any]]:
    """从绘制函数读出写死坐标的文字和按钮，用来画示意图。"""
    # 只取第一种状态：遇到独立一行的 return 就停，避免把几种状态叠在一起。
    cut = re.search(r"^\s{8,}return;\s*$", body, re.M)
    if cut:
        body = body[:cut.start()]
    found: list[tuple[int, dict[str, Any]]] = []
    text = rf"(?:{STRING}|(XIAOTAI_UI_\w+))"

    def words(match: re.Match[str]) -> str:
        return unescape(match.group(1)) if match.group(1) is not None else macros.get(match.group(2), "")

    for match in re.finditer(rf"make_(?:menu_)?button\(\s*screen\s*,\s*{text}\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)", body):
        x, y, w, h = map(int, match.groups()[2:6])
        found.append((match.start(), {"t": "button", "x": x, "y": y, "w": w, "h": h, "s": words(match)}))
    for match in re.finditer(rf"make_label\(\s*screen\s*,\s*{text}\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)", body):
        x, y, w = map(int, match.groups()[2:5])
        found.append((match.start(), {"t": "text", "x": x, "y": y, "w": w, "s": words(match)}))
    result = []
    for _, item in sorted(found, key=lambda pair: pair[0]):
        if item["s"] and "%" not in item["s"] and item not in result:
            result.append(item)
    return result[:16]


def strings(body: str) -> list[str]:
    result: list[str] = []
    for value in re.findall(STRING, body):
        value = unescape(value)
        if HAN.search(value) and "%" not in value and value not in result:
            result.append(value)
    return result[:10]


def page(key: str, source: str, line: int, copy: dict[str, Any], **extra: Any) -> dict[str, Any]:
    note = copy["pages"].get(key, {})
    screen_title = extra.get("title") or ""
    return {"key": key, "source": f"{source}:{line}", "name": note.get("name") or screen_title or key.split("/", 1)[1],
            "about": note.get("about", ""), "features": note.get("features", []), "kind": note.get("kind", "unknown"),
            "sketch": note.get("sketch"), "known": bool(note), **extra}


def esp_pages(reader: Reader, copy: dict[str, Any], macros: dict[str, str]) -> list[dict[str, Any]]:
    text = reader.text(ESP_UI)
    renders: dict[str, str] = {}
    pending: list[str] = []
    for name, call in re.findall(r"case\s+(PAGE_\w+):|\b(render_\w+)\(content\)", text):
        if name:
            pending.append(name)
        elif call:
            renders.update({waiting: call for waiting in pending})
            pending = []
    result = []
    for item in enum_items(text, "PAGE_HOME_FACE"):
        body, _, _ = body_of(text, renders.get(item["name"], "-"))
        header = re.search(r"render_header\(\s*screen\s*,([^;]*)\);", body)
        title = ""
        if header:
            literal = re.search(STRING, header.group(1))
            macro = re.search(r"XIAOTAI_UI_\w+", header.group(1))
            title = unescape(literal.group(1)) if literal else macros.get(macro.group(0), "") if macro else ""
        result.append(page("esp-touch/" + item["name"], ESP_UI, item["line"], copy, title=title, when=item["when"],
                           draw=widgets(body, macros), words=strings(body)))
    return result


def oled_pages(text: str, copy: dict[str, Any]) -> list[dict[str, Any]]:
    """没有页面枚举的画面就是函数里一条 if / else if / else 链；链上每一支算一个状态。"""
    body, _, first = body_of(text, "build_compact_view")
    result: list[dict[str, Any]] = []
    for match in re.finditer(r"^    (?:\} else )?(?:if \(([^{;]*?)\) )?\{\n|^    \} else \{\n", body, re.M):
        condition = match.group(1)
        area = re.search(r"snap->(\w+)", condition or "")
        name = "idle" if not condition else "binding" if "binding" in condition else area.group(1) if area else condition[:20]
        key = f"live-oled/{name}"
        if any(entry["key"] == key for entry in result):
            continue
        following = re.search(r"^    \}", body[match.end():], re.M)
        section = body[match.end():match.end() + following.start() if following else len(body)]
        ascii_words = [unescape(v) for v in re.findall(STRING, section) if re.fullmatch(r"[A-Z][A-Z \-]{2,}", v)]
        result.append(page(key, LIVE, first + body.count("\n", 0, match.start()), copy, title="",
                           when=PROVISION if name == "provisioning" else [], draw=[],
                           words=list(dict.fromkeys(ascii_words))[:8] or strings(section)))
    return result


# 已保存的方案使用这些键。新页面直接用视图 ID，只有源码中实际投影的视图才入选。
TOUCH_KEYS = {"setup.ap": "build_setup_view", "bind.code": "build_binding_view", "ai.talk": "AI 对话",
              "contacts": "联系人", "room.menu": "对讲", "settings": "设置", "call.incoming": "overlay"}
# 双眼预览是同一套伴侣视图的四种摘要，不是另一套页面实现。
EYE_KEYS = {"setup.ap": "provisioning", "bind.code": "binding", "call.active": "call", "home": "idle"}


def companion_pages(reader: Reader, copy: dict[str, Any]) -> tuple[list[dict[str, Any]], list[dict[str, Any]]]:
    scene, _, _ = body_of(reader.text(UI_SCENE), "ui_scene_layer")
    layers = set(re.findall(r"case\s+(XIAOTAI_LAYER_\w+)\s*:", scene))
    dispatch, _, _ = body_of(reader.text(COMPANION), "project_current_state")
    projections = set(re.findall(r"\bcompanion_project_(\w+)\(", dispatch))
    touch, eyes = [], []
    for source in reader.glob(COMPANION_PAGES):
        text = reader.text(source)
        # 只读投影到 UI 场景的视图。一个函数可能依状态写入多个 ID，包括三元表达式。
        for function in re.finditer(r"^(?:static )?void \w+\([^;{}]*\)\s*\{.*?^\}", text, re.M | re.S):
            body = function.group()
            if "xiaotai_view_t" not in body:
                continue
            used = set(re.findall(r"\bXIAOTAI_LAYER_\w+", body))
            if not used or not used <= layers:
                reader.gap("视图层不匹配", source, f"第 {line_of(text, function.start())} 行的视图层无法与 {UI_SCENE} 对应")
            for field in re.finditer(r"\.id\s*=(?!=)\s*([^,;}]+)", body):
                line = line_of(text, function.start() + field.start())
                section = body[field.end():].split("companion_show_", 1)[0]
                words = strings(section) or strings(body)
                for view_id in re.findall(STRING, field.group(1)):
                    when = PROVISION if view_id.startswith("setup.") else []
                    key = TOUCH_KEYS.get(view_id, view_id)
                    touch.append(page("live-touch/" + key, source, line, copy, view_id=view_id,
                                      title="", when=when, draw=[], words=words))
                    state = EYE_KEYS.get(view_id)
                    if state and ("home" if state == "idle" else state) in projections:
                        key = "live-eyes/" + state
                        eyes.append(page(key, source, line, copy, view_id=view_id, title="", when=when, draw=[],
                                         words=words, eyes=copy["pages"].get(key, {}).get("eyes", [])))
    # 保留原来用编号选页时的顺序，新页面追加在后面。
    for pages, aliases in ((touch, TOUCH_KEYS), (eyes, EYE_KEYS)):
        order = {view_id: index for index, view_id in enumerate(aliases)}
        pages.sort(key=lambda item: order.get(item["view_id"], len(order)))
    return touch, eyes


def read_schemes(reader: Reader, copy: dict[str, Any], tracked: list[str]) -> list[dict[str, Any]]:
    macros = {name: unescape(value) for name, value in
              re.findall(rf"#define (XIAOTAI_UI_\w+) {STRING}", reader.text(UI_COPY))}
    touch, eyes = companion_pages(reader, copy)
    found = [("esp-touch", ESP_UI, esp_pages(reader, copy, macros)), ("live-touch", COMPANION, touch),
             ("live-oled", LIVE, oled_pages(reader.text(LIVE), copy)), ("live-eyes", COMPANION, eyes)]
    build = reader.text(STANDALONE)
    at = build.find("HOME_SOURCE")
    found.append(("standalone", STANDALONE, [page("standalone/home", STANDALONE, line_of(build, at), copy, title="", when=[],
                                                  draw=[], words=[])] if at >= 0 else []))
    console = reader.text(CONSOLE)
    found.append(("console", CONSOLE, [page("console/desk", CONSOLE, 1, copy, title="", when=[], draw=[], words=[])] if console else []))
    web = []
    for name in tracked:
        if not name.endswith(".html") or "/tests/" in name or "third_party" in name or "/components/" in name or "skills/" in name:
            continue
        title = re.search(r"<title>([^<]+)</title>", reader.text(name))
        web.append(page("web/" + name, name, 1, copy, title=title.group(1).strip() if title else "", when=[], draw=[], words=[]))
    found.append(("web", "", web))
    schemes = []
    for scheme, source, pages in found:
        note = copy["schemes"].get(scheme, {})
        if not pages:
            reader.gap("没有读到页面", source or scheme, "源码结构可能变了，需要更新 catalog.py 的读取方法")
        schemes.append({"id": scheme, "source": source, "name": note.get("name", scheme), "about": note.get("about", ""),
                        "selectable": note.get("selectable", True), "look": note.get("look", "none"), "pages": pages})
    return schemes


# ---------------------------------------------------------------- 其余清单


def read_apps(reader: Reader, copy: dict[str, Any], tracked: list[str]) -> list[dict[str, Any]]:
    """脚本作品按文件自动发现；新增作品放进 product/ 下即可出现，不写死名单。"""
    apps = []
    kinds = {".lua": "lua", ".py": "python", ".json": "xap"}
    helper = ("_spec", "_pack", "_checkpoint")
    for name in tracked:
        path = Path(name)
        if not re.match(r"product/(\w+_apps|apps|templates)/", name) or path.suffix not in kinds:
            continue
        note = copy["apps"].get(name, {})
        role = note.get("role") or ("helper" if path.stem.endswith(helper) else "app")
        apps.append({"id": name, "language": kinds[path.suffix], "name": note.get("name", path.stem), "role": role,
                     "about": note.get("about", ""), "known": bool(note)})
        reader.data(name)
    return apps


def read_switches(reader: Reader, copy: dict[str, Any], tracked: list[str]) -> list[dict[str, Any]]:
    result: dict[str, dict[str, Any]] = {}
    for name in tracked:
        if not Path(name).name.startswith("Kconfig") or "third_party" in name or re.search(r"/components/(espressif|\w+__)", name):
            continue
        text = reader.text(name)
        blocks = re.split(r"^(?=[ \t]*(?:config|menuconfig|choice|endchoice|menu|endmenu|if|endif|comment|r?source|mainmenu)\b)", text, flags=re.M)
        offset = 0
        for block in blocks:
            start, offset = offset, offset + len(block)
            match = re.match(r"[ \t]*(?:menu)?config[ \t]+(\w+)", block)
            if not match:
                continue
            prompt = re.search(rf"\b(?:bool|int|string|hex|tristate|prompt)\s+{STRING}", block)
            entry = result.setdefault(match.group(1), {"id": match.group(1), "source": f"{name}:{line_of(text, start + match.start(1))}",
                                                       "prompt": unescape(prompt.group(1)) if prompt else "", "places": 0})
            entry["places"] += 1
            entry["about"] = copy["switches"].get(match.group(1), "")
    return [result[key] for key in sorted(result)]


def read_devices(reader: Reader) -> list[dict[str, Any]]:
    result: dict[str, dict[str, Any]] = {}
    catalogue = reader.json("boards/schema/devices.json") or {}
    sources = [("boards/schema/devices.json", catalogue.get("devices", {}))]
    sources += [(name, (reader.json(name) or {}).get("devices", {})) for name in reader.glob("hal/drivers/*/devices.json")]
    for source, devices in sources:
        for name, spec in devices.items():
            entry = result.setdefault(name, {"id": name, "role": spec.get("role", ""), "models": [], "targets": [], "sources": []})
            entry["models"] = sorted({*entry["models"], *spec.get("models", [])})
            entry["targets"] = sorted({*entry["targets"], *(t for t in spec.get("targets", []) if t != "host")})
            entry["sources"].append(source)
            entry["wired"] = entry.get("wired", False) or source.startswith("boards/")
    return [result[key] for key in sorted(result, key=lambda k: (result[k]["role"], k))]


def read_actions(reader: Reader, copy: dict[str, Any]) -> list[dict[str, Any]]:
    text = reader.text(CONTRACT)
    items = enum_items(text, "XIAOTAI_UI_AI_START") + enum_items(text, "XIAOTAI_UI_WECHAT_AUDIO_DIAL")
    return [{"id": item["name"], "about": copy["actions"].get(item["name"].removeprefix("XIAOTAI_UI_"), ""),
             "source": f"{CONTRACT}:{item['line']}"} for item in items]


def read_drafts(reader: Reader) -> list[dict[str, Any]]:
    drafts = []
    for name in reader.glob("boards/schema/fixtures/*.json"):
        data = reader.json(name)
        if isinstance(data, dict) and "id" in data:
            drafts.append({"id": data["id"], "model": data.get("model", ""), "source": name})
    return drafts


def check_copy(reader: Reader, copy: dict[str, Any], catalog: dict[str, Any]) -> None:
    """说明文案只解释事实。事实变了要能看出来：缺说明、多余说明、依据消失都记成缺口。"""
    actual = {
        "features": {f["id"] for f in catalog["features"]}, "plugins": {p["id"] for p in catalog["plugins"]},
        "profiles": {p["id"] for p in catalog["profiles"]}, "contents": {c["id"] for c in catalog["contents"]}, "layouts": {p["id"] for p in catalog["layouts"]},
        "pages": {p["key"] for s in catalog["schemes"] for p in s["pages"]}, "schemes": {s["id"] for s in catalog["schemes"]},
        "products": {p["id"] for p in catalog["products"]}, "components": {c["id"] for c in catalog["components"]},
        "apps": {a["id"] for a in catalog["apps"]}, "switches": {s["id"] for s in catalog["switches"]},
        "actions": {a["id"].removeprefix("XIAOTAI_UI_") for a in catalog["actions"]},
    }
    for section, ids in actual.items():
        for missing in sorted(ids - copy[section].keys()):
            if section == "switches":
                continue  # 开关自带英文说明
            reader.gap("缺说明", f"{section}/{missing}", "仓库里有，向导还没有人话说明，按原名列出")
        for stale in sorted(copy[section].keys() - ids):
            reader.gap("说明过期", f"{section}/{stale}", "说明文案里有，仓库里已找不到，未列为可选")
    for name, fact in copy["facts"].items():
        fact_text = reader.text(fact["file"], needed=False)
        fact["holds"] = fact["contains"] in fact_text if "contains" in fact else bool(fact_text) and fact["absent"] not in fact_text
        if not fact["holds"]:
            reader.gap("依据消失", fact["file"], f"「{name}」的依据变了，相关提示需要重新核对")


def build(root: Path) -> dict[str, Any]:
    """读出整份目录。结果只含相对路径，不含本机路径和用户信息。"""
    reader = Reader(root)
    gen = load_tools(root)
    rules = gen.product_registry
    copy = json.loads(COPY.read_text(encoding="utf-8"))
    registry = reader.json("product/interaction/profiles.json") or {"profiles": {}, "layouts": {}}
    reader.data("boards/schema/chips.json")  # 下行解码能力变更也会使旧方案的来源指纹失效。
    tracked = repo_files(root)
    boards = read_boards(reader, gen, copy, registry)
    products = []
    for name in reader.glob("products/*/product.json"):
        data = reader.json(name)
        if not isinstance(data, dict):
            continue
        errors = rules.validate_product(data, Path(name).parent.name, registry)
        if errors:
            reader.gap("产品清单不合格", name, "；".join(errors))
            continue
        products.append({"id": data["id"], "source": name, "data": data, **copy["products"].get(data["id"], {})})

    def noted(section: str, ids, **facts) -> list[dict[str, Any]]:
        return [{"id": key, "known": key in copy[section], "name": key, **copy[section].get(key, {}),
                 **{k: f(key) for k, f in facts.items()}} for key in ids]

    catalog: dict[str, Any] = {
        "format": 1,
        "boards": boards,
        "drafts": read_drafts(reader),
        "products": products,
        "features": noted("features", rules.FEATURE_CAPABILITIES, needs=lambda k: list(rules.FEATURE_CAPABILITIES[k])),
        "plugins": noted("plugins", rules.PLUGIN_RULES, needs=lambda k: list(rules.PLUGIN_RULES[k]["capabilities"]),
                         tier=lambda k: rules.PLUGIN_RULES[k]["min_tier"]),
        "profiles": noted("profiles", registry["profiles"], needs=lambda k: registry["profiles"][k].get("required_capabilities", [])),
        "layouts": noted("layouts", registry["layouts"], needs=lambda k: registry["layouts"][k].get("required_capabilities", []),
                         font=lambda k: registry["layouts"][k].get("font_size_px")),
        "contents": noted("contents", display_contents(gen)),
        "policies": ["phone"],  # 向导导出 v2 清单，只支持 phone。
        "schemes": read_schemes(reader, copy, tracked),
        "components": noted("components", [name for name, _ in gen.COMPONENTS]),
        "apps": read_apps(reader, copy, tracked),
        "switches": read_switches(reader, copy, tracked),
        "devices": read_devices(reader),
        "actions": read_actions(reader, copy),
        "roles": copy["roles"], "kinds": copy["kinds"],
        "rules": {"id": rules.ID_PATTERN.pattern, "name": rules.NAME_PATTERN.pattern, "hardware_words": rules.CHIP_VALUE_RE.pattern,
                  "hardware_flags": "i" if rules.CHIP_VALUE_RE.flags & re.IGNORECASE else "",
                  "schema": rules.SCHEMA_VERSION, "large_min_edge": rules.LARGE_MIN_EDGE},
        "copy": {key: copy[key] for key in ("issues", "fixes", "errors", "software", "page_states", "paths", "uses", "same_board", "capabilities",
                                            "standalone_screen", "standalone_more", "ready_gap", "settings", "unread_note",
                                            "software_all", "and_more", "released", "video_ways", "older_pages")},
    }
    for layout in catalog["layouts"]:  # 字号只认 profiles.json
        layout["about"] = layout.get("about", "").replace("{font}", str(layout["font"]))
    check_copy(reader, copy, catalog)
    known = {f["id"] for f in catalog["features"]}
    starts = []
    for start in copy["starts"]:
        if set(start["features"]) <= known:
            starts.append(start)
        else:
            reader.gap("场景过期", start["id"], "场景里有仓库未登记的功能，未显示")
    catalog["starts"] = starts
    catalog["next"] = [{**role, "steps": [step for step in role["steps"] if all((root / need).exists() for need in step["needs"])]}
                       for role in copy["next"]]
    for role in copy["next"]:
        for step in role["steps"]:
            if not all((root / need).exists() for need in step["needs"]):
                reader.gap("下一步入口不存在", "、".join(step["needs"]), f"「{step['title']}」没有显示")
    catalog["facts"] = [{"name": name, **{k: fact[k] for k in ("id", "file", "holds")}} for name, fact in copy["facts"].items()]
    mark_unread(root, tracked, catalog["boards"])
    top = git(root, "rev-parse", "--show-toplevel")
    own = bool(top) and Path(top.strip()).resolve() == root.resolve()
    commit = (git(root, "rev-parse", "--short=8", "HEAD") or "").strip() or None if own else None
    catalog["gaps"] = reader.gaps
    catalog["source"] = {"commit": commit, "version": reader.text("VERSION").strip(), "fingerprint": reader.fingerprint(),
                         "files": len(reader.used)}
    return catalog
