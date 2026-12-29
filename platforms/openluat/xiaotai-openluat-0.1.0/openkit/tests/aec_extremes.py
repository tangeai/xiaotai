"""Extra release checks for memory bounds, pauses, restarts and extremes."""
from arm_echo import m,sym,u,sample,elf,digest,energy
import random,math,struct
assert __debug__
owner=''
post={}
for ob in elf.get_section_by_name('.symtab').iter_symbols():
    if ob['st_info']['type']=='STT_FILE':owner=ob.name.replace('\\','/').split('/')[-1]
    elif owner=='echo.c' and ob.name in ('history','bank','clean','near_window','far_window','narrow_mic','narrow_dac','probe_diff'):
        post[ob.name]=(ob['st_value'],ob['st_size'])
print('Extremes and clear-on-release',digest,post)
assert set(post)=={'history','bank','clean','near_window','far_window','narrow_mic','narrow_dac','probe_diff'}
rand=random.Random(685401)
def draw(level):return [rand.randint(-level,level)for i in range(320)]
def assert_zeroed():
    assert m.call('air_echo_bytes')==0 and m.call('air_echo_delay')==0
    for key,(at,size) in post.items():assert not any(u.mem_read(at,size)),key
print('Begin 48 immediate cross-session reset cycles')
for rep in range(48):
    assert m.call('air_echo_reset')==0 and m.call('air_echo_bytes')==66168
    u.mem_write(0x0c600000,struct.pack('<320h',*draw(32000)))
    m.call('air_echo_probe',0x0c600000)
    assert any(u.mem_read(*post['probe_diff']))
    dry=draw(3500)
    assert sample(dry,[0]*320)==dry
    assert sample(dry,[8,-8]*160)==dry
    for j in range(3):
        sample([-32768,32767]*160 if j==1 else draw(32767), draw(32767))
    assert m.call('air_echo_faults')==0
    m.call('air_echo_close');assert_zeroed()
print('Verified 48 sessions and clear of all 8 work areas')
assert m.call('air_echo_reset')==0
m.call('air_echo_apply',0,0)
assert m.call('air_echo_faults')!=0
assert m.call('air_echo_reset')==0 and not m.call('air_echo_faults')
# An independent 1.6s near-start / far-start overlap must not hard gate.
near=[];out=[]
for i in range(80):
    a=draw(4700)
    near+=a
    out+=sample(a,draw(7000))
gain=sum(a*b for a,b in zip(near,out))/energy(near)
assert .78<gain<1.23 and not m.call('air_echo_faults'),gain
for i in range(22):
    clean=draw(1800)
    after=sample(clean,[0]*320)
assert after==clean
m.call('air_echo_close');assert_zeroed()
print('Fault handling, independent near gain',round(gain,3),'tail and dry recovery OK')


for i in range(12):
    assert m.call('air_echo_reset_g711')==0 and m.call('air_echo_g711')==1
    assert 0<m.call('air_echo_bytes')<40000
    for a in ([-32768,32767]*160,[32767]*320,draw(31000),draw(2800)):
        z=sample(a,draw(28500))
        assert len(z)==320 and all(i==j for i,j in zip(z[::2],z[1::2]))
        assert not m.call('air_echo_faults')
    m.call('air_echo_close')
    assert_zeroed()
    assert m.call('air_echo_reset')==0 and not m.call('air_echo_g711')
    dry=draw(3600)
    assert sample(dry,[0]*320)==dry
    m.call('air_echo_close')
    assert_zeroed()
print('12 additional A-law video -> full band cycles and 8 cleared areas OK')
