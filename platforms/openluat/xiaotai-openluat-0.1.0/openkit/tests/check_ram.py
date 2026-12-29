"""Validate the EC718HM memory map and the MPU-independent app contract.
Run after openkit.py update or all with the FW directory and version.
This reads the paired ELF and JSON files only; no board access.
"""
import json
import sys
from pathlib import Path
if not __debug__ or len(sys.argv)!=3:
    raise SystemExit(__doc__)
work=Path(sys.argv[1])
version=sys.argv[2]
sys.path[:0]=[str(work/'test-env'),str(work.parent/'customer/tools')]
from elftools.elf.elffile import ELFFile
from images import check_app
base=work/'dist/base'
app=work/'dist'/version
api=json.loads((base/'runtime-api.json').read_bytes())
image=(app/'xiaotai-app.bin').read_bytes()
check_app(image,api)
first=0x0c400000
end=0x0c600000
assert api['ram']==first and api['ram_bytes']==end-first
assert 'xt_system_heap_bytes' in api['imports']
def symbols(elf):
    return {s.name:s['st_value'] for s in elf.get_section_by_name('.symtab').iter_symbols()}
def reserved(elf):
    return [(s.name,s['sh_addr'],s['sh_addr']+s['sh_size'])
            for s in elf.iter_sections() if s['sh_flags']&2 and s['sh_size']]
with (base/'debug/airbase.elf').open('rb') as fp:
    elf=ELFFile(fp)
    sym=symbols(elf)
    a=sym['end_ap_data_psram']
    z=sym['heap_endAddr_psram']
    assert 0x0c0b0000<=a<=0x0c100000 and a%8==0 and z==first
    assert sym['xt_app_ram']==first and z-a>=3*1024*1024
    area=elf.get_section_by_name('.xt_app_static')
    assert area['sh_type']=='SHT_NOBITS' and area['sh_size']==end-first
    for name,start,stop in reserved(elf):
        if name=='.xt_app_static':
            assert (start,stop)==(first,end)
        elif start<end and stop>a:
            assert False,(name,hex(start),hex(stop))
    assert 'SctShaCalc' in sym and 'excepEcAssert' in sym and '__wrap_excepEcAssert' in sym
with (app/'xiaotai.elf').open('rb') as fp:
    elf=ELFFile(fp)
    own=symbols(elf)
    assert first==own['__data_begin']<=own['__bss_begin']<own['__bss_end']<=end
    for name,start,stop in reserved(elf):
        if 0x0c000000<=start<0x0c800000:
            assert first<=start<stop<=end,(name,hex(start),hex(stop))
facts=dict(application=version,heap_begin=hex(a),heap_end_exclusive=hex(z),
           heap_reservation=z-a,app_begin=hex(first),app_end_exclusive=hex(end),
           app_bytes=own['__bss_end']-first,app_limit=end-first,
           region_check='verified',import_crc=hex(api['crc']))
out=work/'ui-replay'/version/'ram-layout.json'
out.parent.mkdir(exist_ok=True,parents=True)
out.write_text(json.dumps(facts,indent=2)+'\n',encoding='utf8')
print(json.dumps(facts))
