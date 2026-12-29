"""0.1.0 equivalence to 0.8.7. Pass directories containing app.json."""
import sys, hashlib, struct, json, re, zlib
from pathlib import Path

def digest(buf):
    return hashlib.sha256(buf).hexdigest()

def check(folder, source):
    data = (folder / "xiaotai-app.bin").read_bytes()
    meta = json.loads((folder / "app.json").read_bytes())
    assert digest(data) == meta["sha256"] == source
    assert meta["image_bytes"] == len(data) == 1609728
    assert meta["runtime"] == '379e541704b686480da5cd038f5b94a629ef9d2f667345b3bade2ed663369639'
    assert meta["imports_crc"] == '0xd4efc6c4'
    assert meta["ram_used"] == 1950656
    assert meta["sdk"] == 'v2.6.3 mini' and meta['lua_vm_symbols'] == meta['platform_objects'] == 0
    assert not meta['light_test'] and not meta['light_invert']
    n, crc = struct.unpack_from('<2I', data, 12)
    assert crc == zlib.crc32(data[64:64+n]) and zlib.crc32(data[:60]) == struct.unpack_from('<I', data, 60)[0]
    assert data[64+n:] == b'\xff' * (len(data)-64-n)
    return data,meta

def check_delta(old_dir, cur_dir):
    if not __debug__:raise ValueError('Do not use -O')
    a,old = check(old_dir, 'd1e0d36eb28ffb3d661e66837d54eef89daab876a066bf197f4859ad2cb013ae')
    b,cur = check(cur_dir, '57e32a1f9f9bf0a0904f0241f199e705469e6a9571874ec75f38487e17a13001')
    assert old["version"] == "0.8.7" and cur["version"] == "0.1.0"
    assert {k for k in old.keys()|cur.keys() if old.get(k)!=cur.get(k)} == {"version","sha256","crc"}
    # Recreate just the changed link-time data and verify all the other bytes.
    rebuilt=bytearray(a)
    for begin in (16,60): rebuilt[begin:begin+4]=b[begin:begin+4]
    assert a.count(b'0.8.7')==b.count(b'0.1.0')==4 and b'0.8.7' not in b
    rebuilt=rebuilt.replace(b'0.8.7',b'0.1.0')
    for s in [b'app.0.1.0\0',b'Air 0.1.0 / TiRTC 2.6.3\0',b'Air 0.1.0\0',b'"firmware_version":"0.1.0"']:
        assert b.count(s)==1,s
    # The linker previously reused the final '7' of the short UI version
    # as a digit for the on-screen keypad. Prove each moved pointer still
    # refers to the same terminated text, including the keypad glyphs.
    start,end=0x1773cd,0x1773dc
    assert a[start-1]==b[start-1]==0
    assert a[start:end].startswith(b'8\0') and a[end-2:end]==b'\0\0'
    assert b[start:end] == b'7\0' + a[start:end-2]
    rebuilt[start:end]=b[start:end]
    moved={}
    for off in range(64,len(a),4):
        if rebuilt[off:off+4]==b[off:off+4]: continue
        p,q=(struct.unpack_from("<I",z,off)[0]-0xb50000 for z in (a,b))
        assert p in (0x176ee3,0x1773cd,0x1773cf,0x1773d3)
        assert q=={0x176ee3:0x1773cd,0x1773cd:0x1773cf,0x1773cf:0x1773d1,0x1773d3:0x1773d5}[p]
        a1,b1=(z[idx:z.index(0,idx)] for z,idx in ((a,p),(b,q)))
        assert 0<len(a1)<12 and a1==b1
        moved[hex(off)]=[hex(p),hex(q)]
        rebuilt[off:off+4]=b[off:off+4]
    assert rebuilt==b and len(moved)==13
    at=b.index(b'{"hardware":{"chip_model"')
    profile=json.loads(b[at:b.index(0,at)])
    assert profile['hardware']=={'chip_model':'EC718HM','board_model':'Air780EHV_A11_V1.4'}
    assert profile['firmware_version']==cur['version']
    pr=profile['profiles']
    assert (pr['voip']['screen_width'],pr['voip']['screen_height'])==(192,192)
    assert [pr[k]['camera_rotation'] for k in ('call','voip','stream')]==[0,0,90]
    assert pr['stream']['up_video_streamid']==11
    return dict(from_app=old['version'], application=cur['version'],checked_bytes=len(b),
                changed_bytes=sum(x!=y for x,y in zip(a,b)),version_fields=4,crc_fields=2,
                relocated_equal_strings=len(moved),unexplained_bytes=0, firmware=cur["sha256"])
if __name__=='__main__': print(json.dumps(check_delta(*map(Path,sys.argv[1:])),indent=2))
