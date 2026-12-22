"""Observe SDK network boundaries only. Leave the TiRTC archive untouched."""
import re,os
V8 = os.environ.get('XIAOTAI_XBB8') == '1'
TIMING = os.environ.get('XIAOTAI_AUDIO_BLACKBOX') == '1'
WHOLE = {'lwip_sendmsg': 8}
if TIMING:
    WHOLE.update(tcpip_send_msg_wait_sem=10, wired_low_level_output=11, lwip_recvfrom=12)
TARGETS = set(WHOLE)


def instrument(text, label, rows):
    if not label.endswith(('lwip_service138.a:sockets.c.o',
                           'lwip_service138.a:tcpip.c.o',
                           'lwip_port.a:wifi_ethernetif_liangniu.c.o')):
        return text
    def patch(m):
        name=m[1]
        if name not in TARGETS:return m[0]
        lines=m[0].splitlines()
        dbg=re.search(r'!dbg (!\d+)',m[0].split('\n',1)[1])[1]
        stages=[]
        def enter(k):
            stages.append(k)
            return f'  %x7s{k} = call i32 @xbb7_stage(i32 {k}), !dbg {dbg}'
        def leave(k):
            return f'  call void @xbb7_restore(i32 %x7s{k}), !dbg {dbg}'
        out=[lines.pop(0)]
        if re.match(r'[\w.$]+:',lines[0]):out.append(lines.pop(0))
        whole=WHOLE.get(name)
        if whole:out.append(enter(whole))
        returns=0
        for line in lines:
            k=0
            if 'call ' in line:
                if name=='tcpip_send_msg_wait_sem' and '@sys_mutex_lock(' in line:k=9
            if k:out.append(enter(k))
            if line.startswith('  ret '):
                returns+=1
                if whole:out.append(leave(whole))
            out.append(line.replace('tail call','call'))
            if k:out.append(leave(k))
        if not returns or len(stages)!=len(set(stages)):raise ValueError((name,stages,returns))
        rows.append(dict(name='xbb7:'+name,kind='xbb7-stage',input=label,stages=stages,returns=returns))
        return '\n'.join(out)
    result=re.sub(r'^define [^\n]*@([\w.$]+)\([^\n]*\{\n.*?^}',patch,text,flags=re.M|re.S)
    if os.environ.get('XIAOTAI_BR28_AUDIO_197')=='1' and label.endswith('lwip_service138.a:sockets.c.o'):
        anchor='  %144 = call signext i8 @netconn_send(%struct.netconn* %143, %struct.netbuf* nonnull %5) #10, !dbg !2434\n'
        end='  call void @xbb7_restore(i32 %x7s8), !dbg !2228\n  ret i32 %162, !dbg !2464'
        if result.count(anchor)!=1 or result.count(end)!=1:
            raise ValueError('unexpected lwip_sendmsg datagram or return site')
        result=result.replace(anchor,anchor+'  %udp197 = sext i8 %144 to i32\n  call void @br28_udp197(i32 %udp197), !dbg !2434\n')
        result=result.replace(end,'  call void @br28_sendmsg197(i32 %162), !dbg !2464\n'+end)
        result+='\ndeclare void @br28_udp197(i32)\ndeclare void @br28_sendmsg197(i32)\n'
        rows.append(dict(kind='tx197',name='udp-sendmsg',input=label))
    if result!=text:
        result+='\ndeclare i32 @xbb7_stage(i32)\ndeclare void @xbb7_restore(i32)\n'
    return result

def verify(rows):
    hooks=[r for r in rows if r['kind']=='xbb7-stage']
    stages=sorted(k for r in hooks for k in r['stages'])
    expected = [8, 9, 10, 11, 12] if TIMING else [8]
    if sorted(r['name'] for r in hooks)!=sorted('xbb7:'+n for n in TARGETS) or stages!=expected:
        raise RuntimeError(f'XBB7 incomplete, refusing to link: {hooks}')
