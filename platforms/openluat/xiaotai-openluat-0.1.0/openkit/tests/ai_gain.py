"""Exercise actual Air application gain controls and PCM lease boundaries.
Read the hardware request at xt_pcm_gain. No physical output is enabled."""
from duplex_routes import u,m,api,lease,capture,io,report,w,clock,raw,far
from arm_echo import digest
from struct import pack
from sys import argv
assert __debug__
gains=[]
io['xt_pcm_gain']=lambda sp,mic,adc,*_:gains.append((sp,mic,adc))
ai=[0,30,33,36,39,41,43,45,47,49,50]
common=[0,30,33,37,40,43,47,50,53,57,60]
device=[0,38,41,46,50,53,57,61,64,69,72]
print('Air control mapping',digest,flush=True)
assert ai[-1]==common[7] and all(a<b for a,b in zip(ai,ai[1:]))
for kind in [1,2,3,4,5,6,1]:
    report.clear();gains.clear()
    table=ai if kind==1 else (device if kind in [3,5] else common)
    assert api('acquire',kind,lease)==api('prepare_session',lease,10,8)==0
    assert gains==[(table[-1],9,190)],(kind,gains)
    for level in [*range(9,-1,-1),*range(1,11)]:
        assert api('set_levels',lease,level,8)==0
        assert gains[-1]==(table[level],9,190)
        if kind==1:
            assert report['live.aec.ai_spk']==level and report['live.aec.ai_output']==table[level]
            if level:assert m.call('air_echo_ai')==1
            else:assert capture('record_20ms')==raw
    if kind==1:
        assert api('set_levels',lease,10,0)==0
        assert not any(capture('record_20ms'))
        assert api('set_levels',lease,10,8)==0
        def pair(inp,dac,at,*_):
            u.mem_write(inp,raw);u.mem_write(dac,bytes(640));w(at,clock[0])
        old=io['xt_pcm_read_pair'];io['xt_pcm_read_pair']=pair
        assert capture('record_20ms')==raw
        io['xt_pcm_read_pair']=old
    else:
        assert not m.call('air_echo_ai')
    assert api('stop',lease)==api('release',lease)==0
    assert not m.call('air_echo_bytes') and not m.call('air_echo_ai')
    print('owner',kind,'0 to 10',table,'verified',flush=True)
for i in range(12):
    assert m.call('air_echo_reset_ai')==0
    assert m.call('air_echo_ai')==1 and m.call('air_echo_g711')==0
    assert 0<m.call('air_echo_bytes')<40000
    buf=0x0c600000
    for data in ([-32768,32767]*160,[32767]*320,[-32768]*320,[0]*320):
        u.mem_write(buf,pack('<320h',*data));u.mem_write(buf+1024,far)
        m.call('air_echo_apply',buf,buf+1024)
        assert not m.call('air_echo_faults')
    m.call('air_echo_close')
    assert not m.call('air_echo_ai') and not m.call('air_echo_reference')
    assert m.call('air_echo_reset_g711')==0
    assert m.call('air_echo_g711') and not m.call('air_echo_ai')
    m.call('air_echo_close')
print('AI gain limit, unchanged other profiles, mute, dry mic, saturation and mixed-rate resets passed',flush=True)
