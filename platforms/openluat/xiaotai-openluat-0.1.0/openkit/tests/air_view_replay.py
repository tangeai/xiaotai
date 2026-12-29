"""Independent geometry oracle for square calls and QVGA device calls."""
import struct
from fractions import Fraction
def check(m,u,rgb,rotate):
    src,dest=0x0c600000,0x0c6c0000
    guard=b'\x4a\xef'*32
    cases=((320,240),(240,320),(256,192),(192,256),(192,144),(144,192),(192,192),
           (640,480),(480,640),(640,360),(8,8),(8,640),(640,8))
    count=0
    for width,height in cases:
        field=tuple(((x*193)^(y*67)^(x<<8))&65535 for y in range(height) for x in range(width))
        u.mem_write(src,struct.pack('<%dH'%len(field),*field))
        for vw,vh in ((320,240),(240,240),(256,256),(288,288),(320,320)):
            def wire(i,j):return (i if rotate else vw-1-i)*vh+(vh-1-j if rotate else j)
            n=vw*vh
            for turn in (0,1):
                u.mem_write(dest-64,guard);u.mem_write(dest+n*2,guard)
                if vw!=vh:m.call('air_video_fit',dest,src,width,height,turn)
                else:m.call('air_square_view',dest,src,width,height,turn,vw)
                assert bytes(u.mem_read(dest-64,64))==bytes(u.mem_read(dest+2*n,64))==guard
                w,h=(height,width) if turn else (width,height)
                zoom=max(Fraction(vw,w),Fraction(vh,h))
                ax=[int(Fraction(w,2)+Fraction(2*i+1-vw,2)/zoom) for i in range(vw)]
                ay=[int(Fraction(h,2)+Fraction(2*j+1-vh,2)/zoom) for j in range(vh)]
                pixels=struct.unpack('<%dH'%n,u.mem_read(dest,n*2))
                for j,b in enumerate(ay):
                    for i,a in enumerate(ax):
                        k=(height-1-a)*width+b if turn else b*width+a
                        assert pixels[wire(i,j)]==field[k],('geometry',vw,width,height,turn,i,j)
                count+=1
                if (vw!=vh and (width,height)==(320,240)) or (vw==vh and (width,height)==(192,192)):
                    if vw!=vh:assert m.call('tirtc_port_present_call_video',dest,0)==1
                    else:assert m.call('air_video_window',dest,vw,vh)==1
                    for y in range(vh):
                        for x in range(vw):
                            assert rgb((320-vw)//2+x if vw==vh else 80+x,(320-vh)//2+y)==pixels[wire(x,y)],('panel',vw,turn,x,y)
    for ptr,w,h in ((dest,256,240),(dest,321,240),(dest+2,256,256),(0,256,256),(dest,0,0),(dest,304,304),(dest,320,288)):
        assert m.call('air_video_window',ptr,w,h)==0
    print('ARM cover crop OK:',count,'source/view/orientation cases, guards, panel composition and invalid windows',flush=True)
