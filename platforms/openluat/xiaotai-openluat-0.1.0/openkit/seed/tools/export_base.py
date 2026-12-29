"""Make the base SOC and its small ABI description. No product/library inputs."""
import argparse,json,shutil,tempfile,struct,zlib,subprocess
from arm import Path,Arm,need,sha,dump,run,ROOT
from images import BOOT,ABI,APP_XIP,START,END,XIP,LIMIT,pkg_read

def export(tree,out,seven,arm):
    out.mkdir(parents=True,exist_ok=True)
    job=tree/'sdk/project/airbase'
    src=job/'out'
    elf=src/'airbase.elf'
    meta=json.loads((tree/'base.json').read_text(encoding='utf8'))
    need(sha(elf.read_bytes())==meta['elf_sha256'],'Stale base build')
    raw=(src/'airbase_unZip.bin').read_bytes()
    pkg=(src/'airbase.binpkg').read_bytes()
    images=pkg_read(pkg)
    syms=meta['symbols']
    where,size=syms['xt_imports']
    pos=where-(XIP+BOOT['AP'][0])
    names=(ROOT/'platforms/openluat/exports.txt').read_text().split()
    need(pos>=0 and size==4*(1+len(names)),'Exports mismatch')
    table=raw[pos:pos+size]
    need(images['AP'][pos:pos+size]==table,'Table not in XIP')
    words=struct.unpack('<'+'I'*(len(names)+1),table)
    need(words[0]==zlib.crc32(('abi1 '+' '.join(names)).encode()),'Inconsistent ABI')
    imports=dict(zip(names,words[1:]))
    data=['_ctype_','netif_list','errno']
    for k,ptr in imports.items():
        need(ptr and (k in data or (ptr&1)),'Missing symbol or Thumb flag '+k+' '+hex(ptr))
    ram,capacity=syms['xt_app_ram']
    need(capacity==262144 and (ram&31)==0,'Bad PSRAM reservation')
    api=dict(abi=ABI,origin=APP_XIP,limit=LIMIT,table_address=where,ram=ram,ram_bytes=capacity,
             crc=zlib.crc32(table),data=data,imports=imports,order=names,base_package=sha(pkg))
    dump(out/'runtime-api.json',api)
    info=json.loads((tree/'sdk/tools/pack/info.json').read_text(encoding='utf8'))
    info['rom']['file']='airbase.binpkg'
    info['rom']['fs']['filesystem'].update(offset='6D4000',size=1024)
    # The EC718 CLI's prebuilt binary transport reads this offset. No Lua VM.
    info['rom']['fs']['script'].update(offset=f'{START:X}',size=LIMIT//1024,type='raw')
    info['download'].update(bl_addr='00003000',core_addr='00091000',fs_addr='6D4000',script_addr=f'{START:X}')
    info['script'].update({'use-luac':False,'use-debug':False})
    info['fota'].update(full_addr='0',fota_len='106000')
    info['user'].update(project='xiaotai-native',version='B1')
    debug=out/'debug'
    debug.mkdir(exist_ok=True)
    for name in ['airbase.elf','airbase_debug.map','mem_map.txt','comdb.txt','airbase.bin']:
        shutil.copyfile(src/name,debug/name)
    shutil.copyfile(src/'airbase.binpkg',out/'airbase.binpkg')
    with tempfile.TemporaryDirectory(prefix='xtr_') as root:
        tmp=Path(root).resolve()
        stage=tmp/'soc'
        stage.mkdir()
        dump(stage/'info.json',info)
        for name in ['airbase.binpkg','airbase.elf','airbase_debug.map','mem_map.txt','comdb.txt']:
            shutil.copyfile(src/name,stage/name)
        archive=tmp/'base.7z'
        run([seven,'a','-t7z','-mx=3','-mtc=off','-mta=off','-mtm=off',archive,'*'],cwd=stage)
        run([seven,'t',archive])
        need(subprocess.check_output([str(seven),'e','-so',str(archive),'airbase.binpkg'])==pkg,'Bad archive')
        shutil.copyfile(archive,out/'xiaotai-base.soc')
    meta.update(soc=sha((out/'xiaotai-base.soc').read_bytes()),ap_bytes=len(images['AP']),
                segments={k:dict(start=hex(a),end=hex(b),sha256=sha(images[k])) for k,(a,b) in BOOT.items()},
                app_start=hex(START),app_end=hex(END),abi_crc=hex(api['crc']),binary_import_count=len(imports),
                rtc_symbols=0,lua_vm_symbols=0,base_package=sha(pkg))
    dump(out/'runtime.json',meta)
    print('Verified base',meta['soc'],len(imports),'exports, ABI',hex(api['crc']),'RAM',hex(ram))
if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for k in ('tree','out','seven','bin'):
        p.add_argument('--'+k,type=Path,required=True)
    a=p.parse_args()
    export(a.tree.resolve(),a.out.resolve(),a.seven.resolve(),Arm(a.bin))
