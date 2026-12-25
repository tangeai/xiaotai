# SPDX-License-Identifier: MIT
"""Host tests: a good board passes, every deliberately broken one is caught, and
nothing is sent that was not permitted. Time is virtual; no real port is opened."""
import contextlib
import io
import os
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "diagnostics")]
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
