"""Build EC718HM runtime only. No product headers, sources or libraries.
Only run on a separate, disposable SDK staging tree created by prepare.py.
"""
import argparse,os,re,shutil,subprocess,zipfile
from arm import ROOT, Arm, Path, dump, sha, need
FCELF='9677c8a5dfcb0da15e284163faefdc30d7058139de7f3d3fd97fa490e349577f'
SDK_ZIP='3edbb084eee6382e1c397a0b53022f8a06ca89b2e71d925d2fac06f2c22690cf'

def put(src,dst):
    if not dst.exists() or dst.read_bytes()!=src.read_bytes():
        dst.parent.mkdir(parents=True,exist_ok=True)
        shutil.copyfile(src,dst)

def write_changes(path,txt):
    new=txt.encode('utf8')
    if not path.exists() or path.read_bytes()!=new:
        path.write_bytes(new)

def stage(tree, inputs):
    tree=tree.resolve()
    sdk=tree/'sdk'
    need(not any(x in str(tree) for x in [' ','@','%','~']), 'Use a short, plain ASCII staging path')
    need((sdk/'PLAT/core').is_dir() and (tree/'LuatOS/luat/include').is_dir(),'Prepare dependencies first')
    need(sha((sdk/'PLAT/tools/fcelf.exe').read_bytes())==FCELF,'Unexpected fcelf version')
    z=inputs/'csdk.zip'
    need(sha(z.read_bytes())==SDK_ZIP,'Wrong BSP snapshot')
    target=sdk/'project/airbase'
    need(not target.is_symlink() and target.resolve().is_relative_to(tree),'Unexpected staging path')
    with zipfile.ZipFile(z) as src:
        prefix=src.namelist()[0]
        common=src.read(prefix+'csdk.lua').decode('utf8').replace('\r\n','\n')
        project=src.read(prefix+'project/project.lua').decode('utf8').replace('\r\n','\n')
        lfs_path='thirdparty/littlefs/port/lfs_port_task.c'
        lfs=src.read(prefix+lfs_path).decode('utf8').replace('\r\n','\n')
    # Do not erase/format an existing stock filesystem on a different BSP's
    # mount error or based on an inherited filesystem assertion counter.
    start=lfs.index('uint32_t fs_assert_count = BSP_GetFSAssertCount();',lfs.index('int LFS_init(void)'))
    finish=lfs.index('LFS_createDaemonTaskAndQueue();',start)
    need('lfs_format(' in lfs[start:finish] and 'FLASH_eraseSafe(' in lfs[start:finish],
         'Review BSP LittleFS startup before building')
    lfs=lfs[:start]+'int err = lfs_mount(&lfs, &lfs_cfg);\n    if (err) return err;\n    '+lfs[finish:]
    write_changes(sdk/lfs_path,lfs)
    # Use the installed pinned compiler and previously verified inputs only.
    common=common.replace('add_requires("gnu_rm ec7xx")','').replace('set_toolchains("gnu-rm@gnu_rm")','set_toolchains("gnu-rm")')
    a=common.index('local plat_url = ')
    b=common.index('for _, filepath in ipairs(os.files(target:values("project_dir")',a)
    common=common[:a]+'-- Prepared offline. No downloads in the compiler environment.\n        '+common[b:]
    write_changes(sdk/'csdk.lua',common)
    write_changes(sdk/'project/project.lua',project)
    port=ROOT/'platforms/openluat'
    for folder in [port,ROOT/'boards/air780ehv_v14',ROOT/'platforms/common/include']:
        for f in folder.glob('*.c'):
            put(f,target/'src'/f.name)
        for f in folder.glob('*.h'):
            put(f,target/'inc'/f.name)
    put(port/'xmake.lua',target/'xmake.lua')
    put(sdk/'project/example_camera/inc/RTE_Device.h',target/'inc/RTE_Device.h')
    names=(port/'exports.txt').read_text(encoding='ascii').split()
    need(len(set(names))==len(names) and all(re.fullmatch(r'[A-Za-z_]\w*',s) for s in names),'Bad exports')
    import zlib
    tag=zlib.crc32(('abi1 '+' '.join(names)).encode())
    declarations=['.section .rodata.xt_imports,"a",%progbits','.balign 4','.global xt_imports',
                  '.type xt_imports,%object','xt_imports:','.word '+str(tag)]
    declarations+=['.word '+s for s in names]+['.size xt_imports,.-xt_imports']
    import json
    asm='__asm__('+json.dumps('\n'.join(declarations)+'\n')+');\n'
    write_changes(target/'src/xt_exports.c',asm)
    write_changes(target/'inc/xt_exports.h','extern const unsigned int xt_imports[];\n#define XT_TABLE_BYTES '+str(4*(1+len(names)))+'u\n')
    return target

def build(a):
    tree=a.tree.resolve()
    job=stage(tree,a.inputs.resolve())
    xmake=a.xmake.resolve()
    arm=Arm(a.bin)
    gccdir=Path(a.bin).resolve()
    need('10.2.1' in arm('gcc','--version'),'Use Arm 10-2020-q4-major')
    env=dict(os.environ)
    env.update(XMAKE_GLOBALDIR=str(tree/'_xmake'),XMAKE_COLORTERM='nocolor',
               XMAKE_ROOT='y',XMAKE_BINARY_REPO='n', PATH=os.pathsep.join([
                   str(gccdir),str(xmake.parent),str(xmake.parent/'winenv/bin'),env['PATH']]))
    def invoke(args,name):
        log=tree/(name+'.log')
        with log.open('wb') as f:
            rc=subprocess.run([str(xmake),*args],cwd=job,env=env,stdout=f,stderr=subprocess.STDOUT).returncode
        lines=log.read_text(encoding='utf8',errors='replace').splitlines()
        print(name,rc,log)
        for line in lines:
            if any(w in line for w in ('chip_target :','lib_ps_plat :','lib_fw :','CPU :')):
                print(line[:150])
        if rc:
            print('\n'.join(row[-340:] for row in lines[-23:]))
            raise SystemExit(rc)
    if not a.resume:
        invoke(['f','-c','--chip_target=ec718hm','--lspd_mode=y','--denoise_force=n',
                '--sdk='+str(gccdir.parent),'--cross=arm-none-eabi-','-y','-vD'],'configure')
    if a.configure_only: return
    cfg=(tree/'configure.log').read_text(encoding='utf8',errors='replace')
    for flag,value in [('chip_target','ec718hm'),('lib_ps_plat','oc'),('lib_fw','oc')]:
        need(re.search(r'\b'+flag+r'\s*:\s*'+value+r'\b',cfg),'Check '+flag+' in configure.log')
    if a.port_only:
        invoke(['-j',str(a.jobs),'-y','-vD','airbase'],'port')
        return
    need((tree/'sdk/PLAT/prebuild/FW/baaa6847776baaa4248eb4567bf0671f75d18e69').exists(),
         'Full, verified prebuild is required for firmware')
    invoke(['-j',str(a.jobs),'-y','-vD'],'base')
    elf=job/'out/airbase.elf'
    syms=arm.symbols(elf)
    required=['xt_imports','xt_app_ram','xt_launch','xt_services','xt_screen_write','xt_cam','xt_audio']
    need(all(s in syms for s in required),'Missing runtime entry '+str([s for s in required if s not in syms]))
    need(not arm('nm','-u',elf).strip(),'Unresolved BSP symbols')
    forbidden=('TiRtc','lua_','luaL_','luaV_','luaopen_','xt_entry')
    need(not any(k.startswith(forbidden) for k in syms),'Runtime contains app or Lua')
    meta={'target':'ec718hm','mode':'oc','snapshot':'41e631277fb5743a56a81d0a6d0c6f25344d481e',
          'elf_sha256':sha(elf.read_bytes()),'symbols':{s:syms[s] for s in required},
          'size':arm('size',elf).strip().splitlines()[-1].split()[:3]}
    dump(tree/'base.json',meta)
    print(meta)

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for opt in ('tree','inputs','bin','xmake'):
        p.add_argument('--'+opt,type=Path,required=True)
    p.add_argument('--jobs',type=int,default=5)
    p.add_argument('--configure-only',action='store_true')
    p.add_argument('--port-only',action='store_true')
    p.add_argument('--resume',action='store_true')
    build(p.parse_args())
