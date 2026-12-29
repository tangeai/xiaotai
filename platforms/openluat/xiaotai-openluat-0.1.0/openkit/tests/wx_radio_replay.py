"""Test the real ARM video task against an artificial byte-limited sink.
All images, delivery times and rates are modeled. No device, network or audio.
Run python -B tests/wx_radio_replay.py WORK/FW VERSION after openkit.py update.
"""
import sys, json, hashlib, struct
from pathlib import Path
from types import SimpleNamespace

if not __debug__ or len(sys.argv)!=3:raise SystemExit("wx_radio_replay.py FW VERSION")
fw=Path(sys.argv[1]);ver=sys.argv[2]
import ui_replay as ui
import behavior_replay,wx_audio_replay,wx_video_replay
entry=behavior_replay.check(ui.m,ui.sym,ui.hook)
wx_audio_replay.check(ui)
hook=ui.hook
job=None
def pending():
    j=job
    j.ack=[p for p in j.ack if p[0]>ui.now]
    n=sum(p[1] for p in j.ack)
    j.peak=max(j.peak,n)
    assert n<=32768
    return n

def wrap(pos,fn):
    def update(*args):
        j=job
        if j is None:return fn(*args)
        tag=fn.__name__
        if tag=='buffer_used':
            ui.m.u.mem_write(args[2],struct.pack('<I',pending()))
            return 0
        if tag=='opened':
            rc=fn(*args)
            if j.q:ui.now+=34
            j.q=args[2]
            return rc
        if tag=='encode':
            target=(ui.now-j.t0)//65
            if target<=j.slot:return 1
            j.slot=target
            j.stamp=j.t0+65*target
            rc=fn(*args)
            j.n=7440+160*(j.q-20)
            ui.m.u.mem_write(args[0]+4,struct.pack('<I',j.n))
            ui.m.u.mem_write(args[0]+20,struct.pack('<I',1000*(ui.now-j.stamp)))
            ui.now+=31
            j.slot=(ui.now-j.t0)//65
            j.enc+=1
            return rc
        if tag=='send':
            sid,fmt,flags,_,stamp,n=struct.unpack('<4B2I',ui.m.u.mem_read(args[2],12))
            assert (sid,fmt,flags,stamp,n)==(1,65,1,j.stamp&0xffffffff,j.n)
            assert stamp>j.last and pending()+n<=32768
            j.last=stamp
            j.end=max(j.end,ui.now)+(n+j.capacity-1)//j.capacity
            j.ack.append((j.end+j.delayed,n))
            pending()
            j.tx.append((ui.now,n,j.q))
            ui.now+=7
            return n
        if tag=='decode':
            rc=fn(*args);ui.now+=25
            return rc
        return fn(*args)
    hook(pos,update)
ui.hook=wrap
v=wx_video_replay.check(ui,entry)
ui.hook=hook
def scenario(key,cap,delay):
    global job
    j=job=SimpleNamespace(t0=ui.now,slot=-1,q=0,end=0,last=0,enc=0,tx=[],ack=[],peak=0,capacity=cap,delayed=delay)
    v.start(key)
    arrival=j.t0
    while ui.now-j.t0<40500:
        ui.now+=4
        if ui.now>=arrival:
            v.inject(pts=arrival&0xffffffff);arrival+=106
        v.step(0,False)
    elapsed=ui.now-j.t0
    tx=len(j.tx);rx=len(v.drawn)
    assert tx<=j.enc and tx>0 and rx>0
    assert 0<tx*1000/elapsed<12.1 and 7.3<rx*1000/elapsed<8.1
    row=dict(capacity_bytes_per_ms=cap,ack_ms=delay,elapsed_ms=elapsed,peak_queued_bytes=j.peak,
             submitted=tx,encoded=j.enc,submitted_fps=round(1000*tx/elapsed,3),
             displayed_fps=round(1000*rx/elapsed,3),mean_q=round(sum(s[2] for s in j.tx)/tx,2),
             submitted_mean_bytes=round(sum(s[1] for s in j.tx)/tx,2))
    v.stop()
    job=None
    print(row,flush=True)
    return row

results=[scenario(948,118,25),scenario(949,64,40),scenario(950,55,85),scenario(951,118,25)]
assert results[0]['submitted_fps']>=11.2 and results[-1]['submitted_fps']>=11.2
pin=hashlib.sha256((fw/'dist'/ver/'xiaotai-app.bin').read_bytes()).hexdigest()
evidence=dict(version=ver,sha256=pin,synthetic=True,
    assumptions="JPEG bytes = 7440 + 160*(Q-20), 65ms DMA, 31ms encode, 25ms decode, 7ms send. Whole-frame ACK. Capacity excludes audio & headers. Not a link or camera measurement.",
    results=results)
(fw/'ui-replay'/ver/'wx-radio.json').write_text(json.dumps(evidence,indent=2)+'\n',encoding='utf8')
