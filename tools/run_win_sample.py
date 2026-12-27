#!/usr/bin/env python3
"""Windows 原生最小样例：先用 tools/generate_3_0_config.py 从样例的虚拟板和共享产品
（products/companion/product.json）生成配置头，再用 zig cc 把 3.0 的
port/host + port/win32 + common/framework、common/json、离线云服务回环、core/media、core/call、
core/ai_chat、core/protocol、core/contacts、core/desk、core/live、core/bridge、app/desk_console 和样例编成一个 exe，按固定脚本核对输出：
开头核对清单生成的产品、板和需求位，
前 20 步和板子开机跑的 app/desk_console 自测相同，由真实 JSON 协议帧驱动（AI 字幕帧带情绪词与整句标记；
来电、接听、拒接、挂断信令帧：AI 播报时来电转提醒、拒接 AI 照常、接听让 AI 交出音频的会话仲裁；
通话中 PCMA 8k 媒体回环自检；畸形帧与未知情绪词被拒；设备档案帧），接着 6 步核对实时状态、通话行、AI 状态与最新字幕，
最后 12 步走进程内信令链（core/bridge：上线发出带仓库 VERSION 真实版本号与板修订号的设备档案；信令帧经桥到 core/protocol，
驱动 core/call 与 core/ai_chat；联系人簿 core/contacts 按号码与 id 认出设备与微信来电人；接听、挂断、拒接的回执帧发回；
被拒帧只计数），与板子开机跑的信令自测同一份脚本。

先装一次编译器：python -m pip install ziglang
自动核对：python tools/run_win_sample.py
手动试玩：python tools/run_win_sample.py --play
产物在临时目录，用 --keep <目录> 保留 exe。"""
from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import generate_3_0_config as manifest  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "port"
FRAMEWORK = ROOT / "common" / "framework"
SAMPLE = ROOT / "firmware" / "win32" / "xiaotai-win32-sample"
DESK = ROOT / "core" / "desk"
LIVE_SOURCES = sorted((ROOT / "core" / "live" / "src").glob("*.c"))
CALL = ROOT / "core" / "call"
AI_CHAT = ROOT / "core" / "ai_chat"
INTERCOM = ROOT / "core" / "intercom"
MEDIA = ROOT / "core" / "media"
PROTOCOL = ROOT / "core" / "protocol"
CONTACTS = ROOT / "core" / "contacts"
CLOUD = ROOT / "core" / "cloud"
# Linux 和 Windows 离线样例共用请求、回环服务、桌面信令及联系人解码，不带 HTTP 客户端。
API = ROOT / "net" / "api"
API_SOURCES = [API / "src" / name for name in
               ("api.c", "api_loopback.c", "cloud_ai_wire.c", "cloud_protocol.c", "cloud_contacts.c")]
# 两个离线样例保留旧公开头的搜索路径，云连接入口直接返回不支持。
OFFLINE_FLAG = "-DXIAOTAI_DESK_OFFLINE=1"
BRIDGE = ROOT / "core" / "bridge"
JSON = ROOT / "common" / "json"
CONSOLE = ROOT / "app" / "desk_console"
# 只读现场诊断控制台（common/at 里自成一体的那一个源文件，不带完整 AT 引擎）
AT_INCLUDE = ROOT / "common" / "at" / "include"
AT_DIAG = ROOT / "common" / "at" / "src" / "at_diag.c"
# 两个平台共用的桌面应用：①的命令行入口与②的业务装配；firmware/ 的样例只留启动入口
DESK_APP = [CONSOLE / "assembly" / "desk_app.c", BRIDGE / "assembly" / "desk_assembly.c"]

PORT_HOST = ["os", "mem", "sys", "diag", "kv_memory", "clock", "digest", "scratch"]
PORT_COMMON = ["clock_gate", "clock_ntp", "kv_worker", "log_gate", "log_store"]
INCLUDES = [PORT / "include", PORT / "host" / "include", PORT / "common", PORT / "win32" / "include",
            ROOT / "common" / "json" / "include", FRAMEWORK / "include", FRAMEWORK / "internal",
            MEDIA / "include", CALL / "include", AI_CHAT / "include", INTERCOM / "include", PROTOCOL / "include",
            CONTACTS / "include", API / "include", CLOUD / "include", DESK / "include", BRIDGE / "include", CONSOLE / "include", AT_INCLUDE,
            SAMPLE / "generated"]
MANIFEST = SAMPLE / "manifest"

# (命令, 这一步的输出里必须出现的话)
CAPTION_FRAME = 'frame {"type":"ai.caption","caption_type":1,'
CALL_FRAME = 'frame {"type":"call.'
STEPS = [
    # AI 字幕帧（core/protocol → core/ai_chat）：句中只播报，整句成字幕，第一句带情绪词
    ("ai", "AI 开始听你说"),
    (CAPTION_FRAME + '"text":"Hello","is_final":false}', "AI 字幕（句中）：Hello"),
    (CAPTION_FRAME + '"text":"Hello, I am Xiaotai.","is_final":true,"emotion":"开心"}', "AI 情绪：happy"),
    (CAPTION_FRAME + '"text":"How can I help?","is_final":true}', "AI 字幕：How can I help?"),
    # 通话信令帧（core/protocol → core/call）的会话仲裁：AI 对话中来电转为提醒，拒接保留 AI，接听打断 AI
    (CALL_FRAME + 'incoming","session":0,"peer":"desk peer"}', "来电提醒"),
    (CALL_FRAME + 'reject","session":0}', "AI 对话继续"),
    (CALL_FRAME + 'incoming","session":0,"peer":"desk peer"}', "来电提醒"),
    (CALL_FRAME + 'accept","session":0}', "AI 对话被来电打断"),
    ("ai", "BUSY"),
    (CALL_FRAME + 'incoming","session":0,"peer":"second peer"}', "忙音"),
    # 通话的媒体（core/media）：16 kHz 合成音 → PCMA 8 kHz → 回环 → 解码升采样，25 帧收齐 0 丢
    ("media", "收 25/25 帧，丢 0"),
    # 通话的视频（core/call 离线回环）：一帧 MJPEG 原样收回，缺 SOI、缺 EOI、过短三帧被拒（xiaotai/mjpeg.h）
    ("video", "收 1/1 帧（22 字节），坏帧拒 3/3"),
    (CALL_FRAME + 'hangup","session":0}', "设备空闲"),
    ("media", "媒体不通"),
    ("video", "视频不通"),
    # 空闲时来电直接响铃，超时自己结束
    (CALL_FRAME + 'incoming","session":0,"peer":"desk peer"}', "来电响铃"),
    ("wait", "响铃超时"),
    ("answer", "没有来电可接"),
    ("ai", "AI 开始听你说"),
    # 畸形帧与未知情绪词整帧拒收，什么都不改；设备档案帧
    (CALL_FRAME + 'accept","session":0', "协议帧被拒"),
    (CAPTION_FRAME + '"text":"hi","is_final":true,"emotion":"angry"}', "协议帧被拒"),
    ('frame {"type":"device.profile","hardware":{"chip_model":"any","board_model":"desk"},'
     '"firmware_version":"3.0.0","build_number":1000}', "设备档案：any / desk"),
    # 实时状态（core/desk 的 desk_status.h，板上同一份逻辑画在屏上）
    ("key", "PRESSES 1"),
    ("touch 120 200", "1 AT 120,200"),
    ("status", "WI-FI  --"),
    ("status", "CALL IDLE  ENDED 3"),
    # AI 状态与最新字幕（core/ai_chat 的事件，板上同一份逻辑画在屏上）
    ("status", "AI LISTENING  HAPPY"),
    ("status", "SAYS HOW CAN I HELP?"),
]

# 设备档案里应出现的版本：仓库根 VERSION 的 x.y.z 与它的构建号（-dev 0、-rc.N N、正式版 1000）。
_VERSION, _BUILD = manifest.firmware_version(ROOT)
PROFILE_VERSION = f'"firmware_version":"{_VERSION.split("-")[0]}","build_number":{_BUILD}}}'
MQTT_CALL = 'mqtt {"type":"call.'
STEPS += [
    # 进程内信令链（core/bridge），与板子开机的 xiaotai_desk_console_signal_selftest() 同一份脚本
    ("contacts", "联系人 4 个：设备 2，微信 2"),
    ("online", PROFILE_VERSION),
    (MQTT_CALL + 'incoming","session":51,"peer":"8001"}', "来电联系人：Kitchen（设备 8001）"),
    (MQTT_CALL + 'accept","session":0}', '[发布] {"type":"call.accept"'),
    (MQTT_CALL + 'hangup","session":0}', '[发布] {"type":"call.hangup"'),
    (MQTT_CALL + 'incoming","session":52,"peer":"wx-alice"}', "来电联系人：Alice（微信）"),
    (MQTT_CALL + 'reject","session":0}', '"reason":"user"}'),
    ("ai", "AI 开始听你说"),
    ('mqtt {"type":"ai.caption","caption_type":1,"text":"Nice to meet you.","is_final":true,"emotion":"温和"}',
     "AI 情绪：gentle"),
    (MQTT_CALL + 'incoming","session":53}', "信令帧被拒"),
    ("bridge", "拒 1 发 7（档案 1） 失败 0"),
    ("status", "SAYS NICE TO MEET YOU."),
    # 只读现场诊断（common/at 的 at_diag）：版本与构建号、状态、内存分阶段最低值、硬件掩码，不认识的命令安全报错
    # 多人对讲房间（core/intercom）：与 AI、通话共用一份音频租约；按住说话与抢麦；房间里来电转提醒，拒接留在房间，
    # 接听让出麦克风，挂断后回到房间
    ("room join family", "进不了对讲（AI 对话占着麦克风）"),
    ("ai stop", "AI 对话已结束"),
    ("room join family", "对讲：在房间 family 里听（成员 0）"),
    ("room member bob on", "对讲：bob 进入房间（成员 1）"),
    ("ptt", "对讲：你在说话"),
    ("room talk bob on", "抢麦冲突，话筒还在你手里"),
    ("unptt", "对讲：在房间 family 里听（成员 1）"),
    ("room talk bob on", "对讲：bob 正在说话"),
    ("ptt", "bob 正在说话，抢麦失败"),
    ("ring", "对讲中有来电，已转为来电提醒（对讲继续）"),
    ("reject", "已拒接来电，对讲继续"),
    ("ring", "已转为来电提醒"),
    ("answer", "对讲被来电打断，已让出麦克风"),
    ("hangup", "通话结束，回到对讲：bob 正在说话"),
    ("status", "ROOM RX BOB  MEMBERS 1"),
    ("room leave", "对讲：已离开房间（left）"),
    # 业务 HTTP API 回环（core/cloud → net/api）：绑定码、授权、登录、档案、联系人进簿，8 种故障各打联系人与登录
    ("api", "故障 16/16 安全拒绝，请求 "),
    ("AT+VERSION", f"+VERSION: version={_VERSION} build={_BUILD} board="),
    ("AT+STATUS", "+STATUS-CONTACTS: count=4 device=2 wechat=2"),
    ("AT+STATUS", "+STATUS-INTERCOM: state=idle members=0 talker=0 paused_by_call=0 rooms=1"),
    ("AT+MEM", "+MEM-LOW: stages=1 lowest="),
    ("AT+HAL", "missing=0x00000000"),
    ("AT+WIFI", "ERROR: NOT_FOUND COMMAND"),
]


def sources() -> list[Path]:
    files = [PORT / "host" / f"{name}.c" for name in PORT_HOST]
    files += [PORT / "common" / f"{name}.c" for name in PORT_COMMON]
    files += sorted((FRAMEWORK / "src").glob("*.c")) + sorted((JSON / "src").glob("*.c"))
    files += sorted((MEDIA / "src").glob("*.c"))
    files += sorted((CALL / "src").glob("*.c")) + sorted((AI_CHAT / "src").glob("*.c"))
    files += sorted((INTERCOM / "src").glob("*.c"))
    files += sorted((PROTOCOL / "src").glob("*.c")) + sorted((CONTACTS / "src").glob("*.c"))
    files += API_SOURCES + sorted((CLOUD / "src").glob("*.c"))
    files += LIVE_SOURCES
    files += sorted((DESK / "src").glob("*.c")) + sorted((BRIDGE / "src").glob("*.c"))
    files += sorted((CONSOLE / "src").glob("*.c")) + [AT_DIAG] + DESK_APP
    files.append(SAMPLE / "main" / "main.c")
    return files


def build(exe: Path) -> str | None:
    command = [sys.executable, "-m", "ziglang", "cc", "-target", "x86_64-windows-gnu", OFFLINE_FLAG, "-std=gnu11", "-O1",
               "-Wall", "-Werror", "-Wno-unused-function", "-DXIAOTAI_CLOCK_TEST_CONTROLS=1",
               *[f"-I{path}" for path in INCLUDES], "-include", "xiaotai_win32_compat.h",
               *map(str, sources()), "-o", str(exe)]
    result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if result.returncode != 0:
        return (result.stderr or result.stdout)[-4000:] or f"zig cc 退出码 {result.returncode}"
    return None


def generate() -> tuple[str | None, str]:
    """从清单生成配置头；返回（问题，开机时应打印的清单行）。"""
    board = MANIFEST / "win32-virtual-v3" / "board.json"
    product = ROOT / manifest.COMPANION
    try:
        manifest.run(ROOT, board, product, SAMPLE / "generated", check=False)
    except manifest.ConfigError as exc:
        return f"清单不合格：{exc}", ""
    header = (SAMPLE / "generated" / manifest.HEADER_NAME).read_text(encoding="utf-8")
    mask = int(re.search(r"XIAOTAI_PRODUCT_NEEDS_MASK\s+0x([0-9A-F]+)u", header).group(1), 16)
    facts = manifest.read_json(board)
    return None, (f"manifest: product {product.parent.name} on board {facts['id']}, "
                  f"tier {facts['tier']}, needs 0x{mask:08X}")


def check(exe: Path, expected_manifest: str) -> int:
    script = "\n".join([command for command, _ in STEPS] + ["quit", ""])
    run = subprocess.run([str(exe)], input=script.encode("utf-8"), capture_output=True, timeout=60)
    output = run.stdout.decode("utf-8", errors="replace")
    blocks = output.split("> ")[1:]
    print(output)
    passed = int(expected_manifest in output.split("> ")[0])
    print(f"  第  0 步 清单   期望「{expected_manifest}」：{'通过' if passed else '不符'}")
    for index, (command, expected) in enumerate(STEPS, 1):
        got = blocks[index - 1] if index <= len(blocks) else ""
        ok = got.startswith(command) and expected in got
        passed += ok
        print(f"  第 {index:2d} 步 {command[:48]:<6} 期望「{expected}」：{'通过' if ok else '不符'}")
    complete = run.returncode == 0 and len(blocks) == len(STEPS) + 1 and "已退出" in output
    ok = complete and passed == len(STEPS) + 1
    print(f"{'PASS' if ok else 'FAIL'}：{passed}/{len(STEPS) + 1} 步符合预期，退出码 {run.returncode}")
    return 0 if ok else 1


def utf8_output() -> None:
    """控制台编码装不下中文时（如 CI 的 cp1252 管道）改用 UTF-8 输出。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            "中".encode(stream.encoding or "ascii")
        except (LookupError, UnicodeEncodeError):
            stream.reconfigure(encoding="utf-8", errors="replace")


def main(argv: list[str]) -> int:
    utf8_output()
    parser = argparse.ArgumentParser(description="小钛 3.0 Windows 原生最小样例")
    parser.add_argument("--play", action="store_true", help="编好后交给你手动输入命令")
    parser.add_argument("--keep", type=Path, help="把 exe 留在这个目录")
    args = parser.parse_args(argv)
    if sys.platform != "win32":
        print("这个样例只在 Windows 上跑；Linux/WSL 请用 tools/run_linux_sample.py")
        return 2
    if subprocess.run([sys.executable, "-m", "ziglang", "version"], capture_output=True).returncode != 0:
        print("缺编译器：先运行 python -m pip install ziglang")
        return 2
    problem, expected_manifest = generate()
    if problem:
        print(f"FAIL：{problem}")
        return 1
    with tempfile.TemporaryDirectory(prefix="xiaotai-win32-") as tmp:
        exe = Path(tmp) / "xiaotai-win32-sample.exe"
        problem = build(exe)
        if problem:
            print(f"FAIL：编译失败\n{problem}")
            return 1
        if args.keep:
            args.keep.mkdir(parents=True, exist_ok=True)
            shutil.copy2(exe, args.keep / exe.name)
        if args.play:
            return subprocess.run([str(exe)]).returncode
        return check(exe, expected_manifest)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
