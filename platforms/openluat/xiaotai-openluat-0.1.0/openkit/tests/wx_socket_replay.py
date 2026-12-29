"""Exercise the linked ARM socket adapter against a synthetic in-memory
sink. No modem, sockets, DNS, device files or user data are accessed.
Run with: python -B wx_socket_replay.py <work/FW> <app-version>
"""
import hashlib, json, struct, sys
if not __debug__ or len(sys.argv) != 3:
    raise SystemExit(__doc__)
import ui_replay as ui

u, syms, call = ui.u, ui.sym, ui.m.call
for token in ('base_lwip_sendmsg', 'air_link_start', 'air_link_stats', 'errno'):
    assert token in syms, token
for name in ('vPortEnterCritical', 'vPortExitCritical'):
    ui.hook(syms[name], ui.null)
def read(ptr, fmt):
    return struct.unpack(fmt, u.mem_read(ptr, struct.calcsize(fmt)))
seen = []
metrics = {}
def report(key, value, *_):
    field = ui.m.string(key)
    if field.startswith('live.wire.'):
        metrics[field[10:]] = value
    return 0
stub = 0x20035200
u.mem_write(stub, b'\x70\x47')
services = read(syms['xt'], '<I')[0]
u.mem_write(services + 8, ui.p32(stub | 1))
ui.hook(stub, report)
def sink(fd, ptr, flags, _):
    assert (fd, flags) == (7, 8)
    addr, n, iov, cnt, control, clen, old_flags = read(ptr, '<7I')
    assert (addr, n, control, clen, old_flags) == metadata
    data = bytearray()
    for j in range(cnt):
        a, b = read(iov + 8*j, '<II')
        if b:
            data.extend(u.mem_read(a, b))
    assert data == expected
    seen.append((ptr, cnt, len(data)))
    if ret < 0:
        u.mem_write(syms['errno'], ui.p32(11))
    return ret
ui.hook(syms['base_lwip_sendmsg'], sink)

def run(counts, gather, *, off=0, dest=True, ctrl=False, result=None):
    global metadata, expected, ret
    base = 0x20039000
    hdr, vec, payload = base + off, base + 128 + off, base + 512 + off
    expected = bytearray()
    for i, n in enumerate(counts):
        pattern = bytes((j * 17 + i * 7 + 11) & 255 for j in range(n))
        if n:
            u.mem_write(payload, pattern)
        u.mem_write(vec + i*8, struct.pack('<II', payload if n else 0, n))
        expected.extend(pattern)
        payload += n + 5
    a, n = (base+320+off, 16) if dest else (0, 0)
    c, m = (base+400, 8) if ctrl else (0, 0)
    metadata = (a, n, c, m, 0)
    original = struct.pack('<7I', a, n, vec, len(counts), c, m, 0)
    u.mem_write(hdr, original)
    ret = result if result is not None else sum(counts)
    before = len(seen)
    rc = call('lwip_sendmsg', 7, hdr, 8)
    assert rc == ret & 0xffffffff and len(seen)==before+1
    assert seen[-1][1] == (1 if gather else len(counts))
    assert (seen[-1][0] != hdr) == gather
    assert bytes(u.mem_read(hdr, 28)) == original
    if gather:
        assert not any(u.mem_read(syms['joined'], len(expected)))
    ui.now += 20

run([12, 4], False)
call('air_link_start')
for off in range(4):
    run([12, 0, 1080], True, off=off)
run([12, 1652], True, dest=False)
run([12, 1653], False)
run([7, 6], False, ctrl=True)
run([100], False)
run([1]*16, True)
run([1]*17, False)
run([11, 110], True, result=87)
run([2, 6], True, result=-1)
call('air_link_stats', 1)
for k, v in dict(tx=11, fail=1, again=1, partial=1, peak=1665, gathered=8,
                 no_addr=1, with_addr=11, err=11, out=4*1092+1664+1665+13+100+16+17+87).items():
    assert metrics.get(k)==v, (k,metrics.get(k),v)
run([12, 4], False)
call('air_link_start')
call('air_link_stats', 1)
assert all(metrics[k] == 0 for k in ('tx', 'out', 'fail', 'partial', 'gathered'))
data = dict(version=ui.ver, sha256=hashlib.sha256((ui.work/"dist"/ui.ver/"xiaotai-app.bin").read_bytes()).hexdigest(),
            cases=len(seen), misaligned_headers=[1,2,3], synthetic=True,
            checks=['gather bytes','boundary','pass-through','partial','EAGAIN','cleanup','session reset'])
(ui.report/'wx-socket.json').write_text(json.dumps(data, indent=2)+'\n', encoding='utf8')
print('ARM socket adapter checks passed', len(seen), data['sha256'])
