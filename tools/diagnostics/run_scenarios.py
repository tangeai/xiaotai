# SPDX-License-Identifier: MIT
"""One independent group per invocation. No action retries."""
import re
import secrets

import board_cases
from run_console import Failure, MODELS, SIZE, check

ROUTES = ('menu', 'settings', 'network', 'contacts', 'recent', 'room_menu', 'diag', 'faces')
CALLS = ('dial', 'video', 'sendonly', 'sendrecv')


def matrix():
    for a, b in (('s3', 'p4'), ('p4', 's3')):
        for name in ('soft', 'hard', 'network', 'ai', 'interrupt', 'reuse', 'idle300'):
            yield f'{a}.{name}'
        for dest in ROUTES + (('clock',) if a == 'p4' else ()):
            yield f'{a}.ui.{dest}'
        for client in ('web', 'app'):
            for name in ('view', 'passive', 'reconnect', 'muted'):
                yield f'{a}.{client}.{name}'
        for mode in CALLS:
            for op in ('answer', 'reject'):
                yield f'{a}.{b}.{mode}.{op}'
        for name in ('alternate', 'overlap', 'rejoin', 'delayed'):
            yield f'{a}.{b}.{name}'


CASES = tuple(matrix())


def cloud(a, start):
    a.bench.keep['boot_mark'] = start
    result = board_cases.online(a.bench)
    a.event('online', **result)
    check(not result['failed_before'], 'stage_failure')


def network(a):
    a.dropped = True
    a.do('NET DISCONNECT')
    a.poll('AT+NET', 'NET', lambda r: r['connected'] == '0', 5, 'offline')
    a.settle(3)
    mark = a.mark()
    a.do('NET RETRY')
    a.dropped = False
    cloud(a, mark)


def boot(a, hard):
    mark = a.mark()
    a.event('hard_reset' if hard else 'soft_reset')
    a.resets_expected = 1
    try:
        if hard:
            if hasattr(a.port, 'boot'):
                a.port.boot()
            else:
                from esptool.reset import HardReset
                HardReset(a.port.raw, a.key == 's3')()
        else:
            a.do('RESTART')
        a.wait(r'^\+READY: ', 40, mark)
    finally:
        a.resets_expected = 0
    ui = a.do('UI').row('UI')
    perf = a.do('UI PERF').row('UI-PERF')
    w, h = SIZE[a.key]
    check(ui['ready'] == '1' and (int(ui['width']), int(ui['height'])) == (w, h)
          and int(perf['pixels']) >= w*h and int(perf['flush']) > 0 and perf['errors'] == '0', 'display')
    cloud(a, mark)
    lines = '\n'.join(x.text for x in a.lines[mark:])
    slots = re.findall(r'Loaded app from partition at offset (0x[0-9a-fA-F]+)', lines)
    a.event('boot', slots=slots, frame_log='first frame painted' in lines)
    check(slots == [a.cfg['slot']], 'slot')


def navigate(a, dest):
    check(a.page() == 'home', 'not_home')
    before = a.do('UI PERF').row('UI-PERF')
    a.dirty_ui = True
    if dest == 'clock':
        a.do('UI SWIPE 600 240 200 240 160')
        a.settle(.6)
        check(a.page() == 'clock', 'clock')
    else:
        path = ['menu'] + (['settings'] if dest == 'network' else []) + ([] if dest == 'menu' else [dest])
        for page in path:
            a.tap('nav.' + page)
            check(a.page() == {'recent': 'recent_calls', 'room_menu': 'room'}.get(page, page), 'page')
            a.event('page', dest=page)
    a.home()
    after = a.do('UI PERF').row('UI-PERF')
    check(after['errors'] == '0' and all(int(after[k]) > int(before[k]) for k in ('pixels', 'flush')), 'flush')


def ai(a, path):
    for i in range(1 if path == 'ai' else 2):
        if i and path == 'idle300':
            start = a.clock.now()
            a.settle(300)
            a.event('quiet', seconds=a.clock.now()-start)
            check(a.clock.now()-start >= 300, 'short_idle')
        a.owned.add('AI')
        a.do('AI START')
        a.state('AI', 'active', 25)
        a.settle(2)
        if not i and path == 'interrupt':
            a.tap('ai.interrupt')
            a.state('AI', 'active', 4)
        check(a.do('AI').row('AI')['state'] == 'active', 'early_end')
        a.do('AI STOP')
        a.state('AI', 'idle')
        a.owned.remove('AI')


def find(a, who):
    reply = a.ask('AT+CALL FIND ' + who, ok=None)
    index = int(reply.row('CALL-FIND')['index'])
    check(reply.ok or (index == -1 and 'NOT_FOUND' in reply.final), 'lookup_failed')
    return index


def call(a, b, mode, op):
    for x, y in ((a, b), (b, a)):
        check(find(x, x.cfg['id']) == -1 and find(x, y.cfg['id']) >= 0, 'peer')
    check(all(x.do('CALL').row('CALL')['state'] == 'idle' for x in (a, b)), 'occupied')
    a.owned.add('CALL')
    b.owned.add('CALL')
    a.do('CALL ' + mode.upper() + ' ' + b.cfg['id'])
    a.state('CALL', 'dialing', 8)
    b.state('CALL', 'ringing', 14)
    check(a.do('CALL').row('CALL')['state'] == 'dialing', 'lost_call')
    b.do('CALL ' + op.upper())
    if op == 'answer':
        for x in (a, b):
            x.state('CALL', 'talking', 18)
        a.event('connected', requested=mode)
        for x in (a, b):
            x.status()
        a.settle(3 if mode == 'dial' else 6)
        for x in (a, b):
            check(x.do('CALL').row('CALL')['state'] == 'talking', 'early_end')
        a.do('CALL HANGUP')
    for x in (a, b):
        x.state('CALL', 'idle')
        x.owned.remove('CALL')
    a.settle(1.5)
    a.event('signalling', requested=mode, result=op)


def room(a, b, path):
    # Always use the large display to create the disposable protected room.
    host, guest = sorted((a, b), key=lambda x: x.key)
    pin = ''.join(secrets.choice('0123456789') for _ in range(4))
    check(host.page() == 'home', 'not_home')
    host.dirty_ui = True
    host.tap('nav.menu')
    host.tap('nav.room_menu')
    host.settle(2)
    for x in (a, b):
        check(x.do('ROOM').row('ROOM')['code'] == '', 'assigned')
    host.tap('room.create_prot')
    check(host.page() == 'room.create', 'form')
    for digit in pin:
        host.tap('room.key', digit)
    host.owned.add('ROOM')
    host.tap('room.key', '确定')
    code = host.state('ROOM', 'active', 25)['code']
    check(re.fullmatch(r'\d{6}', code), 'room_code')

    def join(x):
        check(x.do('ROOM').row('ROOM')['code'] == '', 'assigned')
        x.owned.add('ROOM')
        x.do('ROOM JOIN ' + code + ',' + pin)
        x.state('ROOM', 'active', 25, code)

    def leave(x):
        x.do('ROOM LEAVE')
        if path == 'delayed':
            x.settle(.35)
        x.state('ROOM', 'idle', 25, '')
        x.owned.remove('ROOM')

    def sample():
        return [x.state('ROOM', 'active', 4, code) for x in (a, b)]

    join(guest)
    if path in ('rejoin', 'delayed'):
        leave(a)
        join(a)
        sample()
    else:
        for speakers in ([(a, b)] if path == 'overlap' else [(a,), (b,)]):
            start = sample()
            for x in speakers:
                x.do('ROOM TALK')
            a.settle(2)
            end = sample()
            for x in speakers:
                x.do('ROOM LISTEN')
            a.settle(.5)
            sample()
            for x, p, q in zip((a, b), start, end):
                delta = {k: int(q[k])-int(p[k]) for k in ('up', 'down')}
                x.event('room_delta', speaking=x in speakers, **delta)
    leave(guest)
    leave(host)
    host.home()


def view(a, client, path):
    failures = []

    def observe(ok, why):
        if not ok:
            a.event('check_failed', reason=why)
            failures.append(why)

    passive = path == 'passive'
    listen = path != 'muted'
    check(find(a, a.cfg['id']) == -1, 'client_identity')
    check(a.do('VIEW').row('VIEW')['state'] == 'idle', 'occupied')
    a.event('client_open')
    a.owned.add('VIEW')
    client.open()
    if not passive:
        a.state('VIEW', 'active', 25)
        a.event('connected')
    a.event('client_select', listen=listen)
    client.select(listen)
    before = client.sample()
    a.event('before', **before)
    check(before['same_page'], 'player_changed')
    observe(before['dynamic'], 'initial_media')
    observe(before['listening'] == listen, 'initial_selection')
    if path in ('muted', 'reconnect'):
        network(a)
        a.state('VIEW', 'active', 35)
        a.event('reconnected')
        after = client.sample()
        a.event('after', **after)
        check(after['same_page'], 'reloaded')
        observe(after['dynamic'], 'insufficient_change')
        observe(after['listening'] == listen, 'selection')
    elif path == 'view':
        a.event('client_select', listen=False)
        client.select(False)
        a.event('client_select', listen=True)
        client.select(True)
    if not passive:
        check(a.do('VIEW').row('VIEW')['state'] == 'active', 'view_lost')
    a.settle(.2)
    mark = a.mark()
    a.event('client_back')
    client.exit()
    a.event('client_list')
    a.wait('passive view listen ready', 20, mark)
    a.state('VIEW', 'idle')
    a.owned.remove('VIEW')
    if failures:
        raise Failure(failures[0])


def execute(name, boards, client):
    key, path, *args = name.split('.')
    a = boards[key]
    if path in MODELS:
        if args[0] in CALLS:
            call(a, boards[path], *args)
        else:
            room(a, boards[path], *args)
    elif path in ('web', 'app'):
        view(a, client, *args)
    elif path in ('hard', 'soft'):
        boot(a, path == 'hard')
    elif path == 'network':
        network(a)
    elif path == 'ui':
        navigate(a, *args)
    else:
        ai(a, path)
