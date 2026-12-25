# SPDX-License-Identifier: MIT
"""Cases every official 3.0 image can run. Read-only unless `needs` says more.

facts a caller may give:
  elf            full or shortened ELF SHA-256 of the image that was written
  version        expected firmware version
  size           (width, height) of the first frame
  largest_floor  lowest accepted largest free internal block, bytes
  restart        callable that restarts the board (the flasher's hard reset);
                 without it AT+RESTART is used where the build has it
"""
from __future__ import annotations

from board_check import Bench, Case, Failed

STAGES = ("clock_sync", "identity", "login", "online_start", "profile", "contacts")


def restart(b: Bench, seconds: float = 40.0) -> int:
    """Restarts the board and returns the mark its boot log starts at."""
    since = b.link.mark()
    b.link.resets_expected = 1
    if b.facts.get("restart"):
        b.facts["restart"]()
    else:
        names = [x.split()[1] for x in b.ask("AT+HELP").lines if x.startswith("+HELP: ")]
        if "AT+RESTART" not in names:
            raise Failed("这份固件没有 AT+RESTART，也没给别的重启办法")
        b.ask("AT+RESTART")
    b.wait(r"^\+READY: ", seconds, since)
    b.link.resets_expected = 0
    return since


def boot(b: Bench) -> dict:
    since = restart(b)
    frame = b.wait(r"\((\d+)\).*first frame painted \((\d+)x(\d+)", 10, since,
                   never=r"display present failed|ui timer start failed|framework start failed|init failed")
    cred = b.wait(r"device credentials: (\w+)", 5, since)
    out = {"first_frame_ms": int(frame[1]), "size": [int(frame[2]), int(frame[3])], "credentials": cred[1]}
    size = b.facts.get("size")
    b.need(size is None or list(size) == out["size"], "首帧尺寸是 %s，应该是 %s" % (out["size"], size))
    b.need(out["first_frame_ms"] <= b.facts.get("first_frame_limit_ms", 5000), "首帧用了 %d 毫秒" % out["first_frame_ms"])
    b.keep["boot_mark"] = since
    return out


def image(b: Bench) -> dict:
    reply = b.ask("AT+VERSION")
    version, elf = reply.row("VERSION"), reply.row("BUILD").get("elf_sha256", "-")
    want = b.facts.get("elf")
    b.need(want is None or elf.startswith(want), "跑着的不是写进去的那一份")
    b.need(b.facts.get("version") in (None, version.get("version")), "版本是 %s" % version.get("version"))
    return {"version": version.get("version"), "chip": version.get("chip"), "elf": elf[:8], "elf_checked": want is not None}


def binding(b: Bench) -> dict:
    state = b.ask("AT+BIND").row("BIND")
    b.need(state.get("state") == "bound", "绑定状态是 %s，应该是 bound" % state.get("state"))
    return state


def online(b: Bench) -> dict:
    """Network and every cloud stage. Needs the boot log of this run."""
    since = b.keep.get("boot_mark")
    b.need(since is not None, "没有这一轮的开机日志，不能判定登录")
    t = b.link.clock.now()
    b.poll("AT+NET", "NET", lambda r: r.get("connected") == "1", 60, "连上网", 1.0)
    out = {"net_s": round(b.link.clock.now() - t, 1)}
    for stage in STAGES:
        b.wait(r"cloud online stage=%s ok" % stage, 60, since)
    out["cloud_s"] = round(b.link.clock.now() - t, 1)
    failed = [x.text for x in b.link.lines[since:] if "cloud online stage=" in x.text and " failed" in x.text]
    out["failed_before"] = len(failed)
    return out


def memory(b: Bench) -> dict:
    """Seven samples over a minute: no steady loss, enough contiguous room, no failed allocation if counted."""
    free, largest, failures = [], [], None
    for i in range(7):
        reply = b.ask("AT+MEM")
        row = next((r for r in reply.rows("MEM") if r.get("kind") == "internal"), None)
        b.need(row, "AT+MEM 没有 internal 那一行")
        free.append(int(row["free"]))
        largest.append(int(row["largest"]))
        fail = reply.row("MEM-FAIL")        # installed=0: nobody counts, so its 0 proves nothing
        failures = int(fail["failures"]) if fail.get("installed") == "1" else None
        if i < 6:
            b.link.settle(10)
    out = {"free": free, "largest": largest, "failures": "没计数" if failures is None else failures}
    b.need(not failures, "分配失败 %s 次" % failures)
    b.need(not (all(y < x for x, y in zip(free, free[1:])) and free[0] - free[-1] > 1024),
           "内部内存一直往下走：%d → %d" % (free[0], free[-1]))
    floor = b.facts.get("largest_floor", 0)
    b.need(min(largest) >= floor, "内部内存最大块 %d，低于 %d" % (min(largest), floor))
    return out


def console(b: Bench) -> dict:
    row = b.ask("AT+CONSOLE").row("CONSOLE")
    bad = {k: row.get(k) for k in ("overflows", "timeouts", "write_errors", "bad_chars") if row.get(k) != "0"}
    b.need(not bad, "串口出错计数不是 0：%s" % bad)
    names = {x.split()[1] for x in b.ask("AT+HELP").lines if x.startswith("+HELP: ")}
    missing = {"AT+VERSION", "AT+STATE", "AT+MEM", "AT+NET", "AT+ROOM", "AT+CALL", "AT+BIND", "AT+AI", "AT+VIEW"} - names
    b.need(not missing, "缺命令：" + " ".join(sorted(missing)))
    return {"commands": len(names)}


def restarts(b: Bench) -> dict:
    return {"rows": [boot(b) for _ in range(5)]}


def session(command: str, head: str, start: str, stop: str, rounds: int = 3, hold: float = 3.0):
    """Open, reach active, stay, close, reach idle; memory must come back."""
    def run(b: Bench) -> dict:
        internal = lambda: int(next(r for r in b.ask("AT+MEM").rows("MEM") if r["kind"] == "internal")["free"])
        rows, before = [], None
        for i in range(rounds):
            t = b.link.clock.now()
            b.ask("%s %s" % (command, start), 10)
            b.poll(command, head, lambda r: r.get("state") == "active", 25, "%s 接通" % command)
            up = round(b.link.clock.now() - t, 1)
            b.link.settle(hold)
            b.need(b.ask(command).row(head).get("state") == "active", "%s 接通后自己掉了" % command)
            t = b.link.clock.now()
            b.ask("%s %s" % (command, stop), 10)
            b.poll(command, head, lambda r: r.get("state") == "idle", 15, "%s 结束" % command)
            b.link.settle(2)
            rows.append({"up_s": up, "down_s": round(b.link.clock.now() - t - 2, 1), "free": internal()})
            before = before or rows[0]["free"]      # the first round may keep caches
        b.need(before - rows[-1]["free"] <= 2048, "%s 开关 %d 次后内部内存少了 %d 字节" % (command, rounds, before - rows[-1]["free"]))
        return {"rows": rows}
    return run


COMMON = (
    Case("C01", "重启后起来", boot, "40 秒内串口就绪，5 秒内出首帧，尺寸对，没崩", ("#141",), 60, ("restart",)),
    Case("C02", "跑的是写进去的那一份", image, "ELF 摘要和镜像一样", (), 10),
    Case("C03", "绑定还在", binding, "AT+BIND 是 bound", ("#156",), 10),
    Case("C04", "联网并登录", online, "60 秒内连上网，六步都 ok", ("#156",), 150, ("restart", "cloud")),
    Case("C05", "内存一分钟", memory, "内部空闲不一直往下走，最大块不低于下限，分配失败有计数时须为 0", (), 90),
    Case("C06", "串口计数和命令表", console, "溢出、超时、写错、坏字符都是 0，九条命令都在", ("#391",), 15),
    Case("C07", "重启五次", restarts, "五次都起来，条件同 C01", (), 260, ("restart",)),
)
SESSIONS = (
    Case("S01", "AI 开关三次", session("AT+AI", "AI", "START", "STOP"),
         "每次 25 秒内 active，停后 15 秒内 idle，三次后内存回来", ("#143",), 180, ("cloud", "mic")),
    Case("S02", "实时查看开关三次", session("AT+VIEW", "VIEW", "OPEN", "CLOSE"),
         "每次 25 秒内 active，关后 15 秒内 idle，三次后内存回来", ("#137",), 180, ("cloud", "camera")),
    Case("S03", "对讲房间进出三次", session("AT+ROOM", "ROOM", "START", "LEAVE"),
         "每次 25 秒内 active，离开后 15 秒内 idle，三次后内存回来", ("#144",), 180, ("cloud", "mic")),
)
