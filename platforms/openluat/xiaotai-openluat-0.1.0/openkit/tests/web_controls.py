"""Read actual LVGL labels from the app and tap them. Synthetic sessions only."""
from pathlib import Path
import struct,sys,types,hashlib
assert __debug__
tests=Path(__file__).resolve().parent
sys.path.insert(0,str(tests))
ui=types.ModuleType('air_control_view')
front=(tests/'ui_replay.py').read_text(encoding='utf8').split("if __name__=='__main__' and '--hm'")[0]
exec(compile(front,'control_harness','exec'),ui.__dict__)
for k in ('vPortEnterCritical','vPortExitCritical'):
    if k in ui.sym:ui.hook(ui.sym[k],ui.null)
from hm_replay import Bench
b=Bench(ui)
print('Air control image',hashlib.sha256(ui.image).hexdigest())
def text(btn):
    key='tirtc_ui.c:'+btn+'_button'
    obj=b.read(b.sym[key] if key in b.sym else b.sym[btn+'_button'])
    label=b.call('lv_obj_get_child',obj,0)
    assert label
    return b.string(b.call('lv_label_get_text',label),64)
def state(mic,cam):
    assert b.call('tirtc_ui_publish_audio_settings',8,8,1,mic)==0
    b.publish('call',struct.pack('<BB2xIII3B',4,1,session,32,ui.now,incoming,wx,cam))
    b.page(10)
    assert b.call('air_call_controls_visible')
    labels=tuple(text(n) for n in ('mute','camera','hangup'))
    assert labels==('关麦克风' if mic else '开麦克风','关摄像头' if cam else '开摄像头','挂断'),labels
    return labels
def press(x,y,code,value):
    n=len(b.actions);b.tap(x,y)
    assert len(b.actions)==n+1,(wx,incoming,code,b.actions[-2:])
    b.event(code,value)
def chart():
    u=ui.u
    n=192 if wx else 320
    u.mem_write(0x0c600000,b''.join(struct.pack('<H',c)*(n//4)for c in [0xf800,0x07e0,0x001f,0xffff])*(192 if wx else 240))
    assert b.call('tirtc_ui_publish_frame',0x0c600000,n,192 if wx else 240)==0
    b.step(3)
for wx in (1,0):
    for incoming in (0,1):
        session=37+wx*10+incoming
        b.show(0)
        first=state(1,1)
        chart()
        if wx and not incoming:ui.frame('web-call-on')
        x,y1,y2,y3=(266,67,134,201) if wx else (294,55,120,185)
        press(x,y1,15,0);state(0,1)
        press(x,y2,16,0);second=state(0,0)
        if wx and not incoming:ui.frame('web-call-off')
        press(x,y1,15,1);state(1,0)
        press(x,y2,16,1);assert state(1,1)==first
        press(x,y3,12,session)
        b.publish('call',struct.pack('<BB2xIII3B',0,0,session,0,ui.now,incoming,wx,0))
        b.step(3)
        print('WeChat' if wx else 'Peer','in' if incoming else 'out',*first,*second)
print('PASS four directions, labels, mute, restore, camera toggle, hangup and action counts')
