"""Add only board services to a private copy of the verified video BSP."""
from pathlib import Path
import shutil
ROOT=Path(__file__).resolve().parents[1]
def put(src,dst):
    if not dst.is_file() or src.read_bytes()!=dst.read_bytes():
        dst.parent.mkdir(parents=True,exist_ok=True)
        shutil.copyfile(src,dst)
def edit(f,a,b):
    s=f.read_text(encoding='utf8')
    if b in s:return
    if a not in s:raise ValueError('Review source '+str(f))
    f.write_text(s.replace(a,b),encoding='utf8')
def panel_test(tree):
    # Run the actual LSPI callback installation in the ARM emulator.
    f=tree/'tools/native_test.py'
    s=f.read_text(encoding='utf8')
    body=(ROOT/'tests/panel_arm.py').read_text(encoding='utf8')
    a=s.index('def check_panel(m):')
    b=s.index('\ndef ',a+1)
    f.write_text(s[:a]+body+'\n'+s[b:],encoding='utf8')
def stage(hal,customer):
    port=hal/'platforms/openluat'
    board=hal/'boards/air780ehv_v14'
    for f in (ROOT/'board').iterdir():
        if f.suffix=='.h':
            for tree in [hal,customer]:put(f,tree/'platforms/common/include'/f.name)
        elif f.name=='platform.c':put(f,port/f.name)
        elif f.suffix=='.c':put(f,board/f.name)
    edit(port/'loader.c','(256u*1024u)','(2048u*1024u)')
    edit(hal/'tools/export_base.py','capacity==262144','capacity==2097152')
    for tree in [hal,customer]:
        panel_test(tree)
        edit(tree/'tools/native_test.py','56000000','360000000')
        edit(tree/'tools/native_test.py','(0x0c000000,0x200000)','(0x0c000000,0x800000)')
    edit(hal/'tools/base_build.py',"    write_changes(sdk/lfs_path,lfs)", """    lfs+='\\nint xt_lfs_mounted(void){return gLfsRequestMsgQueue && gLfsReplyMsgQueue && gLfsDaemonTaskthreadId;}\\n'
    write_changes(sdk/lfs_path,lfs)""")
    if '--wrap=excepEcAssert' not in (hal/'tools/base_build.py').read_text(encoding='utf8'):
        edit(hal/'tools/base_build.py',"    write_changes(sdk/'project/project.lua',project)", """    # Wrap AP assertions only. Keep the bootloader and watchdog intact.
    anchor='add_ldflags("-Wl,--wrap=_malloc_r",'
    need(project.count(anchor)==1, 'Inspect CSDK linker flags before tracing')
    project=project.replace(anchor,'add_ldflags("-Wl,--wrap=excepEcAssert", "-Wl,--wrap=_malloc_r",')
    write_changes(sdk/'project/project.lua',project)""")
    edit(hal/'tools/base_build.py','-Wl,--wrap=excepEcAssert", "-Wl,--wrap=_malloc_r',
        '-Wl,--wrap=excepEcAssert", "-Wl,--wrap=am_usb_direct_output", "-Wl,--wrap=_malloc_r')
    # Library-originated DMA scratch buffers must remain below 4 MiB.
    # Export the disjoint 2 MiB reservation to applications through the ABI.
    edit(port/'loader.c','.cust_sect_ap_psram_p2_bss.xt_app','.xt_app_static')
    edit(hal/'tools/export_base.py','capacity==2097152 and (ram&31)==0',
         'capacity==2097152 and ram==0x0c400000 and (ram&31)==0')
    edit(hal/'tools/base_build.py',"    write_changes(sdk/lfs_path,lfs)", """    write_changes(sdk/lfs_path,lfs)
    # Use the pristine pinned linker file every time. Change only this
    # disposable build tree. The bootloader, CP, vendor code and all
    # hardware address assertions remain untouched.
    linker='PLAT/core/ld/ec7xxxm_0h00_flash.c'
    with zipfile.ZipFile(z) as src:
        mem=src.read(prefix+linker).decode('utf8').replace('\\r\\n','\\n')
    old_heap='PROVIDE(heap_endAddr_psram = heap_boundary_psram);'
    need(mem.count(old_heap)==1 and mem.count('PROVIDE(end_ap_data_psram = . );')==1,
         'Review EC718HM AP PSRAM layout')
    split_layout=\'\'\'PROVIDE(heap_endAddr_psram = 0x0C400000);
    ASSERT(end_ap_data_psram <= 0x0C100000, "low PSRAM needs at least 3 MiB free")
    .xt_app_static 0x0C400000 (NOLOAD) :
    {
        KEEP(*(.xt_app_static))
    } >PSRAM_P2_AREA
    ASSERT(ADDR(.xt_app_static) == heap_endAddr_psram, "heap and app boundary")
    ASSERT(SIZEOF(.xt_app_static) == 0x200000, "independent app memory budget")
    ASSERT(ADDR(.xt_app_static) + SIZEOF(.xt_app_static) <= PSRAM_END_ADDR, "app RAM outside PSRAM")\'\'\'
    write_changes(sdk/linker,mem.replace(old_heap,split_layout))""")
    names=(port/'exports.txt').read_text().split()
    for name in (ROOT/'board/exports.txt').read_text().split():
        if name not in names:names.append(name)
    (port/'exports.txt').write_text('\n'.join(names)+'\n',encoding='ascii')
if __name__=='__main__':
    import sys
    stage(*map(Path,sys.argv[1:]))
