# SPDX-License-Identifier: MIT
"""Run one explicitly selected S3/P4 scenario. Default: inventory only."""
import argparse
import json
import re
import signal
import sys
import uuid
from contextlib import ExitStack
from datetime import datetime, timezone
from pathlib import Path

import board_check as bc
from run_console import Board, Failure, MODELS, check, serial_port
from run_scenarios import CASES, CALLS, execute


def score(results):
    best = tail = 0
    for item in results:
        tail = tail+1 if item == 'passed' else 0
        best = max(best, tail)
    return dict(attempts=len(results), success=results.count('passed'), best=best, tail=tail,
                failed=results.count('failed'), interrupted=results.count('interrupted'),
                first_bad=next((i for i, x in enumerate(results, 1) if x != 'passed'), None))


def reason(error):
    if isinstance(error, Failure):
        return str(error)
    if isinstance(error, bc.Gone):
        return 'usb' if isinstance(error.__cause__, OSError) else 'fatal'
    return type(error).__name__


def connect(args, keys, stack, event):
    boards, client = {}, None
    channel = args.case.split('.')[1]
    if args.simulate:
        sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tests'))
        from run_replay import Client, Replay, VirtualClock
        clock = VirtualClock()
        for key in keys:
            target = keys[-1] if args.fault == '1357' else keys[0]
            raw = Replay(clock, key, args.fault if key == target else None)
            cfg = dict(id=key, elf=raw.ELF, slot='0x20000', commit='simulation')
            boards[key] = Board(key, cfg, raw, clock, event)
        if len(keys) == 2:
            a, b = boards.values()
            a.port.peer, b.port.peer = b.port, a.port
        if channel in ('web', 'app'):
            client = Client(boards[keys[0]].port)
    else:
        config = json.loads(args.live.read_text())
        check(config['isolated'] is True and isinstance(config['allow'], list) and
              args.case in config['allow'], 'authorization')
        clock = bc.Clock
        for key in keys:
            cfg = config[key]
            check(re.fullmatch('[0-9a-f]{64}', cfg['elf']) and re.fullmatch('[0-9a-f]{40}', cfg['commit'])
                  and re.fullmatch('0x[0-9a-f]+', cfg['slot']) and cfg['port'] and cfg['usb'], 'configuration')
            if channel in ('web', 'app') or args.case.split('.')[-2] in CALLS:
                check(re.fullmatch('TIR[A-Z0-9]{9}', cfg['id']), 'identity')
            port = serial_port(key, cfg, event)
            stack.callback(port.close)
            boards[key] = Board(key, cfg, port, clock, event)
        if len(keys) == 2 and args.case.split('.')[-2] in CALLS:
            check(config['s3']['id'] != config['p4']['id'], 'same_peer')
        if channel in ('web', 'app'):
            from run_clients import connect_client
            client = connect_client(channel, config[channel], config[keys[0]]['id'], stack)
    return clock, boards, client


def save(out, batch, rounds, target):
    result = dict(batch, rounds=rounds, target=target, **score([r['result'] for r in rounds]))
    tmp = out / 'pending.json'
    tmp.write_text(json.dumps(result, indent=2) + '\n')
    tmp.replace(out / 'report.json')
    return result


def run(args):
    out = args.out
    out.mkdir(mode=0o700, parents=True, exist_ok=False)
    keys = [x for x in args.case.split('.') if x in MODELS]
    batch = dict(scope='scenario_checks_only', case=args.case, batch=uuid.uuid4().hex, simulation=args.simulate,
                 fault=args.fault, images={})
    rounds = []

    def event(source, kind, **data):
        if kind in ('before', 'after'):
            row[kind] = data
            samples = [row[k] for k in ('before', 'after') if k in row]
            row['render'] = 'dynamic' if all(s['dynamic'] for s in samples) else 'insufficient_change'
            advanced = all(s.get('playback') == 'clock_advanced' for s in samples)
            row['playback'] = 'clock_advanced' if advanced else 'unknown'
        elif kind == 'check_failed':
            row.setdefault('checks_failed', []).append(data['reason'])
            row.setdefault('first_anomaly', dict(source=source, event=data['reason'], elapsed=round(clock.now()-start, 3)))
        elif kind in ('connected', 'reconnected'):
            row['signalling'] = kind
        elif kind == 'media_sample':
            row.setdefault('media_samples', {}).setdefault(source, []).append(data)
            if 'video_dir' in data or 'video_mode' in data:
                row.setdefault('observed_modes', {})[source] = {k: data[k] for k in ('video_dir', 'video_mode')
                                                                if k in data}
        elif kind == 'room_delta':
            row.setdefault('windows', []).append(dict(board=source, **data))
            if data['up'] > 0 or data['down'] > 0:
                row['transport'] = 'counter_change'
        elif kind == 'diagnostic' and data['codes']:
            row.setdefault('first_codes', data['codes'])
        elif kind == 'poll':
            row['busy_count'] += data['busy_count']
        elif kind in ('watchdog', 'crash', 'tlsf_free', 'reset', 'timeout', 'error') or (
                kind == 'reply' and data['result'] == 'BUSY'):
            row.setdefault('first_anomaly', dict(source=source, event=kind, elapsed=round(clock.now()-start, 3)))
        elif kind == 'boot':
            row['boot'] = data
        entry = dict(at=datetime.now(timezone.utc).isoformat(), elapsed=round(clock.now()-start, 3),
                     source=source, event=kind, **data)
        with evidence.open('a') as stream:
            print(json.dumps(entry), file=stream)

    with ExitStack() as stack:
        clock, boards, client = connect(args, keys, stack, event)
        batch['images'] = {k: {x: b.cfg[x] for x in ('elf', 'commit')} for k, b in boards.items()}
        for n in range(1, args.count+1):
            evidence = out / f'{n:03}.jsonl'
            row = dict(round=n, busy_count=0, negotiated='unknown', result='interrupted', evidence=evidence.name, signalling='unknown',
                       transport='unknown', render='unknown', playback='unknown', acoustic='manual',
                       physical_keys='untested', wechat='not_applicable', cleanup='unknown')
            rounds.append(row)
            save(out, batch, rounds, args.count)
            start = clock.now()
            event('run', 'start', **batch)
            halt, started = False, False
            try:
                for b in boards.values():
                    b.lines.clear()
                    b.busy = False
                    if n == 1 and not args.simulate:
                        b.attach()
                    b.verify()
                started = True
                execute(args.case, boards, client)
                if row['signalling'] == 'unknown':
                    row['signalling'] = 'completed'
                row['result'] = 'passed'
            except (Exception, KeyboardInterrupt) as error:
                halt = not started or isinstance(error, (KeyboardInterrupt, bc.Gone, bc.CloseFailed, OSError))
                row['error'] = reason(error)
                row['result'] = 'interrupted' if halt else 'failed'
                event('run', 'error', reason=row['error'])
            finally:
                if started:
                    checks = []
                    if client and client.opened:
                        event('run', 'script_client_exit')
                        checks.append(client.exit)
                    for b in boards.values():
                        if b.fatal:
                            checks.append(None)
                        else:
                            checks.append(b.cleanup)
                    row['cleanup'] = 'verified'
                    for cleanup in checks:
                        try:
                            check(cleanup, 'manual_required')
                            cleanup()
                        except (Exception, KeyboardInterrupt) as error:
                            event('run', 'cleanup_error', reason=reason(error))
                            row['cleanup'], halt = 'unverified', True
                            if row['result'] == 'passed':
                                row.update(result='interrupted', error=reason(error))
                if row['result'] == 'passed' and any(b.busy for b in boards.values()):
                    row.update(result='failed', error='BUSY')
                row['seconds'] = round(clock.now()-start, 3)
                event('run', 'end', **row)
                report = save(out, batch, rounds, args.count)
            if halt:
                break
    return int(report['tail'] < args.count)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--case', choices=CASES)
    parser.add_argument('--count', type=int, default=1)
    parser.add_argument('--out', type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--simulate', action='store_true')
    mode.add_argument('--live', type=Path, metavar='LOCAL_JSON')
    parser.add_argument('--fault', choices=[str(i) for i in range(1355, 1363)] + ['reset', 'busy'])
    args = parser.parse_args(argv)
    if not args.simulate and not args.live:
        print('\n'.join(CASES))
        return 0
    if not args.out or not args.case or args.count < 1 or (args.fault and args.live):
        parser.error('specify --case --out and positive --count, faults require simulation')
    try:
        return run(args)
    except (Exception, KeyboardInterrupt) as error:
        print(reason(error), file=sys.stderr)
        return 2


if __name__ == '__main__':
    signal.signal(signal.SIGTERM, signal.default_int_handler)
    sys.exit(main())
