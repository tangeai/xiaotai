"""Loudspeaker/room stress for the actual release ARM path. Artificial
waveforms only. No assumptions about SPL or ASR: these are regression probes."""
from ai_acoustic import source
from duplex_routes import u,lease,api,capture,io,clock,w,report
from arm_echo import digest,energy
from random import Random
from struct import Struct
from math import sin,pi
import sys
N=320
pcm=Struct('<320h')
assert __debug__
def room_test(seed,delay,coupling,clip,near_amp,changing,speaker=10):
    total,first,last,finish=153,82,111,130
    n=total*N
    rnd=Random(seed)
    src=source(seed,n,11200)
    src[finish*N:]=[0]*(n-finish*N)
    # Pauses and fast changes in playback loudness. No near sound before
    # 'first', and a deliberately quiet dry region after the echo dies.
    for i in range(0,finish*N):
        if 22<=i//N<25 or 51<=i//N<53:src[i]=0
        elif 33<=i//N<44:src[i]//=3
    talk=source(seed+24,n,near_amp)
    near=[v if first*N<=i<last*N or i>=146*N else 0 for i,v in enumerate(talk)]
    room=[];raw=[];prev=slow=0.
    for i,v in enumerate(src):
        # A clipped, band-limited transducer, asymmetric positive/negative
        # slopes and early reflections. Vary acoustic path part way through.
        hi=max(-int(clip*.82),min(clip,v))
        prev=.42*prev+.58*hi
        slow=.92*slow+.08*prev
        room.append(prev-slow+0.11*abs(prev))
        lag=delay+(int(4*sin(i*.00068)) if changing else 0)
        echoes=sum(room[i-lag-k]*a for k,a in ((0,1),(28,-.49),(99,.37),(442,.24),(847,-.14),(1310,.10),(1941,.058),(2733,-.038)) if i>=lag+k)
        echo=coupling*echoes*(1.5 if changing and 44*N<=i<63*N else 1.)
        raw.append(round(max(-32000,min(32000,echo+near[i]+rnd.randint(-40,40)+11))))
    pos=[0]
    def pair(mic,dac,at,*_):
        k=pos[0];u.mem_write(mic,pcm.pack(*raw[k:k+N]));u.mem_write(dac,pcm.pack(*src[k:k+N]))
        w(at,clock[0]);pos[0]+=N
    gains=[]
    io['xt_pcm_read_pair']=pair
    io['xt_pcm_gain']=lambda sp,mic,adc,*_:gains.append((sp,mic,adc))
    report.clear()
    assert api('acquire',1,lease)==api('prepare_session',lease,speaker,8)==0
    out=[]
    for k in range(total):out.extend(pcm.unpack(capture('record_20ms')))
    assert api('stop',lease)==api('release',lease)==0
    assert report['live.aec.errors']==report['live.aec.resets']==0
    assert out[146*N:]==raw[146*N:]
    def mad(t):
        avg=sum(t)/len(t)
        return sum(abs(v-avg) for v in t)/len(t)
    def loud(k):return mad(out[k*N:(k+1)*N])>55
    def g(i,j):
        a=near[i*N:j*N];b=out[i*N:j*N]
        return round(sum(x*y for x,y in zip(a,b))/max(1,energy(a)),3)
    pre=sum(loud(k)for k in range(first))
    post=sum(loud(k)for k in range(last+3,146))
    onset=next(((k-first)*20 for k in range(first,last) if loud(k) and g(k,k+1)>.3),580)
    solo=round(mad(raw[:first*N]))
    result=(seed,delay,coupling,solo,gains[-1][0],pre,post,g(first,last),onset,report['live.aec.ai_sent'])
    print('case',*result,flush=True)
    return result
if __name__=='__main__':
    print('Air AI loud + room test (identical mic and DAC waveforms regardless of volume mapping)',digest,flush=True)
    print('seed lag scale micMAD outputCtrl falsePre/82 falsePost/32 nearGain onsetMs passedMAD',flush=True)
    # Controls are observed only. Keep EXACTLY the same source and echo
    # at the ADC in both binaries so the lower DAC limit cannot mask errors.
    cases=[(117,358,.075,9500,3100,False),(145,319,.10,6900,3000,True),
           (200,356,.18,4700,4100,True),(76,359,.30,5400,5100,True),
           (102,336,-.39,4300,5800,False),(128,294,.46,4500,6400,True),
           (392,712,.29,6700,5000,True),(333,93,.13,5800,3100,False)]
    rows=[room_test(*a) for a in cases]
    print('summary: pre',sum(x[5] for x in rows),'of',82*len(rows),'post',sum(x[6] for x in rows),'of',32*len(rows),
          'min_gain',min(x[7]for x in rows),'max_onset',max(x[8]for x in rows),flush=True)
    if '--baseline' not in sys.argv:
        assert all(x[4]==50 and x[5]==x[6]==0 for x in rows),rows
        assert all(.70<=x[7]<=1.28 and x[8]<=140 for x in rows),rows
        print('Maximum AI playback control, loudspeaker-only and double talk passed',flush=True)
