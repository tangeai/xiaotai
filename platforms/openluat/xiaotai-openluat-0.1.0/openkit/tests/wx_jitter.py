"""Offline cadence controls for the ARM application. The 456 arrivals are synthetic.
No hardware, network, account or user media. Run after openkit.py update."""
import json,sys,random,hashlib
from media_contract import media_contract
from pathlib import Path
if not __debug__ or len(sys.argv)!=3:raise SystemExit('wx_jitter.py <work/FW> <version>')
fw=Path(sys.argv[1]);ver=sys.argv[2]
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
pin=sha(fw/'dist'/ver/'xiaotai-app.bin')
assert json.loads((fw/'dist'/ver/'app.json').read_bytes())['sha256']==pin
obs=dict(net_stalls=27,net_burst=64,**{'in':456})
import ui_replay as ui
import behavior_replay,wx_audio_replay,wx_video_replay
entry=behavior_replay.check(ui.m,ui.sym,ui.hook)
wx_audio_replay.check(ui)
v=wx_video_replay.check(ui,entry)
lab=fw/'ui-replay'/ver
def step(t,queued):
    ui.now+=5
    if t%100==0:v.inject()
    v.step(queued,False)
v.start(801)
for n in range(0,1000,5):step(n,0)
gates=[]
# The adaptive budget observes groups of 12 frames. Following six
# seconds of hard backpressure, it probes 9 -> 10 -> 11 -> 12 fps.
# Assert the first three seconds AND the steady recovery separately.
adaptive=media_contract(ver)>=(0,6,69)
levels=(0,19501,28672,32525,0,0,0,0,0) if adaptive else (0,19501,28672,32525,0)
for slot,q in enumerate(levels):
    started=ui.now
    a=len(v.sent);b=len(v.drawn)
    for n in range(0,3000,5):step(n,q)
    pair=(len(v.sent)-a,len(v.drawn)-b)
    gates.append(dict(artificial_queue_bytes=q,duration_ms=3000,sdk_submissions=pair[0],ui_submissions=pair[1]))
    print('constant queue',gates[-1],flush=True)
    if not adaptive or slot<4:
        assert pair==(0 if q>=28672 else 36,24),pair
    else:
        assert pair[1]==24, pair
        times=v.sent[a:]
        # Timely restart, no stale catch-up or catch-up bursts.
        assert times and 0<=times[0]-started<=125,(slot,times[:2],started)
        assert all(75<=y-x<=120 for x,y in zip(times,times[1:])),(slot,times)
        if slot==4: assert 27<=pair[0]<=36,pair
        if slot in (5,6): assert gates[-2]['sdk_submissions']-1<=pair[0]<=37,pair
        if slot>=7: assert pair==(36,24),pair
        gates[-1]['resume_ms']=times[0]-started
        gates[-1]['tx_gaps_ms']=sorted({y-x for x,y in zip(times,times[1:])})
v.stop()
count=obs['in']
start=305
duration=48555
dmax=duration-5
def distribute(g,ticks):
    return [((i+1)*ticks//g-i*ticks//g)*5 for i in range(g)]
def schedule(seed):
    unusual=[]
    if seed is not None:
        # Illustrative gaps constrained only by the two counts and rounded max.
        # Their exact sizes and order were not in the trace, so vary the order.
        ng=obs['net_stalls']
        uncommon=[(50+round(i*26/(ng-1)))*5 for i in range(ng)]
        unusual=uncommon+[10]*obs['net_burst']
    gaps=distribute(count-1-len(unusual),(dmax-start-sum(unusual))//5)+unusual
    if seed is not None:random.Random(seed).shuffle(gaps)
    ts=[start]
    for g in gaps:ts.append(ts[-1]+g)
    assert ts[-1]==dmax and len(ts)==count
    return ts,gaps
def pass_rx(seed):
    arrivals,gaps=schedule(seed)
    assert all(0<g<500 for g in gaps)
    if seed is not None:
        assert sum(g>=250 for g in gaps)==27 and sum(g<20 for g in gaps)==64 and max(gaps)==380
    epoch=901+(seed or 0)
    v.start(epoch)
    index=0;initial=ui.now;pub=[]
    for t in range(5,duration+1,5):
        ui.now+=5
        if index<len(arrivals) and t==arrivals[index]:
            v.inject(pts=(initial+index*106)&0xffffffff);index+=1
        last=len(v.drawn)
        v.step(0,False)
        if len(v.drawn)>last:pub.append(t)
    gen,tx,rx,drops=v.snapshot()
    assert (gen,tx,rx,index)==(epoch,len(v.sent),len(v.drawn),count)
    assert len(pub)==rx and drops<=count-rx
    v.stop()
    row=dict(seed=seed,frames_in=index,virtual_ms=duration,max_input_gap_ms=max(gaps),long_gaps=sum(g>=250 for g in gaps),short_gaps=sum(g<20 for g in gaps),ui_submissions=rx,ui_fps=round(rx*1000/duration,3),max_submit_gap_ms=max(b-a for a,b in zip(pub,pub[1:])),gaps_over_250ms=sum(b-a>250 for a,b in zip(pub,pub[1:])), tx=tx)
    print('Synthetic RX control',row,flush=True)
    return row
jitter=[pass_rx(seed) for seed in (None,11,22,33,44,55)]
assert jitter[0]['ui_fps']>=7.90
for x in jitter[1:]:
    assert 7.55<=x['ui_fps']<=8.01, x
    assert 0<x['gaps_over_250ms']<=15, x
result=dict(app_version=ver,app_sha256=pin,limits="Application ARM binary, mocked hardware, no real network or runtime durations. The imposed queue levels and jitter schedules are not measured traces.",constant_queue=gates,synthetic_arrivals=jitter)
(lab/'wx-jitter.json').write_text(json.dumps(result,indent=2)+'\n',encoding='utf8')
