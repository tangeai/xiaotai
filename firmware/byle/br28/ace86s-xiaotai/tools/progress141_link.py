"""Observe C/LLVM boundaries on copied link inputs; never edit switch asm."""
from pathlib import Path
import hashlib,json,os,re,subprocess,sys,shutil,tomllib
HERE=Path(__file__).resolve().parent
BIN=Path(os.environ.get('BYLE_TOOL_DIR', ''))
AR=BIN/'llvm-ar.exe';CC=BIN/'clang.exe';LD=BIN/'pi32v2-lto-wrapper.exe'
def run(args):return subprocess.check_output([str(x) for x in args])
def functions(t):return list(re.finditer(r'^define [^\n]*@([\w.$]+)\([^\n]*\{\n.*?^}',t,re.M|re.S))
def insert_entry(body,extra):
    start=body.index('\n')+1
    if re.match(r'[\w.$]+:',body[start:]):start=body.index('\n',start)+1
    return body[:start]+extra+body[start:]
def transform(t,label):
    attrs={m[1] for m in re.finditer(r'^attributes #(\d+) = \{[^\n]*"interrupt"[^\n]*\}',t,re.M)}
    rows=[]
    def patch(m):
        b=m[0];name=m[1];header=b.splitlines()[0]
        if name=='wdt_clear':
            b=b.replace('@wdt_clear(', '@hp_hw_clear(',1)
            b=b.replace(' local_unnamed_addr','').replace(' #',' noinline #',1)
            rows.append(dict(name=name,kind='private-original-hardware-clear',input=label))
        elif any(re.search(r' #'+a+r'\b',header) for a in attrs):
            b=insert_entry(b,f'  call void @hp_irq(i32 {int(name=="__time_tick")})\n')
            rows.append(dict(name=name,kind='lightweight-irq-heartbeat',input=label))
            if os.environ.get('XIAOTAI_DIAG191')=='1' and re.search(r'^  ret ',b,re.M):
                kind=0 if name=='__time_tick' else 1 if name.startswith(('audio','alink','br22_sbc')) else 2 if name.startswith(('uart','UT')) else 3
                loc=re.search(r'!dbg (!\d+)',m[0].split('\n',1)[1])[1]
                b=insert_entry(b,f'  %d3start = call i32 @d3_irq_enter(), !dbg {loc}\n')
                b,n=re.subn(r'^  ret ',f'  call void @d3_irq_leave(i32 %d3start, i32 {kind}), !dbg {loc}\n  ret ',b,flags=re.M)
                rows.append(dict(name='irq:'+name,kind='diag191-irq',category=kind,returns=n,input=label))
        elif name in ('adapter_write_pcm','adapter_read_pcm'):
            b,n=re.subn(r'^(  ret [^\n]*)',r'  call void @hp_work(i32 0)\n\1',b,flags=re.M);assert n
            rows.append(dict(name=name,kind='completed-work-heartbeat',input=label,returns=n))
        if b!=m[0]:
            loc=re.search(r'!dbg (!\d+)',m[0].split('\n',1)[1]);assert loc,name
            b=re.sub(r'^(  call[^\n]*@hp_(?:irq|work)\([^\n]*\))$',lambda q:q[0]+', !dbg '+loc[1],b,flags=re.M)
        assert re.findall(r'asm[^\n]*',b)==re.findall(r'asm[^\n]*',m[0]),name
        return b.replace('tail call','call') if b!=m[0] else b
    t=re.sub(r'^define [^\n]*@([\w.$]+)\([^\n]*\{\n.*?^}',patch,t,flags=re.M|re.S)
    if any(r['name']=='wdt_clear' for r in rows):
        t+='\ndefine void @wdt_clear() noinline section ".os_ram_code" {\nentry:\n  call void @hp_boot_clear()\n  ret void\n}\ndeclare void @hp_boot_clear()\n'
    if '@os_wdt_clr.wdt_clr_core =' in t:
        t+='\ndefine void @hp_idle_read(i32* %out) section ".os_ram_code" {\nentry:\n  %a = load volatile i32, i32* @cpu0_stub, align 4\n  %b = load volatile i32, i32* @cpu1_stub, align 4\n  %m = load volatile i8, i8* @os_wdt_clr.wdt_clr_core, align 1\n  %t = load volatile i8, i8* @os_cpu_core_bit, align 1\n  %mi = zext i8 %m to i32\n  %ti = zext i8 %t to i32\n  %p1 = getelementptr i32, i32* %out, i32 1\n  %p2 = getelementptr i32, i32* %out, i32 2\n  %p3 = getelementptr i32, i32* %out, i32 3\n  store i32 %a, i32* %out, align 4\n  store i32 %b, i32* %p1, align 4\n  store i32 %mi, i32* %p2, align 4\n  store i32 %ti, i32* %p3, align 4\n  ret void\n}\n'
        rows.append(dict(name='hp_idle_read',kind='read-existing-globals',input=label))
    if rows:t+='\ndeclare void @hp_irq(i32)\ndeclare void @hp_work(i32)\n'
    if any(r['kind']=='diag191-irq' for r in rows):
        t+='\ndeclare i32 @d3_irq_enter()\ndeclare void @d3_irq_leave(i32,i32)\n'
    return t,rows

def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_tirtc(path, repo):
    pin = tomllib.loads((repo / 'third_party/tirtc.release.pin').read_text(encoding='utf8'))
    entry, = pin['libs']
    if path != (repo / entry['path'] / entry['name']).resolve() or sha(path) != entry['sha256']:
        raise ValueError('expected the pinned, unmodified TiRTC archive')
    return entry['sha256']


def main():
    stages=os.environ.get('XIAOTAI_XBB7_STAGES')=='1'
    if stages:
        import xbb7_link
    sdk=Path.cwd();out=HERE.parent/'build/progress141-inputs';out.mkdir(exist_ok=True)
    names=set(json.loads((HERE/'kernel-trace-irq-names.json').read_text()))
    names={re.sub(r'\.\d+$','',n) for n in names}|{'wdt_clear','msys_to_p11_common_cmd','___exception_analyze','idle_hook','adapter_write_pcm','adapter_read_pcm'}
    if stages:names.update(xbb7_link.TARGETS)
    wifi190=os.environ.get('XIAOTAI_WIFI190')=='1'
    if wifi190:
        import wifi190_link
        if not stages or not xbb7_link.V8: raise ValueError('190 requires XBB7 and XBB8')
        names.add('lnWIFIUartTxTask')
    trial191=os.environ.get('XIAOTAI_BR28_AUDIO_191')=='1'
    trial193=os.environ.get('XIAOTAI_BR28_AUDIO_193')=='1'
    if trial193 and not trial191:raise ValueError('193 requires the 191 audio profile')
    if trial191:
        if not wifi190:raise ValueError('191 requires SRDY and XBB8')
    rxD1=os.environ.get('XIAOTAI_199D1')=='1'
    if rxD1:
        if not (trial191 and os.environ.get('XIAOTAI_BR28_AUDIO_199')=='1'):raise ValueError('D1 needs 199')
        import rx199d1_link
        names.update(rx199d1_link.TARGETS)
    receipt=[];cache={}
    def obj(src,dst,label):
        ir=dst.with_suffix('.ll');run([CC,'-target','pi32v2','-mcpu=r3','-S','-emit-llvm','-x','ir',src,'-o',ir])
        original=ir.read_text();patched,rows=transform(original,label)
        if stages:patched=xbb7_link.instrument(patched,label,rows)
        if wifi190:patched=wifi190_link.patch(patched,src,label,rows)
        if rxD1:patched=rx199d1_link.patch(patched,src,label,rows)
        if not rows:return False
        ir.write_text(patched,encoding='utf8',newline='\n')
        run([CC,'-target','pi32v2','-mcpu=r3','-c','-emit-llvm','-x','ir',ir,'-o',dst])
        receipt.extend(rows);return True
    tirtc = []
    def patch_path(raw):
        p=(sdk/raw).resolve()
        # Never scan, instrument or repack TiRTC, including diagnostic links.
        if p.name.casefold() == 'libtirtc.a':
            tirtc.append((p, check_tirtc(p, HERE.parents[4])))
            cache[p] = raw
            return raw
        if p in cache:return cache[p]
        if p.suffix not in ('.a','.o'):return raw
        text=run([BIN/'llvm-nm.exe','-A',p]).decode(errors='replace');lines=[]
        for line in text.splitlines():
            m=re.search(r': ([0-9a-f-]+) ([tTW]) ([\w.$]+)$',line)
            if m and m[3] in names:lines.append(line)
        if not lines:cache[p]=raw;return raw
        dst=out/(hashlib.sha256(str(p).encode()).hexdigest()[:8]+'-'+p.name)
        if p.suffix=='.a':
            shutil.copyfile(p,dst)
            members={line[len(str(p))+1:].split(':',1)[0] for line in lines}
            for i,member in enumerate(sorted(members)):
                sub=out/(dst.stem+'-'+str(i));sub.mkdir(exist_ok=True)
                old=sub/member;old.write_bytes(run([AR,'p',p,member]));new=sub/('new-'+member)
                if obj(old,new,str(p)+':'+member):old.write_bytes(new.read_bytes());run([AR,'rcs',dst,old])
        else:
            if not obj(p,dst,str(p)):cache[p]=raw;return raw
        cache[p]=dst.as_posix();return dst.as_posix()
    result=[]
    for arg in sys.argv[1:]:
        if arg.startswith('@'):
            paths=[patch_path(p) for p in Path(arg[1:]).read_text().split()]
            rsp=out/'objects.rsp';rsp.write_text(' '.join('"'+p.replace('\\','/')+'"' for p in paths));result.append('@'+rsp.as_posix())
        elif arg.endswith(('.a','.o')):result.append(patch_path(arg))
        else:result.append(arg)
    if len(tirtc) != 1:
        raise ValueError('expected exactly one direct TiRTC link input')
    for name in ('wdt_clear','hp_idle_read','__time_tick','adapter_write_pcm','adapter_read_pcm'):
        assert sum(r['name']==name for r in receipt)==1,(name,receipt)
    if trial191 and os.environ.get('XIAOTAI_BR28_AUDIO_197')=='1' and sorted(r['name'] for r in receipt if r['kind']=='tx197')!=['uart-depth','udp-sendmsg']:
        raise ValueError('197 transport probes incomplete')
    if rxD1:rx199d1_link.verify(receipt)
    if stages:xbb7_link.verify(receipt)
    if wifi190 and sum(r['kind']=='srdy190' for r in receipt)!=1:raise ValueError('missing Wi-Fi fix')
    inputs={str(p):dict(output=q,before=sha(p),after=sha(Path(q) if Path(q).is_absolute() else p)) for p,q in cache.items()}
    if os.environ.get('XIAOTAI_THREAD_STACK_WRAP') == '1':
        result = ['--wrap=os_task_create', '--undefined=__wrap_os_task_create'] + result
    rc = subprocess.run([str(LD),*result]).returncode
    path, expected = tirtc[0]
    if sha(path) != expected:
        raise ValueError('TiRTC changed during link')
    report = dict(rows=receipt, inputs=inputs, link_returncode=rc, tirtc_sha256=expected)
    (HERE.parent/'build'/'progress141-link-receipt.json').write_text(json.dumps(report,indent=2)+'\n')
    return rc
if __name__=='__main__':sys.exit(main())
