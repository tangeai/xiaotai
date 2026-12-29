"""Lossless compile-time RLE of HM's exact 320x240 RGB565 background."""
from pathlib import Path
import itertools,re,struct,hashlib
def pack(hm):
    d=hm/'ui/assets';f=d/'ui_face_background.c';h=d/'ui_face_background.h'
    text=f.read_text(encoding='utf8')
    if 'air_unpack_background' in text:return
    start=text.index('const uint16_t ui_face_background_pixels[320 * 240] = {')
    end=text.index('};',start)+2
    values=[int(s,16)for s in re.findall(r'0x([0-9a-fA-F]{4})',text[start:end])]
    assert len(values)==320*240
    runs=[]
    for value,group in itertools.groupby(values):
        count=sum(1 for _ in group)
        assert 0<count<65536
        runs.extend([count,value])
    assert values==[runs[i+1] for i in range(0,len(runs),2) for _ in range(runs[i])]
    lines=[','.join(str(x)for x in runs[i:i+16]) for i in range(0,len(runs),16)]
    code="""uint16_t ui_face_background_pixels[320 * 240];
static const uint16_t bg_rle[]={
"""+',\n'.join(lines)+"""
};
void air_unpack_background(void){
    uint16_t *p=ui_face_background_pixels;
    for(unsigned i=0;i<sizeof(bg_rle)/sizeof(*bg_rle);i+=2)
        for(unsigned n=bg_rle[i];n;n--)*p++=bg_rle[i+1];
}"""
    f.write_text(text[:start]+code+text[end:],encoding='utf8')
    h.write_text(h.read_text(encoding='utf8').replace('extern const uint16_t ui_face_background_pixels[','extern uint16_t ui_face_background_pixels['),encoding='utf8')
    print('Background',len(values)*2,'->',len(runs)*2,'lossless bytes',
          hashlib.sha256(struct.pack('<76800H',*values)).hexdigest())
if __name__=='__main__':
    import sys
    pack(Path(sys.argv[1]))
