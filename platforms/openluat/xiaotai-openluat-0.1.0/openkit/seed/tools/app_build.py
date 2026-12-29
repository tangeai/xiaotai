"""Link the complete standalone product with TiRTC, using only a small JSON ABI from the BSP."""
import argparse,struct,zlib,re,shutil,json
from arm import Arm,Path,ROOT,need,sha,dump,CFLAGS
from images import HEAD,MAGIC,ABI,APP_XIP,LIMIT,check_app,table_bytes
HASH='ed0d973d83825bca3c2185f59552be69b54407b298a4c83ca8e8ed68c44df9fa'

def build(arm,api,sdk,out,version,light_test=False,light_invert=False):
    lib=sdk/'lib/libTiRTC.a'
    need(sha(lib.read_bytes())==HASH,'Only the EC71x 2.6.3 mini archive is supported')
    need(re.fullmatch('[0-9]+[.][0-9]+[.][0-9]+',version),'Use a numeric version')
    need(api['origin']==APP_XIP and api['abi']==ABI and api['limit']==LIMIT,'Expected EC718HM native ABI')
    table_bytes(api)
    out.mkdir(exist_ok=True,parents=True)
    # Tiny Thumb tail-call veneers preserve r0..r3, SP and LR, including varargs.
    # Imported data addresses are absolute and checked by the same loader CRC.
    asm=['.syntax unified','.cpu cortex-m3','.thumb']
    datum=[]
    for name,v in sorted(api['imports'].items()):
        need(re.fullmatch('[A-Za-z_][A-Za-z_0-9]*',name) and 0<v<=0xffffffff,'Invalid import')
        if name in api['data']:
            datum.append(name+' = '+hex(v)+';')
        else:
            need(v&1,'Not Thumb '+name)
            asm += [f'.section .text.import.{name},"ax",%progbits','.balign 4',f'.global {name}',
                    f'.type {name},%function','.thumb_func',name+':','ldr.w pc, [pc, #0]',
                    '.word '+hex(v),f'.size {name},.-{name}']
    (out/'imports.S').write_text('\n'.join(asm)+'\n',encoding='ascii')
    (out/'abi.ld').write_text('\n'.join(datum)+'\n',encoding='ascii')
    objs=[out/'imports.o']
    arm('gcc',*CFLAGS[:3],'-c',out/'imports.S','-o',objs[0])
    flags=CFLAGS+['-g','-Wall','-Wextra','-Werror','-fno-common','-ffreestanding','-fno-builtin',
                  '-fno-exceptions','-fno-unwind-tables','-fno-asynchronous-unwind-tables',
                  '-I',ROOT/'platforms/common/include','-I',sdk/'include/tirtc',
                  '-DXT_VERSION="'+version+'"','-DXT_IMPORT_CRC='+hex(api['crc'])+'u',
                  '-DXT_LIGHT_TEST='+str(int(light_test)),'-DXT_LIGHT_INVERT='+str(int(light_invert))]
    for file in sorted((ROOT/'product').glob('*.c')):
        obj=out/(file.stem+'.o')
        arm('gcc',*flags,'-c',file,'-o',obj)
        objs.append(obj)
    elf=out/'xiaotai.elf'
    defs=[('XT_START',APP_XIP),('XT_LENGTH',LIMIT),('XT_RAM',api['ram']),('XT_RAM_BYTES',api['ram_bytes'])]
    args=['-Wl,--defsym='+k+'='+hex(v) for k,v in defs]
    arm('gcc',*CFLAGS,'-nostdlib','-Wl,--gc-sections,--no-undefined,--build-id=none',
        '-Wl,-Map,'+str(out/'xiaotai.map'),*args,'-T',out/'abi.ld','-T',ROOT/'firmware/app.ld',
        *objs,'-Wl,--start-group',lib,'-lgcc','-Wl,--end-group','-o',elf)
    need(not arm('nm','-u',elf).strip(),'Unresolved symbols')
    sym={}
    for row in arm('nm','--defined-only',elf).splitlines():
        cols=row.split()
        if len(cols)==3: sym[cols[2]]=int(cols[0],16)
    required=['xt_entry','TiRtcInit','TiRtcStart','TiRtcGetVersion','TiRtcStop','TiRtcUninit']
    need(all(k in sym for k in required),'Missing RTC functions '+str([k for k in required if k not in sym]))
    need(not any(k.startswith(('lua_','luaL_','luaV_','luat_','luaopen_')) for k in sym),'Vendor SDK or Lua in product')
    raw=out/'payload.bin'
    arm('objcopy','-O','binary',elf,raw)
    data=raw.read_bytes()
    # A sector inside this application image is reserved exclusively for
    # one post-mortem record. Never repurpose SDK, filesystem or OTA space.
    # The checked payload footer identifies its relative offset. Raw
    # executable, symbols, initial data and entry address are unchanged.
    data=data.ljust((len(data)+3)&~3,b'\xff')
    mark=(64+len(data)+16+4095)&~4095
    need(mark+4096<=LIMIT,'No space for the application diagnostic sector')
    data+=struct.pack('<4I',0x31474458,mark,(~mark)&0xffffffff,4096)
    pc=sym['xt_entry']-(APP_XIP+64)
    lma=sym['__data_load']-(APP_XIP+64)
    ds=sym['__data_end']-sym['__data_begin']
    bo=sym['__bss_begin']-api['ram']
    bs=sym['__bss_end']-sym['__bss_begin']
    need(sym['__data_begin']==api['ram'] and pc==0,'Bad data base or entry')
    if not ds:lma=len(data)
    hdr=HEAD.pack(MAGIC,64,ABI,len(data),zlib.crc32(data),api['crc'],pc,lma,ds,bo,bs,api['ram'],APP_XIP,0,0,0)
    hdr=hdr[:60]+struct.pack('<I',zlib.crc32(hdr[:60]))
    image=hdr+data
    image=image.ljust(mark+4096,b'\xff')
    facts=check_app(image,api)
    facts.update(diagnostic_offset=mark,diagnostic_bytes=4096)
    (out/'xiaotai-app.bin').write_bytes(image)
    facts.update(version=version,sdk='v2.6.3 mini',library_sha256=HASH,sha256=sha(image),
                 runtime=api['base_package'],imports_crc=hex(api['crc']),image_bytes=len(image),
                 symbols={k:hex(sym[k]) for k in required},lua_vm_symbols=0,platform_objects=0,
                 light_test=light_test,light_invert=light_invert)
    dump(out/'app.json',facts)
    print('Native app',version,len(image),'bytes','RAM',bo+bs,'bytes',sha(image))

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for k in ('sdk','out','api','bin'):p.add_argument('--'+k,type=Path,required=True)
    p.add_argument('--version',default='0.2.6')
    p.add_argument('--light-test',action='store_true',help='Timed A/B check, not for production')
    p.add_argument('--light-invert',action='store_true',help='Alternate panel polarity')
    a=p.parse_args()
    build(Arm(a.bin),json.loads(a.api.read_text(encoding='utf8')),a.sdk.resolve(),a.out.resolve(),a.version,a.light_test,a.light_invert)
