"""Summarize numeric Air trace counters after an online WeChat test.

Supply chronological logs with numeric [XT] counters.
Never infer what the phone rendered or heard from the board's send count.
"""
import argparse
import json
import re
from pathlib import Path
from wx_rates import COUNTERS, summarize

LINE = re.compile(r'\[XT\] ([A-Za-z0-9_.]+) (-?\d{1,11})')
VIDEO = set(('wx incoming first_w first_h first_bytes camera bytes peak_jpeg backlog held slow '
             'tx_gap qos send_error canceled expired window tx in rx lcd tx_skip rx_err stale '
             'at stop first_err first_enc target rx_target queue_now in_age '
             'pre_skip smooth dec_ms enc_ms send_ms event rtt pending_ms remote_drop '
             'loss_ppm net_gap net_stalls net_burst tx_w tx_h tx_quality '
             'queue_error memory_skip enc_error').split())
VIDEO.update(COUNTERS)
VIDEO.add("received_bytes")
VIDEO.update("enc_drain enc_block".split())
VIDEO.update("at_q20 rate_cut at_nine rate_adjust".split())
VIDEO.update("q_sum at_min detail reduce recover soft_wait short_drain soft_miss".split())
VIDEO.update("capture_first due_late max_lag source_late tx_work rx_work guard_hits empty_polls".split())
VIDEO.update(('q_end q_min q_max q_changes q_failure q_fallback q_ms jpeg_goal '
              'jpeg_in_band jpeg_over jpeg_max jpeg_sum jpeg_count rx_age_total '
              'rx_age_max rx_late rx_gap tx_early tx_late tx_min q_now byte_count screen').split())
# Only known counter fields are retained. In particular, never include
# descriptors, identifiers, socket addresses or vendor text.
WIRE_STATS = set(("at tx out in fail again tx_idle rx_idle bwe_count bwe_low "
                  "bwe_last rx with_addr no_addr gathered large partial peak err "
                  "rx_fail rx_err tx_ms rx_ms tx_gap rx_gap poll timeouts "
                  "poll_fail poll_ms").split())
CLOSE_FLAGS = ("remote","stop","lost","close_error","cause")
SENSOR = set(('w h sof eof dma error short reject max_ms checked changed enc_us age_us rotation turned turn_errors turn_us').split())
RATES = ('tx_submitted', 'inbound', 'decoded', 'lcd')
AUDIO_END = 'stage ms up down play drop mic peak stale full empty'.split()
VIDEO_END = 'tx rx lcd display_gap send_gap bytes_queued late skips'.split()
TALLY = ('tx', 'in', 'rx', 'lcd')

def rows(paths):
    for path in paths:
        with Path(path).open(encoding='utf8', errors='ignore') as stream:
            for line in stream:
                m = LINE.fullmatch(line.strip())
                if m:
                    yield m[1], int(m[2])


def elapsed_restarted(previous, current):
    """The tick is unsigned on the board, signed in the text log."""
    return previous is not None and ((current - previous) & 0xffffffff) >= 0x80000000


class CallTimeline:
    """Correlate transitions with uptime, without treating boot flags as events.

    The board repeats app.reset and diag.ap for the entire boot. A long-running
    device may answer multiple calls after the last reset. State 5 can also
    remain visible between calls. Only use intact four-field state snapshots.
    """
    def __init__(self):
        self.boot = 0
        self.uptime = self.current = self.block = None
        self.calls, self.boundaries = [], []

    def observe(self, key, value):
        if key == 'live.uptime':
            tick = value & 0xffffffff
            if elapsed_restarted(self.uptime, tick):
                self.finish('uptime_restarted_before_end')
                self.boot += 1
                self.block = None
                self.boundaries.append(dict(boot=self.boot, previous_ms=self.uptime, current_ms=tick))
            self.uptime = tick
        elif key in ('diag.ap', 'app.reset') and self.boundaries:
            # Use only markers that were emitted AFTER the observed restart.
            self.boundaries[-1].setdefault(key, value)
        elif key == 'live.call.state':
            self.block = {'state': value}
        elif self.block is not None and key in ('live.call.wx','live.call.video','live.call.err'):
            self.block[key[10:]] = value
            if key == 'live.call.err':
                if len(self.block) == 4:
                    self.transition(**self.block)
                self.block = None

    def transition(self, state, wx, video, err):
        if state not in range(9) or wx not in (0, 1) or video not in (0, 1):
            return
        if not wx or state == 0:
            self.finish('idle_or_other_owner')
            return
        kind = 'video' if video else 'voice'
        if self.current is not None and (kind != self.current['kind'] or
                (state in (1, 2) and state != self.current['states'][-1])):
            self.finish('next_call_before_end')
        if self.current is None:
            if state not in (1, 2, 3, 4):
                return
            self.current = dict(boot=self.boot, kind=kind, states=[])
        states = self.current['states']
        if not states or states[-1] != state:
            states.append(state)
        if err:
            self.current['last_error'] = err
        if state in (5, 6, 8):
            self.finish({5:'ended', 6:'error', 8:'busy'}[state])

    def finish(self, reason):
        if self.current is not None:
            self.current['connected_observed'] = 4 in self.current['states']
            self.current['last_observation'] = reason
            self.calls.append(self.current)
            self.current = None

    def write(self, report):
        self.finish('trace_ended')
        report['uptime_restarts'] = self.boundaries
        # The loopback fixture also sets wx=1. Never count it as a WeChat call.
        if not report['local_test_trace'] and len(report['versions']) == 1:
            report['wechat_transitions'] = self.calls
        else:
            report['wechat_transitions'] = []


def analyze(paths):
    report = dict(versions=[], local_test_trace=False, ap_assert_marker=False,
                  exception_reset_marker=False, video_windows=[], call_samples=[],
                  incomplete_call_samples=0, usb_debug_after_gate=[], retained_assertions=[], app_fault_markers=[])
    timeline = CallTimeline()
    point = {}
    report.update(close_events=[], sim_policy=[], ap_hardfault_marker=False)
    wx_level_keys = ("blocks","active","far","boost","limited","clipped","in_peak","out_peak","in_avg","out_avg")
    wx_level = None
    close = policy = None
    movie = summary = None
    readings = []
    can_repeat = False

    def finish_video():
        nonlocal movie, readings
        point.clear()
        if movie is None:
            return
        out = dict(counters=movie, completed='stop' in movie, points=len(readings))
        # LCD totals may include earlier calls. Only differences within a
        # continuous window of one second or more are meaningful.
        if len(readings) >= 2:
            first, last = readings[0], readings[-1]
            ms = (last[0] - first[0]) & 0xffffffff
            intervals = []
            for a, b in zip(readings, readings[1:]):
                dt = (b[0] - a[0]) & 0xffffffff
                if dt >= 24 * 3600000 or any(x > y for x, y in zip(a[1:], b[1:])):
                    out['counter_discontinuity'] = True
                    break
                if dt == 0:
                    if a != b:
                        out['counter_discontinuity'] = True
                        break
                    continue
                intervals.append(dict(ms=dt, **dict(zip(RATES,
                    (y-x for x, y in zip(a[1:], b[1:]))))))
            if (1000 <= ms < 24 * 3600000 and not out.get('counter_discontinuity')
                    and sum(i['ms'] for i in intervals) == ms):
                out['window_ms'] = ms
                out['window_fps'] = {label:round(1000 * (b - a) / ms, 2)
                    for label, a, b in zip(RATES, first[1:], last[1:])}
                out['intervals'] = intervals
        # No phone-side acknowledgment count exists in the online API.
        if 'ms' in movie and out['completed'] and not movie.get('missing_start'):
            try:
                out['rates'] = summarize(movie)
            except ValueError as error:
                out['rate_error'] = str(error)
        report['video_windows'].append(out)
        movie = None
        readings = []

    def finish_sample():
        nonlocal summary, can_repeat
        if summary is None:
            return
        if all(key in summary for key in AUDIO_END + (VIDEO_END if summary['stage']==4 else [])):
            # The status worker repeats a sample once after the USB backlog clears.
            samples = report['call_samples']
            if not can_repeat or not samples or samples[-1] != summary:
                samples.append(summary)
            can_repeat = True
        else:
            report['incomplete_call_samples'] += 1
        summary = None

    fault = marker = None
    previous_uptime = monitor = None
    for key, val in rows(paths):
        timeline.observe(key, val)
        if re.fullmatch(r'app\.\d+\.\d+\.\d+', key):
            version = key[4:]
            if version not in report['versions']:
                report['versions'].append(version)
        elif key == 'live.uptime':
            if elapsed_restarted(previous_uptime, val):
                fault = monitor = marker = close = policy = wx_level = None
                finish_video()
                finish_sample()
                can_repeat = False
            previous_uptime = val
        elif key == 'live.usb.log_after':
            report['usb_debug_after_gate'].append(val)
        elif key == 'diag.prev_slot':
            marker = {'slot':val} if val==1 else None
        elif key in ('diag.prev_pc','diag.prev_line','diag.prev_ipsr','diag.prev_phase',
                     'diag.prev_ms','diag.prev_tx','diag.prev_rx') and marker is not None:
            marker[key[10:]]=val
            if len(marker)==8:
                if marker not in report['app_fault_markers']:
                    report['app_fault_markers'].append(marker)
                marker=None
        elif key == 'diag.saved':
            fault = {} if val == 1 else None
        elif key in ('diag.line','diag.pc','diag.ipsr','diag.phase','diag.ms',
                     'diag.sent','diag.received') and fault is not None:
            fault[key[5:]]=val
            if len(fault)==7:
                if fault not in report['retained_assertions']:
                    report['retained_assertions'].append(fault)
                fault = None
        elif key == 'diag.ap' and val == 4:
            report['ap_hardfault_marker'] = True
        elif key == 'diag.rtc_restricted':
            policy = val if val in (0,1) else None
        elif key == 'diag.rtc_restricted_rc' and policy is not None:
            entry = dict(restricted=policy, result=val)
            if not report['sim_policy'] or report['sim_policy'][-1] != entry:
                report['sim_policy'].append(entry)
            policy = None
        elif key.startswith('live.wxmic.'):
            name = key[len('live.wxmic.'):]
            if name == 'blocks':
                wx_level = {}
            if wx_level is not None and name in wx_level_keys:
                wx_level[name] = val
                if name == 'out_avg':
                    if all(k in wx_level for k in wx_level_keys):
                        report.setdefault('uplink_levels', []).append(wx_level)
                    wx_level = None
        elif key.startswith('live.wire.'):
            name = key[len('live.wire.'):]
            if name in CLOSE_FLAGS:
                if name == 'remote':
                    close = {}
                if close is not None:
                    close[name] = val
                    if name == 'cause':
                        if all(k in close for k in CLOSE_FLAGS):
                            report['close_events'].append(close)
                        close = None
            elif name in WIRE_STATS and movie is not None:
                snapshots = movie.setdefault('transport', [])
                if name == 'at':
                    snapshots.append({})
                if snapshots:
                    snapshots[-1][name] = val
        elif key == 'diag.ap' and val == 5:
            report['ap_assert_marker'] = True
        elif key == 'app.reset' and val == 225:
            report['exception_reset_marker'] = True
        elif key.startswith('live.ct.') or key.startswith('diag.ct_'):
            report['local_test_trace'] = True
        elif key in ('live.audio.init', 'live.video.owner'):
            finish_sample()
            can_repeat = False
            if key == 'live.video.owner':
                finish_video()
                movie = {}
                if monitor is not None:
                    movie['monitor'] = monitor
                    monitor = None
        elif key == 'live.video.monitor':
            # Emitted before live.video.owner, even when the SDK declines it.
            # It belongs to the next session, not to a previous partial one.
            monitor = val
        elif key.startswith('live.sensor.') and movie is not None:
            name = key[len('live.sensor.'):]
            if name in SENSOR:
                sensors=movie.setdefault('sensor', {})
                if name in ('checked','changed','turned','turn_errors','error','short','reject','dma','sof','eof'):
                    sensors[name]=sensors.get(name,0)+val
                elif name in ('enc_us','age_us','turn_us','max_ms'):
                    sensors[name]=max(val,sensors.get(name,0))
                else:
                    sensors[name]=val
        elif key.startswith('live.video.'):
            name = key[11:]
            if name not in VIDEO:
                continue
            if movie is None:
                movie = {'missing_start':True}
            movie[name] = val
            if name == 'tx':
                point.clear()
            if name in TALLY:
                point[name] = val
            if name == 'at':
                if all(n in point for n in TALLY):
                    readings.append([val] + [point[n] for n in TALLY])
                point.clear()
            if name == 'stop':
                finish_video()
        elif key == 'live.end.stage':
            finish_sample()
            if val in (3, 4):
                summary = {'stage':val}
        elif key.startswith('live.end.') and summary is not None:
            name = key[9:]
            if name in AUDIO_END + VIDEO_END:
                summary[name] = val

    finish_video()
    finish_sample()
    timeline.write(report)
    return report

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('logs',nargs='+',type=Path)
    p.add_argument('--output',type=Path)
    args=p.parse_args()
    data=json.dumps(analyze(args.logs),indent=2)
    if args.output:
        if args.output.resolve() in [v.resolve() for v in args.logs]:
            p.error('Choose a separate output file, not a trace')
        args.output.write_text(data+'\n',encoding='utf8')
    else:
        print(data)
