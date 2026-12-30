# SPDX-License-Identifier: MIT
"""首次使用向导的主机测试：python skills/first-use/scripts/test_first_use.py

不编译、不联网、不写仓库。node 不在时跳过界面逻辑比对。
"""
from __future__ import annotations

import copy
import json
import random
import re
import shutil
import subprocess
import tempfile
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import catalog as catalog_module  # noqa: E402
import first_use  # noqa: E402
import plan as plans  # noqa: E402

ROOT = catalog_module.find_repo()
CATALOG = catalog_module.build(ROOT)
GEN = catalog_module.load_tools(ROOT)
HARNESS = """
const R = require(process.argv[1]);
const { catalog, plans, files } = JSON.parse(require('fs').readFileSync(0, 'utf8'));
const run = p => { const issues = R.evaluate(catalog, p); return { issues, fixed: issues.flatMap(i => i.fixes.map(f => R.apply(structuredClone(p), f.op))), product: R.product(catalog, p), pages: R.pagesFile(catalog, p), outcome: R.outcome(catalog, p, issues) }; };
const read = raw => { try { return R.load(catalog, raw); } catch (e) { return e.message; } };
process.stdout.write(JSON.stringify({ plans: plans.map(run), files: files.map(read) }));
"""


def sample(name: str, path: str, caps: str, **facts) -> dict:
    """样例板：硬件照仓库里同类板子，其余事实在用例里写死。真实板卡改名、换工程或改说明时，行为用例不受影响。"""
    want = set(caps.split())
    base = next(b for b in CATALOG["boards"] if b["schema"] == 2 and "resolve" in b
                and {part for part in ("display", "touch", "camera", "audio") if plans.has(b, part)} == want)
    board = copy.deepcopy(base)
    board.update(id=name, model=name, path=path, registered=None, twins=[], lead=name, transport=True, over_budget={}, record="", abilities="", download="",
                 link=None, guide=None, before="", video={"way": None, "proof": None}, switches=list(catalog_module.PROVISION), setup=True, schemes=["live-touch"])
    for fact in board["features"].values():
        fact.update(listed=None, denied=False, proof=None)
    board.update(facts)
    return board


def with_firmware(board: dict, way: str, *missing: str) -> dict:
    """加上已发布固件：missing 里的功能是说明写明不支持的。"""
    board.update(download="2.1.9+build.1", link="https://github.com/tangeai/xiaotai/releases/download/x/x.bin", abilities="触摸屏", record="已实板验证",
                 before="先核对型号。", video={"way": way, "proof": "x:1"})
    for key, fact in board["features"].items():
        fact.update(listed=not fact["missing"] and key not in missing, denied=key in missing)
    return board


FULL = "display touch camera audio"
BENCH = {**CATALOG, "boards": [
    with_firmware(sample("ready", "fixed", FULL, model="样板 S3", twins=["twin"], schemes=["esp-touch"],
                         variants=[{"name": "default", "default": True, "profile": "touch-full", "layout": "compact"}],
                         unread=["profile", "layout", "content", "home", "ring", "plugins"]), "up"),
    sample("cut", "tailored", FULL, model="样板 3.5", registered={"product": CATALOG["products"][0]["source"]}),
    with_firmware(sample("big", "tailored", FULL, model="样板 Touch-4.3"), "both"),
    sample("mini", "tailored", "display audio", model="样板 C3", switches=[], schemes=["live-oled"], transport=False),
    with_firmware(sample("toy", "recorded", FULL, model="样板 AI 玩具开发板"), "up", "room"),
    sample("twin", "recorded", FULL, model="样板 S3", twins=["ready"], lead="ready", switches=[], setup=False),
]}


class FakeReader:
    def __init__(self, text: str) -> None:
        self.body = text

    def text(self, name: str, needed: bool = True) -> str:
        return self.body


def random_plan(rng: random.Random, c: dict = CATALOG) -> dict:
    """随机方案，掺入少量过期标识和不合格的值。"""
    plan = plans.empty(c)
    pick = lambda items: rng.choice([item["id"] for item in items])  # noqa: E731
    odd = lambda value, bad, rate=0.04: bad if rng.random() < rate else value  # noqa: E731
    plan["board"] = odd(rng.choice([None, *[b["id"] for b in c["boards"]] * 2]), rng.choice(["gone-board", c["boards"][0]["id"] + "x"]))
    plan["features"] = {f["id"]: rng.choice(["required", "optional"]) for f in c["features"] if rng.random() < 0.5}
    if rng.random() < 0.04:
        plan["features"][rng.choice(["teleport", "vidoe_call", "cal", "rooms"])] = "optional"
    plan["hardware"] = {part: rng.random() < 0.5 for part in plans.PARTS if rng.random() < 0.25}
    plan["interaction"] = {"profile": odd(rng.choice([None, pick(c["profiles"])]), "hologram"),
                           "layout": odd(rng.choice([None, pick(c["layouts"])]), "poster"),
                           "voice_control": rng.choice([None, True, False]),
                           "display_content": odd(rng.choice([None, None, *[x["id"] for x in c["contents"]]]), "aurora")}
    plan["plugins"] = [p["id"] for p in c["plugins"] if rng.random() < 0.3]
    pages = [p["key"] for s in c["schemes"] for p in s["pages"]]
    plan["pages"] = {"scheme": rng.choice([None, None, pick(c["schemes"])]),
                     "changes": {key: rng.random() < 0.5 for key in rng.sample(pages, rng.randrange(12))}}
    plan["name"] = rng.choice(["my-toy", "my-toy", "", "Bad Name", "my-s3", "My-ESP32", "companion", "a--b"])
    plan["home"] = odd("companion", "ghost")
    plan["applications"] = odd(["companion"], rng.choice([["Bad App", "companion"], ["camera"], ["my-ESP32"], []]))
    for table in (plan["features"], plan["hardware"], plan["pages"]["changes"]):  # 手改文件时可能留下空标识
        if rng.random() < 0.05:
            table[""] = "optional" if table is plan["features"] else True
    if rng.random() < 0.05:
        plan["plugins"].append("")
    plan["ring_timeout_s"] = odd(30, 0)
    if rng.random() < 0.2:
        start = pick(c["products"] + c["starts"])
        plan = plans.start(c, start, plan["board"])
    if rng.random() < 0.05:
        plan["source"]["fingerprint"] = "0" * 12
    return plan


def broken_files() -> list:
    good = plans.start(CATALOG, "doorbell", CATALOG["boards"][0]["id"])
    native = CATALOG["products"][0]["data"]
    result = [None, 1, [], "x", {}, {"format": "other"}, good, native, plans.pages_file(CATALOG, good)]
    for field, values in {"version": [2, True, "1", None, [1, 2]], "name": [3, None], "board": [7], "hardware": [[], {"touch": 1}],
                          "features": [{"call": "yes"}, []], "interaction": [{"profile": 1}, {"voice_control": 1}, {"display_content": 2}, []],
                          "applications": [["a", "a"], "a", [1]], "home": [None], "ring_timeout_s": ["30", 1.5, True],
                          "plugins": [["lua", "lua"]], "pages": [[], {"changes": {"x": 1}}], "source": ["x", {"commit": 1}]}.items():
        result += [{**good, field: value} for value in values]
    result += [{**native, "schema_version": 9}, {**native, "interaction": {}}, {**native, "required_features": None},
               {**native, "optional_features": native["required_features"]},
               {"format": plans.PAGES_FORMAT, "version": 1, "pages": [{"key": "a"}]}]
    return result


class FirstUseTest(unittest.TestCase):
    def test_python_and_page_rules_agree(self):
        node = shutil.which("node")
        if not node:
            self.skipTest("没有 node，未比对界面逻辑")
        rng = random.Random(20261225)
        # 真实板子加样例板；再补一条少见情况：走现成固件的板子写明不支持某项功能
        light = copy.deepcopy({**CATALOG, "boards": [{**b, "image": None} for b in CATALOG["boards"] + BENCH["boards"]]})
        plans.find(light["boards"], "ready")["features"]["room"].update(listed=False, denied=True)
        plans.find(light["boards"], "toy")["video"]["way"] = None
        cases, files = [random_plan(rng, light) for _ in range(3000)], broken_files()
        done = subprocess.run([node, "-e", HARNESS, str(catalog_module.SKILL / "assets/rules.js")], capture_output=True, text=True,
                              encoding="utf-8", input=json.dumps({"catalog": light, "plans": cases, "files": files}), timeout=120)
        self.assertEqual(done.returncode, 0, done.stderr[-2000:])
        result = json.loads(done.stdout)
        for case, actual in zip(cases, result["plans"], strict=True):
            issues = plans.evaluate(light, case)
            expected = {"issues": issues, "fixed": [plans.apply(copy.deepcopy(case), fix["op"]) for i in issues for fix in i["fixes"]],
                        "product": plans.product(light, case), "pages": plans.pages_file(light, case),
                        "outcome": plans.outcome(light, case, issues)}
            self.assertEqual(expected, actual, json.dumps(case, ensure_ascii=False))
        for raw, actual in zip(files, result["files"], strict=True):
            try:
                expected = plans.load(CATALOG, raw)
            except plans.PlanError as exc:
                expected = str(exc)
            self.assertEqual(expected, actual, json.dumps(raw, ensure_ascii=False)[:300])

    def test_receive_only_video_selection(self):
        for name in ("xmini-c3-v3", "waveshare-esp32-c6-touch-amoled-1-8-v2", "linux-virtual-v3", "win32-virtual-v3"):
            with self.subTest(board=name):
                board = plans.find(CATALOG["boards"], name)
                plan = dict(plans.empty(CATALOG), board=name, features={"video_call": "required"})
                self.assertTrue(board["features"]["video_call"]["missing"])
                self.assertTrue(plans.lacks(CATALOG, plan, board))
                issues = plans.evaluate(CATALOG, plan)
                self.assertTrue(any(i["code"] == "FEATURE_HW" and "MJPEG" in i["text"] for i in issues))
                self.assertFalse(plans.outcome(CATALOG, plan, issues)["export"])
                plan["features"]["video_call"] = "optional"
                self.assertIn("FEATURE_SKIP", [i["code"] for i in plans.evaluate(CATALOG, plan)])

        board = plans.find(CATALOG["boards"], "espressif-esp-mosaico-v3")
        plan = plans.start(CATALOG, "video", board["id"])
        self.assertFalse(plans.lacks(CATALOG, plan, board))
        issues = plans.evaluate(CATALOG, plan)
        self.assertTrue(plans.outcome(CATALOG, plan, issues)["export"])
        self.assertIn("VIDEO_RECVONLY", [i["code"] for i in issues])
        self.assertEqual(plans.feature_state(CATALOG, plan, "live_view", board), "missing")
        plan["hardware"]["camera"] = False
        self.assertFalse(any(i["code"] == "HW_OFF" for i in plans.evaluate(CATALOG, plan)))
        plan["interaction"]["profile"] = "headless-key"
        self.assertEqual(plans.feature_state(CATALOG, plan, "video_call", board), "missing")
        self.assertTrue(plans.lacks(CATALOG, plan, board))

    def test_export_matches_repository_rules(self):
        """放行的方案必须能过仓库校验，且解析结果与向导预告的一致；仓库会拒绝的方案不能放行。"""
        rng, registry, rules = random.Random(7), GEN.load_registry(ROOT) if hasattr(GEN, "load_registry") else None, GEN.product_registry
        registry = registry or json.loads((ROOT / "product/interaction/profiles.json").read_text(encoding="utf-8"))
        manifests = {b["id"]: json.loads((ROOT / b["manifest"]).read_text(encoding="utf-8")) for b in CATALOG["boards"]}
        passed = refused = 0
        for _ in range(3000):
            plan = random_plan(rng)
            verdict = plans.outcome(CATALOG, plan, plans.evaluate(CATALOG, plan))
            product, board = plans.product(CATALOG, plan), plans.find(CATALOG["boards"], plan["board"])
            problems = rules.validate_product(product, product["id"], registry)
            if not problems and board and board["schema"] == 2:
                try:
                    view = rules.resolve_product(product, manifests[board["id"]], registry)
                except ValueError as exc:
                    problems = [str(exc)]
            if verdict["export"]:
                self.assertEqual(problems, [], plan)
                self.assertEqual([view["interaction"][k] for k in ("profile", "layout")] + [int(view["interaction"]["voice_control"])],
                                 plans.resolved(CATALOG, plan, board))
                skipped = {i["subject"] for i in plans.evaluate(CATALOG, plan) if i["code"] == "FEATURE_SKIP"}
                self.assertEqual(set(view["features"]), set(plan["features"]) - skipped)
                passed += 1
            elif problems:
                self.assertTrue(any(i["level"] == "error" for i in plans.evaluate(CATALOG, plan)), (problems, plan))
                refused += 1
        self.assertGreater(passed, 100)
        self.assertGreater(refused, 100)

    def test_fixes_solve_the_issue_without_touching_other_choices(self):
        rng = random.Random(11)
        for _ in range(400):
            plan = random_plan(rng)
            for issue in plans.evaluate(CATALOG, plan):
                for fix in issue["fixes"]:
                    after = plans.apply(copy.deepcopy(plan), fix["op"])
                    # 同一功能可能因两种硬件各报一次，同一个错标识也可能写在两处，这时要连文字一起比。
                    key = lambda i: (i["code"], i["subject"], i["text"] if i["code"] in ("HW_OFF", "HW_UI", "UNKNOWN", "UNKNOWN_PAGE") else "")  # noqa: E731
                    self.assertNotIn(key(issue), [key(i) for i in plans.evaluate(CATALOG, after)], (issue, fix))
                    same = [key for key in plan if after[key] != plan[key]]
                    if issue["code"] == "HOME":  # 首页必须在应用列表里，两项一起改
                        self.assertLessEqual(set(same), {"home", "applications"}, (issue, fix, same))
                    else:
                        self.assertLessEqual(len(same), 1, (issue, fix, same))

    def judge(self, key, board=None, **changes):
        """用样例板得出每条提示的级别、去向和页面状态。"""
        plan = plans.start(BENCH, key, board)
        plan.update(changes)
        issues = plans.evaluate(BENCH, plan)
        return ({(i["code"], i["subject"]): i["level"] for i in issues}, plans.outcome(BENCH, plan, issues),
                {r["key"]: r["state"] for r in plans.page_rows(BENCH, plan)})

    def fixes(self, plan, code):
        return next(i for i in plans.evaluate(BENCH, plan) if i["code"] == code)["fixes"]

    def test_known_conflicts(self):
        found, verdict, _ = self.judge("watch", "mini")
        self.assertEqual(found[("FEATURE_HW", "live_view")], "error")
        self.assertFalse(verdict["export"])
        found, verdict, _ = self.judge("watch", "cut")
        self.assertTrue(verdict["export"])
        self.assertIn(("STANDALONE", "cut"), found)
        said = next(i["text"] for i in plans.evaluate(BENCH, plans.start(BENCH, "watch", "cut")) if i["code"] == "STANDALONE")
        for words in ("不联网、不登录", "构建仓库自带的", "会登录和绑定", "还要 TiRTC"):  # 裁剪工程和完整应用分开说
            self.assertIn(words, said)
        alone = {**BENCH, "boards": [{**plans.find(BENCH["boards"], "cut"), "transport": False}]}
        self.assertNotIn("TiRTC", next(i["text"] for i in plans.evaluate(alone, plans.start(alone, "watch", "cut")) if i["code"] == "STANDALONE"))
        one = [b["lead"] for b in plans.alternatives(BENCH, plans.start(BENCH, "watch"))]
        self.assertEqual(len(one), len(set(one)))  # 同一块板只推荐一次
        self.assertEqual(self.fixes(plans.start(BENCH, "watch", "twin"), "RECORDED")[0]["text"], "同一块板，刷已发布的 2.x 固件")
        found, _, _ = self.judge("speaker")
        self.assertEqual(found[("ALL_SCREENS", "display")], "warn")
        self.assertEqual(self.fixes(plans.start(BENCH, "speaker"), "NO_BOARD")[0]["op"]["value"], "ready")  # 没买板时先推荐有固件的
        found, verdict, _ = self.judge("intercom", "toy")
        self.assertEqual(found[("READY", "toy")], "warn")  # 说明写明已发布固件不支持多人对讲
        self.assertIn(("RECORDED", "toy"), found)
        self.assertTrue(verdict["export"])
        found, verdict, _ = self.judge("watch", "big")
        self.assertTrue(verdict["export"])
        for code in ("STANDALONE", "READY", "EVIDENCE_OLD"):
            self.assertIn((code, "big"), found)
        ui = {"profile": None, "layout": None, "voice_control": None, "display_content": "full"}
        found, verdict, _ = self.judge("intercom", "mini", interaction=ui)
        self.assertEqual(found[("UI_ERROR", "interaction")], "error")
        self.assertFalse(verdict["export"])
        found, _, _ = self.judge("intercom", "mini")
        self.assertIn(("ROOM_JOIN", "room"), found)
        found, verdict, _ = self.judge("speaker", "ready")
        self.assertFalse(verdict["export"])
        self.assertIn(("FIXED_BOARD", "ready"), found)
        found, _, _ = self.judge("doorbell", "cut", hardware={"camera": False})
        self.assertEqual(found[("HW_OFF", "live_view")], "error")

    def test_names_can_be_typed_loosely(self):
        self.assertEqual(first_use.split("1 3,AI 对话、call wechat"), ["1", "3", "AI 对话", "call", "wechat"])
        for typed in ("AI 对话", "ai对话", "ai_talk", "AI", "AI 聊天"):
            self.assertEqual(first_use.choose(BENCH["features"], typed, "功能"), "ai_talk")
        for typed in ("样板 4.3", "样板4.3", "样板 4.3 寸", "样板的4.3寸板子"):
            self.assertEqual(first_use.choose(BENCH["boards"], typed, "板子"), "big")

        def plan(*words):
            return first_use.build_plan(BENCH, first_use.parser().parse_args(["plan", *words]))

        made = plan("--start", "companion", "--without", "AI对话,触摸")
        self.assertNotIn("ai_talk", made["features"])
        self.assertIs(made["hardware"]["touch"], False)
        made = plan("--pages-on", "来电", "--pages-off", "设置")
        self.assertEqual(made["pages"], {"scheme": "live-touch", "changes": {"live-touch/overlay": True, "live-touch/设置": False}})
        with self.assertRaisesRegex(plans.PlanError, "--scheme"):
            plan("--board", "mini", "--pages-off", "鱼缸")
        made = plan("--board", "玩具开发板", "--content", "双眼睛", "--pages-off", "来电页")
        self.assertEqual((made["board"], made["interaction"]["display_content"], made["pages"]["changes"]),
                         ("toy", "eyes", {"live-touch/overlay": False}))
        for words in (("--features", "AI对话", "--without", "AI"), ("--features", "AI", "--optional", "ai_talk"),
                      ("--need", "摄像头", "--without", "摄像头"), ("--pages-on", "设置", "--pages-off", "设置")):
            with self.assertRaisesRegex(plans.PlanError, "只留一处"):  # 要和不要写重了，不替用户取舍
                plan(*words)
        with self.assertRaisesRegex(plans.PlanError, "是同一块板，有 2 种用法.*刷已发布的 2.x 固件.*做 3.0 选配"):  # 一块板两份板表
            plan("--board", "样板的 S3")
        for typed in ("寸", "", "没有这块"):
            with self.assertRaises(plans.PlanError):
                first_use.choose(BENCH["boards"], typed, "板子")

    def test_released_firmware_is_explained_before_download(self):
        plan = plans.start(BENCH, "watch", "big")
        said = "\n".join(first_use.describe(BENCH, plan))
        for words in ("它还自带", "「AI 对话」", "刷入前：先核对型号", "docs/downloads.md"):
            self.assertIn(words, said)
        care = catalog_module.cautions(FakeReader("# 指南\n\n首次烧录前请备份原厂固件。\n"), "适用于 A 版", "x.md")
        self.assertEqual(care, "适用于 A 版。首次烧录前请备份原厂固件。")

    def test_video_direction_and_first_choice(self):
        for text, way in (("微信通话（视频仅上行）", "up"), ("`down_video_mt=none`", "up"), ("仅发送本机画面", "up"),
                          ("| 微信 VoIP | H.264 | MJPEG，硬件 JPEG 解码 | 等比 |", "both"), ("支持视频通话", None)):
            self.assertEqual(catalog_module.video_way(FakeReader(text), "x.md")["way"], way, text)
        plan = plans.start(BENCH, "video")
        first = self.fixes(plan, "NO_BOARD")[0]
        self.assertEqual(first["op"]["value"], "big")  # 要视频通话，先推荐能看到对方的
        self.assertIn("双向", first["text"])
        plan["board"] = "ready"
        self.assertEqual(self.fixes(plan, "VIDEO_ONEWAY")[0]["op"]["value"], "big")
        self.assertNotIn(("VIDEO_ONEWAY", "video_call"), self.judge("video", "big")[0])
        silent = {**BENCH, "boards": [{**plans.find(BENCH["boards"], "ready"), "video": {"way": None, "proof": None}}]}
        self.assertIn("VIDEO_UNKNOWN", [i["code"] for i in plans.evaluate(silent, plan)])  # 说明没写清就照实提示

    def test_page_state_follows_firmware_switches(self):
        config = catalog_module.config_values(FakeReader("CONFIG_A=y\n# CONFIG_XIAOTAI_NET_PROVISION_PORTAL is not set\n"), "x")
        self.assertEqual([config[key] for key in ("CONFIG_A", *catalog_module.PROVISION)], [True, False, True])
        found, _, rows = self.judge("companion", "twin")  # 默认配置没有编入配网
        self.assertEqual(rows["live-touch/build_setup_view"], "switch")
        for code in ("TIRTC_OFF", "NO_SETUP", "FROM_2X"):  # 没有 TiRTC、没有配网、从 2.x 换过来，都要说
            self.assertIn((code, "twin"), found)
        self.assertNotIn(("NO_SETUP", "cut"), self.judge("companion", "cut")[0])
        self.assertEqual(self.judge("companion", "toy")[2]["live-touch/build_setup_view"], "on")

    def test_mistakes_get_a_usable_hint(self):
        plan = plans.start(BENCH, "watch", "cut")
        plan["features"]["vidoe_call"] = "required"
        plans.apply(plan, self.fixes(plan, "UNKNOWN")[0]["op"])
        self.assertEqual(plan["features"].get("video_call"), "required")
        self.assertNotIn("vidoe_call", plan["features"])
        plan["board"] = "reayd"
        self.assertIsNone(plans.nearest(BENCH["boards"], "reayd"))  # 差得多就不猜
        plan["board"] = "readyx"
        self.assertEqual(self.fixes(plan, "UNKNOWN")[0]["op"]["value"], "ready")
        with tempfile.TemporaryDirectory() as folder:
            broken = Path(folder) / "plan.json"
            broken.write_text('{\n "a": 1,\n "b": [1\n}', encoding="utf-8")
            with self.assertRaisesRegex(plans.PlanError, "第 4 行"):
                first_use.read_plan(BENCH, broken)

    def test_every_fix_clears_its_problem(self):
        """写错应用名、漏写标识时，点一次改法就该解决，两边实现结果相同。"""
        plan = {**plans.start(BENCH, "watch", "cut"), "applications": ["Bad App", "camera"], "home": "Bad App", "plugins": [""]}
        plan["features"][""] = "optional"
        plan["hardware"][""] = True
        for _ in range(4):
            broken = [i for i in plans.evaluate(BENCH, plan) if i["code"] in ("HOME", "UNKNOWN")]
            if broken:
                plans.apply(plan, broken[0]["fixes"][0]["op"])
        self.assertEqual([i["code"] for i in plans.evaluate(BENCH, plan) if i["code"] in ("HOME", "UNKNOWN")], [])
        self.assertEqual((plan["home"], plan["applications"]), ("companion", ["companion", "camera"]))
        for name in ("my-ESP32", "My-Xmini"):  # 大小写不影响
            self.assertIn("NAME_HARDWARE", [i["code"] for i in plans.evaluate(BENCH, {**plan, "name": name})])

    def test_text_follows_repository_facts(self):
        registry = json.loads((ROOT / "product/interaction/profiles.json").read_text(encoding="utf-8"))
        for layout in CATALOG["layouts"]:
            size = registry["layouts"][layout["id"]].get("font_size_px")
            self.assertEqual(re.findall(r"(\d+) 像素字", layout["about"]), [str(size)] if size else [], layout["id"])
        for scheme in CATALOG["schemes"]:  # 设备端确认绑定默认关闭，见 PRODUCT_INTERACTION_PROFILES.md
            for page in scheme["pages"]:
                if "绑定码" in page["about"]:
                    self.assertNotIn("确认", page["about"], page["key"])

    def test_suggested_commands_exist(self):
        known = {b.id for b in GEN.board_registry.load_boards(ROOT)}
        for board in CATALOG["boards"]:
            words = (board["command"] or "").split()
            if board["path"] == "host":  # 虚拟板不在 build.py 的登记里，要用样例脚本
                self.assertTrue(re.fullmatch(r"tools/run_\w+_sample\.py", words[1]) and (ROOT / words[1]).is_file(), board["id"])
            else:
                self.assertEqual(words[1:3], ["tools/build.py", "--board"])
                self.assertIn(words[3], known)

    def test_page_and_output_survive_odd_input(self):
        plan = {**plans.start(CATALOG, "watch"), "name": "<!-- <script>"}
        page = first_use.render_page(ROOT, CATALOG, plan)
        self.assertNotIn("<!-- <script>", page)
        with tempfile.TemporaryDirectory() as folder:
            taken = Path(folder) / "taken"
            taken.write_text("x", encoding="utf-8")
            with self.assertRaises(plans.PlanError):
                first_use.check(ROOT, CATALOG, plans.start(CATALOG, "watch"), taken)

    def test_catalog_covers_repository(self):
        self.assertEqual(first_use.coverage(ROOT, CATALOG)["missing"], [])

    def test_invalid_board_stays_in_catalog_as_broken(self):
        board = next(b for b in CATALOG["boards"] if b["path"] == "tailored" and not plans.has(b, "camera")
                     and plans.has(b, "display"))
        read_json = catalog_module.Reader.json

        def malformed(reader, relative):
            data = read_json(reader, relative)
            if relative == board["manifest"]:
                data.pop("capabilities")
                data.pop("peripherals", None)
            return data

        with patch.object(catalog_module.Reader, "json", malformed):
            broken = plans.find(catalog_module.build(ROOT)["boards"], board["id"])
        self.assertEqual(broken["path"], "broken")
        self.assertTrue(broken["problem"])

    def test_companion_pages_survive_monochrome_only_fallback(self):
        # 只保留真实 T1 函数。目录读取和 coverage 的独立读取都指向同一个临时文件。
        live = (ROOT / catalog_module.LIVE).read_text(encoding="utf-8")
        compact = re.search(r"^static void build_compact_view\(.*?^\}", live, re.M | re.S)
        self.assertIsNotNone(compact)
        with tempfile.TemporaryDirectory() as folder:
            fallback = Path(folder) / "live_screen.c"
            fallback.write_text(compact.group(0) + "\n", encoding="utf-8")
            with patch.object(catalog_module, "LIVE", str(fallback)):
                catalog = catalog_module.build(ROOT)
                self.assertEqual(first_use.coverage(ROOT, catalog)["missing"], [])

        for scheme in ("live-touch", "live-eyes"):
            pages = plans.find(catalog["schemes"], scheme)["pages"]
            self.assertEqual(pages, plans.find(CATALOG["schemes"], scheme)["pages"])
            for page in pages:
                self.assertTrue(page["source"].startswith("app/companion_ui/"), page)
        touch = plans.find(catalog["schemes"], "live-touch")["pages"]
        ids = {p["view_id"] for p in touch}
        self.assertEqual(len(ids), len(touch))
        self.assertTrue({"home", "clock", "menu", "setup.ap", "bind.code", "ai.talk", "contacts", "recent_calls",
                         "room.menu", "room.code", "room.create", "room.password", "room.active", "live.view",
                         "call.active", "call.incoming", "settings", "network", "diag"} <= ids)
        eyes = plans.find(catalog["schemes"], "live-eyes")["pages"]
        self.assertEqual({p["key"]: p["view_id"] for p in eyes},
                         {"live-eyes/provisioning": "setup.ap", "live-eyes/binding": "bind.code",
                          "live-eyes/call": "call.active", "live-eyes/idle": "home"})
        args = first_use.parser().parse_args(["plan", "--scheme", "live-touch", "--pages-on", "来电", "--pages-off", "设置"])
        self.assertEqual(first_use.build_plan(catalog, args)["pages"]["changes"],
                         {"live-touch/overlay": True, "live-touch/设置": False})
        self.assertEqual(next(p for p in touch if p["key"] == "live-touch/build_setup_view")["when"], catalog_module.PROVISION)

    def test_coverage_detects_missing_companion_view_even_with_same_count(self):
        catalog = copy.deepcopy(CATALOG)
        pages = plans.find(catalog["schemes"], "live-touch")["pages"]
        next(p for p in pages if p["view_id"] == "room.create")["view_id"] = "room.unknown"
        missing = first_use.coverage(ROOT, catalog)["missing"]
        self.assertIn("3.0 伴侣页面与浮层：room.create", missing)
        self.assertIn("3.0 伴侣页面与浮层：room.unknown", missing)

    def test_catalog_has_no_local_information(self):
        body = json.dumps(CATALOG, ensure_ascii=False)
        self.assertNotIn(str(ROOT), body)
        self.assertNotIn(ROOT.as_posix(), body)
        self.assertIsNone(re.search(r"[A-Za-z]:[\\/]+Users|/home/\w|\b\d+\.\d+\.\d+\.\d+\b", body))


if __name__ == "__main__":
    unittest.main()
