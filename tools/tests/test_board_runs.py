# SPDX-License-Identifier: MIT
import json
import sys
import tempfile
import unittest
from unittest.mock import patch, Mock
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'diagnostics'))
import board_runs as runs


class Runs(unittest.TestCase):
    def test_streak(self):
        for stop in ('failed', 'interrupted'):
            scores = runs.score(['passed'] * 48 + [stop, 'passed'])
            self.assertEqual((scores['attempts'], scores['success'], scores['best'], scores['tail']),
                             (50, 49, 48, 1))

    def exercise(self, name, fault=None, count=1):
        with tempfile.TemporaryDirectory() as root:
            out = Path(root) / 'run'
            args = ['--simulate', '--case', name, '--out', str(out), '--count', str(count)]
            if fault:
                args += ['--fault', fault]
            rc = runs.main(args)
            summary = (out / 'report.json').read_text()
            report = json.loads(summary)
            evidence = (out / '001.jsonl').read_text()
            for secret in ('TIR', 'ssid', '10.0.0.', 'code=123456', 'JOIN 123456', '"123456"', 'private', str(out)):
                self.assertNotIn(secret, evidence)
                self.assertNotIn(secret, summary)
            self.assertEqual(rc, int(report['tail'] < count))
            return report, evidence

    def test_default_and_wrong_identity_do_not_act(self):
        from run_console import Failure
        with tempfile.TemporaryDirectory() as root, patch('board_runs.serial_port') as port:
            with patch('builtins.print'):
                self.assertEqual(runs.main([]), 0)
                example = Path(runs.__file__).with_name('board_runs.example.json')
                self.assertEqual(runs.main(['--live', str(example), '--case', 's3.ai',
                                            '--out', str(Path(root)/'out')]), 2)
            port.assert_not_called()
        from run_replay import Replay, VirtualClock
        clock = VirtualClock()
        raw = Replay(clock, 'p4', None)
        board = runs.Board('s3', {'elf': raw.ELF}, raw, clock, Mock())
        with self.assertRaises(Failure):
            board.verify()
        self.assertEqual(raw.sent, ['AT+VERSION'])

    def test_interrupt_closes_owned_session(self):
        def interrupt(name, boards, client):
            board = boards['s3']
            board.owned.add('AI')
            board.do('AI START')
            raise KeyboardInterrupt
        with patch.object(runs, 'execute', interrupt):
            report, evidence = self.exercise('s3.ai', count=2)
            self.assertEqual(report['interrupted'], 1)
            self.assertIn('script_cleanup', evidence)
            self.assertEqual(report['rounds'][0]['cleanup'], 'verified')

    def test_no_repeat_write_on_reset(self):
        from run_console import ConsolePort
        raw = Mock()
        raw.write.side_effect = OSError
        port = ConsolePort(lambda: raw)
        port.link = Mock(resets_expected=1)
        with self.assertRaises(OSError):
            port.write(b'AT+RESTART')
        raw.write.assert_called_once()

    def test_attach_is_separate_from_reset_under_test(self):
        from run_replay import Replay, VirtualClock
        clock = VirtualClock()
        raw = Replay(clock, 's3', None)
        raw.boot()
        board = runs.Board('s3', {'elf': raw.ELF, 'attach_boot': True}, raw, clock, Mock())
        board.attach()
        board.verify()
        raw.boot()
        with self.assertRaises(runs.bc.Gone):
            board.settle(1)

    def test_client_toggles_only_when_needed(self):
        from run_clients import Viewer
        client = Viewer()
        client.controls = Mock(side_effect=[{'listening': v} for v in (False, True, True, True)])
        client.toggle = Mock()
        client.select(True)
        client.select(True)
        client.toggle.assert_called_once()

    def test_player_identity_begins_in_player(self):
        from run_clients import Web
        client = Web.__new__(Web)
        client.card = Mock(return_value=True)
        client.controls = Mock(return_value=dict(listening=True, stamp=100))
        client.js = Mock(return_value=dict(dynamic=True))
        client.open()
        self.assertTrue(client.sample()['same_page'])
        client.controls.return_value['stamp'] += 1
        self.assertFalse(client.sample()['same_page'])

    def test_idle300_has_no_interleaved_commands(self):
        _, evidence = self.exercise('p4.idle300')
        events = [json.loads(line) for line in evidence.splitlines()]
        i = next(i for i, item in enumerate(events) if item['event'] == 'quiet')
        self.assertGreaterEqual(events[i]['elapsed'] - events[i-1]['elapsed'], 300)
        self.assertEqual(events[i+1]['action'], 'AT+AI START')

    def test_missing_motion_cannot_hide_reconnect_or_exit(self):
        from run_replay import Client
        with patch.object(Client, 'sample', side_effect=[
                dict(same_page=True, dynamic=False, listening=True, changes=1),
                dict(same_page=True, dynamic=True, listening=False, changes=4, playback='clock_advanced')]):
            report, evidence = self.exercise('s3.app.reconnect')
        row = report['rounds'][0]
        self.assertEqual(row['result'], 'failed')
        self.assertEqual(row['checks_failed'], ['initial_media', 'selection'])
        self.assertEqual(row['render'], 'insufficient_change')
        self.assertEqual(row['playback'], 'unknown')
        self.assertEqual(row['first_anomaly']['event'], 'initial_media')
        self.assertFalse(row['before']['dynamic'])
        self.assertEqual(row['after']['playback'], 'clock_advanced')
        self.assertIn('client_list', evidence)
        self.assertNotIn('script_client_exit', evidence)

    def board(self):
        from run_replay import Replay, VirtualClock
        raw = Replay(VirtualClock(), 's3', None)
        return runs.Board('s3', dict(elf=raw.ELF), raw, raw.clock, Mock())

    def test_web_requires_loopback_endpoint(self):
        from run_clients import Web, Failure
        cfg = dict(origin='https://example.invalid', page='0'*36, endpoint='http://example.invalid:9222')
        with self.assertRaisesRegex(Failure, 'local_only'):
            Web(cfg, 'test', Mock())

    def test_missing_controls_are_explicit(self):
        from run_clients import App, Failure
        app = App.__new__(App)
        app.listed = Mock(return_value=True)
        app.get = Mock(side_effect=lambda key: Mock() if key == 'player' else None)
        for method, code in ((app.open, 'missing_open'), (app.toggle, 'no_controls'), (app.back, 'missing_back')):
            with self.subTest(code=code), self.assertRaisesRegex(Failure, code):
                method()

    def test_write_uses_remaining_budget_once_even_on_error(self):
        from run_console import ConsolePort
        from run_replay import VirtualClock
        clock, raw = VirtualClock(), Mock(write_timeout=5)
        observed = []
        def write(data):
            observed.append(raw.write_timeout)
            raise OSError()
        raw.write.side_effect = write
        port = ConsolePort(lambda: raw, clock)
        port.link = Mock(resets_expected=1)
        with self.assertRaises(OSError):
            port.write(b'AT', .25)
        self.assertEqual(observed, [.25])
        self.assertEqual(raw.write_timeout, 5)
        with self.assertRaises(OSError):
            port.write(b'AT', clock.now())
        raw.write.assert_called_once()

    def test_command_deadline_reaches_write(self):
        from run_console import ConsolePort
        from run_replay import VirtualClock
        clock, raw = VirtualClock(), Mock(write_timeout=5)
        observed = []
        def write(data):
            observed.append(raw.write_timeout)
            raise OSError()
        raw.write.side_effect = write
        board = runs.Board('s3', dict(elf=''), ConsolePort(lambda: raw, clock), clock, Mock())
        board.deadline = .125
        with self.assertRaises(runs.bc.Gone):
            board.ask('AT+STATE', seconds=1)
        self.assertEqual(observed, [.125])
        self.assertEqual(raw.write_timeout, 5)

    def test_close_rejection_is_terminal_even_when_ok_is_optional(self):
        for cmd in ('AI STOP', 'VIEW CLOSE', 'ROOM LISTEN', 'ROOM LEAVE', 'CALL HANGUP', 'CALL REJECT'):
            with self.subTest(cmd=cmd):
                board = self.board()
                board.port.run = lambda _: board.port.say('ERROR: FAIL')
                with self.assertRaises(runs.bc.CloseFailed):
                    board.ask('AT+' + cmd, ok=None)

    def test_stop_never_reissued(self):
        from run_replay import Replay
        original = Replay.run
        for fault in ('busy', 'timeout', 'interrupt', 'accepted'):
            def stop(raw, cmd):
                if cmd != 'AT+AI STOP':
                    return original(raw, cmd)
                if fault == 'busy':
                    raw.say('ERROR: BUSY')
                if fault == 'interrupt':
                    raise KeyboardInterrupt
                if fault == 'accepted':
                    raw.say('OK')  # idle never follows
            with self.subTest(fault=fault), patch.object(Replay, 'run', stop):
                report, evidence = self.exercise('s3.ai', count=2)
                row = report['rounds'][0]
                self.assertEqual(report['attempts'], 1)
                self.assertEqual(evidence.count('"event": "send", "action": "AT+AI STOP"'), 1)
                self.assertEqual(row['cleanup'], 'unverified')
                if fault in ('busy', 'timeout'):
                    self.assertEqual(row['error'], 'CloseFailed')

    def test_close_failure_halts_even_after_natural_idle(self):
        from run_replay import Replay
        original = Replay.run
        def busy(raw, cmd):
            if cmd == 'AT+AI STOP':
                raw.ai = 'idle'
                return raw.say('ERROR: BUSY')
            return original(raw, cmd)
        with patch.object(Replay, 'run', busy):
            report, _ = self.exercise('s3.ai', count=2)
        self.assertEqual(report['attempts'], 1)
        self.assertEqual(report['rounds'][0]['cleanup'], 'verified')
        self.assertEqual(report['rounds'][0]['error'], 'CloseFailed')

    def test_ending_only_waits_and_external_sessions_are_untouched(self):
        board = self.board()
        board.owned.add('AI')
        board.port.ai = 'ending'
        board.cleanup()
        self.assertNotIn('AT+AI STOP', board.port.sent)
        board.port.call = 'ringing'
        with self.assertRaisesRegex(runs.Failure, 'occupied'):
            board.cleanup()
        self.assertNotIn('AT+CALL REJECT', board.port.sent)

    def test_usb_fault_only_disables_failed_board(self):
        from run_replay import Replay
        for operation in ('read', 'write'):
            original = getattr(Replay, operation)
            failed = []
            def drop(raw, arg):
                if raw.key == 's3' and raw.call == 'talking':
                    failed.append(raw)
                    raise OSError()
                return original(raw, arg)
            with self.subTest(operation=operation), patch.object(Replay, operation, drop):
                report, evidence = self.exercise('s3.p4.video.answer', count=2)
                self.assertEqual(report['attempts'], 1)
                self.assertEqual(report['rounds'][0]['error'], 'usb')
                self.assertTrue(failed[0].link.fatal)
                self.assertFalse(failed[0].peer.link.fatal)
                self.assertEqual(failed[0].peer.call, 'idle')
                self.assertIn('AT+CALL HANGUP', failed[0].peer.sent)
                self.assertIn('"source": "p4", "event": "script_cleanup"', evidence)

    def test_external_session_during_identity_check_is_not_owned(self):
        from run_replay import Replay
        original = Replay.run
        for case, session, state in [('s3.web.view', 'view', 'active'),
                                     ('s3.p4.video.answer', 'call', 'ringing')]:
            def occupy(raw, cmd):
                original(raw, cmd)
                if cmd.startswith('AT+CALL FIND'):
                    setattr(raw, session, state)
            with self.subTest(case=case), patch.object(Replay, 'run', occupy):
                report, evidence = self.exercise(case)
                self.assertEqual(report['rounds'][0]['error'], 'occupied')
                self.assertNotIn('script_cleanup', evidence)
                self.assertNotIn('client_open', evidence)
                self.assertNotIn('AT+CALL VIDEO', evidence)

    def test_callee_owned_even_when_dial_interrupted(self):
        from run_replay import Replay
        original = Replay.run
        def ring(raw, cmd):
            if cmd.startswith('AT+CALL DIAL '):
                raw.peer.call = 'ringing'
                raise KeyboardInterrupt
            return original(raw, cmd)
        with patch.object(Replay, 'run', ring):
            report, evidence = self.exercise('s3.p4.dial.answer')
        self.assertIn('AT+CALL REJECT', evidence)
        self.assertEqual(report['rounds'][0]['cleanup'], 'verified')

    def test_view_start_interrupted_before_client_receipt(self):
        from run_replay import Client
        def opening(client):
            client.board.view = 'active'
            raise KeyboardInterrupt
        with patch.object(Client, 'open', opening):
            report, evidence = self.exercise('s3.web.view')
        self.assertIn('AT+VIEW CLOSE', evidence)
        self.assertEqual(report['rounds'][0]['cleanup'], 'verified')

    def test_network_cleanup_after_rejected_or_interrupted_retry(self):
        from run_replay import Replay
        original = Replay.run
        for fault in ('interrupt', 'busy'):
            def retry(raw, cmd):
                if cmd == 'AT+NET RETRY' and raw.sent.count(cmd) == 1:
                    if fault == 'interrupt':
                        raise KeyboardInterrupt
                    return raw.say('ERROR: BUSY')
                return original(raw, cmd)
            with self.subTest(fault=fault), patch.object(Replay, 'run', retry):
                report, evidence = self.exercise('s3.network')
                self.assertIn('script_network_recovery', evidence)
                self.assertEqual(report['rounds'][0]['cleanup'], 'verified')
                self.assertEqual(report['success'], 0)

    def test_media_evidence(self):
        report, _ = self.exercise('s3.web.reconnect')
        row = report['rounds'][0]
        self.assertEqual(row['playback'], 'unknown')
        self.assertEqual(row['render'], 'dynamic')
        report, _ = self.exercise('p4.s3.dial.answer')
        self.assertEqual(report['rounds'][0]['negotiated'], 'unknown')

    def test_matrix(self):
        for name in runs.CASES:
            with self.subTest(name=name):
                report, evidence = self.exercise(name)
                self.assertEqual(report['tail'], 1, evidence[-500:])

    def test_incidents(self):
        for fault, name, flag in [
            ('1355', 'p4.web.view', 'tlsf_free'),
            ('1356', 'p4.app.view', 'timeout'),
            ('1357', 'p4.s3.video.answer', 'watchdog'),
            ('1358', 's3.web.reconnect', 'selection'),
            ('1359', 'p4.ai', '-17'),
            ('1360', 's3.app.view', 'list_timeout'),
            ('1361', 's3.soft', 'usb'),
            ('1362', 's3.p4.rejoin', 'BUSY'),
            ('1362', 's3.ai', 'BUSY'),
            ('reset', 's3.ai', 'reset'),
            ('busy', 's3.ai', 'BUSY'),
        ]:
            with self.subTest(fault=fault):
                report, evidence = self.exercise(name, fault, 2)
                self.assertIn(flag, evidence)
                self.assertEqual(report['first_bad'], 1)
                if fault in ('1355', '1357', '1361', 'reset'):
                    self.assertEqual(report['attempts'], 1)
                if fault == '1362':
                    self.assertEqual(report['tail'], 1)
                    self.assertIn('busy_count": 1', evidence)
                    self.assertIn('natural', evidence)


if __name__ == '__main__':
    unittest.main()
