"""Derive cadence from numeric snapshots only. No remote presentation inference."""
from pathlib import Path
import argparse, json, sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from wx_trace import rows, analyze
from wx_rates import summarize
FIELDS = 'tx in rx at byte_count screen q_now queue_now tx_skip'.split()

def collect(paths):
    series, active, point = [], [], {}
    for key, val in rows(paths):
        if key == 'live.video.owner':
            active, point = [], {}
        elif key == 'live.video.stop':
            series.append(active)
            active, point = [], {}
        elif key.startswith('live.video.'):
            k = key[11:]
            if k=='tx': point = {}
            if k in FIELDS: point[k]=val
            if all(s in point for s in FIELDS):
                active.append(point.copy())
                point={}
    return series

def intervals(points):
    seq=[]
    for a,b in zip(points,points[1:]):
        ms=(b['at']-a['at'])&0xffffffff
        if not 1<=ms<86400000:continue
        values={k:b[k]-a[k] for k in ('tx','in','rx','screen','byte_count','tx_skip')}
        if min(values.values())<0:raise ValueError('Counter reset within session')
        fps={k+'_fps':round(values[k]*1000/ms,3) for k in ('tx','in','rx','screen')}
        seq.append(dict(ms=ms,**values,**fps,q_end=b['q_now'],queued_end_bytes=b['queue_now'],
                        bytes_per_tx=round(values['byte_count']/values['tx'],1) if values['tx'] else None))
    return seq

def digest(paths):
    observations = analyze(paths)
    movies=[r for r in observations['video_windows'] if r.get('completed')]
    series=collect(paths)
    if len(movies)!=len(series):raise ValueError('Check trace continuity')
    out=[]
    for w,points in zip(movies,series):
        c=w['counters']
        schedule=intervals(points)
        sample=dict(complete_snapshots=len(points),intervals=schedule)
        have=[j for j in schedule if j['ms']>=2000]
        if have:
            ms=sum(x['ms'] for x in have)
            sample.update(sampled_ms=ms,minimum_interval_ms=min(x['ms'] for x in have),
                          maximum_interval_ms=max(x['ms'] for x in have))
            for key in ('tx','in','rx','screen'):
                sample[key+'_fps']=dict(minimum=min(j[key+'_fps'] for j in have),
                                        weighted_mean=round(1000*sum(x[key] for x in have)/ms,3),
                                        maximum=max(j[key+'_fps'] for j in have))
        result={'after_first_snapshot':sample}
        targets=dict(target=12,rx_target=8)
        if not all(c.get(k,v)==v for k,v in targets.items()):raise ValueError('Different frame-rate configuration')
        result['targets_inferred_from_profile']=[k for k in targets if k not in c]
        result['rates']=summarize({**targets,**c})
        if c.get('tx') and c.get('ms'):
            result['submitted_mean_bytes']=round(c['bytes']/c['tx'],2)
            result['submitted_payload_kbps']=round(8*c['bytes']/c['ms'],2)
            result['theoretical_12fps_payload_kbps']=round(96*c['bytes']/c['tx']/1000,2)
        if c.get('in') and c.get('ms'):
            result['received_fps']=round(c['in']*1000/c['ms'],3)
            result['received_payload_kbps']=round(8*c['received_bytes']/c['ms'],2)
        if c.get('jpeg_count'):
            result['encoded_mean_bytes']=round(c['jpeg_sum']/c['jpeg_count'],2)
            result['encoded_in_4000_5800_pct']=round(100*c['jpeg_in_band']/c['jpeg_count'],2)
        if c.get('dec_calls') and 'rx_age_total' in c:
            result['mean_age_to_decode_ms']=round(c['rx_age_total']/c['dec_calls'],1)
        out.append(result)
    return dict(versions=observations['versions'],board_loopback=observations['local_test_trace'],
                method='Only complete windows. All seconds include warm-up. Camera-on excludes initial start and disabled periods. Steady intervals use adjacent snapshots >= 2 s and exclude time before the first one. Nonuniform samples cannot prove every second. Screen is the completed display counter. SDK acceptance is not phone delivery. Payload excludes headers and audio.',
                windows=out,call_samples=observations['call_samples'],uptime_restarts=observations['uptime_restarts'])

if __name__=='__main__':
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument('logs',nargs='+',type=Path)
    print(json.dumps(digest(cli.parse_args().logs),indent=2))
