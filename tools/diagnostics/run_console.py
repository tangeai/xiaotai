# SPDX-License-Identifier: MIT
"""Serial side of board_runs. Never persist arbitrary console strings."""
import re
import subprocess

import board_check as bc
import board_cases as cases

MODELS = {'s3': 'lckfb-szpi-esp32s3', 'p4': 'waveshare-esp32p4-touch-lcd-43c-v10'}
USB = {'s3': (0x303A, 0x1001), 'p4': (0x1a86, 0x55d3)}
SIZE = {'s3': (320, 240), 'p4': (800, 480)}
STATES = 'idle active connecting ending ringing dialing answering talking bound up down'.split()


class Failure(Exception):
    """Only constant messages from this suite can be published."""


def check(ok, reason):
    if not ok:
        raise Failure(reason)


class ConsolePort(bc.Port):
    def write(self, data, until=None):
        # Only reads may reopen during expected reset. Never retry a write.
        if until is not None and self.clock.now() >= until:
            raise TimeoutError()
        if self.raw is None:
            self.raw = self.open_port()
        raw = self.raw
        if until is not None:
            remaining = until - self.clock.now()
            if remaining <= 0:
                raise TimeoutError()
            previous = raw.write_timeout
            raw.write_timeout = remaining if previous is None else min(previous, remaining)
        try:
            if raw.write(data) != len(data):
                raise OSError()
        finally:
            if until is not None:
                raw.write_timeout = previous


def serial_port(key, cfg, log):
    from serial.tools.list_ports import comports
    import serial

    def open_verified():
        matches = [p.device for p in comports() if (p.vid, p.pid) == USB[key]
                   and p.serial_number and p.serial_number == cfg['usb']]
        if not matches:
            raise OSError()
        check(len(matches) == 1 and (port.reopened or matches == [cfg['port']]), 'port_identity')
        if port.reopened:
            log(key, 'usb_reenumeration', changed=matches[0] != cfg['port'])
        check(subprocess.run(['lsof', '-t', matches[0]], capture_output=True).returncode == 1, 'occupied')
        raw = serial.Serial(port=None, baudrate=115200, timeout=.05, write_timeout=5, exclusive=True)
        raw.port, raw.dtr, raw.rts = matches[0], False, False
        raw.open()
        port.reopened = True
        return raw

    port = ConsolePort(open_verified)
    port.reopened = False
    return port


def fields(row):
    result = {k: int(v) for k, v in row.items() if k in
              'connected video last_failures up down signal flush pixels errors uptime_ms count free largest'.split()
              and re.fullmatch(r'\d{1,18}', v)}
    if row.get('state') in STATES:
        result['state'] = row['state']
    if 'code' in row:
        result['assigned'] = bool(row['code'])
    return result


class Board(bc.Link):
    def __init__(self, key, cfg, port, clock, log):
        super().__init__(port, clock, grants=['call', 'camera', 'mic', 'restart'])
        self.key, self.cfg, self.log = key, cfg, log
        self.owned = set()
        self.closing = set()  # Clear only after confirmed idle, including between uses within one round.
        self.dropped = self.dirty_ui = self.busy = self.fatal = self.attaching = False
        self.bench = bc.Bench(self, MODELS[key], {'elf': cfg['elf']})
        port.link = self

    def event(self, kind, **data):
        self.log(self.key, kind, **data)

    def allowed(self, command):
        if not re.fullmatch(r'AT\+(NET (DISCONNECT|RETRY)|UI( ACTIONS| PERF| TAP \d+ \d+| SWIPE (\d+ ){4}\d+)?)',
                            command):
            super().allowed(command)

    def _line(self, text):
        if re.search(r'watchdog got triggered|WDT_(CPU|SYS)_RESET|task_wdt:.*(triggered|reset)', text, re.I):
            self.event('watchdog')
            self.fatal = True
            raise bc.Gone()
        reset = re.search(r'rst:(0x[0-9a-fA-F]+)', text)
        if reset:
            self.event('rom_reset', cause=reset[1], usb='USB_UART_CHIP_RESET' in text)
        if reset and self.resets_expected:
            if any('rst:0x' in x.text for x in self.lines) or (
                    self.attaching and reset[1] != {'s3': '0x15', 'p4': '0x1'}[self.key]):
                self.event('reset')
                self.fatal = True
                raise bc.Gone()
        if bc.CRASH.search(text) or bc.RESTART.search(text):
            self.event('tlsf_free' if 'tlsf_free' in text else 'crash' if bc.CRASH.search(text)
                       else 'expected_reset' if self.resets_expected else 'reset')
        for stage in cases.STAGES:
            if 'cloud online stage=' + stage + ' ' in text:
                self.event(stage, ok='stage=' + stage + ' ok' in text)
        if not text.startswith(('+', 'AT+')) and re.search(
                r'failed|rejected|ai_access|interrupt|passive view listen ready', text, re.I):
            self.event('listener' if 'listen ready' in text else 'interrupt' if 'interrupt' in text else 'diagnostic',
                       codes=dict(re.findall(r'\b(err|rc|error|reason|status)=(-?\d{1,5})\b', text)))
        media = dict(re.findall(r'\b(played|plc|rx_fps|tx_fps|dec_fps|video_mode|video_dir)=(\d{1,9}(?:\.\d+)?)\b', text))
        if media:
            self.event('media_sample', **media)
        try:
            super()._line(text)
        except bc.Gone:
            self.fatal = True
            raise

    def pump(self, until=None):
        try:
            return super().pump(until)
        except bc.Gone:
            self.fatal = True
            raise

    def ask(self, command, seconds=5.0, ok=True, *, until=None):
        action = ' '.join(command.split()[:2])
        close = any(re.fullmatch(pattern, command) for pattern in bc.CLOSING)
        # LISTEN releases PTT, not room membership. LEAVE is still needed.
        if close and command != 'AT+ROOM LISTEN':
            self.closing.add(command.split()[0][3:])
        self.event('send', action=action)
        start = self.clock.now()
        end = self.left(seconds)
        try:
            reply = super().ask(command, seconds, ok=None, until=end if until is None else min(end, until))
        except bc.Gone:
            self.fatal = True
            raise
        except bc.Failed as error:
            self.event('timeout', action=action, seconds=self.clock.now()-start)
            if close and not isinstance(error, bc.CloseFailed):
                raise bc.CloseFailed(action) from error
            raise
        result = 'OK' if reply.ok else 'BUSY' if 'BUSY' in reply.final else 'ERROR'
        rows = [fields(dict(bc.FIELD.findall(x))) for x in reply.lines if x.startswith('+')]
        self.event('reply', action=action, result=result, rows=[r for r in rows if r], seconds=reply.seconds,
                   codes=re.findall(r'\b(?:INVALID_STATE|INVALID_ARG|NOT_FOUND|BUSY|TIMEOUT|FAIL|NOT_SUPPORTED)\b',
                                    reply.final))
        if close and not reply.ok:
            raise bc.CloseFailed(result)
        if ok is not None:
            check(reply.ok == ok, result)
        return reply

    def poll(self, *args, **kwargs):
        try:
            row = super().poll(*args, **kwargs)
            if self.polls[-1]['busy_count']:
                self.event('natural', after='BUSY')
            return row
        finally:
            audit = self.polls.pop()
            first = audit.pop('first_reply')
            self.busy |= bool(audit['busy_count'])
            self.event('poll', first_reply=None if not first else 'BUSY' if first.endswith('ERROR: BUSY')
                       else 'OK' if first.endswith('OK') else 'ERROR', **audit)

    def do(self, action):
        return self.ask('AT+' + action)

    def state(self, name, target, seconds=15, code=None):
        def reached(row):
            return row.get('state') == target and (code is None or row.get('code') == code)
        row = self.poll('AT+' + name, name, reached, seconds, target)
        if target == 'idle':
            self.closing.discard(name)
        return row

    def attach(self):
        # Some USB consoles present boot messages on open. Isolate this
        # from the measured action, never ignore a panic or a second boot.
        self.event('attach')
        self.attaching = True
        self.resets_expected = int(self.cfg.get('attach_boot') is True)
        try:
            self.settle(2)
            if any(bc.RESTART.search(x.text) for x in self.lines):
                self.event('attach_boot')
                self.wait(r'^\+READY: ', 40, 0)
                self.wait('cloud online stage=contacts ok', 65, 0)
                self.settle(1)
        finally:
            self.resets_expected = 0
            self.attaching = False
        self.lines.clear()

    def verify(self):
        version = self.do('VERSION')
        check(version.row('VERSION')['board'] == MODELS[self.key] and
              version.row('BUILD')['elf_sha256'] == self.cfg['elf'], 'image_identity')
        cases.binding(self.bench)
        check(self.do('NET').row('NET')['connected'] == '1', 'offline')
        check(not bc.open_sessions(self) and self.do('ROOM').row('ROOM')['code'] == '', 'occupied')
        check(bc.uptime(self) > 0, 'uptime')
        self.status()

    def status(self):
        reply = self.do('STATUS')
        n = int(reply.row('TASKS')['count'])
        check(n > 0 and len(reply.rows('TASK')) == n and len(reply.rows('MEM')) == 3, 'partial_status')
        check(all(int(r['failures']) == 0 for r in reply.rows('MEM-FAIL') if r.get('installed') == '1'),
              'allocation_failure')
        self.event('status', tasks=n, uptime=int(reply.row('STATE')['uptime_ms']))

    def page(self):
        return self.do('UI').row('UI')['view']

    def tap(self, intent, label=None):
        for attempt in range(3):
            hits = [r for r in self.do('UI ACTIONS').rows('UI-ACTION')
                    if r['enabled'] == '1' and r['intent'] == 'companion.' + intent
                    and (label is None or r['text_hex'].lower() == label.encode().hex())]
            if hits or not intent.startswith('nav.') or attempt == 2:
                break
            self.do('UI SWIPE ' + ('400 360 400 120 400' if self.key == 'p4' else '150 196 150 48 400'))
            self.settle(.7)
        check(len(hits) == 1, 'missing_action')
        row = hits[0]
        x, y, w, h = (int(row[k]) for k in 'xywh')
        x, y = x+w//2, y+h//2
        width, height = SIZE[self.key]
        check(0 < x < width and 0 < y < height, 'offscreen')
        self.event('tap', intent=intent)
        self.do(f'UI TAP {x} {y}')
        self.settle(.4)

    def home(self):
        for _ in range(5):
            page = self.page()
            if page == 'home':
                self.dirty_ui = False
                return
            if page == 'clock' and self.key == 'p4':
                self.do('UI SWIPE 200 240 600 240 160')
                self.settle(.5)
            else:
                actions = self.do('UI ACTIONS').rows('UI-ACTION')
                self.tap('nav.home' if any(r['intent'] == 'companion.nav.home' and r['enabled'] == '1'
                                           for r in actions) else 'nav.back')
        raise Failure('no_home')

    def cleanup(self):
        if self.dropped:
            self.event('script_network_recovery')
            self.do('NET RETRY')
            self.dropped = False
            self.poll('AT+NET', 'NET', lambda r: r.get('connected') == '1', 60, 'network')
        for name in sorted(self.owned):
            row = self.do(name).row(name)
            if row['state'] == 'ending' or name in self.closing:
                self.event('await_idle', session=name)
                self.state(name, 'idle', code='' if name == 'ROOM' else None)
            elif row['state'] != 'idle' or (name == 'ROOM' and row['code']):
                self.event('script_cleanup', session=name)
                verb = {'AI': 'STOP', 'ROOM': 'LEAVE', 'CALL': 'REJECT' if row['state'] == 'ringing'
                        else 'HANGUP', 'VIEW': 'CLOSE'}[name]
                self.do(name + ' ' + verb)
                self.state(name, 'idle', code='' if name == 'ROOM' else None)
            else:
                self.event('natural', session=name)
        if self.dirty_ui:
            self.home()
        self.verify()
        self.owned.clear()
