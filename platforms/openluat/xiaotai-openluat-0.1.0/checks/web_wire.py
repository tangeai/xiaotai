"""Link-level VIEW test. Only DMA, RTOS and the final SDK send are doubles.
No real samples, servers or devices are opened. Verify actual A-law bytes,
subscription gating, mute, stale controls, repeated start and close.
"""
import sys,types,math,struct,hashlib
from pathlib import Path
q=Path(__file__).resolve().parent
tests=q.parent/'openkit/tests'
sys.path.insert(0,str(tests))
ui=types.ModuleType('webwire')
front=(tests/'ui_replay.py').read_text(encoding='utf8').split("if __name__=='__main__' and '--hm'")[0]
exec(compile(front,'air_view_audio','exec'),ui.__dict__)
print('image',hashlib.sha256(ui.image).hexdigest())
from hm_replay import Bench
from peer_audio import Loop
for k in ('vPortEnterCritical','vPortExitCritical'):
    if k in ui.sym:ui.hook(ui.sym[k],ui.null)
b=Bench(ui)
tap=ui.hook
PAIR=ui.sym['xt_pcm_read_pair']&~1
level=[0];samples=[0]
def intercept(target,cb):
    if target&~1==PAIR:
        def read(p,dac,ts,r):
            cb(p,dac,ts,r)
            samples[0]+=1
            ui.u.mem_write(p,struct.pack('<320h',*[round(level[0]*math.sin(math.pi*i/16)) for i in range(320)]))
        return tap(target,read)
    return tap(target,cb)
ui.hook=intercept
pre='--previous' in sys.argv
def rms(s):return math.sqrt(sum(v*v for v in s)/len(s))
class Web(Loop):
    def run(self,pump,retries,playback,jobs,decode):
        self.baseline=self.active.copy()
        self.owner=4
        def tick():
            assert not self.call('calls_audio_step',self.owner,self.gen)
            if jobs:pump()
            self.now.now+=20
        count=0
        for self.gen,x in enumerate((220,760,0,31000,220),600):
            level[0]=x
            self.sent.clear()
            assert not jobs and not self.call('calls_audio_start',self.owner,self.gen)
            for i in range(3):tick()
            assert not self.sent
            self.controls(1,0)
            for i in range(4):tick()
            assert not self.sent
            self.controls(1,1)
            for i in range(22):tick()
            assert len(self.sent)==22
            assert all(v[0]-u[0]==20 for u,v in zip(self.sent,self.sent[1:]))
            assert self.call('calls_audio_set_session_controls',self.owner,self.gen-1,1,0,0)
            tick();assert len(self.sent)==23
            self.controls(0,1)
            for i in range(5):tick()
            assert len(self.sent)==23
            self.controls(1,1)
            for i in range(4):tick()
            assert len(self.sent)==27
            self.controls(1,0)
            for i in range(3):tick()
            assert len(self.sent)==27
            wire=[decode(c) for frame in self.sent[10:22] for c in frame[3]]
            assert len(wire)==12*160
            peak=max(map(abs,wire))
            r=rms(wire)
            print('LIVE stream 10',x,'decoded RMS',round(r,1),'peak',peak,'wire packets',len(self.sent),flush=True)
            if not x:assert peak<=8
            if not pre and x:
                assert r>1650 and r<3200 and peak<25000
            if pre and 0<x<1000:assert r<650
            count+=len(self.sent)
            assert not self.call('calls_audio_stop',self.owner,self.gen)
            assert not jobs and self.active==self.baseline
        assert samples[0]==count==135,(samples,count)
Web(b).test()
print('PASS 5 LIVE sessions, 135 stream-10 packets, A-law DSP and mute/subscribe/re-entry')
