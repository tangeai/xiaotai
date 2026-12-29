"""Compare two sanitized wx_trace JSON reports. Keep phone observations separate."""
from pathlib import Path
import argparse
import json


def one(trace):
    if trace['local_test_trace']:
        raise ValueError("Use a pair of real calls")
    if len(trace['versions'])!=1:
        raise ValueError("Mixed application versions")
    if any(trace.get(k) for k in ('uptime_restarts','app_fault_markers',
                                  'exception_reset_marker','ap_assert_marker','ap_hardfault_marker')):
        raise ValueError("Review resets or faults before comparing calls")
    windows=trace['video_windows']
    if not windows or not windows[-1]['completed']:
        raise ValueError("No final video counters")
    c=windows[-1]['counters']
    t=c['ms']
    if c['stop'] or not (t>0 and c['send_calls']>=c['tx']>0 and c['dec_ok']>=c['shown']>=0):
        raise ValueError("Incomplete or inconsistent video counters")
    result=dict(version=trace['versions'][0],duration_ms=t,
                bytes_per_frame=round(c['bytes']/c['tx'],2),
                jpeg_kbps=round(c['bytes']*8/t,2),
                sdk_accept_pct=round(c['tx']*100/c['send_calls'],2),
                sdk_fps=round(c['tx']*1000/t,3),
                display_fps=round(c['shown']*1000/t,3),
                encoded_frames=c['jpeg_count'],skipped_before_encode=c['pre_skip'],
                audio_priority_deferrals=c['qos'],queue_deferrals=c['held'],
                queue_peak_bytes=c['backlog'],min_quality=c['q_min'],
                end_quality=c['q_now'],quality_changes=c['q_changes'])
    if 'q_sum' in c:
        count=c['jpeg_count']
        if not (count>0 and c['q_min']*count<=c['q_sum']<=c['q_max']*count and
                0<=c['at_min']<=count and 0<=c['detail']<=count and
                c['soft_wait']-c['short_drain']-c['soft_miss'] in (0,1)):
            raise ValueError("Inconsistent queue or quality counters")
        result.update(mean_quality=round(c['q_sum']/count,2),
                      at_q9_pct=round(c['at_min']*100/count,2),
                      detail_target_pct=round(c['detail']*100/count,2),
                      early_drains=c['short_drain'],waits=c['soft_wait'],
                      unresolved_waits=c['soft_miss'])
        if 'at_q20' in c:
            if not (0<=c['at_q20']<=count and 0<=c['at_nine']<=c['rate_cut']<=count):
                raise ValueError("Inconsistent frame rate counters")
            result.update(at_q20_or_above_pct=round(c['at_q20']*100/count,2),
                          reduced_cadence_pct=round(c['rate_cut']*100/count,2),
                          nine_fps_target_pct=round(c['at_nine']*100/count,2),
                          rate_changes=c['rate_adjust'])
    return result


def compare(first,second):
    a=one(first)
    b=one(second)
    return dict(before=a,after=b,
                delta_bytes_per_frame_pct=round((b['bytes_per_frame']/a['bytes_per_frame']-1)*100,2),
                delta_sdk_fps=round(b['sdk_fps']-a['sdk_fps'],3),
                delta_display_fps=round(b['display_fps']-a['display_fps'],3))


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('before',type=Path)
    p.add_argument('after',type=Path)
    a=p.parse_args()
    print(json.dumps(compare(json.loads(a.before.read_bytes()),json.loads(a.after.read_bytes())),indent=2))
