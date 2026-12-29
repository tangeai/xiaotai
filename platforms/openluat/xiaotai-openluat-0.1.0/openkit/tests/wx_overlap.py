"""Paired WeChat uplink test on the release ARM image. Never reads a device.
Use the same synthetic near sequence alone and during an independent far
sequence. Quantify projected near level relative to dry and far-only noise.
No assertion about the user's actual loudspeaker or WeChat postprocessing."""
from duplex_routes import m,u,sym,lease,api,capture,io,clock,w,report
from arm_echo import digest,energy
from duplex_signals import band,dot
from math import log10,sqrt,cos,sin,pi
from random import Random
from struct import Struct
import sys
assert __debug__
N=320
pcm=Struct('<320h')
def db(n,d):return round(20*log10(max(1e-6,abs(n)/max(d,1e-6))),2)
def rms(x):return sqrt(energy(x)/len(x))
def isolate(amp):
    a,b=0x0c600000,0x0c600400
    # Fixed post-canceller signal with and without render. Hardware/driver
    # are absent. This isolates the leveler's contribution to the difference.
    v=[round(amp*sin(i*2*pi*650/16000))for i in range(N)]
    m.call('wx_voice_reset')
    def block(far):
        u.mem_write(a,pcm.pack(*v));u.mem_write(b,pcm.pack(*far))
        m.call('wx_voice_before_aec',a)
        m.call('wx_voice_process',a,b,8)
        return list(pcm.unpack(u.mem_read(a,640)))
    dry=[rms(block([0]*N)) for i in range(18)]
    wet=[rms(block([3000 if i%9<4 else -3000 for i in range(N)]))for j in range(18)]
    after=[rms(block([0]*N))for i in range(12)]
    print('leveler',amp,round(dry[-1]),round(wet[-1]),db(wet[-1],dry[-1]),db(after[-1],dry[-1]),flush=True)
    return db(wet[-1],dry[-1])
def encode(x):
    mask=0x55 if x<0 else 0xD5
    v=(-x-1 if x<0 else x)>>3
    s=(v|31).bit_length()-5
    return (0x7f if s>=8 else (s*16|((v>>max(s,1))&15)))^mask
def signed(v):return (v+32768)%65536-32768
decode=[signed(m.call('demo_g711_alaw_decode_sample',i))for i in range(256)]
for k in [-32768,-32767,-555,-93,0,1,30,556,1916,31045,32767]:
    assert m.call('demo_g711_alaw_encode_sample',k&0xffffffff)==encode(k)
def alaw(v):return [decode[encode(int((x+y)/2))]for x,y in zip(v[::2],v[1::2])]
def probe(video,amp,gain,clip,delay,seed,extended=False):
    r=Random(seed)
    n=46;cnt=243 if extended else 214;start=48;double=144;end=226 if extended else 197
    # Independent band-limited voice-band sources, not a recording.
    near0=band(r,n*N,5000)
    a=[0,0]+near0+[0,0]
    smooth=[sum(c*v for c,v in zip((1,4,6,4,1),a[i:i+5])) for i in range(n*N)]
    scale=amp/rms(smooth)
    near=[round(x*scale) for x in smooth]
    tx=[0]*(N*cnt)
    tx[0:n*N]=near
    tx[double*N:(double+n)*N]=near
    remote=band(r,(end-start)*N//2,8200)
    far=[0]*(N*cnt)
    far[start*N:end*N]=[z for x in remote for z in [decode[encode(x)]]*2]
    path=[];raw=[];echo=[];low=0
    for i,v in enumerate(far):
        low=.48*low+.52*max(-clip,min(clip,v))
        path.append(low)
        e=round(gain*sum(path[i-d-delay]*k for d,k in ((0,1.),(21,.28),(99,-.21),(352,.079)) if i>=delay+d))
        echo.append(e)
        raw.append(tx[i]+e+r.randint(-6,6))
    pos=[0]
    def pair(mic,dac,at,*_):
        j=pos[0];pos[0]+=N
        u.mem_write(mic,pcm.pack(*raw[j:j+N]));u.mem_write(dac,pcm.pack(*far[j:j+N]));w(at,clock[0])
    w(sym['air_reporting_video'],int(video))
    io['xt_pcm_read_pair']=pair;report.clear()
    assert api('acquire',2,lease)==api('prepare_session',lease,8,8)==api('set_av_focus',lease,int(video))==0
    out=[]
    for i in range(cnt):out.extend(pcm.unpack(capture('record_wechat_20ms')))
    assert api('stop',lease)==api('release',lease)==0
    assert report['live.aec.errors']==report['live.aec.resets']==0
    assert report['live.aec.g711']==(cnt if video else 0)
    assert max(map(abs,out))<=24000
    g=alaw(out)
    # Compare re-quantized projected levels using the same near waveform.
    # Dry/wet frames pass through the same downsampler with matching delay.
    begin=5*160
    dry=g[begin:n*160]
    mixed=g[double*160+begin:(double+n)*160]
    ref=[int((x+y)/2) for x,y in zip(near[::2],near[1::2])]
    if video:ref=[0]*12+ref[:-12]
    ref=ref[begin:n*160]
    corr=dot(mixed,ref)/sqrt(max(1,energy(mixed)*energy(ref)))
    proj=db(dot(mixed,ref),dot(dry,ref))
    solo=g[104*160:140*160]
    ahead=g[48*160:72*160]
    print('path',int(video),amp,gain,clip,delay,'dB',proj,'corr',round(corr,3),'farRms',round(rms(solo),1),'startRms',round(rms(ahead),1),'dryRms',round(rms(dry)),'mixRms',round(rms(mixed)),'offset',report['live.aec.offset'],flush=True)
    if '--baseline' not in sys.argv:
        assert report['live.wxmic.blocks']==cnt and report['live.wxmic.clipped']==0
        assert 0<report['live.wxmic.mix']<=report['live.wxmic.far']
        assert 0<report['live.wxmic.solo']<=cnt-report['live.wxmic.far']
        assert abs(proj)<=3.0 and corr>=.84,(video,amp,proj,corr)
        assert rms(solo)<55 and rms(ahead)<220,(video,amp,rms(solo),rms(ahead))
    if extended:
        # Far playback keeps running for 36 blocks after local speech.
        # Check both a short release window and the steady return to quiet.
        tail=rms(g[194*160:200*160])
        settled=rms(g[202*160:226*160])
        quiet=rms(g[236*160:])
        print('tail',round(tail,1),round(settled,1),'final',round(quiet,1),flush=True)
        if '--baseline' not in sys.argv:assert max(tail,settled)<65 and quiet<=16
    return (proj,corr,rms(solo),rms(ahead),rms(dry))
if __name__=='__main__':
    print('WeChat 8/8 ARM G711 near paired replay',digest,flush=True)
    levels=[isolate(a)for a in (86,148,268,600)]
    if '--baseline' not in sys.argv:assert all(abs(r)<.5 for r in levels),levels
    if '--level' in sys.argv:sys.exit()
    args=[(78,.055,12400,358,95),(130,.09,12400,332,813),(235,.145,6600,313,142),(410,.16,3900,389,248)]
    res=[probe(v,*a)for v in (False,True)for a in args]
    extra=[(100,.052,7000,318,1104),(150,-.079,9000,176,2854),(240,.13,5800,289,88),
           (340,-.155,4200,731,955),(620,.18,5600,341,596),(135,.038,3850,400,776)]
    res.extend(probe(v,*a,extended=True)for v in (False,True) for a in extra)
    print('projection dB range',min(x[0]for x in res),max(x[0]for x in res),'max steady far-only RMS',round(max(x[2]for x in res),1),flush=True)
