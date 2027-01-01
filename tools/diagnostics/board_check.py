# SPDX-License-Identifier: MIT
"""Board acceptance over the serial console the firmware already has.

The runner sends only documented AT commands, reads the replies and the log,
and gives every case a pass condition and a time limit. It never flashes,
never opens a port by itself and adds nothing to the firmware.

Layers:
  Link     one console: lines with receive times, ask(), wait(), crash watch
  Case     what to prove, on which boards, what it needs, how it cleans up
  Runner   runs cases one by one; a failed case is cleaned up and the next one
           runs; a crashed, restarted or silent board stops the run

Statuses: pass, fail, skip (a need was not granted), manual (a person must
judge), not_run (the run stopped earlier or ran out of time).
"""
from __future__ import annotations

from dataclasses import dataclass, field
import json
import os
import re
import time
from typing import Callable

# Only initial attachment and explicit restart cases may observe a boot. The ROM
# prints "rst:0x..", and the console prints "+READY:" once per boot.
CRASH = re.compile(r"\bpanic\b|Guru Meditation|abort\(\) was called|assert failed|Backtrace:|stack overflow|CORRUPT HEAP|"
                   r"Task watchdog got triggered|WDT_(CPU|SYS)_RESET", re.I)
# Known power-on and USB UART reset causes. Other ROM reasons stay fatal.
OPEN_RESET = re.compile(r"rst:0x(?:1|15)\b")
RESTART = re.compile(r"rst:0x[0-9a-fA-F]+|^\+READY: at=\d+")
READY = re.compile(r"^\+READY: at=\d+ source=\S+ locked=[01]")
FINAL = re.compile(r"^(OK|ERROR: .*)$")
ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
FIELD = re.compile(r"(\w+)=(\S*)")

# Commands that change nothing. Everything else needs the grant next to it;
# a command in neither table is refused, so a typo cannot reach a board.
READ_ONLY = (
    r"AT", r"AT\+HELP", r"AT\+VERSION", r"AT\+STATE", r"AT\+STATUS(?: [a-z0-9_.-]+)?", r"AT\+MEM(?: RTC)?",
    r"AT\+HAL", r"AT\+CONSOLE", r"AT\+LOG(?: \d+| TOPICS| STATS)?", r"AT\+LOGLEVEL", r"AT\+NET", r"AT\+BIND",
    r"AT\+COMPANION", r"AT\+CALL", r"AT\+ROOM", r"AT\+AI", r"AT\+VIEW", r"AT\+SET(?: [a-z0-9_.]+)?")
GRANTS = {
    r"AT\+RESTART": "restart",
    r"AT\+AI (?:START|SUBMIT|STOP)": "mic",
    r"AT\+ROOM (?:REFRESH|START|JOIN \d{6},\d{4}|TALK|LISTEN|LEAVE)": "mic",
    r"AT\+CALL (?:FIND|DIAL|VIDEO|SENDONLY|SENDRECV) \S+": "call",
    r"AT\+CALL INDEX \d+": "call",
    r"AT\+CALL (?:ANSWER|REJECT|HANGUP)": "call",
    r"AT\+VIEW (?:OPEN|CLOSE)": "camera",
}
# Whoever may open one kind of session may close any: clean-up never lacks a
# grant. Without such a grant a session on the board is somebody else's.
ACTING = {"mic", "call", "camera"}
CLOSING = (r"AT\+AI STOP", r"AT\+ROOM (?:LISTEN|LEAVE)", r"AT\+CALL (?:HANGUP|REJECT)", r"AT\+VIEW CLOSE")

SECRET_KEY = r"(?:ssid|ssid_hex|psk|password|token|secret|code|pin)"
SECRETS = (
    (re.compile(r"TIR[0-9A-Z]{6,}"), "TIR<id>"),
    (re.compile(r"\b(?:\d{1,3}\.){3}\d{1,3}\b"), "<ip>"),
    (re.compile(r"\b(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}\b"), "<mac>"),
    (re.compile(rf'("{SECRET_KEY}"\s*:\s*)("(?:\\.|[^"\\])*"|[^\s,}}]+)', re.I), r'\1"<hidden>"'),
    (re.compile(rf"({SECRET_KEY}[=:]\s*)[^\s,]+", re.I), r"\1<hidden>"),
    (re.compile(r"(JOIN )\d{6},\d{4}"), r"\1<room>"),
    (re.compile(r"https?://[^\s\"']+"), "<url>"),
    (re.compile(r"\b1[3-9]\d{9}\b"), "<phone>"),
)


def redact(text: str) -> str:
    for pattern, shown in SECRETS:
        text = pattern.sub(shown, text)
    return text


class Failed(Exception):
    """The case did not meet its pass condition."""


class CloseFailed(Failed):
    """A rejected close must not be sent again by cleanup or a later case."""


class Gone(Exception):
    """The board crashed, restarted or went silent; no later case can run."""


class Refused(Exception):
    """The script asked for something outside its permission. Nothing was sent."""


@dataclass
class Line:
    at: float
    text: str


@dataclass
class Reply:
    command: str
    ok: bool
    final: str
    lines: list[str]
    seconds: float

    def rows(self, head: str) -> list[dict[str, str]]:
        """Fields of every "+HEAD: k=v ..." line."""
        return [dict(FIELD.findall(x)) for x in self.lines if x.startswith("+%s:" % head)]

    def row(self, head: str) -> dict[str, str]:
        found = self.rows(head)
        if not found:
            raise Failed("%s：应答里没有 +%s" % (self.command, head))
        return found[0]


class Clock:
    now = staticmethod(time.monotonic)
    sleep = staticmethod(time.sleep)


class Port:
    """A byte port that may vanish while a restart is expected (USB consoles
    re-enumerate) and is opened again then. At any other time that is an error."""

    def __init__(self, open_port: Callable[[], object], clock=Clock, tries: int = 40):
        self.open_port, self.clock, self.tries = open_port, clock, tries
        self.raw, self.link = None, None

    def close(self) -> None:
        raw, self.raw = self.raw, None
        if raw is not None:
            try:
                raw.close()
            except OSError:
                pass

    def _run(self, do):
        for left in range(self.tries, 0, -1):
            try:
                if self.raw is None:
                    self.raw = self.open_port()
                return do(self.raw)
            except OSError:
                self.close()
                if left == 1 or not (self.link and self.link.resets_expected):
                    raise
                self.clock.sleep(0.5)

    def _bounded(self, operation, setting, until):
        """Limit blocking serial I/O to the remaining observation window."""
        def perform(port):
            timeout = getattr(port, setting, None)
            if until is None or timeout is None or self.clock.now() + timeout <= until:
                return operation(port)
            try:
                setattr(port, setting, max(0, until - self.clock.now()))
                return operation(port)
            finally:
                setattr(port, setting, timeout)
        return self._run(perform)

    def read(self, n: int, until: float | None = None) -> bytes:
        return self._bounded(lambda p: p.read(n), "timeout", until)

    def write(self, data: bytes, until: float | None = None):
        return self._bounded(lambda p: p.write(data), "write_timeout", until)


class Link:
    """One console. `port` needs read(n) -> bytes (short timeout) and write(b)."""

    def __init__(self, port, clock=Clock, record: Callable[[str], None] | None = None, grants=()):
        self.port, self.clock, self.record, self.grants = port, clock, record, set(grants)
        self.lines: list[Line] = []
        self.polls: list[dict] = []
        self.partial = b""
        self.deadline: float | None = None
        self.resets_expected = 0
        self.opening: str | None = None
        self.open_boot_banner: dict | None = None
        self.lost_evidence: dict | None = None
        self.base: tuple[float, float] | None = None    # uptime ms, host time it was read at

    # -- input ---------------------------------------------------------------
    def _disconnect(self, operation: str, error: OSError) -> Gone:
        self.lost_evidence = {"operation": operation, "errno": error.errno, "at": self.clock.now()}
        message = "lost_evidence 串口断了：%s %s errno=%s" % (operation, type(error).__name__, error.errno)
        if self.record:
            self.record("%.3f %s" % (self.clock.now(), message))
        return Gone(message)

    def pump(self, until: float | None = None) -> bool:
        try:
            data = self.port.read(4096, until) if isinstance(self.port, Port) else self.port.read(4096)
        except OSError as error:
            raise self._disconnect("read", error) from error
        if not data:
            return False
        parts = (self.partial + data).split(b"\n")
        self.partial = parts.pop()
        for raw in parts:
            text = ANSI.sub("", raw.decode("utf-8", "replace")).strip("\r\0 ")
            if text:
                self._line(text)
        return True

    def _line(self, text: str) -> None:
        self.lines.append(Line(self.clock.now(), text))
        if self.record:
            self.record("%.3f %s" % (self.clock.now(), redact(text)))
        if CRASH.search(text):
            raise Gone("板子崩了：" + redact(text)[:120])
        # Ignore stale finals while listening. Once the probe finishes, even
        # a reset in the same read is unexpected unless a boot is in progress.
        if self.opening == "probe" and FINAL.match(text) and self.open_boot_banner is None:
            self.opening = None
        if RESTART.search(text):
            if self.opening:
                boot = self.open_boot_banner
                if boot is None and OPEN_RESET.search(text):
                    self.open_boot_banner = {"line": redact(text), "at": self.lines[-1].at,
                                             "ready_at": None, "recovered_at": None}
                    if self.record:
                        self.record("%.3f open_boot_banner %s" % (self.lines[-1].at, redact(text)))
                    return
                if boot and boot["ready_at"] is None and READY.match(text):
                    boot["ready_at"] = self.lines[-1].at
                    return
            if not self.resets_expected:
                raise Gone("板子重启了：" + redact(text)[:120])
            if READY.match(text):
                self.resets_expected -= 1
                self.base = (0.0, self.clock.now())

    def mark(self) -> int:
        """Lines from here on are what the next wait() looks at."""
        return len(self.lines)

    def left(self, seconds: float) -> float:
        end = self.clock.now() + seconds
        return min(end, self.deadline) if self.deadline is not None else end

    def settle(self, seconds: float) -> None:
        end = self.left(seconds)
        while self.clock.now() < end:
            self.pump()

    def wait(self, pattern: str, seconds: float, since: int | None = None, never: str | None = None) -> re.Match:
        """The first line from `since` on that matches; `never` fails at once."""
        at = self.mark() if since is None else since
        want, bad, end = re.compile(pattern), re.compile(never) if never else None, self.left(seconds)
        while True:
            while at < len(self.lines):
                text = self.lines[at].text
                at += 1
                if bad and bad.search(text):
                    raise Failed("出现了不该有的：" + redact(text)[:160])
                hit = want.search(text)
                if hit:
                    return hit
            if self.clock.now() >= end:
                raise Failed("%g 秒内没等到 /%s/" % (seconds, pattern))
            self.pump()

    # -- output --------------------------------------------------------------
    def allowed(self, command: str) -> None:
        if any(re.fullmatch(p, command) for p in READ_ONLY + (CLOSING if self.grants & ACTING else ())):
            return
        need = next((g for p, g in GRANTS.items() if re.fullmatch(p, command)), None)
        if need is None:
            raise Refused("不在清单里的命令，不发：" + redact(command))
        if need not in self.grants:
            raise Refused("没有「%s」的许可，不发：%s" % (need, redact(command)))

    def ask(self, command: str, seconds: float = 5.0, ok: bool | None = True, *,
            until: float | None = None) -> Reply:
        """Sends one command and reads up to its final line. ok=None takes both."""
        self.allowed(command)
        start, at = self.clock.now(), self.mark()
        end = self.left(seconds)
        if until is not None:
            end = min(end, until)
        if start >= end:
            raise Failed("%s：已到截止时间" % redact(command))
        try:
            data = command.encode("ascii") + b"\r\n"
            if isinstance(self.port, Port):
                self.port.write(data, end if until is not None else None)
            else:
                self.port.write(data)
        except OSError as error:
            raise self._disconnect("write", error) from error
        if self.opening == "listen" and command == "AT+STATE":
            self.opening = "probe"
        failure = CloseFailed if any(re.fullmatch(p, command) for p in CLOSING) else Failed
        if self.record:
            self.record("%.3f > %s" % (start, redact(command)))
        while True:
            for i in range(at, len(self.lines)):
                hit = FINAL.match(self.lines[i].text)
                if hit and self.lines[i].at <= end:
                    reply = Reply(command, hit[1] == "OK", hit[1], [x.text for x in self.lines[at:i]],
                                  self.lines[i].at - start)
                    if ok is not None and reply.ok != ok:
                        raise failure("%s 应答 %s" % (redact(command), reply.final))
                    return reply
            if self.clock.now() >= end:
                raise failure("%s：%g 秒没有应答" % (redact(command), end - start))
            self.pump(end if until is not None else None)
            if self.opening and self.open_boot_banner:
                raise Failed("开口复位中断了首次探测")

    def poll(self, command: str, head: str, test: Callable[[dict[str, str]], bool], seconds: float, what: str,
             every: float | None = None) -> dict[str, str]:
        """Observe one status at a time. Keep the first complete reply even on failure."""
        if command != "AT+" + head or head not in ("ROOM", "AI", "VIEW", "CALL", "NET"):
            raise Refused("只轮询无参状态命令：" + redact(command))
        start, end = self.clock.now(), self.left(seconds)
        audit = {"command": command, "first_reply": None, "first_seconds": None, "busy_count": 0}
        self.polls.append(audit)
        last = "无应答"
        while self.clock.now() < end:
            try:
                reply = self.ask(command, ok=None, until=end)
            except Failed as error:
                if self.clock.now() < end:
                    raise
                raise Failed("%s：%g 秒没到，最后是 %s，%s" % (what, seconds, last, error)) from error
            if audit["first_reply"] is None:
                audit["first_reply"] = "\n".join([*reply.lines, reply.final])
                audit["first_seconds"] = reply.seconds
            if reply.final == "ERROR: BUSY":
                audit["busy_count"] += 1
                last = reply.final
            elif not reply.ok:
                raise Failed("%s 应答 %s" % (command, reply.final))
            else:
                row = reply.row(head)
                last = redact(json.dumps(row, ensure_ascii=False))
                if head == "NET":
                    valid = row.get("connected") in ("0", "1")
                elif head == "CALL":
                    valid = row.get("state") in ("idle", "ringing", "dialing", "answering", "connecting", "talking")
                else:
                    valid = row.get("state") in ("idle", "connecting", "active", "ending")
                if not valid:
                    raise Failed("%s 状态无效：%s" % (command, last))
                if test(row):
                    return row
            now = self.clock.now()
            interval = every if every is not None and every > 0 else (0.1 if now - start < 2 else 0.25)
            self.clock.sleep(max(0, min(interval, end - now)))
        raise Failed("%s：%g 秒没到，最后是 %s" % (what, seconds, last))


@dataclass
class Case:
    id: str
    title: str
    run: Callable[["Bench"], dict | None]
    passes: str                      # the pass condition in words, printed with the result
    sources: tuple[str, ...] = ()    # issues and pull requests that wait for it
    seconds: float = 60.0
    needs: tuple[str, ...] = ()      # grants: restart, cloud, mic, call, camera, person ...
    boards: tuple[str, ...] = ()     # empty: every board
    cleanup: Callable[["Bench"], None] | None = None
    manual: str = ""                 # what a person has to look at or listen to afterwards


@dataclass
class Bench:
    """What a case works with."""
    link: Link
    board: str
    facts: dict = field(default_factory=dict)   # expected version, elf, limits
    keep: dict = field(default_factory=dict)    # numbers one case leaves for another

    def ask(self, *a, **k):
        return self.link.ask(*a, **k)

    def wait(self, *a, **k):
        return self.link.wait(*a, **k)

    def poll(self, *a, **k):
        return self.link.poll(*a, **k)

    @staticmethod
    def need(condition, why: str) -> None:
        if not condition:
            raise Failed(why)


def uptime(link: Link, *, until: float | None = None) -> int:
    """Uptime, checked against the host's clock: a board that restarted without
    a word has been up for less time than has passed since the last reading."""
    value = link.ask("AT+STATE", until=until).row("STATE").get("uptime_ms", "")
    if not value.isdecimal():
        raise Failed("AT+STATE：无有效 uptime_ms")
    now = int(value)
    if link.base is not None:
        least = link.base[0] + (link.clock.now() - link.base[1]) * 980 - 1500
        if now < least:
            raise Gone("板子悄悄重启过：已运行 %d 毫秒，按时钟至少该有 %d 毫秒" % (now, least))
    link.base = (now, link.clock.now())
    return now


SESSIONS = (("AT+CALL", "CALL", "AT+CALL HANGUP"), ("AT+ROOM", "ROOM", "AT+ROOM LEAVE"),
            ("AT+AI", "AI", "AT+AI STOP"), ("AT+VIEW", "VIEW", "AT+VIEW CLOSE"))


def open_sessions(link: Link) -> dict[str, str]:
    """What is not idle, with the command that closes it. AT+STATE cannot tell:
    the live sessions hold leases, not activities, so activity= stays "none"."""
    found = {}
    for command, head, close in SESSIONS:
        state = link.ask(command).row(head).get("state")
        if state == "ringing":      # hanging up is dropped while a call rings
            close = "AT+CALL REJECT"
        if state != "idle":
            found[close] = "%s=%s" % (head.lower(), state)
    return found


def go_idle(link: Link, seconds: float = 25.0) -> None:
    """Closes whatever is open, by the product's own commands, and proves it."""
    link.deadline = None
    if not link.grants & ACTING:
        return
    end = link.clock.now() + seconds
    while True:
        still = open_sessions(link)
        if not still:
            return
        if link.clock.now() >= end:
            raise Failed("收尾后 %g 秒还没回到空闲：%s" % (seconds, "、".join(still.values())))
        for command in still:
            link.ask(command, 20)  # a slow platform can hold the answer for 15 s
        link.settle(1.0)


class Runner:
    def __init__(self, bench: Bench, cases, grants=(), budget: float = 1800.0, log: Callable[[str], None] = print,
                 save: Callable[[list[dict]], None] | None = None):
        self.bench, self.cases, self.grants = bench, list(cases), set(grants)
        self.budget, self.log, self.save = budget, log, save
        self.results: list[dict] = []
        self.bench.link.grants |= self.grants

    def _handshake(self) -> None:
        """Only the first listen and probe can encounter an opening reset.
        Keep resets_expected clear so a USB disconnect cannot trigger a retry.
        """
        link = self.bench.link
        end = link.clock.now() + min(40, self.budget)
        if link.base is not None:
            self._alive()
            return
        link.opening = "listen"
        try:
            link.settle(.2)
            if link.open_boot_banner is None:
                try:
                    uptime(link, until=end)
                    return
                except Failed:
                    if link.open_boot_banner is None:
                        link.opening = None
                        self._alive((2.0, 5.0))
                        return
            boot = link.open_boot_banner
            while boot["ready_at"] is None and link.clock.now() < end:
                link.pump(end)
            if boot["ready_at"] is None or link.clock.now() >= end:
                raise Gone("open_boot_banner：未在限时内就绪")
        finally:
            link.opening = None
        # Discard any probe crossing the reset. Require a fresh reply.
        link.base = (0, boot["ready_at"])
        uptime(link, until=end)
        boot["recovered_at"] = link.clock.now()
        if link.record:
            link.record("%.3f open_boot_banner recovered" % boot["recovered_at"])

    def _alive(self, waits=(0.2, 2.0, 5.0)) -> None:
        """Exhaust the remaining probes before declaring the board silent."""
        link, last = self.bench.link, None
        link.deadline = None
        for wait in waits:
            link.settle(wait)
            try:
                uptime(link)
                return
            except Failed as error:
                last = error
        raise Gone("板子不应答：%s" % last)

    def _put(self, case: Case, status: str, detail="", seconds=0.0, data=None) -> None:
        self.results.append({"id": case.id, "title": case.title, "sources": list(case.sources), "status": status,
                             "passes": case.passes, "detail": redact(str(detail)), "seconds": round(seconds, 1),
                             "manual": case.manual, "data": data or {}})
        self.log("%-8s %-10s %s%s" % (status, case.id, case.title, "：" + redact(str(detail)) if detail else ""))
        if self.save:
            self.save(self.results)

    def run(self) -> dict:
        link, start, gone = self.bench.link, self.bench.link.clock.now(), None
        try:
            self._handshake()
            busy = open_sessions(link) if self.grants & ACTING else {}
            if busy:
                gone = "开始时板子正忙：%s，不是这个脚本开的，不去关它" % "、".join(busy.values())
        except (Gone, Failed) as error:
            gone = str(error)
        for case in self.cases:
            if case.boards and self.bench.board not in case.boards:
                continue
            missing = [x for x in case.needs if x not in self.grants]
            spent = link.clock.now() - start
            if gone:
                self._put(case, "not_run", gone)
            elif missing:
                self._put(case, "skip", "缺许可：" + "、".join(missing))
            elif spent + min(case.seconds, 30) > self.budget:
                self._put(case, "not_run", "总时间用完")
            else:
                gone = self._one(case)
        if gone is None:
            gone = self._last_look()
        counts = {k: sum(r["status"] == k for r in self.results) for k in ("pass", "fail", "manual", "skip", "not_run")}
        return {"open_boot_banner": link.open_boot_banner, "lost_evidence": link.lost_evidence,
                "board": self.bench.board, "stopped": gone, "counts": counts, "results": self.results,
                "seconds": round(link.clock.now() - start, 1)}

    def _last_look(self) -> str | None:
        """A crash can come seconds after the last case passed."""
        case = Case("END", "最后再听三秒", lambda b: None, "没崩，没重启，仍应答，空闲")
        t = self.bench.link.clock.now()
        try:
            self.bench.link.settle(3)
            self._alive()
            go_idle(self.bench.link)
        except (Failed, Gone) as error:
            self._put(case, "fail", str(error), self.bench.link.clock.now() - t)
            return str(error)
        self._put(case, "pass", "", self.bench.link.clock.now() - t)
        return None

    def _one(self, case: Case) -> str | None:
        link, t = self.bench.link, self.bench.link.clock.now()
        link.deadline, status, detail, data, gone = t + case.seconds, "pass", "", None, None
        first_poll = len(link.polls)
        try:
            data = case.run(self.bench)
            if case.manual:
                status = "manual"
        except (Gone, CloseFailed) as error:
            status, detail, gone = "fail", str(error), str(error)
        except (Failed, Refused) as error:
            status, detail = "fail", str(error)
        except Exception as error:  # a bug in the case must not leave the board open
            status, detail = "fail", "脚本自己出错：%s %s" % (type(error).__name__, str(error)[:160])
        link.deadline = None
        if gone is None:
            try:
                if case.cleanup:
                    case.cleanup(self.bench)
                link.resets_expected = 0
                self._alive()
                go_idle(link)
            except (Gone, Refused, CloseFailed) as error:
                gone = str(error)
                status, detail = "fail", (detail + "；" if detail else "") + gone
            except Failed as error:
                status, detail = "fail", (detail + "；" if detail else "") + "收尾没做成：" + str(error)
        if len(link.polls) > first_poll:
            data = dict(data or {})
            data["polls"] = [dict(p, first_reply=redact(p["first_reply"] or "")) for p in link.polls[first_poll:]]
        self._put(case, status, detail, link.clock.now() - t, data)
        return gone


def table(report: dict) -> str:
    words = {"pass": "过", "fail": "不过", "manual": "等人看", "skip": "没许可", "not_run": "没跑到"}
    rows = ["| 项 | 结果 | 怎么算过 | 说明 | 来自 |", "|---|---|---|---|---|"]
    for r in report["results"]:
        note = r["detail"] or r["manual"] or ""
        rows.append("| %s %s | %s | %s | %s | %s |" % (r["id"], r["title"], words[r["status"]], r["passes"],
                                                       note.replace("|", "／"), " ".join(r["sources"])))
    c = report["counts"]
    head = "过 %(pass)d，不过 %(fail)d，等人看 %(manual)d，没许可 %(skip)d，没跑到 %(not_run)d。" % c
    if boot := report.get("open_boot_banner"):
        def timestamp(value):
            return "%.3f" % value if value is not None else "None"

        head += " open_boot_banner %.3f %s，ready_at=%s，recovered_at=%s。" % (
            boot["at"], boot["line"], timestamp(boot["ready_at"]), timestamp(boot["recovered_at"]))
    if report["stopped"]:
        head += "中途停了：" + redact(report["stopped"]) + "。"
    return head + "\n\n" + "\n".join(rows) + "\n"


def write_json(path: str, value) -> None:
    with open(path + ".new", "w", encoding="utf-8") as f:
        json.dump(value, f, ensure_ascii=False, indent=1)
    os.replace(path + ".new", path)


def open_serial(device: str, baud: int = 115200):
    """Opens without touching the control lines: on these boards they reset the chip."""
    import serial
    port = serial.Serial(port=None, baudrate=baud, timeout=0.05, write_timeout=5)
    port.port, port.dtr, port.rts = device, False, False
    port.open()
    return port


def main(argv=None, open_port=open_serial, clock=Clock) -> int:
    import argparse
    import board_cases
    known = {c.id: c for c in board_cases.COMMON + board_cases.SESSIONS}
    p = argparse.ArgumentParser(description="Runs acceptance cases on one board that already runs an official 3.0 image.")
    p.add_argument("--port", help="serial device; without it the cases are only listed")
    p.add_argument("--board", default="board", help="name for the report")
    p.add_argument("--grant", action="append", default=[], choices=("restart", "cloud", "mic", "camera", "call"),
                   help="allow what these cases do; nothing but read-only commands is sent without it")
    p.add_argument("--case", action="append", choices=sorted(known), help="only these cases")
    p.add_argument("--elf", help="ELF SHA-256 (or its start) the board must report")
    p.add_argument("--size", help="first frame size, WIDTHxHEIGHT")
    p.add_argument("--largest-floor", type=int, default=0, help="lowest accepted largest free internal block, bytes")
    p.add_argument("--budget", type=float, default=1800, help="seconds for the whole run")
    p.add_argument("--out", help="directory for report.json, report.md and the redacted console.log")
    a = p.parse_args(argv)
    cases = [known[x] for x in a.case] if a.case else list(known.values())
    if not a.port:
        for c in cases:
            print("%s  %s  需要：%s  算过：%s" % (c.id, c.title, "、".join(c.needs) or "只读", c.passes))
        return 0
    facts = {"elf": a.elf, "largest_floor": a.largest_floor}
    if a.size:
        facts["size"] = tuple(int(x) for x in a.size.split("x"))
    log = None
    if a.out:
        os.makedirs(a.out, exist_ok=False)
        log = open(os.path.join(a.out, "console.log"), "w", encoding="utf-8")
    port = Port(lambda: open_port(a.port), clock)
    try:
        link = Link(port, clock, (lambda x: log.write(x + "\n")) if log else None)
        port.link = link
        save = (lambda r: write_json(os.path.join(a.out, "progress.json"), r)) if a.out else None
        report = Runner(Bench(link, a.board, facts), cases, a.grant, a.budget, save=save).run()
    finally:
        port.close()
        if log:
            log.close()
    if a.out:
        write_json(os.path.join(a.out, "report.json"), report)
        with open(os.path.join(a.out, "report.md"), "w", encoding="utf-8") as f:
            f.write(table(report))
    print(table(report).split("\n", 1)[0])
    return 1 if report["stopped"] or report["counts"]["fail"] or report["counts"]["not_run"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
