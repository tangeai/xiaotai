"""199D1 RX probes for staged BR28 objects. Pin both bytes and branch counts."""
import hashlib
import os
import re

TARGETS = {'lnWIFIUartRxTask', 'wifi_ethernetif_input', 'ip4_input', 'udp_input', 'ethernet_input'}
START209 = os.environ.get('XIAOTAI_START209') == '1'
if START209:
    import start209_link
    TARGETS.update(start209_link.TARGETS)
PINS = {
    'lnwifi.a:wifi_liangniu.c.o': '74ae7434ecf2dd3d73fb42cc2519e6a6962c72387a0fa9b0171300ca84d49320',
    'lwip_port.a:wifi_ethernetif_liangniu.c.o': '6d0bd1b5b44a24f40782ae44253da22088d5ba161c5a7f3d7555eff835427311',
    'lwip_service138.a:ip4.c.o': 'a7c5352e29cf4d2ca8c5f9f6de4b520f031f220bbdbb5b983f818d4d8d0b49ba',
    'lwip_service138.a:udp.c.o': '010026ce99d2ef44ae1b8ae299f1c289d1266a819c1c76093eea29ac7845abee',
    'lwip_service138.a:ethernet.c.o': '2dd2843a303e85d3b9c0be9e5c2809ce4cf72660310fc22b02ca3dc8db0b0b5a',
}


def guard203(ir):
    """Split only the pinned wired_low_level_input path before truncation."""
    anchor = ('  %11 = trunc i32 %10 to i16, !dbg !310\n'
              '  %12 = tail call %struct.pbuf* @pbuf_alloc(i32 0, i16 zeroext %11, i32 386) #6, !dbg !311\n')
    if ir.count(anchor)!=1 or '@br28_rx203_allow' in ir:
        raise ValueError('unexpected 203D1 WiFi allocation site')
    code = ('  %rx203 = call i32 @br28_rx203_allow(i32 %10), !dbg !310\n'
            '  %ok203 = icmp ne i32 %rx203, 0\n'
            '  br i1 %ok203, label %alloc203, label %skip203\n'
            'skip203:\n  ret void\nalloc203:\n')
    return ir.replace(anchor,code+anchor)+'\ndeclare i32 @br28_rx203_allow(i32)\n'


def pace_k(ir, member, label, digest, rows):
    # Two verified SDK calls only. Neither modifies packets nor hooks libTiRTC.
    if member=='lwip_service138.a:udp.c.o':
        anchor=re.findall(r'^  %108 = tail call signext i8 @ip4_output_if_src\(%struct.pbuf\* nonnull %55, [^\n]+!dbg !931$',ir,re.M)
        layout='%struct.pbuf = type { %struct.pbuf*, i8*, i16, i16, i8, i8, i8, i8 }'
        if len(anchor)!=1 or layout not in ir or '@xk_ip' in ir:raise ValueError('K IP anchor')
        before=('  %k_ptr = getelementptr inbounds %struct.pbuf, %struct.pbuf* %55, i32 0, i32 2\n'
                '  %k_len = load i16, i16* %k_ptr, align 2\n'
                '  %k_bytes = zext i16 %k_len to i32\n'
                '  call void @xk_ip(%struct.pbuf* %55, i32 %k_bytes), !dbg !931\n')
        ir=ir.replace(anchor[0],before+anchor[0])+'\ndeclare void @xk_ip(%struct.pbuf*, i32)\n'
        rows.append(dict(kind='k-pace',name='udp-media',input=label,sha256=digest,sites=1))
    if member=='lnwifi.a:wifi_liangniu.c.o':
        anchor=re.findall(r'^  %11 = tail call i32 @cbuf_write\(%struct._cbuffer\* nonnull @wifi_tx_cbuffer, i8\* %0, i32 %8\) #12, !dbg !636$',ir,re.M)
        if (len(anchor)!=1 or '@xk_queue' in ir or 'call void @br28_wire203(' not in ir
                or 'call i32 @br28_uart206(' not in ir):raise ValueError('K UART anchor')
        dbg=anchor[0].split('!dbg ')[1]
        after='\n  call void @xk_queue(i8* %0, i32 %8, i32 %11), !dbg '+dbg
        ir=ir.replace(anchor[0],anchor[0].replace('tail call','call')+after)
        ir+='\ndeclare void @xk_queue(i8*, i32, i32)\n'
        rows.append(dict(kind='k-pace',name='uart-enqueue',input=label,sha256=digest,sites=1))
    return ir


def patch(ir, src, label, rows):
    if START209:
        ir = start209_link.patch(ir, src, label, rows)
    member = label.replace('\\', '/').split('/')[-1]
    if member not in PINS:
        return ir
    digest = hashlib.sha256(src.read_bytes()).hexdigest()
    if digest != PINS[member] or '@br28_d1_' in ir:
        raise ValueError('unexpected 199D1 RX input '+member)
    if not START209:
        if os.environ.get('XIAOTAI_K_PACE')=='1':
            ir=pace_k(ir,member,label,digest,rows)
        # Keep the physical-page guard before pbuf allocation in both profiles.
        if member.startswith('lwip_port'):
            ir = guard203(ir)
            rows.append(dict(kind='guard203', name='rx-before-pbuf', input=label, sha256=digest))
        return ir
    decl = ['event(i32)']
    sites = 0

    def insert(func, anchor, code, count=1):
        nonlocal ir, sites
        m = re.search(r'^define [^\n]*@'+func+r'\([^\n]*\{\n.*?^}', ir, re.M | re.S)
        if not m:
            raise ValueError('missing '+func)

        def add(line):
            dbg = re.search(r', !dbg !\d+', line[0])
            if not dbg:
                raise ValueError('no location '+anchor)
            return '  '+code.replace('\n', '\n  ')+dbg[0]+'\n'+line[0]

        body, n = re.subn(r'^  '+anchor+r'[^\n]*', add, m[0], flags=re.M)
        if n != count:
            raise ValueError(f'{func} {anchor} matched {n}, expected {count}')
        ir = ir[:m.start()]+body+ir[m.end():]
        sites += n

    def event(func, anchor, k, count=1):
        insert(func, anchor, f'call void @br28_d1_event(i32 {k})', count)

    if member.startswith('lnwifi'):
        func = 'lnWIFIUartRxTask'
        decl.append('uart(i32, i32, i32, i32)')
        event(func, '%58 = load i32, i32\\* @receive_timeout_cnt', 0)
        event(func, '%46 = tail call i32 .*@printf', 1)
        insert(func, '%96 = icmp eq i32 %95, %94',
               '%d1crc = icmp ne i32 %95, %94\n'
               '%d1kind = select i1 %d1crc, i32 2, i32 99\n'
               'call void @br28_d1_event(i32 %d1kind)')
        for partial, got in [(1, 68), (0, 76)]:
            insert(func, f'%{got+2} = icmp eq i8 %{got+1}, -95',
                   f'%d1cmd{partial} = zext i8 %{got+1} to i32\n'
                   f'call void @br28_d1_uart(i32 {partial}, i32 %48, i32 %{got}, i32 %d1cmd{partial})')
    elif member.startswith('lwip_port'):
        if os.environ.get('XIAOTAI_203D1')=='1':
            ir=guard203(ir)
            rows.append(dict(kind='guard203',name='rx-before-pbuf',input=label,sha256=digest))
        decl.append('alloc(i8*, i32)')
        event('wifi_rx_parse', '%14 = tail call i32 .*@printf', 3)
        insert('wifi_ethernetif_input', r'%13 = icmp eq %struct.pbuf\* %12, null',
               '%d1p = bitcast %struct.pbuf* %12 to i8*\n'
               'call void @br28_d1_alloc(i8* %d1p, i32 %10)')
        event('wifi_ethernetif_input', '%45 = tail call i32 @puts', 4)
    elif member.endswith(':ethernet.c.o'):
        event('ethernet_input', 'store i16 %8, .*@lwip_stats', 5)
    elif member.endswith(':ip4.c.o'):
        decl.append('ip(i8*, i32, i32, i32, i8*)')
        insert('ip4_input', '%38 = icmp ugt i32 %34, %37',
               '%d1p = bitcast %struct.pbuf* %0 to i8*\n'
               '%d1n = zext i16 %30 to i32\n'
               'call void @br28_d1_ip(i8* %d1p, i32 %28, i32 %d1n, i32 %37, i8* %6)')
        for reg, k in [(67, 6), (80, 7), (17, 9)]:
            event('ip4_input', f'store i16 %{reg}, .*@lwip_stats', k)
        event('ip4_input', r'store i16 %\d+, .*@lwip_stats, i32 0, i32 3, i32 3\)', 8, 6)
    else:
        decl.extend(['udp(i8*, i32)', 'flow(i8*, i8*, i32, i32)'])
        insert('udp_sendto_if_src', '%108 = tail call signext i8 @ip4_output_if_src',
               '%d1local = bitcast %struct.ip4_addr* %5 to i8*\n'
               '%d1peer = bitcast %struct.ip4_addr* %2 to i8*\n'
               '%d1lp = zext i16 %65 to i32\n'
               '%d1rp = zext i16 %3 to i32\n'
               'call void @br28_d1_flow(i8* %d1local, i8* %d1peer, i32 %d1lp, i32 %d1rp)')
        insert('udp_input', '%26 = load i32, .*@ip_data',
               '%d1h = bitcast %struct.udp_hdr* %25 to i8*\n'
               '%d1lenp = getelementptr inbounds %struct.pbuf, %struct.pbuf* %0, i32 0, i32 2\n'
               '%d1n = load i16, i16* %d1lenp, align 2\n'
               '%d1bytes = zext i16 %d1n to i32\n'
               'call void @br28_d1_udp(i8* %d1h, i32 %d1bytes)')
        for reg, k in [(12, 10), (18, 11), (121, 13), (162, 14)]:
            event('udp_input', f'store i16 %{reg}, .*@lwip_stats', k)
        event('udp_input', r'store i16 %\d+, .*@lwip_stats, i32 0, i32 6, i32 3\)', 12, 3)
    rows.append(dict(kind='rx199d1', name=member, input=label, sha256=digest, sites=sites))
    return ir + ''.join('\ndeclare void @br28_d1_'+sig+'\n' for sig in decl)


def verify(rows):
    if os.environ.get('XIAOTAI_K_PACE')=='1':
        if START209 or sorted(r['name'] for r in rows if r['kind']=='k-pace')!=['uart-enqueue','udp-media']:
            raise ValueError('K pacing inputs incomplete')
    if START209:
        start209_link.verify(rows)
    if os.environ.get('XIAOTAI_203D1')=='1' and sum(r['kind']=='guard203' for r in rows)!=1:
        raise ValueError('missing WiFi preflight')
    if not START209:
        return
    probes = [r for r in rows if r['kind'] == 'rx199d1']
    if sorted(r['name'] for r in probes) != sorted(PINS) or sum(r['sites'] for r in probes) != 28:
        raise ValueError('incomplete 199D1 RX coverage')
