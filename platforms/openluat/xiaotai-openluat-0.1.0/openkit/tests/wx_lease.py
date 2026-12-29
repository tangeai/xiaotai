"""Exercise the real Thumb video task against an artificial two-slot DMA camera.
Supply a prepared FW directory and a version. Time costs are *assumptions* to
stress ordering, not measurements of any silicon or actual phone traffic.
"""
import sys, json, struct, hashlib
from pathlib import Path
from types import SimpleNamespace
if not __debug__ or len(sys.argv)!=3:raise SystemExit('wx_lease.py WORK/FW VERSION')
fw=Path(sys.argv[1]);ver=sys.argv[2]
import ui_replay as ui
import behavior_replay, wx_audio_replay, wx_video_replay
entry=behavior_replay.check(ui.m,ui.sym,ui.hook)
wx_audio_replay.check(ui)
cur=None
install=ui.hook
def substitute(pos,fn):
    def timed(*args):
        if cur is None:
            return fn(*args)
        kind=fn.__name__
        if kind=='encode':
            slot=(ui.now-cur.zero)//65
            if slot<=cur.used:
                cur.misses+=1
                return 1
            cur.stamp=cur.zero+slot*65
            cur.used=slot
            rv=fn(*args)
            age=ui.now-cur.stamp
            assert 0<=age<65
            ui.m.u.mem_write(args[0]+20,struct.pack('<I',age*1000))
            cur.age.append(age)
            ui.now+=cur.enc+(23 if len(cur.age)%41==0 else 0)
            # The sensor cannot publish another slot during a lease.
            cur.used=(ui.now-cur.zero)//65
            if cur.used>slot:cur.overlaps+=1
            return rv
        if kind=='send':
            # The unmodified fixture checks timestamps against now-2. Check
            # the app supplied the actual sensor tick, then adapt its clock.
            _,_,_,_,stamp,_=struct.unpack('<4B2I',ui.m.u.mem_read(args[2],12))
            assert stamp==(cur.stamp&0xffffffff)
            assert not cur.sent or cur.sent[-1]<cur.stamp
            cur.sent.append(cur.stamp)
            end=ui.now+cur.send+(17 if len(cur.sent)%37==0 else 0)
            ui.now=cur.stamp+2
            try:rv=fn(*args)
            finally:ui.now=end
            cur.done.append(end)
            return rv
        if kind=='decode':
            rv=fn(*args);ui.now+=cur.dec
            return rv
        if kind=='display' and args[0]:
            rv=fn(*args);cur.lcd.append(ui.now);return rv
        if kind=='wait' and 1<=args[1]<=5:
            cur.delay=args[1]
        return fn(*args)
    install(pos,timed)
ui.hook=substitute
v=wx_video_replay.check(ui,entry)
ui.hook=install

def run(index,enc,dec,send):
    global cur
    start=ui.now
    v.start(index)
    cur=SimpleNamespace(zero=start,used=-1,enc=enc,dec=dec,send=send,
                        lcd=[],age=[],sent=[],done=[],delay=5,misses=0,overlaps=0)
    arrivals=0;dt=0
    while ui.now-start<32000:
        ui.now+=cur.delay
        while ui.now-start>=106*arrivals+(265 if arrivals%17==7 else 0):
            v.inject(pts=(start+106*arrivals)&0xffffffff)
            arrivals+=1
        v.step(340,False)
    last=ui.now-start
    assert len(cur.done)==len(v.sent)==len(cur.age) and len(cur.lcd)==len(v.drawn)
    def gap(l):return max((y-x for x,y in zip(l,l[1:])),default=0)
    def count(l):return sum(k>=start+2000 for k in l)
    tx,rx=count(cur.done),count(cur.lcd)
    rate=lambda n:round(1000*n/(last-2000),3)
    row=dict(encode_cost_ms=enc,decode_cost_ms=dec,send_cost_ms=send,elapsed_ms=last,
             tx_steady_fps=rate(tx),rx_steady_fps=rate(rx),tx_gap_ms=gap(cur.done),
             rx_gap_ms=gap(cur.lcd),queue_max_age_ms=max(cur.age),capture_polls_empty=cur.misses,
             captured=len(cur.sent),leases_overlapped=cur.overlaps)
    assert 0<rate(tx)<=12.1 and 0<rate(rx)<=8.1
    assert all(y-x>=65 for x,y in zip(cur.sent,cur.sent[1:]))
    cur=None
    v.stop()
    print('DMA lease model',row,flush=True)
    return row
rows=[run(800+i,*costs) for i,costs in enumerate(((15,14,4),(19,23,7),(23,27,8),(28,31,10),(35,35,12)))]
image=fw/'dist'/ver/'xiaotai-app.bin'
out=dict(version=ver,sha256=hashlib.sha256(image.read_bytes()).hexdigest(),rows=rows,
         scope='Artificial 65 ms camera, costs in virtual ms, no user media or network. First two seconds excluded from rates. Distinct source timestamps checked.')
(fw/'ui-replay'/ver/'wx-lease.json').write_text(json.dumps(out,indent=2)+'\n',encoding='utf8')
