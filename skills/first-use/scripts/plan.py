# SPDX-License-Identifier: MIT
"""选配方案的读入、核对和换算。

规则来自 catalog.py 从仓库读出的结果；这里只负责对照方案给出提示和改法。界面里的 assets/rules.js 与本文件
一一对应，test_first_use.py 用同一批方案比对两边输出。
"""
from __future__ import annotations

import copy as copylib
import itertools
import json
import re
from typing import Any

FORMAT = "xiaotai-first-use-plan"
PAGES_FORMAT = "xiaotai-first-use-pages"
VERSION = 1
PARTS = ("display", "touch", "camera", "audio", "buttons")
RING = 30
UI = ("profile", "layout", "voice_control", "display_content")
APP = "companion"


class PlanError(ValueError):
    pass


def empty(catalog: dict[str, Any]) -> dict[str, Any]:
    return {"format": FORMAT, "version": VERSION, "name": "my-xiaotai", "start": None, "board": None, "hardware": {},
            "features": {}, "interaction": dict.fromkeys(UI),
            "applications": [APP], "home": APP, "ring_timeout_s": RING, "plugins": [],
            "pages": {"scheme": None, "changes": {}},
            "source": {"commit": catalog["source"]["commit"], "fingerprint": catalog["source"]["fingerprint"]}}


def find(items: list[dict[str, Any]], key: Any, field: str = "id") -> dict[str, Any] | None:
    return next((item for item in items if item[field] == key), None)


def words(catalog: dict[str, Any], section: str, key: str) -> str:
    entry = find(catalog[section], key)
    return entry["name"] if entry else key


def has(board: dict[str, Any], part: str) -> bool:
    return any(cap == part or cap.startswith(part + "-") for cap in board["capabilities"])


def from_product(catalog: dict[str, Any], data: dict[str, Any], name: str) -> dict[str, Any]:
    plan = empty(catalog)
    plan["name"] = name
    plan["features"] = {**{f: "required" for f in data["required_features"]}, **{f: "optional" for f in data["optional_features"]}}
    ui = data["interaction"]
    plan["interaction"] = {key: ui.get(key) for key in UI}
    plan["applications"], plan["home"] = list(data["applications"]), data["home"]
    plan["ring_timeout_s"] = data.get("arbitration", {}).get("ring_timeout_s", RING)
    plan["plugins"] = list(data.get("plugins", []))
    return plan


def start(catalog: dict[str, Any], key: str, board: str | None = None) -> dict[str, Any]:
    """从现有产品或场景起步；只填初值，后面都能改。"""
    product, scene = find(catalog["products"], key), find(catalog["starts"], key)
    if product:
        plan = from_product(catalog, product["data"], "my-" + key)
    elif scene:
        plan = empty(catalog)
        plan["name"], plan["features"] = "my-" + key, dict(scene["features"])
        plan["hardware"] = {part: True for part in scene["hardware"]}
        plan["interaction"].update(scene.get("interaction", {}))
    else:
        raise PlanError(f"没有起点「{key}」")
    plan["start"], plan["board"] = key, board
    return plan


# ---------------------------------------------------------------- 读入


def _is_int(value: Any) -> bool:
    return (isinstance(value, int) and not isinstance(value, bool)) or (isinstance(value, float) and value.is_integer())


def _names(value: Any) -> bool:
    return isinstance(value, list) and all(isinstance(item, str) for item in value) and len(set(value)) == len(value)


def _text(value: Any) -> bool:
    return value is None or isinstance(value, str)


def load(catalog: dict[str, Any], raw: Any, current: dict[str, Any] | None = None) -> dict[str, Any]:
    """读方案、界面方案或仓库的 product.json。格式不对就整份拒绝；不认识的条目保留，交给核对提示。"""
    errors = catalog["copy"]["errors"]

    def need(ok: bool, field: str) -> None:
        if not ok:
            raise PlanError(errors["field"].replace("{field}", field))

    if not isinstance(raw, dict):
        raise PlanError(errors["format"])
    if "format" not in raw and "schema_version" in raw and "interaction" in raw:
        need(raw["schema_version"] == catalog["rules"]["schema"], "schema_version")
        need(isinstance(raw.get("id"), str), "id")
        for field in ("applications", "required_features", "optional_features"):
            need(_names(raw.get(field)), field)
        need(_names(raw.get("plugins", [])), "plugins")
        need(isinstance(raw.get("home"), str), "home")
        ui = raw["interaction"]
        need(isinstance(ui, dict) and isinstance(ui.get("profile"), str) and isinstance(ui.get("layout"), str)
             and ui.get("voice_control") in (None, True, False) and not _is_int(ui.get("voice_control"))
             and _text(ui.get("display_content")), "interaction")
        rules = raw.get("arbitration", {})
        need(isinstance(rules, dict) and _is_int(rules.get("ring_timeout_s", RING)), "arbitration")
        need(not set(raw["required_features"]) & set(raw["optional_features"]), "optional_features")
        plan = from_product(catalog, raw, raw["id"])
        if current:
            plan["board"], plan["hardware"] = current["board"], dict(current["hardware"])
        return plan
    if raw.get("format") not in (FORMAT, PAGES_FORMAT):
        raise PlanError(errors["format"])
    if raw.get("version") != VERSION or isinstance(raw.get("version"), bool):
        shown = json.dumps(raw.get("version"), ensure_ascii=False, separators=(",", ":"))
        raise PlanError(errors["version"].replace("{version}", shown))
    if raw["format"] == PAGES_FORMAT:
        need(_text(raw.get("scheme")), "scheme")
        pages = raw.get("pages")
        need(isinstance(pages, list) and all(isinstance(p, dict) and isinstance(p.get("key"), str) and
                                             isinstance(p.get("want"), bool) for p in pages), "pages")
        plan = copylib.deepcopy(current) if current else empty(catalog)
        plan["pages"] = {"scheme": raw.get("scheme"), "changes": {**plan["pages"]["changes"], **{p["key"]: p["want"] for p in pages}}}
        return plan
    plan = empty(catalog)
    for field in ("start", "board"):
        need(_text(raw.get(field)), field)
        plan[field] = raw.get(field)
    need(isinstance(raw.get("name", ""), str), "name")
    plan["name"] = raw.get("name", "")
    hardware = raw.get("hardware", {})
    need(isinstance(hardware, dict) and all(isinstance(v, bool) for v in hardware.values()), "hardware")
    features = raw.get("features", {})
    need(isinstance(features, dict) and all(v in ("required", "optional") for v in features.values()), "features")
    ui = raw.get("interaction", {})
    need(isinstance(ui, dict) and all(_text(ui.get(key)) for key in ("profile", "layout", "display_content"))
         and (ui.get("voice_control") is None or isinstance(ui.get("voice_control"), bool)), "interaction")
    need(_names(raw.get("applications", [APP])), "applications")
    need(isinstance(raw.get("home", APP), str), "home")
    need(_is_int(raw.get("ring_timeout_s", RING)), "ring_timeout_s")
    need(_names(raw.get("plugins", [])), "plugins")
    pages = raw.get("pages", {})
    need(isinstance(pages, dict) and _text(pages.get("scheme")) and isinstance(pages.get("changes", {}), dict)
         and all(isinstance(v, bool) for v in pages.get("changes", {}).values()), "pages")
    source = raw.get("source", {})
    need(isinstance(source, dict) and _text(source.get("commit")) and _text(source.get("fingerprint")), "source")
    plan.update(hardware=dict(hardware), features=dict(features),
                interaction={key: ui.get(key) for key in UI},
                applications=list(raw.get("applications", [APP])), home=raw.get("home", APP),
                ring_timeout_s=int(raw.get("ring_timeout_s", RING)), plugins=list(raw.get("plugins", [])),
                pages={"scheme": pages.get("scheme"), "changes": dict(pages.get("changes", {}))},
                source={"commit": source.get("commit"), "fingerprint": source.get("fingerprint")})
    return plan


# ---------------------------------------------------------------- 换算


def interaction(catalog: dict[str, Any], plan: dict[str, Any], board: dict[str, Any] | None) -> dict[str, Any]:
    """没有指定的按板子推荐：触摸大屏、有屏按键、无屏依次问仓库规则，取第一个在这块板上成立的。"""
    asked, off = plan["interaction"], {part for part, use in plan["hardware"].items() if not use}
    if board and board["path"] == "fixed":
        variant = next((v for v in board["variants"] if v["default"]), board["variants"][0])
        auto = {"profile": variant["profile"], "layout": variant["layout"], "voice_control": True}
    else:
        tries = [(profile, layout) for profile, layout, part in (("touch-full", "large", "touch"), ("display-key", "large", "display"),
                                                                 ("headless-key", "none", ""))
                 if asked["profile"] in (None, profile) and not {part, "display" if part else ""} & off]
        first = tries[0] if tries else (asked["profile"] or "headless-key", "large")
        auto = {"profile": first[0], "layout": "compact" if first[1] == "large" else first[1], "voice_control": True}
        voices = (True, False) if asked["voice_control"] is None else (asked["voice_control"],)
        for voice, (profile, layout) in itertools.product(voices, tries):
            real = ((board or {}).get("resolve") or {}).get(ui_key({"profile": profile, "layout": layout, "voice_control": voice,
                                                                    "display_content": asked["display_content"]}))
            if isinstance(real, list):
                auto = {"profile": real[0], "layout": real[1], "voice_control": bool(real[2])}
                break
    return {key: asked[key] if asked[key] is not None else auto.get(key) for key in UI}


def ui_key(ui: dict[str, Any]) -> str:
    """catalog.py 里组合表的键。"""
    return f"{ui['profile']}|{ui['layout']}|{int(ui['voice_control'])}|{ui['display_content'] or ''}"


def resolved(catalog: dict[str, Any], plan: dict[str, Any], board: dict[str, Any] | None) -> Any:
    """仓库规则在这块板上的实际结果：[形态, 布局, 语音]，或报错文字；没有依据时返回 None。"""
    if not board or not board.get("resolve"):
        return None
    ui = interaction(catalog, plan, board)
    return board["resolve"].get(ui_key(ui))


def product(catalog: dict[str, Any], plan: dict[str, Any]) -> dict[str, Any]:
    """换算成仓库认识的 product.json；只写登记过的字段。"""
    order = [f["id"] for f in catalog["features"]]
    chosen = sorted(plan["features"], key=lambda f: order.index(f) if f in order else len(order))
    return {"schema_version": catalog["rules"]["schema"], "id": plan["name"], "applications": list(plan["applications"]),
            "home": plan["home"], "required_features": [f for f in chosen if plan["features"][f] == "required"],
            "optional_features": [f for f in chosen if plan["features"][f] == "optional"],
            "interaction": {key: value for key, value in interaction(catalog, plan, find(catalog["boards"], plan["board"])).items()
                            if value is not None},
            "arbitration": {"policy": catalog["policies"][0], "ring_timeout_s": plan["ring_timeout_s"]},
            "plugins": list(plan["plugins"])}


def registered(catalog: dict[str, Any], plan: dict[str, Any], board: dict[str, Any] | None) -> dict[str, Any] | None:
    """内容与这块板登记的产品相同，就该直接用登记工程。"""
    if not board or not board.get("registered"):
        return None
    entry = next((p for p in catalog["products"] if p["source"] == board["registered"]["product"]), None)
    if not entry:
        return None

    def content(data: dict[str, Any]) -> Any:
        ui = data["interaction"]
        return (sorted(data["applications"]), data["home"], sorted(data["required_features"]), sorted(data["optional_features"]),
                *(ui.get(key) for key in UI), data.get("arbitration", {}).get("ring_timeout_s"),
                sorted(data.get("plugins", [])))

    return entry if content(entry["data"]) == content(product(catalog, plan)) else None


def active_schemes(catalog: dict[str, Any], plan: dict[str, Any]) -> list[str]:
    """按这份方案生成后，屏幕上真正会出现哪套界面。"""
    board = find(catalog["boards"], plan["board"])
    if not board or board["path"] in ("broken", "config"):
        return []
    if board["path"] == "tailored" and not registered(catalog, plan, board):
        real = resolved(catalog, plan, board)
        return ["standalone"] if isinstance(real, list) and real[0] != "headless-key" else []
    return board["schemes"]


def target_scheme(catalog: dict[str, Any], plan: dict[str, Any]) -> str:
    """界面方案用哪套界面：用户选的优先，其次这块板的界面，再按操作方式推荐。"""
    if plan["pages"]["scheme"]:
        return plan["pages"]["scheme"]
    board = find(catalog["boards"], plan["board"])
    if board and board["schemes"]:
        return board["schemes"][0]
    if board and active_schemes(catalog, plan):
        return active_schemes(catalog, plan)[0]
    return next(s["id"] for s in catalog["schemes"] if s["selectable"])


def page_rows(catalog: dict[str, Any], plan: dict[str, Any], scheme: str | None = None) -> list[dict[str, Any]]:
    """一套界面里每个页面要不要、现在是什么状态。"""
    scheme = scheme or target_scheme(catalog, plan)
    entry, board = find(catalog["schemes"], scheme), find(catalog["boards"], plan["board"])
    now = scheme in active_schemes(catalog, plan)
    rows = []
    for page in entry["pages"] if entry else []:
        built = not page["when"] or any(name in (board or {}).get("switches", []) for name in page["when"])
        default = built if page["kind"] == "switch" else not page["features"] or any(f in plan["features"] for f in page["features"])
        want = plan["pages"]["changes"].get(page["key"], default)
        if want:
            state = "later" if not now else "on" if built else "switch"
        else:
            state = "stays" if now and built else "off"
        rows.append({"key": page["key"], "want": want, "state": state, "changed": page["key"] in plan["pages"]["changes"]})
    return rows


def pages_file(catalog: dict[str, Any], plan: dict[str, Any]) -> dict[str, Any]:
    """界面方案单独成文件：product.json 没有页面字段，不能写进去。"""
    scheme = target_scheme(catalog, plan)
    entry = find(catalog["schemes"], scheme)
    pages = {p["key"]: p for p in entry["pages"]} if entry else {}
    return {"format": PAGES_FORMAT, "version": VERSION, "name": plan["name"], "board": plan["board"], "scheme": scheme,
            "active": scheme in active_schemes(catalog, plan),
            "pages": [{"key": r["key"], "name": pages[r["key"]]["name"], "want": r["want"], "state": r["state"],
                       "source": pages[r["key"]]["source"]} for r in page_rows(catalog, plan)]}


def feature_fact(catalog: dict, plan: dict, feature: str, board: dict) -> dict | None:
    fact = board["features"].get(feature)
    if fact and "headless" in fact:
        ui = interaction(catalog, plan, board)
        if ui["profile"] == "headless-key" or ui["display_content"] == "none":
            return {**fact, **fact["headless"]}
    return fact


def feature_state(catalog: dict[str, Any], plan: dict[str, Any], feature: str, board: dict[str, Any] | None) -> str:
    if not board:
        return "none"
    fact = feature_fact(catalog, plan, feature, board)
    if fact is None or fact["missing"]:
        return "missing"
    if board["path"] == "fixed":
        return "denied" if fact["denied"] else "listed" if fact["listed"] else "unlisted"
    if board["path"] == "tailored" and not registered(catalog, plan, board):
        return "offline"
    return {"host": "console", "config": "config"}.get(board["path"], "built")


def budget_failure(catalog: dict, plan: dict, board: dict, real: Any) -> str | None:
    """按实际保留的功能匹配 catalog.budget_failures 生成的预算表。"""
    if not isinstance(real, list) or not board.get("over_budget"):
        return None
    chosen = sorted(f for f in plan["features"] if f in board["features"] and not feature_fact(catalog, plan, f, board)["missing"])
    plugins = sorted(p for p in plan["plugins"] if board["plugins"].get(p))
    return board["over_budget"].get("|".join((",".join(chosen), ",".join(plugins), real[0], str(real[2]))))


def lacks(catalog: dict[str, Any], plan: dict[str, Any], board: dict[str, Any], also: str | None = None) -> list[str]:
    """这块板缺哪些：用户要的硬件，以及必须有的功能所需的硬件。"""
    missing = [part for part in PARTS if plan["hardware"].get(part) and not has(board, part)]
    for feature in catalog["features"]:
        if plan["features"].get(feature["id"]) == "required" or feature["id"] == also:
            fact = feature_fact(catalog, plan, feature["id"], board)
            missing += [part for part in fact["missing"] if part not in missing]
    return missing


def alternatives(catalog: dict[str, Any], plan: dict[str, Any], also: str | None = None,
                 ready: bool = False) -> list[dict[str, Any]]:
    """硬件和必须功能（以及 also 指定的功能）都满足的其他板子，同一条路优先，最多三块；ready 只要有已发布固件的，要视频通话时双向的排前面。"""
    here = find(catalog["boards"], plan["board"])
    order = ["fixed", "tailored", "recorded"] if ready else ["tailored", "recorded", "fixed", "config", "host"]
    if here and here["path"] in order and not ready:
        order = [here["path"]] + [p for p in order if p != here["path"]]
    needed = [f for f, level in plan["features"].items() if level == "required" or f == also]
    fits = [b for b in catalog["boards"] if b["id"] != plan["board"] and b["path"] in order and not lacks(catalog, plan, b, also)
            and (b["download"] or not ready)
            and not ((ready or b["path"] == "fixed") and any(not (b["features"].get(f) or {}).get("listed") for f in needed))]
    oneway = lambda b: ready and "video_call" in plan["features"] and b["video"]["way"] != "both"  # noqa: E731
    other = lambda b: not (ready and here and b["id"] in here["twins"])  # 手上这块板自己就有固件时，排最前  # noqa: E731
    ranked = sorted(fits, key=lambda b: (other(b), oneway(b), order.index(b["path"])))
    return [b for n, b in enumerate(ranked) if b["lead"] not in {x["lead"] for x in ranked[:n]}][:3]


def nearest(items: list[dict[str, Any]], value: str) -> dict[str, Any] | None:
    """标识写错一两个字时，找最接近的一项；差得多就不猜。"""
    def distance(a: str, b: str) -> int:
        row = list(range(len(b) + 1))
        for i, x in enumerate(a, 1):
            last, row[0] = row[0], i
            for j, y in enumerate(b, 1):
                last, row[j] = row[j], min(row[j] + 1, row[j - 1] + 1, last + (x != y))
        return row[-1]

    ranked = sorted((distance(value, item["id"]), item["id"]) for item in items)
    return find(items, ranked[0][1]) if ranked and ranked[0][0] <= len(value) // 4 else None


# ---------------------------------------------------------------- 核对


def evaluate(catalog: dict[str, Any], plan: dict[str, Any]) -> list[dict[str, Any]]:
    """逐条给出问题和改法。只提示，不改方案。error 会挡住导出，warn 说明结果与期望不同，info 供了解。"""
    text = catalog["copy"]
    found: list[dict[str, Any]] = []

    def fix(kind: str, op: dict[str, Any], name: str = "") -> dict[str, Any]:
        return {"text": text["fixes"][kind].replace("{name}", name), "op": op}

    def add(code: str, level: str, step: str, subject: str = "", fixes: list | None = None, **args: str) -> None:
        message = text["issues"][code]
        for key, value in args.items():
            message = message.replace("{" + key + "}", value)
        found.append({"code": code, "level": level, "step": step, "subject": subject, "text": message, "fixes": fixes or []})

    def part_name(part: str) -> str:
        return text["capabilities"].get(part, part)

    def swap(also: str | None = None) -> list[dict[str, Any]]:
        return [move(b) for b in alternatives(catalog, plan, also)]

    def move(b: dict[str, Any], ready: bool = False) -> dict[str, Any]:
        """换板的改法。同一块板的另一种用法不说成换板。"""
        if board and b["id"] in board["twins"]:
            return fix("twin", {"set": "board", "value": b["id"]}, use_of(catalog, b))
        return fix("ready" if ready else "board", {"set": "board", "value": b["id"]}, ready_label(catalog, b, plan) if ready else board_label(catalog, b))

    def ui_name(profile: str, layout: str) -> str:
        return f"「{words(catalog, 'profiles', profile)}」{words(catalog, 'layouts', layout)}"

    board = find(catalog["boards"], plan["board"])
    fixed = bool(board) and board["path"] == "fixed"
    known = {f["id"]: f for f in catalog["features"]}

    # 仓库里已经没有的条目：保留，标出来
    if plan["board"] and not board:
        near = nearest(catalog["boards"], plan["board"])
        add("UNKNOWN", "error", "hardware", plan["board"], [*([fix("use", {"set": "board", "value": near["id"]}, board_label(catalog, near))] if near else []),
                                                            *(f for f in swap() if not near or f["op"]["value"] != near["id"])], kind="板子", id=plan["board"])
    for part in plan["hardware"]:
        if part not in PARTS:
            add("UNKNOWN", "error", "hardware", part, [fix("drop_unknown", {"part": part, "to": None})], kind="硬件", id=part)
    for feature in plan["features"]:
        if feature not in known:
            near = nearest(catalog["features"], feature)
            add("UNKNOWN", "error", "features", feature, [*([fix("use", {"feature": feature, "to": None, "use": near["id"]}, near["name"])] if near else []),
                                                          fix("drop_unknown", {"feature": feature, "to": None})], kind="功能", id=feature)
    for plugin in plan["plugins"]:
        if not find(catalog["plugins"], plugin):
            add("UNKNOWN", "error", "features", plugin, [fix("drop_unknown", {"plugin": plugin, "to": False})], kind="插件", id=plugin)
    unknown_ui = False
    for field, section, label in (("profile", "profiles", "操作方式"), ("layout", "layouts", "布局"),
                                  ("display_content", "contents", "屏幕显示")):
        value = plan["interaction"][field]
        if value is not None and not find(catalog[section], value):
            unknown_ui = True
            add("UNKNOWN", "error", "features", value, [fix("drop_unknown", {"ui": {field: None}})], kind=label, id=value)
    if plan["pages"]["scheme"] and not find(catalog["schemes"], plan["pages"]["scheme"]):
        add("UNKNOWN_PAGE", "warn", "pages", plan["pages"]["scheme"], [fix("drop_unknown", {"set": "scheme", "value": None})], id=plan["pages"]["scheme"])
    pages = {p["key"]: p for s in catalog["schemes"] for p in s["pages"]}
    for key in plan["pages"]["changes"]:
        if key not in pages:
            add("UNKNOWN_PAGE", "warn", "pages", key, [fix("drop_unknown", {"page": key, "to": None})], id=key)

    # 板子和硬件
    if not plan["board"]:
        choices = []
        if plan["features"] or plan["hardware"]:  # 还没买板子时，先给有已发布固件的
            first = alternatives(catalog, plan, None, True)
            rest = [b for b in alternatives(catalog, plan) if b["lead"] not in {x["lead"] for x in first}]
            choices = [fix("pick", {"set": "board", "value": b["id"]}, ready_label(catalog, b, plan)) for b in first]
            choices += [fix("pick", {"set": "board", "value": b["id"]}, board_label(catalog, b)) for b in rest[:2]]
        add("NO_BOARD", "error", "hardware", "", choices)
        headless = plan["interaction"]["profile"] == "headless-key" or plan["hardware"].get("display") is False
        if headless and all(has(b, "display") for b in catalog["boards"] if b["path"] != "host"):
            add("ALL_SCREENS", "warn", "hardware", "display")
    if board and board["path"] == "broken":
        add("BOARD_BROKEN", "error", "hardware", board["id"], swap(), detail=board["problem"])
    for part in PARTS:
        use = plan["hardware"].get(part)
        if use and board and not has(board, part):
            add("HW_LACK", "error", "hardware", part, [*swap(), fix("skip_part", {"part": part, "to": None}, part_name(part))], part=part_name(part))
        if use is False:
            for feature in catalog["features"]:
                fact = feature_fact(catalog, plan, feature["id"], board) if board else feature
                if feature["id"] in plan["features"] and part in fact["needs"]:
                    add("HW_OFF", "error", "features", feature["id"],
                        [fix("use_part", {"part": part, "to": True}, part_name(part)),
                         fix("drop_feature", {"feature": feature["id"], "to": None}, feature["name"])],
                        part=part_name(part), feature=feature["name"])

    # 功能
    if not plan["features"] and not fixed:
        add("NO_FEATURE", "warn", "features")
    for feature in catalog["features"]:
        level = plan["features"].get(feature["id"])
        if not level or not board or board["path"] == "broken":
            continue
        state, name = feature_state(catalog, plan, feature["id"], board), feature["name"]
        drop = fix("drop_feature", {"feature": feature["id"], "to": None}, name)
        if state == "missing":
            need = "、".join(part_name(p) for p in feature_fact(catalog, plan, feature["id"], board)["missing"])
            if level == "required":
                add("FEATURE_HW", "error", "features", feature["id"],
                    [*swap(feature["id"]), fix("optional", {"feature": feature["id"], "to": "optional"}), drop], feature=name, need=need)
            else:
                add("FEATURE_SKIP", "warn", "features", feature["id"], [drop], feature=name, need=need)
        elif state == "denied":
            add("FEATURE_DENIED", "error" if level == "required" else "warn", "features", feature["id"], [*swap(feature["id"]), drop], feature=name)
        elif state == "unlisted":
            add("FEATURE_UNLISTED", "warn", "features", feature["id"], [*swap(feature["id"]), drop], feature=name)
        elif not fixed and feature["id"] == "video_call" and "display" in board["features"]["video_call"]["needs"]:
            add("VIDEO_RECVONLY", "info", "features", feature["id"])

    # 操作方式
    ui, real = interaction(catalog, plan, board), resolved(catalog, plan, board)
    content = ui["display_content"]

    def retune() -> list[dict[str, Any]]:
        """先试只放开操作方式和布局，再试只放开屏幕显示，都不行才全部放开。"""
        fixes = []
        for change in ({"profile": None, "layout": None}, {"display_content": None}, dict.fromkeys(UI)):
            if all(plan["interaction"][key] is None for key in change) or (len(change) == len(UI) and fixes):
                continue
            trial = {**plan, "interaction": {**plan["interaction"], **change}}
            after = resolved(catalog, trial, board)
            shown_part = [p for p in ("display", "touch", "buttons") if plan["hardware"].get(p) is False]
            if isinstance(after, list) and not set(find(catalog["profiles"], after[0])["needs"]) & set(shown_part):
                fixes.append(fix("ui", {"ui": change}, ui_name(after[0], after[1])) if "profile" in change else fix("ui_content", {"ui": change}))
        return fixes

    if fixed:
        variant = next((v for v in board["variants"] if v["default"]), board["variants"][0])
        if (ui["profile"], ui["layout"]) != (variant["profile"], variant["layout"]):
            add("UI_FIXED", "warn", "features", "interaction", [fix("ui", {"ui": {"profile": None, "layout": None}}, ui_name(variant["profile"], variant["layout"]))],
                asked=ui_name(ui["profile"], ui["layout"]), real=ui_name(variant["profile"], variant["layout"]))
    elif isinstance(real, str) and not unknown_ui:
        add("UI_ERROR", "error", "features", "interaction", retune(), detail=real)
    elif isinstance(real, list) and real[:2] != [ui["profile"], ui["layout"]]:
        add("UI_ADJUST", "warn", "features", "interaction", [fix("ui", {"ui": {"profile": real[0], "layout": real[1]}}, ui_name(real[0], real[1]))],
            asked=ui_name(ui["profile"], ui["layout"]), real=ui_name(real[0], real[1]))
    shown = real[0] if isinstance(real, list) else ui["profile"]
    if not fixed and not unknown_ui:
        needs = find(catalog["profiles"], shown)["needs"]
        for part in ("display", "touch", "buttons"):
            if plan["hardware"].get(part) is False and part in needs:
                add("HW_UI", "error", "features", "interaction",
                    [*(retune() if board else [fix("ui", {"ui": {"profile": None, "layout": None}}, "合适的操作方式")]), fix("use_part", {"part": part, "to": True}, part_name(part))],
                    part=part_name(part), profile=words(catalog, "profiles", shown))
        layout = real[1] if isinstance(real, list) else ui["layout"]
        if (shown == "headless-key") != (layout == "none"):
            want = "none" if shown == "headless-key" else "compact"
            add("LAYOUT_PAIR", "warn", "features", "interaction", [fix("ui", {"ui": {"layout": want}}, words(catalog, "layouts", want))],
                profile=words(catalog, "profiles", shown), layout=words(catalog, "layouts", want))
        if "room" in plan["features"] and board and "touch" not in needs and any(f["id"] == "no_local_room" and f["holds"] for f in catalog["facts"]):
            add("ROOM_JOIN", "info", "features", "room")
    if content and board and find(catalog["contents"], content) and (fixed or "content" in board["unread"]):
        add("CONTENT_FIXED" if fixed else "CONTENT_ONLY", "warn" if fixed else "info", "features", "content",
            [fix("ui_content", {"ui": {"display_content": None}})], content=words(catalog, "contents", content))
    if board and not fixed and board["path"] not in ("broken", "recorded"):
        touched = {"profile": plan["interaction"]["profile"], "layout": plan["interaction"]["layout"], "home": plan["home"] != APP,
                   "ring": plan["ring_timeout_s"] != RING}
        names = "、".join(text["settings"][key] for key, value in touched.items() if value and key in board["unread"])
        if names:
            add("UNREAD", "info", "features", "interaction", None, names=names)
    for plugin in catalog["plugins"]:
        if plugin["id"] in plan["plugins"] and board:
            drop = [fix("drop_plugin", {"plugin": plugin["id"], "to": False}, plugin["name"])]
            if fixed:
                add("PLUGIN_FIXED", "warn", "features", plugin["id"], drop, plugin=plugin["name"])
            elif not board["plugins"].get(plugin["id"]):
                add("PLUGIN_SKIP", "warn", "features", plugin["id"], drop, plugin=plugin["name"], tier=plugin["tier"],
                    need="、".join(part_name(p) for p in plugin["needs"]))
            elif "plugins" in board["unread"]:
                add("PLUGIN_ONLY", "info", "features", plugin["id"], drop, plugin=plugin["name"])

    # 页面
    rows = page_rows(catalog, plan)
    for row in rows:
        page = pages[row["key"]]
        if row["want"] and page["features"] and not any(f in plan["features"] for f in page["features"]):
            names = [words(catalog, "features", f) for f in page["features"]]
            add("PAGE_FEATURE", "warn", "pages", row["key"],
                [*(fix("add_feature", {"feature": f, "to": "optional"}, name) for f, name in zip(page["features"], names)), fix("drop_page", {"page": row["key"], "to": False})],
                page=page["name"], feature="或".join(f"「{name}」" for name in names))
    older = bool(board and board["download"] and board["path"] != "fixed")  # 走 3.0 工程，但同一块板另有已发布的 2.x 固件
    if board:
        for state, code in (("later", "PAGE_LATER"), ("switch", "PAGE_SWITCH"), ("stays", "PAGE_STAYS")):
            names = [pages[row["key"]]["name"] for row in rows if row["state"] == state]
            if names:
                more = text["and_more"].replace("{count}", str(len(names))) if len(names) > 4 else ""
                add(code, "info", "pages", "", None, names="、".join(names[:4]) + more, older=text["older_pages"] if older else "")

    # 名称、首页、响铃
    name, rules = plan["name"], catalog["rules"]
    flags = re.A | (re.I if rules["hardware_flags"] else 0)
    hardware_word = re.search(rules["hardware_words"], name, flags)
    if not name:
        add("NAME_EMPTY", "error", "confirm", "name", [fix("name", {"set": "name", "value": "my-xiaotai"}, "my-xiaotai")])
    elif hardware_word:
        add("NAME_HARDWARE", "error", "confirm", "name", [fix("name", {"set": "name", "value": "my-xiaotai"}, "my-xiaotai")], word=hardware_word.group(0))
    elif not re.search(rules["id"], name) or "\n" in name:
        add("NAME_FORMAT", "error", "confirm", "name", [fix("name", {"set": "name", "value": "my-xiaotai"}, "my-xiaotai")])
    elif find(catalog["products"], name):
        add("NAME_TAKEN", "error", "confirm", "name", [fix("name", {"set": "name", "value": "my-" + name}, "my-" + name)], id=name)
    apps = plan["applications"]
    good = [a for a in apps if re.search(rules["name"], a) and "\n" not in a and not re.search(rules["hardware_words"], a, flags)]
    if plan["home"] not in good:
        add("HOME", "error", "confirm", "home", [fix("home", {"set": "home", "value": APP, "apps": good if APP in good else [APP, *good]},
                                                     words(catalog, "products", APP))], home=plan["home"])
    elif good != apps:
        add("HOME", "error", "confirm", "home", [fix("apps", {"set": "applications", "value": good})], home=plan["home"])
    if plan["ring_timeout_s"] <= 0:
        add("RING", "error", "confirm", "ring", [fix("ring", {"set": "ring", "value": RING})])

    # 这块板走哪条路
    if board and board["path"] != "broken":
        same = registered(catalog, plan, board)
        unlisted = [f["id"] for f in catalog["features"] if plan["features"].get(f["id"]) == "required"
                    and not (board["features"].get(f["id"]) or {}).get("listed")]
        ready = [move(b, True) for b in alternatives(catalog, plan, None, True)]
        spare = [f["id"] for f in catalog["features"] if f["id"] not in plan["features"] and (fixed or older)
                 and (board["features"].get(f["id"]) or {}).get("listed")]
        extra = text["ready_gap"]["extra"].replace("{names}", "、".join(f"「{words(catalog, 'features', f)}」" for f in spare)) if spare else ""
        if fixed:
            twins = [b for b in catalog["boards"] if b["id"] in board["twins"] and b["path"] != "fixed"]
            add("FIXED_BOARD", "warn", "confirm", board["id"],
                [move(b) for b in twins], extra=extra)
        elif board["path"] == "host":
            add("HOST_BOARD", "info", "confirm", board["id"])
        elif board["path"] == "recorded":
            names = "、".join(text["settings"][key] for key in ("profile", "layout", "home", "ring") if key in board["unread"])
            add("RECORDED", "warn", "confirm", board["id"], [] if older else ready, unread=text["unread_note"].replace("{names}", names) if names else "")
        if same and board["path"] == "tailored":
            add("REGISTERED", "info", "confirm", board["id"], None, product=same["name"])
        elif board["path"] == "tailored":
            screen = isinstance(real, list) and real[0] != "headless-key"
            add("STANDALONE", "warn", "confirm", board["id"], [] if older else ready, screen=text["standalone_screen"]["yes" if screen else "no"],
                full=text["standalone_more"]["full"].replace("{product}", words(catalog, "products", board["registered"]["product"].split("/")[-2])) if board["registered"] else "",
                rtc=text["standalone_more"]["rtc"] if board.get("transport") and board["registered"] else "")
        if board.get("setup") is False:
            add("NO_SETUP", "warn", "confirm", board["id"])
        if older or (board["path"] != "fixed" and any(find(catalog["boards"], twin)["download"] for twin in board["twins"])):
            add("FROM_2X", "warn", "confirm", board["id"])
        if board.get("transport") is False:
            add("NO_TRANSPORT", "warn", "confirm", board["id"])
        elif board.get("transport") and (board["path"] == "recorded" or same):
            add("TIRTC_OFF", "warn", "confirm", board["id"])
        if "video_call" in plan["features"] and (fixed or older) and board["features"]["video_call"].get("listed") and not board["video"]["way"]:
            add("VIDEO_UNKNOWN", "info", "features", "video_call")
        if "video_call" in plan["features"] and (fixed or older) and board["video"]["way"] == "up":
            both = [b for b in alternatives(catalog, plan, None, True) if b["video"]["way"] == "both"]
            add("VIDEO_ONEWAY", "warn", "features", "video_call",
                [move(b, True) for b in both])
        detail = budget_failure(catalog, plan, board, real)
        if detail:
            add("BUDGET", "error", "confirm", board["id"], swap(), detail=detail)
        if older:
            denied = [f["id"] for f in catalog["features"] if f["id"] in plan["features"] and (board["features"].get(f["id"]) or {}).get("denied")]
            gap = "".join(text["ready_gap"][kind].replace("{names}", "、".join(f"「{words(catalog, 'features', f)}」" for f in ids))
                          for kind, ids in (("denied", denied), ("unlisted", [f for f in unlisted if f not in denied])) if ids)
            add("READY", "warn" if set(denied) & set(unlisted) else "info", "confirm", board["id"], ready if unlisted else [], version=board["download"], abilities=board["abilities"], gap=gap + extra)
        if board["record"]:
            add("EVIDENCE_OLD" if older else "EVIDENCE", "info", "confirm", board["id"], None, record=board["record"])
    if plan["source"]["fingerprint"] and plan["source"]["fingerprint"] != catalog["source"]["fingerprint"]:
        add("STALE", "info", "confirm")
    return found


def use_of(catalog: dict[str, Any], board: dict[str, Any]) -> str:
    """这一项用来做什么。同一块板有两种用法时，说用法，不让人以为是两块板。"""
    if board["twins"]:
        return catalog["copy"]["uses"]["fixed" if board["path"] == "fixed" else "other"]
    return catalog["copy"]["paths"][board["path"]]["name"]


def board_label(catalog: dict[str, Any], board: dict[str, Any]) -> str:
    return f"{board['model']}（{use_of(catalog, board)}）"


def ready_label(catalog: dict[str, Any], board: dict[str, Any], plan: dict[str, Any]) -> str:
    video = catalog["copy"]["video_ways"].get(board["video"]["way"], "") if "video_call" in plan["features"] else ""
    return (catalog["copy"]["released"].replace("{model}", board["model"]).replace("{version}", board["download"].split("+")[0])
            .replace("{video}", video))


def apply(plan: dict[str, Any], op: dict[str, Any]) -> dict[str, Any]:
    """执行一条改法；只动这一处。"""
    if "set" in op:
        if op["set"] == "scheme":
            plan["pages"]["scheme"] = op["value"]
        elif op["set"] == "home":
            plan["home"] = op["value"]
            plan["applications"] = list(op.get("apps", plan["applications"]))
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


def host_run(catalog: dict[str, Any]) -> str:
    return catalog["copy"]["issues"]["HOST_RUN"].replace("{product}", words(catalog, "products", APP))


def outcome(catalog: dict[str, Any], plan: dict[str, Any], issues: list[dict[str, Any]]) -> dict[str, Any]:
    """能不能导出产品配置，以及方案落到哪条路。"""
    board = find(catalog["boards"], plan["board"])
    path = board["path"] if board else "none"
    same = registered(catalog, plan, board)
    blocked = [i for i in issues if i["level"] == "error"]
    return {"path": path, "ok": not blocked, "export": not blocked and path in ("tailored", "recorded", "config", "host"),
            "registered": same["id"] if same else None}
