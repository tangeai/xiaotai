"""Air setup wizard. Only publishes synthetic UI state, never invokes the platform."""
import struct


def run(b):
    def platform(state=2,code=b'',seconds=0,required=True,busy=False,api=False,mqtt=False):
        fields=bytearray(228)
        fields[:9]=bytes((1,1,api,mqtt,1,0,busy,required,state))
        fields[9:9+len(code)]=code
        struct.pack_into('<H',fields,224,seconds)
        b.publish('platform',fields)
        b.step(3)

    def network(online):
        b.publish('network',bytes([1,online,0,0,0,1,3 if online else 2])+bytes(300))
        b.step(3)

    def digits():
        label=b.read(b.sym['binding_code'])
        assert label
        return b.string(b.call('lv_label_get_text',label),20)

    b.show(0)
    network(False)
    platform(1)
    b.page(8)
    network(True)
    platform(2,b'12345X',6)
    b.page(9)
    assert digits()=='------'
    platform(2,b'000000',2)
    assert digits()=='000000'
    b.delay(2100)
    assert digits()=='------'
    before=len(b.actions)
    b.tap(288,66);b.tap(288,66)
    assert sum(a[0]==20 for a in b.actions[before:])==1,b.actions[before:]
    platform(4,busy=True)
    assert digits()=='------'
    count=len(b.actions)
    b.tap(288,66)
    assert len(b.actions)==count
    platform(3,required=False,api=True,mqtt=False)
    b.page(9)
    platform(3,required=False,api=True,mqtt=True)
    b.page(0)
    # A reconnect must not open the wizard. A confirmed unbind must.
    platform(3,required=False,api=False,mqtt=False)
    b.page(0)
    platform(1)
    b.page(9)
    platform(3,required=False,api=True,mqtt=True)
    b.page(0)
    count=len(b.actions)
    b.tap(298,172)
    assert b.read(b.sym['qr_layer']) and len(b.actions)==count
    b.tap(28,42)
    assert not b.read(b.sym['qr_layer'])
    b.ok('Setup UI: network gate, code syntax and expiry, retry debounce, bound + MQTT, reconnect, unbind, no-contact QR')
