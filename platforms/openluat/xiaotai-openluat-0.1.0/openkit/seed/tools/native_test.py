"""Verify actual packaged AP functions at their target addresses, without starting the modem."""
import argparse, io, json, struct, hashlib, subprocess
from arm import Path, need, sha, dump
from install import verify,member
from images import APP_XIP,HEAD,check_app
import zlib
AP_START=0x891000
from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
                                UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC)

class Machine:
    def __init__(self,elf_bytes,ap):
        self.u=u=Uc(UC_ARCH_ARM,UC_MODE_THUMB|UC_MODE_MCLASS)
        self.elf=elf=ELFFile(io.BytesIO(elf_bytes))
        self.syms={s.name:int(s['st_value']) for s in elf.get_section_by_name('.symtab').iter_symbols() if s.name}
        for origin,size in [(0,0x10000),(0x400000,0x30000),(0x800000,0x800000),
                            (0x08000000,0x100000),(0x0a000000,0x100000),
                            (0x0c000000,0x200000),(0x20000000,0x100000)]:
            u.mem_map(origin,size)
        for seg in elf.iter_segments():
            if seg['p_type']=='PT_LOAD' and seg['p_filesz'] and seg['p_paddr']>=AP_START:
                u.mem_write(seg['p_vaddr'],seg.data())
        # XIP is taken from the real binpkg. RAM-resident routines use ELF initial contents.
        u.mem_write(AP_START,ap)
    def call(self,name,*args):
        u=self.u
        for reg,v in zip([UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3],args):
            u.reg_write(reg,v)
        u.reg_write(UC_ARM_REG_LR,0x200f0001)
        u.reg_write(UC_ARM_REG_SP,0x200efff0)
        for n,v in enumerate(args[4:]):
            u.mem_write(0x200efff0+4*n,struct.pack('<I',v & 0xffffffff))
        try:
            u.emu_start(self.syms[name]|1,0x200f0000,count=56000000)
        except Exception as e:
            raise RuntimeError('Failed in '+name+' at '+hex(u.reg_read(UC_ARM_REG_PC))) from e
        need(u.reg_read(UC_ARM_REG_PC)==0x200f0000,'No return from '+name)
        return u.reg_read(UC_ARM_REG_R0)
    def string(self,ptr):
        return bytes(self.u.mem_read(ptr,100)).split(b'\0',1)[0].decode('ascii')


def check_panel(m):
    # This pinned CSDK stores is_init_done at byte 28 of luat_lcd_conf_t.
    # Intercept the peripheral only, exercise the actual product-facing driver.
    u=m.u
    address=m.syms['luat_lcd_draw'] & ~1
    panel=m.syms['panel']
    flag=bytes(u.mem_read(panel+28,1))
    pixels=struct.pack('<8H',0xf800,0x07e0,0x001f,0xffe0,0x07ff,0xf81f,0xffff,0)
    source=0x20004000
    u.mem_write(source,pixels*17)
    blocks=[]
    def intercept(uc,pc,size,data):
        y2,buffer=struct.unpack('<II',uc.mem_read(uc.reg_read(UC_ARM_REG_SP),8))
        y1=uc.reg_read(UC_ARM_REG_R2)
        need(uc.reg_read(UC_ARM_REG_R0)==panel and y1<=y2<480,'Bad LCD call')
        need(uc.reg_read(UC_ARM_REG_R1)==4 and uc.reg_read(UC_ARM_REG_R3)==11,'Bad LCD x')
        rows=y2-y1+1
        blocks.append((y1,rows,bytes(uc.mem_read(buffer,rows*len(pixels)))))
        uc.reg_write(UC_ARM_REG_R0,0)
        uc.reg_write(UC_ARM_REG_PC,uc.reg_read(UC_ARM_REG_LR))
    hook=u.hook_add(UC_HOOK_CODE,intercept,begin=address,end=address)
    try:
        u.mem_write(panel+28,b'\1')
        need(m.call('xt_screen_write',4,2,8,17,source)==0,'Panel rejected chart')
        need(blocks==[(2,16,pixels*16),(18,1,pixels)],'RGB565 native order or stripe mismatch')
        for args in [(316,2,8,1,source),(0,479,8,2,source),(0,1,8,1,0)]:
            need(m.call('xt_screen_write',*args)==(0xffffffff-201),'Invalid LCD input accepted')
        return pixels.hex()
    finally:
        u.hook_del(hook)
        u.mem_write(panel+28,flag)

def check_preview(m,syms):
    if 'preview_prepare' not in syms:
        return None
    m.syms['preview_prepare']=syms['preview_prepare']
    m.call('preview_prepare')
    data=m.u.mem_read(syms['display_lut'],131072)
    words=struct.unpack('<65536H',data)
    changed=0
    for code,out in enumerate(words):
        r,g,b=(code>>11),(code>>5)&63,code&31
        rr,gg,bb=(out>>11),(out>>5)&63,out&31
        need(rr>=r and gg>=g and bb>=b,'Darkened a channel')
        r,g,b=(r*255+15)//31,(g*255+31)//63,(b*255+15)//31
        y=(77*r+150*g+29*b+128)>>8
        lift=min(round(255*(y/255)**0.55)-y,255-max(r,g,b))
        wanted=(((r+lift)*31+127)//255,((g+lift)*63+127)//255,((b+lift)*31+127)//255)
        need(wanted==(rr,gg,bb),'Preview tone curve mismatch')
        changed+=int(code!=out)
    need(all(words[i]==i for i in (0,0xffff,0xf800,0x07e0,0x001f)) and changed>45000,'Invalid tone map')
    if 'video_map' in syms:
        m.syms['video_map']=syms['video_map']
        original=struct.pack('<65536H',*range(65536))
        for n,offset in ((65536,0),(31,0),(23,2),(7,0),(0,0)):
            src=0x20010000+offset
            dst=0x20050000+offset
            m.u.mem_write(src,original[:max(2,2*n)])
            m.u.mem_write(dst-4,b'\xA5'*(8+2*n))
            m.call('video_map',dst,src,n)
            need(bytes(m.u.mem_read(dst-4,8+2*n))==b'\xA5'*4+bytes(data[:2*n])+b'\xA5'*4,
                 'Wrong mapped pixels or output overrun')
            need(bytes(m.u.mem_read(src,max(2,2*n)))==original[:max(2,2*n)],'Modified decoded frame')
    return {'checked':len(words),'brighter':changed,'sha256':sha(data)}

def check(runtime,appdir,seven,only=False):
    soc=None if only else appdir/'xiaotai-install.soc'
    images,app,api=verify(runtime,appdir,seven,soc)
    # A redistributable .soc does not contain debug symbols. Load the local
    # reference ELF only after verify() has matched the full AP bytes.
    elf=member(seven,runtime/'xiaotai-base.soc','airbase.elf')
    need(sha(elf)==json.loads((runtime/'runtime.json').read_bytes())['elf_sha256'],
         'The runtime ELF does not match its manifest')
    m=Machine(elf,images['AP'])
    u=m.u
    ram=api['ram']
    need(m.syms['xt_app_ram']==ram,'RAM not reserved')
    need('TiRtcInit' not in m.syms,'TiRTC linked into base')
    appelf=ELFFile(io.BytesIO((appdir/'xiaotai.elf').read_bytes()))
    appsyms={s.name:int(s['st_value']) for s in appelf.get_section_by_name('.symtab').iter_symbols() if s.name}
    entry=appsyms['xt_entry'] & ~1
    need(entry==APP_XIP+64,'Incorrect entry')
    tests=[]
    def invalid(field,val,error,reseal=True):
        bad=bytearray(app)
        struct.pack_into('<I',bad,field*4,val)
        if reseal:struct.pack_into('<I',bad,60,zlib.crc32(bad[:60]))
        try:check_app(bad,api)
        except ValueError:pass
        else:raise ValueError('Host accepted corrupted image')
        u.mem_write(APP_XIP,bytes(bad))
        code=m.call('xt_launch')
        need(code==(error&0xffffffff),'Wrong loader result for '+str(field)+' '+hex(code))
        tests.append(dict(offset=field*4,expected=error))
    invalid(0,0,-1101)
    invalid(4,0,-1102,False)
    invalid(2,0,-1103)
    invalid(5,api['crc']^1,-1103)
    invalid(11,ram+16,-1103)
    invalid(12,APP_XIP+4096,-1103)
    invalid(3,0xffffffff,-1104)
    invalid(6,1,-1104)
    invalid(7,0xffffffff,-1104)
    invalid(8,0xffffffff,-1104)
    invalid(9,0xfffffff0,-1104)
    invalid(10,0xffffffff,-1104)
    invalid(30,struct.unpack_from('<I',app,120)[0]^1,-1105,False)
    u.mem_write(APP_XIP,app)
    u.mem_write(ram,b'\xcc'*api['ram_bytes'])
    u.reg_write(UC_ARM_REG_LR,0x200f0001)
    u.reg_write(UC_ARM_REG_SP,0x200efff0)
    u.emu_start(m.syms['xt_launch']|1,entry,count=56000000)
    need(u.reg_read(UC_ARM_REG_PC)==entry,'Loader failed to enter application')
    need(u.reg_read(UC_ARM_REG_R0)==m.syms['xt_services'],'Service pointer mismatch')
    lma,ds,bo,bs=HEAD.unpack_from(app)[7:11]
    need(bytes(u.mem_read(ram,ds))==app[64+lma:64+lma+ds],'Bad .data')
    need(bytes(u.mem_read(ram+bo,bs))==bytes(bs),'Bad .bss')
    need(bytes(u.mem_read(ram+bo+bs,16))==b'\xcc'*16,'Static buffer overflow')
    m.syms['TiRtcGetVersion']=appsyms['TiRtcGetVersion']
    version=m.string(m.call('TiRtcGetVersion'))
    need(version=='v2.6.3','Wrong TiRTC version')
    for fn in ('strlen','memcpy','memcmp'):
        if fn in appsyms and APP_XIP<appsyms[fn]<APP_XIP+len(app):
            m.syms['app_'+fn]=appsyms[fn]
    u.mem_write(0x20001000,b'xiaotai\0')
    if 'app_strlen' in m.syms:need(m.call('app_strlen',0x20001000)==7,'Bad strlen import')
    if 'app_memcpy' in m.syms:
        m.call('app_memcpy',0x20001200,0x20001000,8)
        need(bytes(u.mem_read(0x20001200,8))==b'xiaotai\0','Bad memcpy import')
    vectors=[]
    for data in [b'',b'abc',bytes(range(256)),b'A'*55,b'B'*56,b'C'*64,b'D'*129]:
        u.mem_write(0x20001000,data+b'\0')
        m.call('mbedtls_sha256',0x20001000,len(data),0x20002000,0)
        result=bytes(u.mem_read(0x20002000,32))
        need(result==hashlib.sha256(data).digest(),'SHA-256 failed')
        vectors.append(len(data))
    chart=check_panel(m)
    tone_map=check_preview(m,appsyms)
    info=dict(app=sha(app),base=api['base_package'],install=sha(soc.read_bytes()) if soc else None,
              lcd_rgb565_le=chart,tone_map=tone_map,
              entry=hex(entry|1),services=hex(m.syms['xt_services']),version=version,
              data=ds,bss=bs,rejected=tests,sha256_input_lengths=vectors,
              tested_imports=[k for k in ['app_strlen','app_memcpy'] if k in m.syms])
    dump(appdir/('app-test.json' if only else 'native-test.json'),info)
    print('PASS Thumb XIP, services, .data, .bss, SDK',version,'bad images',len(tests),'SHA256',len(vectors),
          info['tested_imports'],'RGB565',chart,'tone map',tone_map)

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for k in ('base','app','seven'):
        p.add_argument('--'+k,type=Path,required=True)
    p.add_argument('--app-only',action='store_true')
    a=p.parse_args()
    check(a.base.resolve(),a.app.resolve(),a.seven.resolve(),a.app_only)
