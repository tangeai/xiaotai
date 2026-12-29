"""Exercise the application's JPEG controller compiled for Cortex-M3.
Run python -B tests/wx_budget_replay.py /path/to/FW 0.6.68.
The input sequences are synthetic. The output is a control test, not an estimate of phone quality."""
from pathlib import Path
import sys, subprocess, struct, json, hashlib
fw=Path(sys.argv[1]).resolve()
ver=sys.argv[2]
src=Path(__file__).resolve().parent.parent/'app/air'
if len(sys.argv)==4:src=Path(sys.argv[3]).resolve()
sys.path.insert(0,str(fw/'test-env'))
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS
from unicorn.arm_const import UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_R0, UC_ARM_REG_PC
if not __debug__:raise RuntimeError("Enable assertions")
out=fw/'ui-replay'/ver
out.mkdir(exist_ok=True,parents=True)
gcc=Path(json.loads((fw/'paths.json').read_bytes())['bin'])
driver=out/'wx-budget-driver.c'
driver.write_text(r'''
#include "wx_pacing.h"
struct in {
   unsigned tick, holds, bytes, level, new_call, freeze;
   wx_budget_t state;
   unsigned decision;
};
__attribute__((section(".text.entry"),used))
void step(struct in *v) {
    wx_budget_t *b=&v->state;
    unsigned t=v->tick;
    if(v->new_call) wx_budget_init(b,t);
    if(v->freeze==1)b->failed=1;
    if(v->freeze==2)b->waits+=4;
    if(v->freeze==3)b->speech+=2;
    v->decision=0;
    for(unsigned i=0;i<12;i++){
        t+=83u;
        unsigned q=wx_measure(b,v->bytes,v->level,v->holds,t);
        if(q) {
            if(i!=11){v->decision=999;return;}
            v->decision=q;b->q=q;b->changes++;b->q_at=t;
        }
    }
    v->tick=t;
}
''',encoding='ascii')
elf=out/'wx-budget.elf'
binary=out/'wx-budget.bin'
def run(tool,*args):
    subprocess.run([str(gcc/('arm-none-eabi-'+tool+'.exe')),*map(str,args)],cwd=out,check=True)
run('gcc','-mthumb','-mcpu=cortex-m3','-mfloat-abi=soft','-fshort-enums','-Os','-I',src,'-nostdlib','-ffreestanding','-Wl,-Ttext=0x1000','-Wl,-e,step','-o',elf,driver,'-lc','-lgcc')
run('objcopy','-O','binary','-j','.text','-j','.rodata',elf,binary)
entry=struct.unpack_from('<I',elf.read_bytes(),24)[0]
cpu=Uc(UC_ARCH_ARM,UC_MODE_THUMB|UC_MODE_MCLASS)
cpu.mem_map(0x1000,0x7000)
cpu.mem_write(0x1000,binary.read_bytes())
def case(events,tick=0):
    cpu.mem_write(0x4000,b'\x00'*1024)
    rejects=0
    rows=[]
    for i,(sz,level,skip,freeze) in enumerate(events):
        rejects+=skip
        cpu.mem_write(0x4000,struct.pack('<6I',tick,rejects,sz,level,i==0,freeze))
        cpu.reg_write(UC_ARM_REG_SP,0x7ff0)
        cpu.reg_write(UC_ARM_REG_R0,0x4000)
        cpu.reg_write(UC_ARM_REG_LR,0x3001)
        cpu.emu_start(entry|1,0x3000,count=5000)
        assert cpu.reg_read(UC_ARM_REG_PC)==0x3000
        b=struct.unpack('<60I',cpu.mem_read(0x4000,240))
        assert b[0]==(tick+996)&0xffffffff
        tick=b[0]
        q,goal,changes,failed=b[6:10]
        assert 9<=q<=32 and 4280<=goal<=7440 and changes<=24
        assert b[12]==0 and b[23]==12*(i+1)
        rows.append(dict(q=q,goal=goal,changes=changes,failed=failed,rate=(b[34] or 12)))
    return rows
low=(4400,0,0,0);mid=(7440,1000,0,0)
step=case([mid,(7440,1000,1,0)]+[(7400,3200,2,0)]*8+[low]*10)
assert [r['goal'] for r in step]==[7440,7440,7440,7440,6900,6080,5560,4960,4560,4280,4280,4280,4280,4960,4960,6080,6080,6900,6900,7440],step
assert [s['rate'] for s in step]==[12,12,11,10]+[9]*7+[10,11]+[12]*7,step
assert case([(7500,0,5,0)]+[mid]*6)[0]['rate']==12
drains=case([(7400,9000,0,2)]*12+[mid]*4)
assert all(r['rate']==11 and r['goal']==7440 and r['q']==18 for r in drains[:12]),drains
assert drains[-1]['rate']==12
speech=case([(7440,3000,0,3)]*4)
assert speech[0]['rate']==9 and speech[0]['goal']==6080 and speech[-1]['goal']==4280
busy=case([(7700,24576,0,0)]*12)
assert busy[0]['goal']==6080 and busy[0]['rate']==9 and busy[-1]['q']==9
variable=[e for i in range(15) for e in ([low]*10+[(10800,0,0,0)]*7)]
cap=case(variable)
assert cap[-1]['changes']==24 and cap[-1]['q']==cap[-30]['q']
assert cap==case(variable,2**32-1690)
fail=case([(7410,0,0,1)]+[low]*12)
assert all(e['failed']==1 and e['changes']==0 and e['q']==18 for e in fail)
assert case([mid])[0]==dict(q=18,goal=7440,changes=0,failed=0,rate=12)
result=dict(version=ver,arm_controller_sha256=hashlib.sha256((src/'wx_pacing.h').read_bytes()).hexdigest(),app_sha256=hashlib.sha256((fw/'dist'/ver/'xiaotai-app.bin').read_bytes()).hexdigest(),synthetic=True,recovered_drains=drains,speech=speech,goal_steps=step,high_queue=busy,cap=cap[-1],wrap_same=True,freeze_ok=True,reset_ok=True)
(out/'wx-budget.json').write_text(json.dumps(result,indent=2)+'\n',encoding='ascii')
print('PASS',ver,'ARM JPEG policy',len(variable)*12,'pictures, 24 changes, pressure, recovery, failures and tick wrap')
