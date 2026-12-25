# SPDX-License-Identifier: MIT
"""Stand-ins for a board, for host tests of board_check. No real port is opened.

VirtualClock  time moves only when the runner waits, so minutes take milliseconds
FakeBoard     answers the AT vocabulary in the firmware's own formats and can be
              broken on purpose through `faults`
ReplayPort    plays a recorded session back: each command gets the reply that
              was recorded for it, unsolicited lines come at their place
"""
from __future__ import annotations

import re


class VirtualClock:
    def __init__(self):
        self.t = 0.0

    def now(self) -> float:
        return self.t

    def sleep(self, seconds: float) -> None:
        self.t += seconds


class FakeBoard:
    """One official 3.0 image. Formats: common/at/src/at_local.c, at_framework.c,
    net/src/serial.c, app/desk_console/src/live_commands.c, core/cloud, core/desk."""

    BOOT = (
        (0.00, "ESP-ROM:esp32s3-20210327"),
        (0.01, "rst:0x15 (USB_UART_CHIP_RESET),boot:0x8 (SPI_FAST_FLASH_BOOT)"),
        (0.85, "I (852) main_task: Calling app_main()"),
        (0.95, "I (951) identity: device credentials: {cred}"),
        (1.27, "I (1272) live_ui: first frame painted ({w}x{h} strip_rows=20 swap=1)"),
        (1.30, "I (1301) live_console: interactive console started (active=1)"),
        (1.31, "+READY: at=1 source=console locked=0"),
        (1.60, "I (1600) net: connecting (attempt 1)"),
        (3.40, "I (3400) net: connected: IPv4 address obtained, gen=1"),
        (4.10, "I (4100) live_start: cloud online stage=clock_sync ok"),
        (4.40, "I (4400) live_start: cloud online stage=identity ok"),
        (5.20, "I (5200) live_start: cloud online stage=login ok"),
        (6.10, "I (6100) live_start: cloud online stage=online_start ok gen=1"),
        (6.20, "I (6200) live_biz: cloud online=1 gen=1"),
        (6.40, "I (6400) live_start: cloud online stage=profile ok"),
        (6.50, "I (6500) live_start: cloud online stage=contacts ok gen=2 devices=2 wechat=1 count=3 skipped=0 dropped=0"),
    )
    ELF = "ab" * 32

    def __init__(self, clock, board="szpi-esp32s3-v3", size=(320, 240), chip="esp32s3", cores=2, external=1,
                 internal=92471, largest=51200, version="3.0.0-dev", booted=False, faults=None):
        self.clock, self.faults, self.sent = clock, dict(faults or {}), []
        self.board, self.size, self.chip, self.cores, self.external = board, size, chip, cores, external
        self.internal, self.largest, self.version = internal, largest, version
        self.boots, self.queue, self.input = 0, [], b""
        self.boot(quiet=booted)
        if booted:
            self.t0 = clock.now() - 60

    # -- power ---------------------------------------------------------------
    def boot(self, quiet=False):
        self.boots += 1
        self.t0 = self.clock.now()
        self.queue = []
        self.ai = self.room = self.view = "idle"
        self.call = "idle"
        self.gen, self.up, self.down, self.rounds, self.since = 0, 0, 0, 0, 0.0
        self.leaked = 0
        if quiet:
            return
        f = self.faults
        for after, text in self.BOOT:
            if "first frame" in text and f.get("no_frame"):
                continue
            if "contacts ok" in text and f.get("no_contacts"):
                text = "W (6500) live_start: cloud online stage=contacts failed: err=-1 attempt=1 retry_ms=2000"
            if "stage=login ok" in text and f.get("no_login"):
                text = "W (5200) live_start: cloud online stage=login failed: err=-1"
            if after > 5.2 and f.get("no_login") or after > 3.0 and f.get("no_net"):
                continue
            if "+READY" in text and f.get("no_ready"):
                continue
            self.say(text.format(cred="unbound" if f.get("unbound") else "valid", w=self.size[0], h=self.size[1]),
                     after)
        if f.get("boot_crash"):
            self.say("Guru Meditation Error: Core  0 panic'ed (LoadProhibited). Exception was unhandled.", 2.0)

    def say(self, text, after=0.0):
        self.queue.append((self.clock.now() + after, text.encode() + b"\r\n"))

    def crash(self):
        self.say("Guru Meditation Error: Core  1 panic'ed (LoadProhibited). Exception was unhandled.")
        self.say("Backtrace: 0x4200beef:0x3fcebeef")
        greet = self.queue
        self.boot()
        self.queue = greet + self.queue

    # -- port ----------------------------------------------------------------
    def read(self, n):
        self.clock.t += 0.02
        now = self.clock.now()
        if self.faults.get("unplug_at") and now >= self.faults["unplug_at"]:
            raise OSError("gone")
        if self.faults.get("glitch_at") and now >= self.faults["glitch_at"]:    # gone once, then back
            del self.faults["glitch_at"]
            raise OSError("gone")
        due = [x for x in self.queue if x[0] <= now]
        self.queue = [x for x in self.queue if x[0] > now]
        return b"".join(x[1] for x in sorted(due, key=lambda x: x[0]))

    def write(self, data):
        self.input += data
        while b"\n" in self.input:
            line, self.input = self.input.split(b"\n", 1)
            command = line.decode().strip()
            if command:
                self.sent.append(command)
                self.run(command)

    # -- console -------------------------------------------------------------
    def uptime(self):
        return int((self.clock.now() - self.t0) * 1000)

    def step(self):
        """Sessions move on with time."""
        now, f = self.clock.now(), self.faults
        for name in ("ai", "room", "view"):
            if getattr(self, name) == "connecting" and now - self.since > 1.5 and not f.get(name + "_stuck"):
                setattr(self, name, "active")
            if getattr(self, name) == "ending" and now - self.since > 0.5 and not f.get(name + "_wont_end"):
                setattr(self, name, "idle")
        if self.call == "dialing" and now - self.since > 2 and f.get("peer_answers", True):
            self.call = "talking"

    def busy(self):
        for name in ("ai", "room", "view"):
            if getattr(self, name) != "idle":
                return name
        return "call" if self.call != "idle" else "none"

    def run(self, command):
        f = self.faults
        if f.get("mute") or f.get("mute_after") and len(self.sent) > f["mute_after"]:
            return
        if f.get("crash_on") == command:
            f.pop("crash_on")
            return self.crash()
        if f.get("restart_on") == command:  # a restart with its usual log
            f.pop("restart_on")
            return self.boot()
        if f.get("reboot_on") == command:   # a restart that prints nothing
            f.pop("reboot_on")
            self.boot(quiet=True)
        self.step()
        rows, final = self.reply(command)
        if f.get("error_on") == command:
            rows, final = [], "ERROR: FAIL REQUEST"
        if f.get("noise"):                  # other tasks log between the lines of a reply
            rows = [x for r in rows for x in (r, "I (9999) net: noise")]
        for text in rows:
            self.say(text)
        self.say(final)

    def reply(self, command):
        w, f = command.split(), self.faults
        if w[0] == "AT" and len(w) == 1:
            return [], "OK"
        if command == "AT+VERSION":
            elf = "cd" * 32 if f.get("other_elf") else self.ELF
            return ["+VERSION: board=%s revision=- version=%s platform=esp-idf chip=%s cores=%d at=1"
                    % (self.board, self.version, self.chip, self.cores), "+BUILD: elf_sha256=" + elf], "OK"
        if command == "AT+STATE":
            # Live sessions hold leases, not activities: activity= never leaves "none".
            return ["+STATE: started=1 app=live_ui activity=none id=0 uptime_ms=%d" % self.uptime()], "OK"
        if command == "AT+MEM":
            self.leaked += f.get("leak", 0)
            free, big = self.internal - self.leaked, min(self.largest, f.get("largest", self.largest))
            rows = []
            for kind, total, now, block in (("internal", 376923, free, big), ("bulk", 8388608, 8220064, 8126464),
                                            ("dma", 368755, free - 7788, big)):
                rows.append("+MEM: kind=%s total=%d free=%d min_free=%d largest=%d min_largest=%d samples=9"
                            % (kind, total, now, min(now, 39828), block, block))
            # Shipping images never install the observer; a fault stands for one that does.
            hook = "installed=1 error=0" if "alloc_failures" in f else "installed=0 error=259"
            rows.append("+MEM-FAIL: %s failures=%d first_us=- size=- caps=- isr=- cache=- "
                        "function_hex=- task_hex=-" % (hook, f.get("alloc_failures", 0)))
            return rows + ["+MEM-INFO: external=%d" % self.external], "OK"
        if command == "AT+CONSOLE":
            return ["+CONSOLE: lines=%d ok=%d failed=0 overflows=%d bad_chars=0 gate=0 timeouts=%d late=0 "
                    "write_errors=0 owner_flushes=0 streams=0 notify_sent=0 notify_dropped=0"
                    % (len(self.sent), len(self.sent), f.get("overflows", 0), f.get("timeouts", 0))], "OK"
        if command == "AT+HELP":
            names = ["AT+HELP", "AT+VERSION", "AT+STATE", "AT+STATUS [<section>]", "AT+MEM", "AT+CONSOLE", "AT+NET",
                     "AT+LOG [<after>]", "AT+ROOM", "AT+CALL", "AT+BIND", "AT+AI", "AT+VIEW"]
            return ["+HELP: " + x for x in names if x.split()[0] != f.get("missing_command")], "OK"
        if command == "AT+NET":
            up = not f.get("no_net") and self.uptime() > 3400
            return ["+NET: state=%s kind=wifi connected=%d provisioning=0 held=0 gen=1 ssid_hex=6c6162 ip=%s "
                    "gateway=10.0.0.1 rssi=-50 channel=6 mac=02:00:00:00:00:01 error=0"
                    % ("up" if up else "waiting", up, "10.0.0.2" if up else "-")], "OK"
        if command == "AT+COMPANION":
            return ["+COMPANION: project=eh_cp_wifi_sta version=3.0.7 platform=esp32c6 protocol=- elf_sha256=" + "c6" * 32], "OK"
        if command.startswith("AT+STATUS"):
            return ["+STATE: started=1 app=live_ui activity=none id=0 uptime_ms=%d" % self.uptime()], "OK"
        if command == "AT+BIND":
            return ["+BIND: state=%s delivery=confirmed" % ("unbound" if f.get("unbound") else "bound")], "OK"
        for name in ("AI", "ROOM", "VIEW", "CALL"):
            if w[0] == "AT+" + name:
                return self.session(name.lower(), w[1:])
        return [], "ERROR: NOT_FOUND COMMAND"

    def session(self, name, args):
        f, final, verb = self.faults, "OK", args[0] if args else ""
        opened = {"ai": "START", "room": "START", "view": "OPEN"}.get(name)
        closed = {"ai": "STOP", "room": "LEAVE", "view": "CLOSE", "call": "HANGUP"}[name]
        # The row shows the snapshot taken before the action, as the firmware does.
        row, state = self.row(name), getattr(self, name)
        if verb == opened:
            if self.busy() != "none":
                final = "ERROR: BUSY RUNNING"
            elif f.get("no_service"):
                final = "ERROR: NOT_SUPPORTED NO_SERVICE"
            else:
                setattr(self, name, "connecting")
                self.gen, self.since, self.up, self.down = self.gen + 1, self.clock.now(), 0, 0
        elif verb in ("DIAL", "VIDEO") and name == "call":
            self.call, self.since = "dialing", self.clock.now()
        elif verb == closed or verb == "REJECT":
            if state == "idle":
                final = "ERROR: INVALID_STATE NOT_RUNNING"
            elif name == "call" and (verb == "REJECT") != (state == "ringing"):
                pass                        # accepted, then dropped by the business layer
            elif name == "call":
                self.call = "talking" if f.get("call_wont_end") else "idle"
            else:
                setattr(self, name, "ending")
                self.since = self.clock.now()
                if f.get("leak_session"):
                    self.internal -= f["leak_session"]
        elif verb in ("TALK", "LISTEN", "SUBMIT"):
            if state != "active":
                final = "ERROR: INVALID_STATE NOT_RUNNING"
            self.talking = verb == "TALK"
        elif verb:
            final = "ERROR: INVALID_ARG ARGUMENTS"
        return [row], final

    def row(self, name):
        state = getattr(self, name)
        if name == "room":
            if state == "active":
                self.up += 0 if self.faults.get("no_uplink") or not getattr(self, "talking", False) else 25
                self.down += 25
            return "+ROOM: state=%s code=%s up=%d down=%d signal=0" % (state, "123456" if state == "active" else "",
                                                                      self.up, self.down)
        if name == "call":
            return "+CALL: state=%s ringing=%d busy_rejects=0" % (state, state == "ringing")
        if name == "ai":
            return "+AI: state=%s rounds=%d last_failures=0" % (state, self.rounds)
        return "+VIEW: state=%s video=%d" % (state, state == "active" and not self.faults.get("no_video"))


class ReplayPort:
    """A recorded session: "> AT+..." lines are commands, the rest is what the
    board said. Replies come back per command in recorded order; a command that
    was never recorded gets no answer, so a script cannot pass on invented data."""

    def __init__(self, clock, text):
        self.clock, self.queue, self.input, self.sent = clock, b"", b"", []
        self.replies: dict[str, list[list[str]]] = {}
        self.greeting, command, block, last = [], None, [], None
        for raw in text.splitlines():
            line = re.sub(r"^\d+\.\d{3} ", "", raw).strip()
            if line.startswith("> "):
                command, block = line[2:].strip(), []
            elif command is None:
                self.greeting.append(line)
            elif line:
                block.append(line)
                if re.match(r"OK$|ERROR: ", line):
                    self.replies.setdefault(command, []).append(block)
                    command, block, last = "", [], block
            if command == "" and block:     # unsolicited lines after a reply travel with it
                last.extend(block)
                block = []
        self.queue = "".join(x + "\r\n" for x in self.greeting if x).encode()

    def read(self, n):
        self.clock.t += 0.02
        data, self.queue = self.queue[:n], self.queue[n:]
        return data

    def write(self, data):
        self.input += data
        while b"\n" in self.input:
            line, self.input = self.input.split(b"\n", 1)
            command = line.decode().strip()
            self.sent.append(command)
            left = self.replies.get(command)
            if left:                        # the last recorded reply repeats
                block = left.pop(0) if len(left) > 1 else left[0]
                self.queue += "".join(x + "\r\n" for x in block).encode()
