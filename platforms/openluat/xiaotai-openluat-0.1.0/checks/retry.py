"""Run the unmodified, released ARM worker, both UI buffers, LVGL, touch and
LCD sink together. The only media is a generated moving four-colour chart."""
import sys,types,hashlib
from pathlib import Path
q=Path(__file__).resolve().parent
tests=q.parent/'openkit/tests'
sys.path.insert(0,str(tests))
ui=types.ModuleType('panel_harness')
front=(tests/'ui_replay.py').read_text(encoding='utf8').split("if __name__=='__main__' and '--hm'")[0]
exec(compile(front,'panel_replay','exec'),ui.__dict__)
print('Image',hashlib.sha256(ui.image).hexdigest())
for key in ('vPortEnterCritical','vPortExitCritical'):
    if key in ui.sym:ui.hook(ui.sym[key],ui.null)
import behavior_replay
task=behavior_replay.check(ui.m,ui.sym,ui.hook)
import struct
# A GUI-only retry must not consume or double count a new media frame.
raw=0x0c600000
u,m=ui.u,ui.m
u.mem_write(raw,struct.pack('<BB2xIII3B',4,1,600,0,99,1,1,1)+bytes(520))
assert m.call('tirtc_ui_publish_call',raw)==0
ui.step(4);assert u.mem_read(ui.sym['ui_page'],1)[0]==10
xt=struct.unpack('<I',u.mem_read(ui.sym['xt'],4))[0]
sink=0x20031900
u.mem_write(sink,b'\x70\x47')
u.mem_write(xt+24,struct.pack('<I',sink+1))
counts=[0]
def draw(x,y,w,h):
    if (x,y,w,h)==(16,16,288,288):
        counts[0]+=1
        if counts[0] in (1,2):return -203
    ui.flush(x,y,w,h)
    return 0
ui.hook(sink,draw)
before=m.call('air_call_screen_count')
back=m.call('air_video_back_buffer')
assert back
u.mem_write(back,b'\x34\x12'*(288*288))
assert m.call('tirtc_ui_publish_frame',back,288,288)==0
ui.step(1);assert counts==[1] and m.call('air_call_screen_count')==before
ui.step(1);assert counts==[2] and m.call('air_call_screen_count')==before
ui.step(1);assert counts==[3] and m.call('air_call_screen_count')==before+1
ui.step(6);assert counts==[3],counts
m.call('air_video_damage');ui.step(2)
assert counts==[4] and m.call('air_call_screen_count')==before+1
assert m.call('air_call_controls_visible')
for x,y in ((16,16),(303,303),(152,74)):
    assert struct.unpack_from('<H',ui.screen,((479-x)*320+y)*2)[0]==0x1234
u.mem_write(raw,struct.pack('<BB2xIII3B',5,1,600,0,100,1,1,1)+bytes(520))
m.call('tirtc_ui_publish_call',raw)
m.call('air_video_damage');ui.step(3)
assert u.mem_read(ui.sym['ui_page'],1)[0]==11 and counts==[4]
print('PASS two simulated LCD failures, retry, no duplicate fresh frames, no late re-paint on hangup')
