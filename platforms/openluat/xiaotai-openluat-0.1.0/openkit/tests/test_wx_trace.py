"""Offline regression tests for wx_trace. No modem or external media."""
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from wx_trace import analyze

def log_rows(*rows):
    return ''.join(f'[XT] {key} {value}\n' for key, value in rows)

version = log_rows(('app.0.6.34',0))
crash = log_rows(('app.reset',225), ('diag.ap',5))

def state(n, video=1, wx=1):
    return log_rows(('live.call.state',n), ('live.call.wx',wx), ('live.call.video',video), ('live.call.err',0))

def sample(t, n, omit=''):
    return log_rows(*[('live.video.'+k,v) for k,v in
        [('tx',n), ('in',n+2), ('rx',n+1), ('lcd',n+10), ('at',t)] if k!=omit])

def seconds(n):
    return log_rows(('live.uptime',n*1000))

class TraceCheck(unittest.TestCase):
    def run_log(self, *parts):
        with TemporaryDirectory() as folder:
            files = []
            for i,part in enumerate(parts):
                file = Path(folder)/str(i)
                file.write_text(part, encoding='utf8')
                files.append(file)
            return analyze(files)

    def test_numeric_transport_and_policy(self):
        packet = log_rows(('diag.rtc_restricted',0), ('diag.rtc_restricted_rc',0),
                          ('diag.rtc_restricted',0), ('diag.rtc_restricted_rc',0),
                          ('live.video.owner',2), ('live.video.received_bytes',7800),
                          ('live.wire.at',2002), ('live.wire.out',1920),
                          ('live.wire.at',3060), ('live.wire.tx',31),
                          ('live.wire.account',444444), ('live.wire.partial',1),
                          ('live.video.stop',0), ('live.wire.remote',0),
                          ('live.wire.stop',1), ('live.wire.lost',0),
                          ('live.wire.close_error',0), ('live.wire.cause',4))
        a=self.run_log(version+packet)
        self.assertEqual(a['sim_policy'],[dict(restricted=0,result=0)])
        self.assertEqual([x['cause'] for x in a['close_events']],[4])
        m=a['video_windows'][0]['counters']
        self.assertEqual(m['received_bytes'],7800)
        self.assertEqual(m['transport'],[dict(at=2002,out=1920),dict(at=3060,tx=31,partial=1)])
        self.assertNotIn('444444',str(a))

    def test_cut_wire_reboot(self):
        a=self.run_log(version + seconds(50) + log_rows(('diag.rtc_restricted',1),
                       ('live.wire.remote',1), ('live.wire.stop',0)),
                       seconds(2)+log_rows(('diag.ap',4), ('diag.rtc_restricted_rc',0),
                           ('live.wire.lost',1), ('live.wire.close_error',0), ('live.wire.cause',1)))
        self.assertTrue(a['ap_hardfault_marker'])
        self.assertEqual(a['sim_policy'],[])
        self.assertEqual(a['close_events'],[])

    def test_previous_fault_and_repeated_end(self):
        first = version+crash+seconds(23)+state(2,0)+state(3,0)+state(4,0)
        last = state(4,0)+seconds(39)+state(7,0)+state(5,0)+crash+state(5,0)
        out = self.run_log(first, last)
        self.assertTrue(out['ap_assert_marker'])
        self.assertEqual(out['uptime_restarts'], [])
        self.assertEqual(out['wechat_transitions'], [
            dict(boot=0, kind='voice', states=[2,3,4,7,5],
                 connected_observed=True, last_observation='ended')])

    def test_ringing_then_restart(self):
        a = version + seconds(1040) + state(2) + state(3)
        b = seconds(58) + crash + seconds(60) + state(0) + crash
        out = self.run_log(a,b)
        self.assertEqual(out['uptime_restarts'], [
            {'boot':1, 'previous_ms':1040000, 'current_ms':58000, 'diag.ap':5, 'app.reset':225}])
        self.assertEqual(out['wechat_transitions'][0]['last_observation'],'uptime_restarted_before_end')
        self.assertFalse(out['wechat_transitions'][0]['connected_observed'])

    def test_voice_video_and_redial(self):
        text = version + seconds(7) + state(0)
        for mode in (0,1,0):
            text += ''.join(state(n,mode) for n in (2,3,4,4,4,7,5,5))
        calls = self.run_log(text)['wechat_transitions']
        self.assertEqual([r['kind'] for r in calls], ['voice','video','voice'])
        self.assertTrue(all(r['last_observation']=='ended' for r in calls))

    def test_no_wechat_inference(self):
        sample = state(2)+state(3)+state(4)
        for text in (version+sample+'[XT] live.ct.done 0\n', sample,
                     version+sample+'[XT] app.0.6.35 0\n', version+state(4,wx=0),
                     version+state(4).replace('[XT] live.call.wx 1\n','')):
            self.assertEqual(self.run_log(text)['wechat_transitions'], [])

    def test_incomplete(self):
        calls = self.run_log(version+state(2)+state(4))['wechat_transitions']
        self.assertEqual(calls[0]['last_observation'], 'trace_ended')
        self.assertTrue(calls[0]['connected_observed'])
        self.assertFalse(self.run_log(version+state(2)+state(5))['wechat_transitions'][0]['connected_observed'])

    def test_wrap_without_restart(self):
        ticks = log_rows(*[('live.uptime',x) for x in [2147483646,-2147483640,-2000,1000]])
        out = self.run_log(version+ticks+sample(-2000,10)+sample(1000,46))
        self.assertEqual(out['uptime_restarts'],[])
        self.assertEqual(out['video_windows'][0]['window_fps']['lcd'],12)

    def test_lost_counters_do_not_reuse_previous_value(self):
        out = self.run_log(version+sample(1000,4)+sample(4000,40,'lcd'))
        self.assertEqual(out['video_windows'][0]['points'],1)
        self.assertNotIn('window_fps', out['video_windows'][0])

    def test_repeated_and_truncated_summary(self):
        text = log_rows(*[('live.end.'+k,v) for k,v in zip(
            'stage ms up down play drop mic peak stale full empty'.split(),[3,2000,60,50,100,0,101,622,0,0,0])])
        out = self.run_log(version+text+text+text.split('[XT] live.end.peak')[0])
        self.assertEqual(len(out['call_samples']),1)
        self.assertEqual(out['incomplete_call_samples'],1)

    def test_online_diag_order_and_numeric_allowlist(self):
        diag = log_rows(('live.video.monitor',0), ('live.video.owner',2),
            ('live.video.target',12), ('live.video.rx_target',8),
            ('live.video.net_gap',2283), ('live.video.net_burst',62),
            ('live.video.pre_skip',289), ('live.sensor.dma',402),
            ('live.sensor.changed',0), ('live.sensor.serial',311),
            ('live.video.unknown',735))
        tail = log_rows(('live.video.stop',0), ('live.video.owner',2), ('live.video.stop',0))
        out = self.run_log(version+diag+sample(3000,4),sample(6000,40)+sample(9000,40)+tail)
        first, second = out['video_windows']
        self.assertEqual(first['counters']['sensor'],{'dma':402,'changed':0})
        self.assertEqual(first['counters']['monitor'],0)
        self.assertEqual(first['counters']['pre_skip'],289)
        self.assertEqual(first['counters']['net_gap'],2283)
        self.assertEqual(first['counters']['rx_target'],8)
        self.assertNotIn('unknown', first['counters'])
        self.assertNotIn('monitor', second['counters'])
        self.assertEqual(first['intervals'][0]['tx_submitted'],36)
        self.assertEqual(first['intervals'][1]['tx_submitted'],0)
        self.assertEqual(first['window_fps']['tx_submitted'],6)

    def test_counter_reset_inside_window(self):
        seq = sample(2000,9)+sample(5000,1)+sample(8000,13)
        w = self.run_log(version+seq)['video_windows'][0]
        self.assertTrue(w['counter_discontinuity'])
        self.assertNotIn('window_fps',w)
        self.assertNotIn('intervals',w)

    def test_monitor_does_not_cross_restart(self):
        a = version+seconds(77)+log_rows(('live.video.monitor',-1))
        b = seconds(1)+log_rows(('live.video.owner',2), ('live.video.stop',0))
        first, = self.run_log(a,b)['video_windows']
        self.assertNotIn('monitor',first['counters'])

    def test_fault_marker_is_historical_and_complete(self):
        sample = log_rows(*[('diag.prev_'+k,v) for k,v in zip(
            'slot pc line ipsr phase ms tx rx'.split(),[1,103993,366,52,15,5400,44,27])])
        out = self.run_log(version+sample+sample+sample.split('diag.prev_tx')[0])
        self.assertEqual(len(out['app_fault_markers']),1)
        self.assertEqual(out['app_fault_markers'][0]['tx'],44)
        self.assertEqual(out['uptime_restarts'],[])
        self.assertEqual(out['wechat_transitions'],[])

    def test_rates_keep_fps_distinct_from_api_and_delivery(self):
        from wx_rates import summarize
        row=dict(ms=75003,cam_ms=74000,target=12,rx_target=8,enc_ok=889,enc_error=1,
                 tx=885,send_calls=886,send_error=1,pre_skip=6,tx_skip=11,
                 dec_calls=600,dec_ok=599,rx=598,shown=597)
        info=summarize(row)
        self.assertEqual(info['tx_cadence']['percent'],98.33)
        self.assertEqual(info['sdk_accepted']['percent'],99.89)
        self.assertEqual(info['display_cadence']['percent'],99.5)
        self.assertEqual(info['decode_cadence']['percent'],99.83)
        self.assertIsNone(info['peer_received_per_accepted'])
        self.assertEqual(summarize(row,peer_received=884)['peer_cadence']['count'],884)
        for bad in (dict(shown=600),dict(tx=888),dict(send_calls=None),dict(tx_skip=-1),dict(cam_ms=80000)):
            with self.assertRaises(ValueError):
                summarize(dict(row,**bad))
        for k,v in list(row.items()):
            if k not in ('ms','target','rx_target'):row[k]=0
        info=summarize(row)
        self.assertIsNone(info['sdk_accepted']['percent'])
        self.assertIsNone(info['tx_camera_on'])
        self.assertEqual(info['tx_cadence']['percent'],0)

    def test_online_stats_do_not_assume_delivery_or_complete_a_cut_log(self):
        frame=dict(owner=2,wx=1,ms=3000,cam_ms=2500,target=12,rx_target=8,
                   enc_ok=30,enc_error=0,tx=30,send_calls=30,send_error=0,pre_skip=0,
                   tx_skip=0,dec_calls=24,dec_ok=24,rx=24,shown=24)
        log=version+log_rows(*[('live.video.'+k,v) for k,v in frame.items()])
        self.assertNotIn('rates',self.run_log(log)['video_windows'][0])
        log+=log_rows(('live.video.stop',0))
        report=self.run_log(log)['video_windows'][0]['rates']
        self.assertEqual(report['tx_cadence']['fps'],10)
        self.assertEqual(report['tx_camera_on']['fps'],12)
        self.assertIsNone(report['peer_cadence'])

if __name__ == '__main__':
    unittest.main()
