#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""小钛首次使用：选硬件、功能、页面，导出并核对产品配置。

    first_use.py open                     生成离线选配页并打开
    first_use.py menu                     没有图形界面时，按编号选同一套内容
    first_use.py plan --board 1 ...       按编号或标识生成方案文件
    first_use.py check 方案.json          用仓库原有工具核对，生成到新目录
    first_use.py list [类别]              列出仓库里登记的全部内容
    first_use.py coverage                 清点有没有漏项

只读仓库已有文件；结果写到 .local/first-use/，不编译、不联网、不改产品清单。
"""
from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import webbrowser
from pathlib import Path
from typing import Any

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import catalog as catalog_module  # noqa: E402
import plan as plans  # noqa: E402

SKILL = catalog_module.SKILL
LEVELS = {"error": "要处理", "warn": "请留意", "info": "说明"}
STEPS = {"hardware": "硬件", "features": "功能", "pages": "页面", "confirm": "确认"}


def dump(value: Any) -> str:
    return json.dumps(value, ensure_ascii=False, indent=2) + "\n"


def write(path: Path, text: str) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")
    return path


def shown(root: Path, path: Path) -> str:
    """显示相对仓库的路径，避免把本机目录写进输出文件。"""
    path = path.resolve()
    return path.relative_to(root).as_posix() if path.is_relative_to(root) else path.name


def fresh(folder: Path, name: str) -> Path:
    """总是用新目录，不覆盖以前的结果。"""
    index = 1
    while (folder / f"{name}-{index}").exists():
        index += 1
    return folder / f"{name}-{index}"


def tool_command(root: Path) -> str:
    here = Path(__file__).resolve()
    return here.relative_to(root).as_posix() if here.is_relative_to(root) else "skills/first-use/scripts/first_use.py"


def apply(plan: dict[str, Any], op: dict[str, Any]) -> dict[str, Any]:
    """执行一条改法；只动这一处。"""
    if "set" in op:
        if op["set"] == "scheme":
            plan["pages"]["scheme"] = op["value"]
        elif op["set"] == "home":
            plan["home"] = op["value"]
        elif op["set"] == "ring":
            plan["ring_timeout_s"] = op["value"]
        else:
            plan[op["set"]] = op["value"]
        return plan
    if "ui" in op:
        plan["interaction"].update(op["ui"])
        return plan
    if "plugin" in op:
        plan["plugins"] = [p for p in plan["plugins"] if p != op["plugin"]] + ([op["plugin"]] if op["to"] else [])
        return plan
    for field, table in (("feature", plan["features"]), ("part", plan["hardware"]), ("page", plan["pages"]["changes"])):
        if field in op:
            if "use" in op:  # 写错的标识换成对的，要不要的程度不变
                table.setdefault(op["use"], table[op[field]])
            if op["to"] is None:
                table.pop(op[field], None)
            else:
                table[op[field]] = op["to"]
    return plan


# ---------------------------------------------------------------- 选择


def match(items: list[dict[str, Any]], value: str) -> list[str]:
    """先比编号、标识和全名，再看每个词是不是都对得上；空格和大小写不影响，例如“微雪 4.3”“ai对话”。"""
    plain = lambda text: re.sub(r"\s+", "", text or "").casefold()  # noqa: E731
    value, wanted = value.strip(), plain(value)
    if value.isdigit() and 1 <= int(value) <= len(items):
        return [items[int(value) - 1]["id"]]
    exact = [i["id"] for i in items if wanted in map(plain, (i["id"], i["id"].split("/")[-1], i.get("name"), i.get("model"), *i.get("aka", [])))]
    pieces = re.findall(r"[\u4e00-\u9fff]+|[^\s\u4e00-\u9fff]+", value.casefold())
    bare = [p for p in (re.sub(r"(的|英?寸屏?|开发板|板子|那块板?|这块板?|页面|页)+$", "", p) for p in pieces) if p]  # “4.3 寸”“来电页”
    for words in (pieces, bare):
        found = [i["id"] for i in items if words and all(p in plain(i.get("name") or i.get("model")) for p in words)]
        if exact or found:
            return exact or found
    return []


def choose(items: list[dict[str, Any]], value: str, label: str, tell: Any = None) -> str:
    """只对得上一项才算数，否则列出可选项；tell 用来分清同名的几项。"""
    found = match(items, value)
    if len(found) == 1:
        return found[0]
    tell = tell or (lambda i: i.get("name") or i.get("model"))
    if found:
        options = "；".join(f"{n} {tell(i)}，标识 {i['id']}" for n, i in enumerate(items, 1) if i["id"] in found)
        if len({i.get("lead", i["id"]) for i in items if i["id"] in found}) == 1:
            raise plans.PlanError(f"{label}「{value}」是同一块板，有 {len(found)} 种用法，请改填编号或标识：{options}")
        raise plans.PlanError(f"{label}「{value}」对得上 {len(found)} 项，请改填编号或标识：{options}")
    raise plans.PlanError(f"{label}「{value}」没有找到。可选：" + "、".join(f"{n} {tell(i)}" for n, i in enumerate(items, 1)))


def split(value: str | None) -> list[str]:
    """按逗号或顿号分开；只有编号或英文标识时，空格也算分隔。"""
    parts = [part.strip() for part in re.split(r"[,，、]+", value or "")]
    return [item for part in parts for item in (part.split() if re.fullmatch(r"[\w\s-]+", part, re.A) else [part] if part else [])]


def parts(catalog: dict[str, Any]) -> list[dict[str, Any]]:
    return [{"id": part, "name": catalog["copy"]["capabilities"][part]} for part in plans.PARTS]


def starts(catalog: dict[str, Any]) -> list[dict[str, Any]]:
    return catalog["products"] + catalog["starts"]


def build_plan(catalog: dict[str, Any], args: argparse.Namespace) -> dict[str, Any]:
    if getattr(args, "plan", None):
        plan = read_plan(catalog, args.plan)
    elif args.start:
        plan = plans.start(catalog, choose(starts(catalog), args.start, "起点"))
    else:
        plan = plans.empty(catalog)
    if args.board:
        plan["board"] = choose(catalog["boards"], args.board, "板子", lambda b: plans.board_label(catalog, b))
    said: dict[str, str] = {}

    def once(items: list[dict[str, Any]], item: str, label: str, place: str) -> str:
        """同一项写进两处时停下来问，不替用户取舍。"""
        found = choose(items, item, label)
        if said.setdefault(found, place) != place:
            name = next(i["name"] for i in items if i["id"] == found)
            raise plans.PlanError(f"「{name}」同时写在“{said[found]}”和“{place}”里，只留一处。")
        return found

    if args.features is not None:
        plan["features"] = {once(catalog["features"], f, "功能", "必须有"): "required" for f in split(args.features)}
    for item in split(args.optional):
        plan["features"][once(catalog["features"], item, "功能", "有就更好")] = "optional"
    for item in split(args.need):
        plan["hardware"][once(parts(catalog), item, "硬件", "一定要有")] = True
    for item in split(args.without):  # “不要 AI”也写在这里；编号只指硬件
        dropped = [] if item.isdigit() or match(parts(catalog), item) else match(catalog["features"], item)
        if len(dropped) == 1:
            plan["features"].pop(once(catalog["features"], item, "功能", "不要"), None)
        else:
            plan["hardware"][once(parts(catalog), item, "不要的硬件或功能", "不要")] = False
    if args.profile:
        plan["interaction"]["profile"] = choose(catalog["profiles"], args.profile, "操作方式")
    if args.layout:
        plan["interaction"]["layout"] = choose(catalog["layouts"], args.layout, "布局")
    if args.content:
        plan["interaction"]["display_content"] = choose(catalog["contents"], args.content, "屏幕显示")
    if args.voice:
        plan["interaction"]["voice_control"] = args.voice == "on"
    if args.scheme:
        plan["pages"]["scheme"] = choose(catalog["schemes"], args.scheme, "界面")
    pick_pages(catalog, plan, [(item, True) for item in split(args.pages_on)] + [(item, False) for item in split(args.pages_off)])
    if args.name:
        plan["name"] = args.name
    return plan


def pick_pages(catalog: dict[str, Any], plan: dict[str, Any], wanted: list[tuple[str, bool]]) -> None:
    """页面名按当前界面找。没选板子也没指定界面时，用第一套能全部对上的界面。"""
    both = {item for item, want in wanted if want} & {item for item, want in wanted if not want}
    if both:
        raise plans.PlanError(f"页面「{sorted(both)[0]}」同时写在要加上和不要的里，只留一处。")
    current = plans.find(catalog["schemes"], plans.target_scheme(catalog, plan))
    others = [s for s in catalog["schemes"] if s["selectable"] and s is not current]
    named = {s["id"]: [{**page, "id": page["key"]} for page in s["pages"]] for s in [current, *others] if s}
    free = not plan["board"] and not plan["pages"]["scheme"]
    for scheme in ([current, *others] if free else [current]) if wanted else []:
        found = [match(named[scheme["id"]], item) for item, _ in wanted]
        if all(len(hit) == 1 for hit in found):
            plan["pages"]["changes"].update({hit[0]: want for hit, (_, want) in zip(found, wanted, strict=True)})
            if scheme is not current:
                plan["pages"]["scheme"] = scheme["id"]
            return
    for item, want in wanted:
        if not match(named[current["id"]], item):
            has = [s for s in others if match(named[s["id"]], item)]
            if has:
                raise plans.PlanError(f"「{current['name']}」里没有页面「{item}」，" + "、".join(f"「{s['name']}」" for s in has)
                                      + f"里有。要换界面，加 --scheme {has[0]['id']}。")
        plan["pages"]["changes"][choose(named[current["id"]], item, "页面")] = want


def read_plan(catalog: dict[str, Any], path: Path) -> dict[str, Any]:
    try:
        raw = json.loads(path.read_text(encoding="utf-8-sig"))
    except FileNotFoundError as exc:
        raise plans.PlanError(f"找不到文件「{path.name}」，看看路径和文件名对不对。") from exc
    except (OSError, UnicodeError) as exc:
        raise plans.PlanError(f"打不开文件「{path.name}」，它可能没有读取权限，或者不是文本文件。") from exc
    except ValueError as exc:
        errors = catalog["copy"]["errors"]
        raise plans.PlanError(errors["json"].replace("{where}", errors["json_line"].replace("{line}", str(exc.lineno)))) from exc
    return plans.load(catalog, raw)


# ---------------------------------------------------------------- 输出


def render_page(root: Path, catalog: dict[str, Any], plan: dict[str, Any] | None) -> str:
    """把模板、规则和目录合成一个文件；页面不请求任何外部资源。"""
    data = {"catalog": catalog, "preset": plan, "tool": tool_command(root)}
    body = json.dumps(data, ensure_ascii=False, separators=(",", ":")).replace("</", "<\\/").replace("\u2028", "\\u2028").replace("\u2029", "\\u2029")
    html = (SKILL / "assets/wizard.html").read_text(encoding="utf-8")
    for mark, content in (("/*RULES*/", (SKILL / "assets/rules.js").read_text(encoding="utf-8")), ("/*DATA*/", body)):
        if html.count(mark) != 1:
            raise plans.PlanError(f"界面模板缺少 {mark} 标记")
        html = html.replace(mark, content)
    return html


def describe(catalog: dict[str, Any], plan: dict[str, Any]) -> list[str]:
    """方案的文字说明，图形和文字两种方式共用同一套判断。"""
    issues = plans.evaluate(catalog, plan)
    verdict = plans.outcome(catalog, plan, issues)
    board = plans.find(catalog["boards"], plan["board"])
    ui = plans.interaction(catalog, plan, board)
    level = {"required": "必须有", "optional": "有就更好"}
    lines = [f"板子：{plans.board_label(catalog, board) if board else plan['board'] or '还没选'}"]
    wants = [f"{catalog['copy']['capabilities'].get(p, p)}{'要用' if use else '不用'}" for p, use in plan["hardware"].items()]
    if wants:
        lines.append("硬件要求：" + "、".join(wants))
    lines.append("功能：" + ("、".join(f"{plans.words(catalog, 'features', f)}（{level[v]}）" for f, v in plan["features"].items()) or "还没选"))
    lines.append(f"操作方式：{plans.words(catalog, 'profiles', ui['profile'])}，{plans.words(catalog, 'layouts', ui['layout'])}，"
                 f"语音控制{'开' if ui['voice_control'] else '关'}"
                 + (f"，屏幕显示{plans.words(catalog, 'contents', ui['display_content'])}" if ui["display_content"] else ""))
    scheme = plans.find(catalog["schemes"], plans.target_scheme(catalog, plan))
    if scheme:
        rows = plans.page_rows(catalog, plan)
        states = catalog["copy"]["page_states"]
        count = {state: sum(r["state"] == state for r in rows) for state in states}
        if board:
            lines.append(f"界面方案：{scheme['name']}，" + "，".join(f"{states[s]['name']} {n}" for s, n in count.items() if n))
        else:
            lines.append(f"界面方案：{scheme['name'] if plan['pages']['scheme'] else '还没定，先按 ' + scheme['name'] + ' '}"
                         f"勾选了 {sum(r['want'] for r in rows)} 个页面，选好板子才知道哪些已生效")
        named = {page["key"]: page["name"] for page in scheme["pages"]}
        for want, title in ((True, "要的页面"), (False, "不要的页面")):
            picked = [named[r["key"]] + (f"（{states[r['state']]['name']}）" if board and r["state"] != "off" else "")
                      for r in rows if r["changed"] and r["want"] is want]
            if picked:
                lines.append(f"{title}：{'、'.join(picked)}。页面勾选只记录意向，不会改固件。")
    for issue in issues:
        lines.append(f"[{LEVELS[issue['level']]}] {issue['text']}")
        if issue["fixes"] and issue["level"] != "info":
            lines.append("    可以：" + "；".join(fix["text"] for fix in issue["fixes"]))
    if board and board["download"]:
        lines += [f"已发布固件：{board['download']}，各板下载页 docs/downloads.md",
                  f"刷入前：{board['before']}步骤看 {board['guide'] or 'docs/boards/README.md'}"]
        if board["link"]:
            lines.append(f"下载：{board['link']}")
    lines.append("结果：" + ("可以导出产品配置" if verdict["export"] else
                            "使用现成固件，不需要产品配置" if verdict["ok"] and verdict["path"] == "fixed" else "暂时不能导出，先处理上面“要处理”的项"))
    return lines


SECTIONS = {
    "boards": ("板子", lambda c, b: f"{c['copy']['same_board'] if b['lead'] != b['id'] else ''}{b['model']}{'（版次 ' + b['revision'] + '）' if b['revision'] and b['path'] != 'host' else ''}｜{plans.use_of(c, b)}{'，已发布 ' + b['download'].split('+')[0] if b['download'] else ''}｜{'、'.join(c['copy']['capabilities'].get(x, x) for x in b['capabilities'])}"),
    "drafts": ("草稿板表（不能选）", lambda c, x: x["model"]),
    "products": ("现有产品", lambda c, x: f"{x.get('name', x['id'])}｜{x.get('about', '')}"),
    "starts": ("使用场景", lambda c, x: f"{x['name']}｜{x['about']}"),
    "features": ("功能", lambda c, x: f"{x['name']}｜{x.get('about', '')}｜需要{'、'.join(c['copy']['capabilities'].get(n, n) for n in x['needs'])}"),
    "profiles": ("操作方式", lambda c, x: f"{x['name']}｜{x.get('about', '')}"),
    "layouts": ("布局", lambda c, x: f"{x['name']}｜{x.get('about', '')}"),
    "contents": ("屏幕显示", lambda c, x: f"{x['name']}｜{x.get('about', '')}"),
    "plugins": ("插件", lambda c, x: f"{x['name']}｜{x.get('about', '')}"),
    "pages": ("页面", None),
    "apps": ("脚本作品", lambda c, x: f"{x['name']}｜{x['about']}"),
    "components": ("组成模块", lambda c, x: x["name"]),
    "devices": ("可接器件", lambda c, x: f"{c['roles'].get(x['role'], x['role'])}｜{'、'.join(x['models'])}"),
    "actions": ("界面动作", lambda c, x: x["about"] or "还没有说明"),
    "switches": ("构建开关", lambda c, x: x["about"] or x["prompt"]),
}


def listing(catalog: dict[str, Any], section: str) -> list[str]:
    title, line = SECTIONS[section]
    if section == "pages":
        lines = []
        for scheme in catalog["schemes"]:
            lines.append(f"{scheme['name']}（{scheme['id']}，{len(scheme['pages'])} 个）")
            lines += [f"  {n:>2}. {p['name']}｜{catalog['kinds'][p['kind']]}｜{p['about']}  [{p['source']}]" for n, p in enumerate(scheme["pages"], 1)]
        return [f"{title}：{sum(len(s['pages']) for s in catalog['schemes'])} 个", *lines]
    count = f"{len(catalog[section])} 个"
    if section == "boards":
        real, desk = (len({b["lead"] for b in catalog["boards"] if (b["path"] == "host") is host}) for host in (False, True))
        extra = len(catalog["boards"]) - real - desk
        count = f"{real} 块实物，{desk} 个电脑虚拟板" + (f"。{extra} 块有两种用法，分两项列出" if extra else "")
    return [f"{title}：{count}", *[f"  {n:>2}. {item['id']}  {line(catalog, item)}" for n, item in enumerate(catalog[section], 1)]]


# ---------------------------------------------------------------- 核对与清点


def defines(text: str) -> dict[str, str]:
    return {name: value.strip().strip('"') for name, value in re.findall(r"^#define (XIAOTAI_\w+)[ \t]+([^\\\n]+)$", text, re.M)}


def check(root: Path, catalog: dict[str, Any], plan: dict[str, Any], out: Path | None) -> tuple[int, list[str]]:
    """写出产品配置，交给仓库自己的校验和生成工具，再从生成结果读回来比对。"""
    issues = plans.evaluate(catalog, plan)
    verdict = plans.outcome(catalog, plan, issues)
    board = plans.find(catalog["boards"], plan["board"])
    safe = plan["name"] if re.fullmatch(r"[a-z0-9-]{1,60}", plan["name"]) else "plan"
    folder = out or fresh(root / ".local/first-use/out", safe)
    if folder.exists() and any(folder.iterdir()):
        raise plans.PlanError(f"{shown(root, folder)} 不是空目录，换一个新目录。")
    lines = describe(catalog, plan)
    write(folder / "plan.json", dump(plan))
    write(folder / "pages.json", dump(plans.pages_file(catalog, plan)))
    lines += ["", f"方案：{shown(root, folder / 'plan.json')}", f"界面方案：{shown(root, folder / 'pages.json')}"]
    if not verdict["export"]:
        if verdict["ok"] and verdict["path"] == "fixed":
            variant = next((v["name"] for v in board["variants"] if v["default"]), None)
            option = f" --variant {variant}" if variant and len(board["variants"]) > 1 else ""
            lines += [f"查看构建命令（不会编译）：python tools/build.py --board {board['id']}{option} --dry-run"]
            write(folder / "summary.md", "\n".join(["# 选配结果", "", *lines]) + "\n")
            return 0, lines
        write(folder / "summary.md", "\n".join(["# 选配结果", "", *lines]) + "\n")
        return 1, lines
    data = plans.product(catalog, plan)
    product = write(folder / data["id"] / "product.json", dump(data))
    gen = catalog_module.load_tools(root)
    try:
        _, view = gen.validate(root, root / board["manifest"], product)
    except ValueError as exc:
        return 1, [*lines, f"仓库校验没有通过：{exc}"]
    generated = folder / "generated"
    if board["path"] in ("tailored", "recorded") and board["platform"] == "esp-idf":
        target = folder / "firmware"
        command = ["tools/build_3_0.py", "--board", board["manifest"], "--product", str(product), "--out", str(target), "--generate-only"]
        generated = target / "project/generated"
    else:
        command = ["tools/generate_3_0_config.py", "--board", board["manifest"], "--product", str(product), "--out", str(generated)]
    again = ["tools/generate_3_0_config.py", "--board", board["manifest"], "--product", str(product), "--out", str(generated), "--check"]
    for step, args in (("生成工具", command), ("生成器回读", again)):
        done = subprocess.run([sys.executable, *args], cwd=root, capture_output=True, text=True, encoding="utf-8", errors="replace",
                              env={**os.environ, "PYTHONUTF8": "1"}, timeout=300)
        if done.returncode:
            reason = (done.stderr or done.stdout).strip().splitlines()[-1:]
            return 1, [*lines, f"仓库{step}报错：" + "".join(reason).replace(str(root), ".")]
    header = (generated / gen.HEADER_NAME).read_text(encoding="utf-8")
    got, ui = defines(header), plans.resolved(catalog, plan, board)
    expected = {"XIAOTAI_PRODUCT_ID": data["id"], "XIAOTAI_BOARD_ID": board["id"], "XIAOTAI_PRODUCT_HOME": data["home"],
                "XIAOTAI_PRODUCT_FEATURES": ",".join(sorted(view["features"])), "XIAOTAI_PRODUCT_INTERACTION": ui[0],
                "XIAOTAI_PRODUCT_LAYOUT": ui[1], "XIAOTAI_PRODUCT_VOICE_CONTROL": str(ui[2]),
                "XIAOTAI_PRODUCT_RING_TIMEOUT_S": str(data["arbitration"]["ring_timeout_s"])}
    if "display_content" in data["interaction"]:
        expected["XIAOTAI_PRODUCT_DISPLAY_CONTENT"] = data["interaction"]["display_content"]
    if "XIAOTAI_PRODUCT_FEATURES" in got:
        got["XIAOTAI_PRODUCT_FEATURES"] = ",".join(sorted(filter(None, got["XIAOTAI_PRODUCT_FEATURES"].split(","))))
    wrong = [f"{key}：应为 {value}，实际 {got.get(key, '没有')}" for key, value in expected.items() if got.get(key) != value]
    if json.loads(product.read_text(encoding="utf-8")) != data or plans.load(catalog, json.loads((folder / "plan.json").read_text(encoding="utf-8"))) != plan:
        wrong.append("写出的文件读回后不一致")
    if wrong:
        return 1, [*lines, "生成结果与方案不一致：", *["  " + item for item in wrong]]
    names = [plans.words(catalog, "features", f) for f in view["features"]]
    lines += [f"产品配置：{shown(root, product)}", f"生成结果：{shown(root, generated)}",
              f"已读回：功能 {'、'.join(names) or '无'}；{plans.words(catalog, 'profiles', ui[0])}，{plans.words(catalog, 'layouts', ui[1])}",
              "仓库生成器逐字节回读一致",
              "验证状态：主机已验证配置和生成；没有编译，待实板验证"]
    if verdict["registered"]:
        lines.append(f"直接用登记工程（不会编译）：python tools/build.py --board {board['id']} --dry-run")
    elif board["shared"] and product.resolve().is_relative_to(root):
        lines.append(f"查看构建命令（不会编译）：python tools/build.py --board {board['id']} --product {shown(root, product)} --dry-run")
    write(folder / "summary.md", "\n".join(["# 选配结果", "", *lines]) + "\n")
    return 0, lines


def coverage(root: Path, catalog: dict[str, Any]) -> dict[str, Any]:
    """换一种读法重新清点仓库，再和目录求差集；与 catalog.py 的解析互相独立。"""
    def text(name: str) -> str:
        path = root / name
        return path.read_text(encoding="utf-8", errors="replace") if path.is_file() else ""

    def ids(section: str) -> set[str]:
        return {item["id"] for item in catalog[section]}

    def pages(scheme: str) -> set[str]:
        entry = plans.find(catalog["schemes"], scheme)
        return {p["key"].split("/", 1)[1] for p in entry["pages"]} if entry else set()

    registry = text("tools/firmware/product_registry.py")

    def table(name: str) -> set[str]:
        block = re.search(rf"^{name}\b[^={{]*= *\{{(.*?)^\S", registry, re.M | re.S)
        inner = re.sub(r"\{[^{}]*\}", "{}", block.group(1)) if block else ""  # 只留最外层的键
        return set(re.findall(r'"([\w-]+)":', inner))

    profiles = json.loads(text("product/interaction/profiles.json"))
    generator = text("tools/generate_3_0_config.py")
    c = catalog_module
    esp_names = set(re.findall(r"case (PAGE_\w+):", text(c.ESP_UI)))
    contract = text(c.CONTRACT)

    def branches(function: str) -> set[str]:
        body = re.search(rf"static void {function}\(.*?^\}}", text(c.LIVE), re.M | re.S)
        return {str(1 + len(re.findall(r"^    (?:\} else )?if \(", body.group(0), re.M)) if body else 0)}

    tracked = c.repo_files(root)
    models = {model for name in tracked if re.search(r"^(boards/schema|hal/drivers/\w+)/devices\.json$", name)
              for group in re.findall(r'"models":\s*\[([^\]]*)\]', text(name)) for model in re.findall(r'"([^"]+)"', group)}

    actual = {
        "板子": (ids("boards"), {json.loads(p.read_text(encoding="utf-8"))["id"] for p in root.glob("boards/*/*/board.json")}
                 | {json.loads(text(m))["id"] for m in re.findall(r'"(firmware/\S+?/board\.json)"', generator)}),
        "产品": (ids("products"), {p.parent.name for p in root.glob("products/*/product.json")}),
        "功能": (ids("features"), table("FEATURE_CAPABILITIES")),
        "插件": (ids("plugins"), table("PLUGIN_RULES")),
        "操作方式": (ids("profiles"), set(profiles["profiles"])),
        "布局": (ids("layouts"), set(profiles["layouts"])),
        "屏幕显示": (ids("contents"), set(re.findall(r'"(\w+)"', (re.search(r"^DISPLAY_CONTENT = \((.*?)\)", registry, re.M | re.S) or [""])[0]))),
        "组成模块": (ids("components"), set(re.findall(r'^    \("(xiaotai_\w+)", lambda', generator, re.M))),
        "ESP 触摸页面": (pages("esp-touch"), esp_names),
        "3.0 单色屏状态数": ({str(len(pages("live-oled")))}, branches("build_compact_view")),
        "3.0 双眼状态数": ({str(len(pages("live-eyes")))}, branches("build_eye_view")),
        "3.0 触摸页签数": ({str(len([p for p in pages("live-touch") if not p.startswith("build_") and p != "overlay"]))},
                       {str(len(set(re.findall(r"v->tabs\[(\d)\], sizeof", text(c.LIVE)))))}),
        "界面动作": ({a["id"] for a in catalog["actions"]},
                 set(re.findall(r"^    (XIAOTAI_UI_\w+)", contract[contract.find("typedef enum"):contract.find("typedef struct")], re.M))),
        "脚本作品": (ids("apps"), {p.relative_to(root).as_posix() for d in root.glob("product/*") if d.name in ("apps", "templates") or d.name.endswith("_apps")
                                for p in d.rglob("*") if p.suffix in (".lua", ".py", ".json")}),
        "网页": (pages("web"), {name for name in tracked if name.endswith(".html") and not re.search(r"tests?/|third_party|components/|^skills/", name)}),
        "可接器件": ({model for d in catalog["devices"] for model in d["models"]}, models),
        "构建开关": (ids("switches"), {word for name in tracked if re.search(r"(^|/)Kconfig[^/]*$", name) and not re.search(r"third_party|components/(espressif|\w+__)", name)
                                   for word in re.findall(r"^\s*(?:menu)?config\s+(\w+)\s*$", text(name), re.M)}),
        "草稿板表": ({d["source"] for d in catalog["drafts"]},
                 {p.relative_to(root).as_posix() for p in root.glob("boards/schema/fixtures/*.json") if '"id"' in p.read_text(encoding="utf-8")}),
    }
    rows, missing = [], []
    for name, (listed, found) in actual.items():
        rows.append({"name": name, "listed": len(listed), "found": len(found), "missing": sorted(found - listed), "extra": sorted(listed - found)})
        missing += [f"{name}：{item}" for item in sorted(found ^ listed)]
    # 只缺中文说明的条目已经按原名列出，不算漏项；读不到、对不上、依据变了才算。
    missing += [f"{gap['kind']} {gap['source']}：{gap['detail']}" for gap in catalog["gaps"] if gap["kind"] != "缺说明"]
    return {"rows": rows, "missing": missing, "notes": [gap for gap in catalog["gaps"] if gap["kind"] == "缺说明"]}


# ---------------------------------------------------------------- 命令


def menu(root: Path, catalog: dict[str, Any], args: argparse.Namespace) -> int:
    """按编号选择；任何一步留空都表示保持现在的选择。"""
    plan = build_plan(catalog, args)

    def ask(prompt: str) -> str:
        try:
            return input(prompt + "：").strip()
        except EOFError:
            return ""

    def pick(prompt: str, items: list[dict[str, Any]], label: str) -> list[str]:
        while True:
            value = ask(prompt)
            try:
                return [choose(items, item, label) for item in split(value)]
            except plans.PlanError as exc:
                if not sys.stdin.isatty():  # 输入来自管道时重问会让后面的答案错位
                    raise
                print(f"{exc}\n请重新输入。")

    if not args.start and not args.plan:
        print("\n".join(["从哪里开始（可以跳过）", *[f"  {n}. {s['name']}：{s['about']}" for n, s in enumerate(starts(catalog), 1)]]))
        picked = pick("起点编号", starts(catalog), "起点")
        if picked:
            keep = plan
            plan = plans.start(catalog, picked[0], keep["board"])
            plan["hardware"].update(keep["hardware"])
            plan["features"].update(keep["features"])
    print("\n1/4 硬件\n" + "\n".join(listing(catalog, "boards")[1:]))
    for item in pick("板子编号", catalog["boards"], "板子")[:1]:
        plan["board"] = item
    print("\n".join(f"  {n}. {p['name']}" for n, p in enumerate(parts(catalog), 1)))
    for item in pick("一定要有的硬件，可多选", parts(catalog), "硬件"):
        plan["hardware"][item] = True
    for item in pick("这次不用的硬件，可多选", parts(catalog), "硬件"):
        plan["hardware"][item] = False
    print("\n2/4 功能")
    board = plans.find(catalog["boards"], plan["board"])
    for number, feature in enumerate(catalog["features"], 1):
        state = catalog["copy"]["software"][plans.feature_state(catalog, plan, feature["id"], board)]
        mark = "✓" if feature["id"] in plan["features"] else " "
        print(f"  [{mark}] {number}. {feature['name']}：{feature['about']}（{state}）")
    picked = pick("必须有的功能，可多选；留空保持不变", catalog["features"], "功能")
    if picked:
        plan["features"] = {item: "required" for item in picked}
    for item in pick("有就更好的功能，可多选", catalog["features"], "功能"):
        plan["features"][item] = "optional"
    print("\n".join(listing(catalog, "profiles")[1:]))
    for item in pick("操作方式编号，留空按板子推荐", catalog["profiles"], "操作方式")[:1]:
        plan["interaction"]["profile"] = item
    if catalog["contents"]:
        print("\n".join(listing(catalog, "contents")[1:]))
        for item in pick("屏幕上显示什么，留空不指定", catalog["contents"], "屏幕显示")[:1]:
            plan["interaction"]["display_content"] = item
    print("\n3/4 页面")
    options = [s for s in catalog["schemes"] if s["selectable"]]
    active = plans.active_schemes(catalog, plan)
    print("\n".join(f"  {n}. {s['name']}（{'这份方案生成后就有' if s['id'] in active else '要另接'}）：{s['about']}" for n, s in enumerate(options, 1)))
    for item in pick(f"用哪套界面，留空用「{plans.words(catalog, 'schemes', plans.target_scheme(catalog, plan))}」", options, "界面")[:1]:
        plan["pages"]["scheme"] = item
    scheme = plans.find(catalog["schemes"], plans.target_scheme(catalog, plan))
    keyed = [{**page, "id": page["key"]} for page in scheme["pages"]]
    for number, (page, row) in enumerate(zip(keyed, plans.page_rows(catalog, plan), strict=True), 1):
        print(f"  [{'✓' if row['want'] else ' '}] {number}. {page['name']}：{page['about']}（{catalog['copy']['page_states'][row['state']]['name']}）")
    for item in pick("要加上的页面，可多选", keyed, "页面"):
        plan["pages"]["changes"][item] = True
    for item in pick("不要的页面，可多选", keyed, "页面"):
        plan["pages"]["changes"][item] = False
    print("\n4/4 确认")
    name = ask(f"产品英文名，留空用 {plan['name']}")
    plan["name"] = name or plan["name"]
    print("\n" + "\n".join(describe(catalog, plan)))
    return save(root, plan, args.out)


def save(root: Path, plan: dict[str, Any], out: Path | None) -> int:
    safe = plan["name"] if re.fullmatch(r"[a-z0-9-]{1,60}", plan["name"]) else "plan"
    if out is None:
        index = 1
        while (root / f".local/first-use/plans/{safe}-{index}.json").exists():
            index += 1
        out = root / f".local/first-use/plans/{safe}-{index}.json"
    elif out.exists():
        raise plans.PlanError(f"{out.name} 已经存在，换一个文件名。")
    write(out, dump(plan))
    print(f"\n方案已保存：{shown(root, out)}\n下一步：python {tool_command(root)} check {shown(root, out)}")
    return 0


def parser() -> argparse.ArgumentParser:
    top = argparse.ArgumentParser(description="小钛首次使用：选硬件、功能和页面，导出并核对产品配置。")
    top.add_argument("--repo", type=Path, help="仓库根目录；默认自动查找")
    sub = top.add_subparsers(dest="command", required=True)
    chosen = argparse.ArgumentParser(add_help=False)
    for flag, text in (("--start", "现有产品或场景"), ("--board", "板子"), ("--features", "必须有的功能，逗号分隔"),
                       ("--optional", "有就更好的功能"), ("--need", "一定要有的硬件"), ("--without", "不要的硬件或功能"),
                       ("--profile", "操作方式"), ("--layout", "布局"), ("--content", "屏幕上显示什么"), ("--scheme", "界面方案用哪套界面"),
                       ("--pages-on", "要加上的页面"), ("--pages-off", "不要的页面"), ("--name", "产品英文名")):
        chosen.add_argument(flag, help=text + "；可填编号、标识或中文名" if flag != "--name" else text)
    chosen.add_argument("--voice", choices=("on", "off"), help="语音控制")
    chosen.add_argument("--plan", type=Path, help="接着已有方案改")
    page = sub.add_parser("open", parents=[chosen], help="生成离线选配页并打开")
    page.add_argument("--out", type=Path, help="默认 .local/first-use/index.html")
    page.add_argument("--no-browser", action="store_true", help="只生成文件")
    for name, text in (("menu", "按编号选择"), ("plan", "按参数生成方案")):
        sub.add_parser(name, parents=[chosen], help=text).add_argument("--out", type=Path, help="方案文件，不能已存在")
    verify = sub.add_parser("check", help="核对方案并生成")
    verify.add_argument("file", type=Path)
    verify.add_argument("--out", type=Path, help="新的空目录")
    show = sub.add_parser("list", help="列出全部内容")
    show.add_argument("section", nargs="?", help="只看一类：" + "、".join(f"{key} {title}" for key, (title, _) in SECTIONS.items()))
    sub.add_parser("coverage", help="清点有没有漏项")
    return top


def main(argv: list[str]) -> int:
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace")
    args = parser().parse_args(argv)
    try:
        root = catalog_module.find_repo(args.repo)
        catalog = catalog_module.build(root)
        if args.command == "open":
            preset = any(getattr(args, key) not in (None, False) for key in vars(args) if key not in ("command", "repo", "out", "no_browser"))
            plan = build_plan(catalog, args) if preset else None
            target = write(args.out or root / ".local/first-use/index.html", render_page(root, catalog, plan))
            print(f"选配页：{shown(root, target)}")
            if plan:
                print("\n".join(describe(catalog, plan)))
            if not args.no_browser and not webbrowser.open(target.resolve().as_uri()):
                print("没有打开浏览器，请双击这个文件。")
            return 0
        if args.command == "menu":
            return menu(root, catalog, args)
        if args.command == "plan":
            plan = build_plan(catalog, args)
            print("\n".join(describe(catalog, plan)))
            return save(root, plan, args.out)
        if args.command == "check":
            code, lines = check(root, catalog, read_plan(catalog, args.file), args.out)
            print("\n".join(lines))
            return code
        if args.command == "list":
            kinds = [{"id": key, "name": title} for key, (title, _) in SECTIONS.items()]
            shown_kinds = [choose(kinds, args.section, "类别")] if args.section else SECTIONS
            print("\n\n".join("\n".join(listing(catalog, s)) for s in shown_kinds))
            for gap in catalog["gaps"]:
                print(f"[缺口] {gap['kind']} {gap['source']}：{gap['detail']}")
            return 0
        result = coverage(root, catalog)
        for row in result["rows"]:
            print(f"{row['name']}：列出 {row['listed']}，清点 {row['found']}")
        for item in result["missing"]:
            print(f"[漏项] {item}")
        for gap in result["notes"]:
            print(f"[待补说明] {gap['source']}")
        print("有漏项" if result["missing"] else "通过")
        return 1 if result["missing"] else 0
    except (catalog_module.RepoError, plans.PlanError) as exc:
        print(f"没有完成：{exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
