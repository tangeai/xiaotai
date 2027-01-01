# SPDX-License-Identifier: MIT
"""Host tests: a good board passes, every deliberately broken one is caught, and
nothing is sent that was not permitted. Time is virtual; no real port is opened."""
import contextlib
import errno
import io
import json
from pathlib import Path
import os
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..", "diagnostics")]
import board_check as B
import board_cases as C
import fake_board as F

ALL = ("restart", "cloud", "mic", "camera", "call")


def run(cases=C.COMMON + C.SESSIONS, grants=ALL, facts=None, budget=3000, **faults):
    clock = F.VirtualClock()
    board = F.FakeBoard(clock, booted=True, faults=faults)
    link = B.Link(board, clock)
    bench = B.Bench(link, "szpi", {"elf": F.FakeBoard.ELF, "version": "3.0.0-dev", "size": (320, 240),
                                   "largest_floor": 40000, "restart": board.boot} | (facts or {}))
    report = B.Runner(bench, cases, grants, budget, log=lambda s: None).run()
    return board, link, report, {r["id"]: r for r in report["results"]}


def only(*ids):
    return [c for c in C.COMMON + C.SESSIONS if c.id in ids]


class Good(unittest.TestCase):
    def test_everything_passes_and_ends_idle(self):
        board, _, report, _ = run()
        self.assertEqual(report["counts"]["pass"], len(C.COMMON + C.SESSIONS) + 1, B.table(report))
        self.assertIsNone(report["stopped"])
        self.assertEqual(board.busy(), "none")

    def test_log_lines_between_reply_lines_do_not_matter(self):
        self.assertEqual(run(noise=1)[2]["counts"]["fail"], 0)


class Opening(unittest.TestCase):
    banners = ("rst:0x1 (POWERON),boot:0x8", "rst:0x15 (USB_UART_CHIP_RESET),boot:0x8")
    ready = "+READY: at=1 source=console locked=0"
    queries = ("VERSION", "BIND", "MEM", "CONSOLE", "HELP", "NET", "ROOM", "AI", "VIEW", "CALL")

    def setUp(self):
        self.clock = F.VirtualClock()
        self.board = F.FakeBoard(self.clock, booted=True)
        self.board.close = lambda: None

    def inspect(self, board, cases=None, grants=()):
        self.log = []
        port = B.Port(lambda: board, self.clock)
        port.link = B.Link(port, self.clock, self.log.append)
        bench = B.Bench(port.link, "test")
        if cases is None:
            def check(name):
                def query(b):
                    b.ask("AT+" + name)
                return B.Case(name, name, query, "OK")
            cases = [check(name) for name in self.queries]
        return B.Runner(bench, cases, grants, log=self.log.append).run()

    def test_open_then_ten_read_only_checks(self):
        for banner in self.banners:
            with self.subTest(banner=banner):
                board = F.FakeBoard(self.clock, booted=True)
                board.say(banner)
                board.say(self.ready, 1.3)
                report = self.inspect(board)
                self.assertIsNone(report["stopped"], report["counts"])
                self.assertEqual(report["counts"]["pass"], 11)  # ten queries and END
                self.assertEqual([x[3:] for x in board.sent if x != "AT+STATE"], list(self.queries))
                boot = report["open_boot_banner"]
                self.assertEqual(boot["line"], banner)
                self.assertLess(boot["at"], boot["ready_at"])
                self.assertLess(boot["ready_at"], boot["recovered_at"])
                self.assertIn("open_boot_banner", "\n".join(self.log))

    def test_default_cli_records_boot_without_granting_actions(self):
        self.board.boot()
        with tempfile.TemporaryDirectory() as root, contextlib.redirect_stdout(io.StringIO()):
            out = Path(root) / "run"
            code = B.main(["--port", "X", "--out", str(out)], lambda _: self.board, self.clock)
            report = json.loads((out / "report.json").read_text())
            self.assertEqual(code, 0)
            self.assertEqual(report["counts"], dict(skip=6, not_run=0, fail=0, manual=0, **{"pass": 5}))
            self.assertIn("open_boot_banner", (out / "console.log").read_text())
            self.assertIn("USB_UART_CHIP_RESET", (out / "report.md").read_text())
            self.assertRegex((out / "report.md").read_text(),
                             r"ready_at=\d+\.\d{3}，recovered_at=\d+\.\d{3}。")

    def test_stale_ok_during_listen_does_not_close_opening(self):
        self.board.say("OK")
        self.board.say(self.banners[1], .1)
        self.board.say(self.ready, .5)
        report = self.inspect(self.board)
        self.assertIsNone(report["stopped"])
        self.assertEqual(report["open_boot_banner"]["line"], self.banners[1])
        self.assertIsNotNone(report["open_boot_banner"]["recovered_at"])

    def test_no_reset_fast_path(self):
        report = self.inspect(self.board)
        self.assertIsNone(report["open_boot_banner"])
        self.assertTrue(self.log[0].endswith("> AT+STATE"))
        self.assertLessEqual(float(self.log[0].split()[0]), .25)

    def test_bad_open_stops_before_cases(self):
        for suffix, reason in ((self.banners[1], "重启"), ("panic: fault", "崩了"),
                               ("", "就绪"), (self.ready + "\n" + self.ready, "重启")):
            with self.subTest(suffix=suffix):
                board = F.ReplayPort(self.clock, self.banners[0] + "\n" + suffix + "\n")
                report = self.inspect(board)
                self.assertIn(reason, report["stopped"])
                self.assertEqual(report["counts"]["not_run"], 10)
                self.assertIsNone(report["open_boot_banner"]["recovered_at"])
                self.assertLessEqual(report["seconds"], 40.1)
                self.assertEqual(board.sent, [])

    def test_software_or_watchdog_reset_is_not_an_open_reset(self):
        for banner in ("rst:0x3 (SW_RESET)", "rst:0x8 (TG1WDT_SYS_RESET)"):
            with self.subTest(banner=banner):
                board = F.ReplayPort(self.clock, banner + "\n" + self.ready)
                report = self.inspect(board)
                self.assertIsNone(report["open_boot_banner"])
                self.assertTrue(report["stopped"])
                self.assertEqual(board.sent, [])

    def test_ready_without_state_is_not_recovery(self):
        board = F.ReplayPort(self.clock, self.banners[0] + "\n" + self.ready)
        report = self.inspect(board)
        self.assertTrue(report["stopped"])
        self.assertIsNone(report["open_boot_banner"]["recovered_at"])
        self.assertEqual(set(board.sent), {"AT+STATE"})

    def test_runtime_banner_even_after_ok_stops_immediately(self):
        for event in (*self.banners, self.ready, "panic: fault"):
            with self.subTest(event=event):
                board = F.ReplayPort(self.clock, "> AT+STATE\n+STATE: uptime_ms=5000\nOK\n"
                                     "> AT+VERSION\nOK\n" + event)
                report = self.inspect(board)
                self.assertEqual(board.sent, ["AT+STATE", "AT+VERSION"])
                self.assertEqual(report["results"][0]["status"], "fail")
                self.assertEqual(report["counts"]["not_run"], 9)
                self.assertIsNone(report["open_boot_banner"])

    def test_reset_crossing_first_probe_requires_new_state(self):
        board = F.ReplayPort(self.clock, "> AT+STATE\n" + self.banners[0] + "\n" + self.ready +
                             "\nOK\n> AT+STATE\n+STATE: uptime_ms=5000\nOK\n> AT+BIND\n+BIND: state=bound\nOK\n"
                             "> AT+STATE\n+STATE: uptime_ms=5300\nOK\n> AT+STATE\n+STATE: uptime_ms=8600\nOK")
        report = self.inspect(board, only("C03"))
        self.assertIsNone(report["stopped"])
        self.assertEqual(board.sent[:3], ["AT+STATE", "AT+STATE", "AT+BIND"])

    def test_reset_after_first_probe_in_same_read_is_fatal(self):
        board = F.ReplayPort(self.clock, "> AT+STATE\n+STATE: uptime_ms=5000\nOK\n" + self.banners[1])
        report = self.inspect(board)
        self.assertIn("重启", report["stopped"])
        self.assertIsNone(report["open_boot_banner"])

    def test_error_final_also_closes_first_probe(self):
        board = F.ReplayPort(self.clock, "> AT+STATE\nERROR: BUSY\n" + self.banners[1])
        report = self.inspect(board)
        self.assertIn("重启", report["stopped"])
        self.assertIsNone(report["open_boot_banner"])

    def test_transient_enxio_reopens_only_for_expected_reset(self):
        for expected in (0, 1):
            with self.subTest(expected=expected):
                closed = []
                old = F.FakeBoard(self.clock, booted=True)
                old.close = lambda: closed.append(old)

                def unplug(_):
                    raise OSError(errno.ENXIO, "Device not configured")

                old.read = unplug
                devices = iter((old, self.board))
                port = B.Port(lambda: next(devices), self.clock)
                link = port.link = B.Link(port, self.clock)
                link.resets_expected = expected
                if expected:
                    self.board.boot()
                    link.wait(B.READY.pattern, 3)
                    self.assertEqual(link.resets_expected, 0)
                    self.assertIs(port.raw, self.board)
                    self.assertIsNone(link.lost_evidence)
                    self.assertTrue(link.ask("AT+STATE").ok)
                else:
                    start = self.clock.now()
                    with self.assertRaisesRegex(B.Gone, "lost_evidence"):
                        link.pump()
                    self.assertEqual(self.clock.now(), start)
                    self.assertEqual(link.lost_evidence["errno"], errno.ENXIO)
                    self.assertIsNone(port.raw)
                self.assertEqual(closed, [old])

    def test_disconnect_during_case_stops_remaining_checks(self):
        def unplug(command):
            if command == "AT+BIND":
                raise OSError(errno.ENXIO, "Device not configured")
            F.FakeBoard.run(self.board, command)

        self.board.run = unplug
        report = self.inspect(self.board)
        self.assertEqual(report["results"][1]["status"], "fail")
        self.assertIn("lost_evidence", report["results"][1]["detail"])
        self.assertEqual(report["counts"]["not_run"], 8)
        self.assertEqual(self.board.sent[-1], "AT+BIND")

    def test_disconnect_loses_evidence(self):
        def drop(_):
            raise OSError(errno.ENXIO, "Device not configured")

        for operation in ("read", "write"):
            with self.subTest(operation=operation):
                board = F.FakeBoard(self.clock, booted=True)
                board.close = lambda: None
                setattr(board, operation, drop)
                report = self.inspect(board)
                self.assertIn("lost_evidence", report["stopped"])
                self.assertEqual(report["lost_evidence"]["errno"], errno.ENXIO)
                self.assertEqual(report["lost_evidence"]["operation"], operation)
                self.assertEqual(report["counts"]["not_run"], 10)

    def test_first_busy_after_action_survives_recovery(self):
        self.board.boot()
        respond = self.board.run

        def intercept(command):
            if self.board.sent[-2:] == ["AT+AI STOP", "AT+AI"]:
                self.board.say("ERROR: BUSY")
            else:
                respond(command)

        self.board.run = intercept
        report = self.inspect(self.board, only("S01"), ALL)
        self.assertIsNotNone(report["open_boot_banner"]["recovered_at"])
        case = report["results"][0]
        self.assertEqual(case["status"], "pass")
        audit = case["data"]["polls"][1]
        self.assertEqual((audit["first_reply"], audit["busy_count"]), ("ERROR: BUSY", 1))
        self.assertLess(case["data"]["rows"][0]["down_s"], 15)
        self.assertEqual(self.board.sent.count("AT+AI STOP"), 3)


class Broken(unittest.TestCase):
    """One fault at a time; the named case and no other status must report it."""
    CASES = (
        ("no first frame", {"no_frame": 1}, "C01", "fail", "没等到"),
        ("console never ready", {"no_ready": 1}, "C01", "fail", "没等到"),
        ("crash just after boot", {"boot_crash": 1}, "END", "fail", "崩了"),
        ("another image runs", {"other_elf": 1}, "C02", "fail", "不是写进去的"),
        ("binding lost", {"unbound": 1}, "C03", "fail", "unbound"),
        ("no network", {"no_net": 1}, "C04", "fail", "连上网"),
        ("login refused", {"no_login": 1}, "C04", "fail", "stage=login"),
        ("contacts not read", {"no_contacts": 1}, "C04", "fail", "stage=contacts"),
        ("steady leak", {"leak": 900}, "C05", "fail", "往下走"),
        ("failed allocation", {"alloc_failures": 2}, "C05", "fail", "分配失败"),
        ("fragmented memory", {"largest": 20000}, "C05", "fail", "最大块"),
        ("console overflow", {"overflows": 3}, "C06", "fail", "overflows"),
        ("command missing", {"missing_command": "AT+VIEW"}, "C06", "fail", "AT+VIEW"),
        ("AI never connects", {"ai_stuck": 1}, "S01", "fail", "接通：25 秒没到"),
        ("no cloud service", {"no_service": 1}, "S01", "fail", "NO_SERVICE"),
        ("view will not end", {"view_wont_end": 1}, "S02", "fail", "结束"),
        ("a session keeps memory", {"leak_session": 3000}, "S03", "fail", "少了"),
    )

    def test_each_fault_is_caught(self):
        for name, faults, case, status, words in self.CASES:
            with self.subTest(name):
                _, _, report, r = run(only(*{"C04": ("C01", "C04"), "END": ("C01",)}.get(case, (case,))), **faults)
                hit = r[case]
                self.assertEqual(hit["status"], status, B.table(report))
                self.assertIn(words, hit["detail"])

    def test_uncounted_allocation_failures_are_not_reported_as_zero(self):
        _, _, _, r = run(only("C05"))
        self.assertEqual((r["C05"]["status"], r["C05"]["data"]["failures"]), ("pass", "没计数"))
        _, _, _, r = run(only("C05"), alloc_failures=0)
        self.assertEqual((r["C05"]["status"], r["C05"]["data"]["failures"]), ("pass", 0))

    def test_crash_stops_the_run_and_is_named(self):
        _, _, report, r = run(crash_on="AT+CONSOLE")
        self.assertEqual(r["C06"]["status"], "fail")
        self.assertIn("崩了", report["stopped"])
        self.assertEqual({r[k]["status"] for k in ("C07", "S01", "S02", "S03")}, {"not_run"})

    def test_restart_in_the_log_is_named(self):
        self.assertIn("板子重启了", run(only("C06"), restart_on="AT+CONSOLE")[2]["stopped"])

    def test_silent_restart_is_caught_by_uptime(self):
        _, _, report, r = run(only("C02", "C06"), reboot_on="AT+CONSOLE")
        self.assertIn("悄悄重启", r["C06"]["detail"])
        self.assertIn("悄悄重启", report["stopped"])

    def test_silent_board_stops_the_run(self):
        _, _, report, r = run(mute_after=6)
        self.assertIn("不应答", report["stopped"])
        self.assertIn("not_run", [x["status"] for x in report["results"]])

    def test_unplugged(self):
        self.assertIn("串口断了", run(unplug_at=30)[2]["stopped"])

    def test_failed_session_is_closed_before_the_next_case(self):
        board, _, _, r = run(only("S01", "S02"), ai_stuck=1)
        self.assertEqual((r["S01"]["status"], r["S02"]["status"]), ("fail", "pass"))
        self.assertIn("AT+AI STOP", board.sent)
        self.assertEqual(board.busy(), "none")

    def test_a_ringing_call_is_rejected_not_hung_up(self):
        clock = F.VirtualClock()
        board = F.FakeBoard(clock, booted=True)
        link = B.Link(board, clock, grants=("call",))
        board.call = "ringing"
        B.go_idle(link)
        self.assertEqual(board.call, "idle")
        self.assertNotIn("AT+CALL HANGUP", board.sent)

    def test_not_closing_is_a_failure_of_its_own(self):
        self.assertIn("收尾没做成", run(only("S02"), view_wont_end=1)[3]["S02"]["detail"])


class Observation(unittest.TestCase):
    def scripted(self, *answers):
        clock = F.VirtualClock()
        board = F.FakeBoard(clock, booted=True)
        self.sent = board.sent
        self.times = []

        def respond(command):
            self.times.append(clock.now())
            for line in answers[min(len(self.times), len(answers)) - 1]:
                board.say(line)

        board.run = respond
        return B.Link(board, clock, grants=ALL)

    def test_busy_then_ending_then_idle(self):
        link = self.scripted(["ERROR: BUSY"], ["+ROOM: state=ending", "OK"], ["+ROOM: state=idle", "OK"])
        row = link.poll("AT+ROOM", "ROOM", lambda r: r["state"] == "idle", 15, "退出")
        self.assertEqual(row, {"state": "idle"})
        self.assertEqual(self.sent, ["AT+ROOM"] * 3)
        self.assertEqual([round(t, 3) for t in self.times], [0, .12, .24])
        audit = link.polls[0]
        self.assertEqual(audit["first_reply"], "ERROR: BUSY")
        self.assertAlmostEqual(audit["first_seconds"], .02)
        self.assertEqual(audit["busy_count"], 1)

    def test_busy_until_deadline(self):
        for deadline in (None, 2.4):
            with self.subTest(deadline=deadline):
                link = self.scripted(["ERROR: BUSY"])
                link.deadline = deadline
                with self.assertRaisesRegex(B.Failed, "结束.*BUSY"):
                    link.poll("AT+AI", "AI", lambda r: False, 15 if deadline else 2.4, "结束")
                self.assertAlmostEqual(link.clock.now(), 2.4)
                self.assertEqual([round(t, 3) for t in self.times[-3:]], [1.92, 2.04, 2.31])
                self.assertEqual(self.sent, ["AT+AI"] * 19)
                self.assertEqual(link.polls[0]["first_reply"], "ERROR: BUSY")
                self.assertEqual(link.polls[0]["busy_count"], 19)

    def test_silent_serial_is_bounded_and_timeouts_are_restored(self):
        clock = F.VirtualClock()
        board = F.FakeBoard(clock, booted=True, faults={"mute": True})
        board.timeout, board.write_timeout = .05, 5
        writes = []
        board.write = lambda data: writes.append(board.write_timeout)
        board.read = lambda n: clock.sleep(board.timeout) or b""
        link = B.Link(B.Port(lambda: board, clock), clock)
        with self.assertRaisesRegex(B.Failed, "没有应答"):
            link.poll("AT+ROOM", "ROOM", lambda r: True, .03, "退出")
        self.assertAlmostEqual(clock.now(), .03)
        self.assertEqual(writes, [.03])
        self.assertEqual((board.timeout, board.write_timeout), (.05, 5))

    def test_first_reply_stays_raw_only_in_memory(self):
        def observe(b):
            b.poll("AT+ROOM", "ROOM", lambda r: True, 1, "读取")

        case = B.Case("Q", "读取", observe, "-")
        clock = F.VirtualClock()
        board = F.FakeBoard(clock, booted=True)
        board.room = "active"
        link = B.Link(board, clock)
        report = B.Runner(B.Bench(link, "szpi"), [case], log=lambda s: None).run()
        self.assertIn("code=123456", link.polls[0]["first_reply"])
        self.assertNotIn("123456", str(report))
        self.assertIn("code=<hidden>", report["results"][0]["data"]["polls"][0]["first_reply"])

    def test_errors_are_final(self):
        for reason in ("BUSY PREVIOUS_COMMAND", "TIMEOUT HANDLER", "BUSY RUNNING", "FAIL REQUEST"):
            with self.subTest(reason):
                link = self.scripted(["ERROR: " + reason])
                with self.assertRaisesRegex(B.Failed, reason):
                    link.poll("AT+AI", "AI", lambda r: False, 15, "结束")
                self.assertEqual(self.sent, ["AT+AI"])

    def test_actions_are_never_retried(self):
        for command in ("AT+ROOM LEAVE", "AT+AI STOP"):
            with self.subTest(command):
                link = self.scripted(["ERROR: BUSY"])
                with self.assertRaisesRegex(B.Failed, "ERROR: BUSY"):
                    link.ask(command)
                self.assertEqual(self.sent, [command])

    def test_sent_stop_failure_stops_run_without_resending(self):
        for cleanup in (False, True):
            for response in ("ERROR: BUSY", None):
                with self.subTest(cleanup=cleanup, response=response):
                    clock = F.VirtualClock()
                    board = F.FakeBoard(clock, booted=True, faults={"ai_stuck": cleanup})
                    respond = board.run

                    def intercept(command):
                        if command != "AT+AI STOP":
                            respond(command)
                        elif response:
                            board.say(response)

                    board.run = intercept
                    bench = B.Bench(B.Link(board, clock), "szpi")
                    report = B.Runner(bench, only("S01", "S02"), ALL, log=lambda s: None).run()
                    self.assertEqual(board.sent.count("AT+AI STOP"), 1)
                    first, second = report["results"][:2]
                    self.assertEqual((first["status"], second["status"]), ("fail", "not_run"))
                    self.assertIn(response or "没有应答", report["stopped"])
                    self.assertIn(report["stopped"], first["detail"])
                    self.assertEqual("接通：25 秒没到" in first["detail"], cleanup)
                    self.assertNotIn("AT+VIEW OPEN", board.sent)

    def test_expired_before_stop_leaves_cleanup_and_next_case_enabled(self):
        def expire(b):
            b.ask("AT+AI START")
            b.link.clock.sleep(b.link.deadline - b.link.clock.now())
            b.ask("AT+AI STOP")

        case = B.Case("X", "关闭前到期", expire, "-", seconds=3)
        board, _, report, results = run([case, *only("S02")])
        self.assertEqual(results["X"]["status"], "fail")
        self.assertIn("已到截止时间", results["X"]["detail"])
        self.assertEqual(board.sent.count("AT+AI STOP"), 1)
        self.assertEqual(board.busy(), "none")
        self.assertIsNone(report["stopped"])
        self.assertEqual(results["S02"]["status"], "pass")

    def test_explicit_network_interval(self):
        link = self.scripted(["+NET: connected=0", "OK"], ["ERROR: BUSY"], ["+NET: connected=1", "OK"])
        link.poll("AT+NET", "NET", lambda r: r["connected"] == "1", 60, "联网", every=1.0)
        self.assertEqual([round(t, 3) for t in self.times], [0, 1.02, 2.04])

    def test_write_respects_shorter_command_timeout(self):
        clock = F.VirtualClock()
        board = F.FakeBoard(clock, booted=True)
        board.write_timeout = 5
        writes = []
        board.write = lambda data: writes.append(board.write_timeout)
        link = B.Link(B.Port(lambda: board, clock), clock)
        with self.assertRaisesRegex(B.Failed, "没有应答"):
            link.ask("AT+AI", seconds=.1, until=15)
        self.assertEqual(writes, [.1])
        self.assertEqual(board.write_timeout, 5)

    def test_timeout_detail_redacts_json_fields(self):
        link = self.scripted(["+ROOM: state=active code=123456", "OK"])
        with self.assertRaises(B.Failed) as caught:
            link.poll("AT+ROOM", "ROOM", lambda r: False, .05, "退出")
        self.assertNotIn("123456", str(caught.exception))
        self.assertIn('"code": "<hidden>"', str(caught.exception))
        self.assertNotIn("two words", B.redact('{"token": "two words, more"}'))

    def test_poll_refuses_actions_and_arguments(self):
        for command in ("AT+AI STOP", "AT+RESTART", "AT+MEM RTC"):
            with self.subTest(command):
                link = self.scripted(["+AI: state=ending", "OK"])
                with self.assertRaises(B.Refused):
                    link.poll(command, "AI", lambda r: False, .2, "结束")
                self.assertEqual(self.sent, [])

    def test_invalid_state_is_final(self):
        link = self.scripted(["+AI: state=failed", "OK"])
        with self.assertRaisesRegex(B.Failed, "failed"):
            link.poll("AT+AI", "AI", lambda r: False, .2, "结束")
        self.assertEqual(self.sent, ["AT+AI"])

    def test_case_report_keeps_first_reply_even_on_failure(self):
        for stuck in (False, True):
            with self.subTest(stuck=stuck):
                _, _, _, results = run(only("S01"), ai_stuck=stuck)
                first = results["S01"]["data"]["polls"][0]
                self.assertIn("+AI: state=connecting", first["first_reply"])
                self.assertTrue(first["first_reply"].endswith("OK"))
                self.assertEqual(first["busy_count"], 0)


class Permission(unittest.TestCase):
    def test_nothing_that_acts_is_sent_without_grants(self):
        board, _, report, _ = run(grants=())
        self.assertEqual(report["counts"]["skip"], 6)
        self.assertEqual(report["counts"]["fail"], 0)
        self.assertFalse([c for c in board.sent if " " in c], board.sent)

    def test_a_session_somebody_else_opened_is_left_alone(self):
        for grants, stopped in (((), False), (ALL, True)):
            with self.subTest(grants):
                clock = F.VirtualClock()
                board = F.FakeBoard(clock, booted=True)
                board.ai = "active"
                report = B.Runner(B.Bench(B.Link(board, clock), "x"), only("C02", "C03"), grants, log=lambda s: None).run()
                self.assertEqual(board.ai, "active")
                self.assertEqual(bool(report["stopped"]), stopped)
                self.assertFalse([c for c in board.sent if " " in c], board.sent)

    def test_unknown_and_ungranted_commands_never_reach_the_port(self):
        clock = F.VirtualClock()
        board = F.FakeBoard(clock, booted=True)
        link = B.Link(board, clock)
        for command in ("AT+NET FORGET", "AT+AI STOP", "AT+BIND CANCEL", "AT+BIND CONFIRM", "AT+SET a 1", "AT+INTENT x", "AT+AI START",
                        "AT+RESTART", "AT+RESTART FORCE", "AT+ROOM JOIN 1,2", "AT+STATE\r\nAT+AI START", "ai-start"):
            with self.subTest(command), self.assertRaises(B.Refused) as caught:
                link.ask(command)
            acts = command in ("AT+AI START", "AT+AI STOP", "AT+RESTART")
            self.assertIn("没有「" if acts else "不在清单", str(caught.exception))
        self.assertEqual(board.sent, [])

    def test_companion_identity_is_read_from_the_cache_and_nothing_else_reaches_it(self):
        clock = F.VirtualClock()
        board = F.FakeBoard(clock, booted=True)
        link = B.Link(board, clock, grants=ALL)
        self.assertEqual(link.ask("AT+COMPANION").row("COMPANION")["version"], "3.0.7")
        for word in ("LIVE", "RETRY", "SEND INFO", "ROLLBACK", "UPDATE a b", "live", ""):
            with self.subTest(word), self.assertRaises(B.Refused):
                link.ask("AT+COMPANION " + word)
        self.assertEqual(board.sent, ["AT+COMPANION"])

    def test_case_limit_and_total_budget_hold(self):
        clock = F.VirtualClock()
        link = B.Link(F.FakeBoard(clock, booted=True), clock)
        forever = B.Case("X", "等不到", lambda b: b.wait("never", 9999), "-", seconds=5)
        report = B.Runner(B.Bench(link, "x"), [forever] * 9, budget=30, log=lambda s: None).run()
        self.assertEqual(report["results"][0]["status"], "fail")
        self.assertLess(report["results"][0]["seconds"], 10)
        self.assertEqual(report["results"][-2]["detail"], "总时间用完")
        self.assertLess(clock.now(), 45)


class Records(unittest.TestCase):
    def test_secrets_never_reach_the_record_or_the_report(self):
        for raw in ("+NET: ssid_hex=6c6162 ip=10.1.2.3 mac=02:00:00:00:00:01", "TIRABCDEFGH1234", "AT+ROOM JOIN 123456,9876",
                    "+ROOM: state=active code=123456", "https://example.invalid/x?token=abc", "13800138000"):
            shown = B.redact(raw)
            for secret in ("6c6162", "10.1.2.3", "02:00", "TIRABCD", "123456", "9876", "example.invalid", "13800138000"):
                self.assertNotIn(secret, shown)

    def test_replay_answers_only_what_was_recorded(self):
        text = "+READY: at=1 source=console locked=0\n1.000 > AT+STATE\n+STATE: started=1 app=- activity=none id=0 uptime_ms=5\nOK\n"
        clock = F.VirtualClock()
        link = B.Link(F.ReplayPort(clock, text), clock)
        link.resets_expected = 1
        self.assertEqual(link.ask("AT+STATE").row("STATE")["uptime_ms"], "5")

        text = "> AT\nOK\n> AT+BIND\nOK\n> AT\nOK\nI (9) net: late line\n"
        port = F.ReplayPort(clock, text)
        self.assertEqual(port.replies["AT"][1], ["OK", "I (9) net: late line"])
        self.assertEqual(port.replies["AT+BIND"], [["OK"]])

        with self.assertRaises(B.Failed):
            link.ask("AT+MEM", 1)


class CommandLine(unittest.TestCase):
    def go(self, *argv, **faults):
        clock, opened = F.VirtualClock(), []
        board = F.FakeBoard(clock, booted=True, faults=faults)
        board.close = lambda: None
        with contextlib.redirect_stdout(io.StringIO()) as out:
            code = B.main(list(argv), lambda device: opened.append(device) or board, clock)
        return code, out.getvalue(), opened, board

    def test_without_a_port_it_only_lists(self):
        code, text, opened, _ = self.go()
        self.assertEqual((code, opened), (0, []))
        self.assertIn("C04", text)

    def test_exit_code_and_files(self):
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "run")
            self.assertEqual(self.go("--port", "X", "--out", out, "--elf", "abab")[0], 0)
            self.assertEqual(sorted(os.listdir(out)), ["console.log", "progress.json", "report.json", "report.md"])
            with open(os.path.join(out, "console.log"), encoding="utf-8") as f:
                self.assertNotIn("10.0.0.2", f.read())
        self.assertEqual(self.go("--port", "X", "--elf", "cdcd")[0], 1)
        self.assertEqual(self.go("--port", "X", unplug_at=20)[0], 1)


if __name__ == "__main__":
    unittest.main()
