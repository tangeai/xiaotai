"""Strictly validate EC718HM native runtime and XIP application ranges."""
import struct,zlib,json
from arm import sha,need,Path,dump,run
XIP=0x800000
START=0x350000
END=0x4ee000
LIMIT=END-START
BOOT={'BL':(0x3000,0x20000),'CP':(0x2d000,0x91000),'AP':(0x91000,START)}
APP_XIP=XIP+START
HEAD=struct.Struct('<16I')
ABI=0x10000
MAGIC=0x31505458
def table_bytes(api):
    order=api['order']
    need(len(order)==len(api['imports']) and set(order)==set(api['imports']),'Wrong import list')
    tag=zlib.crc32(('abi1 '+' '.join(order)).encode())
    block=struct.pack('<I',tag)+b''.join(struct.pack('<I',api['imports'][k]) for k in order)
    need(zlib.crc32(block)==api['crc'] and api['data']==['_ctype_','netif_list','errno'],'Wrong ABI CRC')
    return block

def pkg_read(data,kind='base'):
    bounds=dict(BOOT)
    if kind=='install':
        bounds['APP']=(START,END)
    elif kind=='stock':
        bounds['AP']=(0x91000,END)
    else:
        need(kind=='base','Unknown package profile')
    need(data[0x38:0x40]==b'pkgmode\0' and data[0x190:0x1a0].split(b'\0')[0]==b'EC718HM_PRD','Wrong package')
    off=0x1d8
    images={}
    while off<len(data):
        need(off+364<=len(data),'Short metadata')
        meta=data[off:off+364]
        typ=meta[336:352].split(b'\0')[0].decode('ascii')
        name=meta[:64].split(b'\0')[0].decode('ascii')
        addr,limit,ofs,n=struct.unpack_from('<4I',meta,64)
        if name=='xt_app' and kind=='install' and addr==APP_XIP and typ=='XT':typ='APP'
        if kind!='stock':
            expected={'BL':'ap_bootloader','AP':'ap','CP':'cp-demo-flash','APP':'xt_app'}
            need(expected.get(typ)==name,'Segment name and type disagree')
        need(typ in bounds and typ not in images,'Unexpected or duplicate '+typ)
        a,b=bounds[typ]
        need((addr,limit,ofs)==(XIP+a,b-a,off),'Unexpected '+typ+' offset or extent')
        off+=364
        need(0<n<=limit and off+n<=len(data),'Invalid size')
        blob=data[off:off+n]
        need(sha(blob)==meta[80:144].decode().lower(),'Bad hash '+typ)
        images[typ]=blob
        off+=n
    need(images.keys()==bounds.keys(),'Missing segment')
    return images

def check_app(data,api):
    need(HEAD.size<=len(data)<=LIMIT and len(data)%4096==0,'Bad image size/alignment')
    magic,head,abi,n,crc,imports,pc,src,ds,bo,bs,ram,origin,flags,reserved,hcrc=HEAD.unpack_from(data)
    need((magic,head,abi,origin,flags,reserved)==(MAGIC,64,ABI,APP_XIP,0,0),'Header mismatch')
    need(zlib.crc32(data[:60])==hcrc,'Header CRC')
    need(imports==api['crc'] and ram==api['ram'],'Wrong service ABI')
    need(4<=n<=len(data)-64 and pc<src<=n and pc%2==0 and ds<=n-src,'XIP or data outside image')
    need(ds<=bo and bo+bs<=api['ram_bytes'],'Memory overflow')
    need(zlib.crc32(data[64:64+n])==crc,'Payload CRC')
    need(data[n+64:]==b'\xff'*(len(data)-64-n),'Nonempty padding')
    if n>=16 and struct.unpack_from('<I',data,64+n-16)[0]==0x31474458:
        tag,mark,guard,size=struct.unpack_from('<4I',data,64+n-16)
        need(mark==((64+n+4095)&~4095) and guard==((~mark)&0xffffffff)
             and size==4096 and mark+size==len(data),'Invalid diagnostic extent')
    return dict(payload_bytes=n,entry=hex(APP_XIP+64+pc|1),data=ds,bss=bs,ram_used=bo+bs,crc=f'{crc:08x}')
