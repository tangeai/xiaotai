"""Instrument only staged bitcode for the optional wake timing profile."""
import hashlib
import re

TARGETS = {'tcp_slowtmr', 'tcp_connect', 'tcp_input', 'tcp_rexmit_fast'}
PINS = {
    "tcp.c.o": "ab503494515de68562ee6bdbcc6c6d600a7c52d701dd42598d67650792dd9188",
    "tcp_in.c.o": "40ea7f542efb0dfa8bd333c9426a18caadf768dae679030ab860d23566d338d1",
    "tcp_out.c.o": "f75ee637fd5f12ee0d6e3c063467003789c991ae93ad6179351d0ea9feb0ada4",
}

# Each match is unique in pinned bitcode. Filter failed fast retransmits.
TCP = {
    'tcp.c.o': [('tcp_connect', 'store i32 2, i32* %13, align 4, !dbg !2286,', 0, 0),
                ('tcp_slowtmr', '@tcp_rexmit_rto_commit(%struct.tcp_pcb* nonnull %17)', 17, 1)],
    'tcp_in.c.o': [('tcp_input', 'store i32 4, i32* %460, align 4, !dbg !1139,', 451, 2)],
    'tcp_out.c.o': [('tcp_rexmit_fast', '%15 = tail call signext i8 @tcp_rexmit(', 0, 3)],
}


def patch(ir, src, label, rows):
    name = label.rsplit(':', 1)[-1]
    if name not in PINS:
        return ir
    digest = hashlib.sha256(src.read_bytes()).hexdigest()
    if digest != PINS[name] or '@br28_209_' in ir:
        raise ValueError('unexpected 209 input '+label)

    def insert(fn, pattern, code, after=False):
        nonlocal ir
        block = re.search(r'^define [^\n]*@'+fn+r'\([\s\S]*?^}', ir, re.M)
        matches = re.findall(r'^  [^\n]*'+pattern+r'[^\n]*$', block[0], re.M)
        if len(matches) != 1:
            raise ValueError('209 anchor mismatch '+fn+' '+pattern)
        line = matches[0]
        code += ', '+re.search(r'!dbg !\d+', line)[0]
        new = line+'\n'+code if after else code+'\n'+line
        ir = ir[:block.start()]+block[0].replace(line, new)+ir[block.end():]

    for fn, anchor, pcb, kind in TCP.get(name, []):
        code = f'  %ptr209_{kind} = bitcast %struct.tcp_pcb* %{pcb} to i8*\n'
        if kind == 3:
            code += '  %rc209 = sext i8 %15 to i32\n'
        rc = '%rc209' if kind == 3 else '0'
        if kind == 0:
            code += '  %port209 = load i16, i16* %43, align 2\n  %local209 = zext i16 %port209 to i32\n'
            rc = '%local209'
        code += f'  call void @br28_209_tcp(i32 {kind}, i8* %ptr209_{kind}, i32 {rc})'
        insert(fn, re.escape(anchor), code, after=kind in (2,3))
    rows.append(dict(kind='start209', name=name, input=label, sha256=digest,
                     sites=len(TCP[name])))
    return ir + '\ndeclare void @br28_209_tcp(i32, i8*, i32)\n'


def verify(rows):
    probes = [r for r in rows if r['kind'] == 'start209']
    if sorted(r['name'] for r in probes) != sorted(PINS) or sum(r['sites'] for r in probes) != 4:
        raise ValueError('incomplete 209 coverage '+str([r['name'] for r in probes]))
