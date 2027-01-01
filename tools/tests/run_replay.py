# SPDX-License-Identifier: MIT
"""Synthetic AT transcripts. One fault per invocation, no external I/O."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from fake_board import FakeBoard, VirtualClock
from run_console import MODELS, SIZE, Failure
from run_scenarios import ROUTES


class Replay(FakeBoard):
    def __init__(self, clock, key, fault):
        super().__init__(clock, board=MODELS[key], size=SIZE[key], booted=True)
        self.key, self.fault = key, fault
        self.page = 'home'
        self.net, self.peer = True, None
        self.actions = ['nav.' + n for n in (*ROUTES, 'home')] + ['ai.interrupt', 'room.create_prot']

    def take(self, fault):
        if self.fault == fault:
            self.fault = None
            return True
        return False

    def boot(self, quiet=False):
        super().boot(quiet)
        if not quiet:
            self.say('Loaded app from partition at offset 0x20000', .6)

    def run(self, cmd):
        if cmd == 'AT+RESTART':
            if self.take('1361'):
                raise OSError()
            self.boot()
            self.say('OK')
        elif cmd == 'AT+AI START' and self.take('reset'):
            self.boot()
        elif cmd == 'AT+AI START' and self.take('1359'):
            self.say('ai start failed err=-17 token=private')
            self.say('ERROR: FAIL')
        elif cmd == 'AT+AI' and self.ai == 'connecting' and self.fault == 'busy':
            self.say('ERROR: BUSY')
        elif ((cmd == 'AT+ROOM' and self.room == 'ending') or
              (cmd == 'AT+AI' and self.ai == 'ending')) and self.take('1362'):
            self.say('ERROR: BUSY')
        elif cmd == 'AT+VIEW' and self.view == 'active' and self.take('1356'):
            return
        elif cmd == 'AT+STATUS' and self.call == 'talking' and self.take('1357'):
            self.say('task_wdt: Task watchdog got triggered IDLE0')
        else:
            super().run(cmd)

    def reply(self, cmd):
        if cmd == 'AT+STATUS':
            return (super().reply('AT+STATE')[0] + super().reply('AT+MEM')[0] +
                    ['+TASKS: supported=1 count=1', '+TASK: index=0']), 'OK'
        if cmd == 'AT+NET DISCONNECT':
            self.net = False
            return [], 'OK'
        if cmd == 'AT+NET RETRY':
            self.net = True
            for _, line in self.BOOT:
                if 'cloud online stage=' in line:
                    self.say(line)
            return [], 'OK'
        if cmd == 'AT+NET' and not self.net:
            return ['+NET: connected=0'], 'OK'
        if cmd == 'AT+UI':
            return [f'+UI: view={self.page} ready=1 width={self.size[0]} height={self.size[1]}'], 'OK'
        if cmd == 'AT+UI PERF':
            return [f'+UI-PERF: errors=0 flush={len(self.sent)} pixels={500000+len(self.sent)}'], 'OK'
        if cmd == 'AT+UI ACTIONS':
            keys = [('room.key', k.encode().hex()) for k in '0123456789'] + [('room.key', '确定'.encode().hex())]
            return [f'+UI-ACTION: enabled=1 x={i+1} y=1 w=1 h=1 intent=companion.{k} text_hex={v}'
                    for i, (k, v) in enumerate([(k, '') for k in self.actions] + keys)], 'OK'
        if cmd.startswith('AT+UI TAP'):
            i = int(cmd.split()[2])-1
            if i < len(self.actions):
                action = self.actions[i]
                if action.startswith('nav.'):
                    self.page = {'recent': 'recent_calls', 'room_menu': 'room'}.get(action[4:], action[4:])
                elif action == 'room.create_prot':
                    self.page = 'room.create'
            elif i == len(self.actions)+10:
                self.room = 'active'
            return [], 'OK'
        if cmd.startswith('AT+UI SWIPE'):
            self.page = 'clock' if self.page == 'home' else 'home'
            return [], 'OK'
        if cmd.startswith('AT+ROOM JOIN'):
            self.room = 'active'
            return [], 'OK'
        if cmd.startswith('AT+CALL FIND'):
            return ['+CALL-FIND: index=' + ('-1' if cmd.endswith(self.key) else '0')], 'OK'
        if cmd.startswith('AT+CALL '):
            verb = cmd.split()[1]
            if verb in ('ANSWER', 'REJECT', 'HANGUP'):
                self.call = self.peer.call = 'talking' if verb == 'ANSWER' else 'idle'
            else:
                self.call, self.peer.call = 'dialing', 'ringing'
                self.since = self.clock.now()
            return [], 'OK'
        return super().reply(cmd)


class Client:
    def __init__(self, board):
        self.board, self.opened = board, False

    def open(self):
        self.opened = True
        self.board.view = 'active'
        self.samples = 0
        if self.board.take('1355'):
            self.board.say('assert failed: tlsf_free already free')

    def select(self, value):
        self.listening = value

    def sample(self):
        self.samples += 1
        if self.samples == 2 and self.board.take('1358'):
            self.listening = False
        return dict(same_page=True, dynamic=True, listening=self.listening, playback='unknown')

    def exit(self):
        if self.board.take('1360'):
            raise Failure('list_timeout')
        self.opened = False
        self.board.view = 'idle'
        self.board.say('passive view listen ready')
