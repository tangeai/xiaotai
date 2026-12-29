"""Inject pre/post encode queue occupancy into the actual ARM application.
CPU times and queue levels here are synthetic. No network or user media.
Run python -B tests/wx_drain_replay.py <work/FW> <version>."""
import hashlib
import json
from pathlib import Path
import struct
import sys
from types import SimpleNamespace

if not __debug__ or len(sys.argv)!=3:
    raise SystemExit("wx_drain_replay.py FW VERSION")
fw=Path(sys.argv[1])
ver=sys.argv[2]
import ui_replay as ui
import behavior_replay, wx_audio_replay, wx_video_replay
entry=behavior_replay.check(ui.m,ui.sym,ui.hook)
wx_audio_replay.check(ui)
hook=ui.hook
job=None
def wrap(pos,fn):
    def timed(*args):
        if job is None:
            return fn(*args)
        if fn.__name__=='encode':
            assert not job.issued
            job.t=ui.now
            rv=fn(*args)
            assert rv==0
            job.issued=True
            job.n+=1
            ui.now+=23
            return rv
        if fn.__name__=='buffer_used':
            result=fn(*args)
            if job.issued:
                assert not result
                ui.m.u.mem_write(args[2],struct.pack('<I',job.post))
            return result
        if fn.__name__=='send':
            assert job.issued and job.post<28672
            after=ui.now
            ui.now=job.t
            try:return fn(*args)
            finally:ui.now=after
        return fn(*args)
    hook(pos,timed)
ui.hook=wrap
v=wx_video_replay.check(ui,entry)
ui.hook=hook
def step(ms,pre,post=None):
    ui.now+=ms
    job.issued=False
    job.post=pre if post is None else post
    x,y=job.n,len(v.sent)
    v.step(pre,False)
    return job.n-x,len(v.sent)-y
def first():
    for _ in range(20):
        if step(100,0)==(1,1):return
    raise AssertionError('Camera startup')
def second_frame():
    assert step(100,6080)==(1,1)
def short_retry():
    second_frame()
    assert step(100,12160)==(0,0)
    assert step(14,0)==(1,1)
v.start(831)
job=SimpleNamespace(issued=False,n=0,t=0,post=0)
first()
short_retry()
short_retry()
# Only the third transient can overlap. The second queue read admits a
# frame only if the radio actually drained at least 801 bytes.
second_frame()
assert step(100,12160,9000)==(1,1)
assert step(100,0)==(1,1)
second_frame()
assert step(100,12160,12000)==(1,0)
assert step(100,0)==(1,1)
# Backoff on failure, followed by another trial after the timer.
short_retry()
for _ in range(3):
    v.inject()
    assert step(130,32000)==(0,0)
assert step(1250,0)==(1,1)
second_frame()
assert step(100,12160,0)==(1,1)
assert job.n==len(v.sent)+1
assert len(v.drawn)>=3 and len(set(v.sent))==len(v.sent)
v.stop()
v.start(832)
first()
short_retry()
v.stop()
pin=hashlib.sha256((fw/'dist'/ver/'xiaotai-app.bin').read_bytes()).hexdigest()
info=dict(version=ver,sha256=pin,mode='synthetic',encode_ms=23,early_success=2,
          failed_probe_dropped=1,high_queue_not_encoded=3,backoff=True,reset=True)
(fw/'ui-replay'/ver/'wx-drain.json').write_text(json.dumps(info,indent=2)+'\n',encoding='utf8')
print("PASS",ver,"WX ARM post-encode queue gate, recovery, hard stop, new call")
