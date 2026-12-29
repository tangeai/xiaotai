"""Exercise the installed Thumb camera orientation service without hardware.
Test each byte of the actual QVGA YUYV transform. Run with FW and version.
"""
import hashlib
import json
import struct
import sys
from pathlib import Path
if not __debug__ or len(sys.argv)!=3:
    raise SystemExit(__doc__)
fw=Path(sys.argv[1])
ver=sys.argv[2]
sys.path[:0]=[str(fw/'test-env'),str(fw.parent/'customer/tools')]
from native_test import (Machine,UC_HOOK_CODE,UC_ARM_REG_R0,UC_ARM_REG_R1,
    UC_ARM_REG_R2,UC_ARM_REG_R3,UC_ARM_REG_SP,UC_ARM_REG_PC,UC_ARM_REG_LR)
from images import pkg_read
b=fw/'dist/base'
package=(b/'airbase.binpkg').read_bytes()
m=Machine((b/'debug/airbase.elf').read_bytes(),pkg_read(package)['AP'])
u=m.u
src=0x0c110020
dst=0x0c150020
back=0x0c190020
n=320*240*2
prefix=bytes([0x5c])*32
suffix=bytes([0xa7])*32
assert m.call('xt_camera_start_oriented',90)==(-307&0xffffffff)
assert m.call('xt_sensor_encoder_input',src)==src
for a,bad in [(0,src),(dst,0),(src,src),(dst,src+1),(dst+2,src)]:
    assert m.call('qvga_half_turn',a,bad)==0xffffffff
results=[]
import random
rnd=random.Random(780032)
for index in range(6):
    if index<2:
        # Use different Y0, U, Y1, V functions. Respect YUYV sharing but
        # change horizontal as well as vertical chroma across the image.
        frame=bytes((x*(17+index)+y*71+k*53+(x^y))&255
                    for y in range(240) for x in range(160) for k in range(4))
    elif index==2:frame=bytes((16,128,235,128))*(n//4)
    elif index==3:frame=bytes((17,92,118,223))*(n//4)
    else:frame=bytes(rnd.randrange(256)for _ in range(n))
    u.mem_write(src-32,prefix+frame+suffix)
    for address in (dst,back):u.mem_write(address-32,prefix+bytes(n)+suffix)
    assert not m.call('qvga_half_turn',dst,src)
    assert bytes(u.mem_read(src-32,n+64))==prefix+frame+suffix
    actual=u.mem_read(dst,n)
    for y in range(240):
        for x in range(320):
            sx,sy=319-x,239-y
            i,j=y*320+x,sy*320+sx
            assert actual[2*i]==frame[2*j]
            assert actual[(i//2)*4+1]==frame[(j//2)*4+1]
            assert actual[(i//2)*4+3]==frame[(j//2)*4+3]
    assert not m.call('qvga_half_turn',back,dst)
    assert bytes(u.mem_read(back-32,n+64))==prefix+frame+suffix
    assert bytes(u.mem_read(dst-32,n+64))==prefix+bytes(actual)+suffix
    results.append(dict(test=index+1,pixels=320*240,input_unchanged=True,
                        guards_intact=True,full_yuv_comparison=True,roundtrip=True))
q=fw/'ui-replay'/ver
q.mkdir(exist_ok=True,parents=True)
data=dict(base=hashlib.sha256(package).hexdigest(),version=ver,checked=results,
          invalid_angle_rejected=True,invalid_buffers_rejected=5,native_unchanged=True)
(q/'camera-axis.json').write_text(json.dumps(data,indent=2)+'\n',encoding='utf8')
print('ARM YUYV 180 full-frame luma/chroma, source, guards and roundtrip OK',len(results)*320*240)
