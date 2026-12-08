"""Versioned JSON <-> AQS1 data codec. No paths, scripts, images or executable content."""
import json
from pathlib import Path
import re
import struct

MAX_JSON=16384
KINDS={'rectangle':1,'ellipse':2,'seaweed':3,'rock':4}

def integer(value,low,high):
    if type(value) is not int or not low<=value<=high:
        raise ValueError('integer outside format limits')
    return value

def keys(obj,expected):
    if not isinstance(obj,dict) or set(obj)!=set(expected):
        raise ValueError('missing/unknown fields; executable extensions are unsupported')

def encode(scene):
    keys(scene,['schemaVersion','logicalCoordinates','background','elements','fish'])
    if scene['schemaVersion']!=1 or type(scene['schemaVersion']) is not int or scene['logicalCoordinates']!='u16-normalized':
        raise ValueError('unsupported schema/coordinates')
    color=integer(scene['background'],0,0xffffff)
    elements=scene['elements']
    if not isinstance(elements,list) or len(elements)>16: raise ValueError('too many elements')
    out=bytearray(b'AQS1'+struct.pack('<IB',color,len(elements)))
    ids=set()
    for e in elements:
        keys(e,['id','kind','x','y','w','h','color'])
        eid=integer(e['id'],1,65535)
        if eid in ids or not isinstance(e['kind'],str) or e['kind'] not in KINDS:
            raise ValueError('duplicate element/unknown kind')
        ids.add(eid)
        vals=[integer(e[k],0 if k in ('x','y') else 1,65535) for k in ('x','y','w','h')]
        if vals[0]+vals[2]>65535 or vals[1]+vals[3]>65535: raise ValueError('element outside logical canvas')
        out.extend(struct.pack('<6HI',eid,KINDS[e['kind']],*vals,integer(e['color'],0,0xffffff)))
    f=scene['fish'];keys(f,['id','seed','color','outline'])
    if not isinstance(f['id'],str) or not re.fullmatch(r'[A-Za-z0-9:_-]{1,32}',f['id']): raise ValueError('invalid fish ID')
    if not isinstance(f['outline'],list) or len(f['outline'])!=8: raise ValueError('fish outline must have 8 points')
    points=[]
    for point in f['outline']:
        if not isinstance(point,list) or len(point)!=2: raise ValueError('invalid outline point')
        points.extend(integer(v,0,65535) for v in point)
    out.extend(struct.pack('<33sII16H',f['id'].encode(),integer(f['seed'],0,0xffffffff),integer(f['color'],0,0xffffff),*points))
    return bytes(out)

def decode(raw):
    if not isinstance(raw,bytes) or len(raw)<82 or len(raw)>338 or raw[:4]!=b'AQS1': raise ValueError('invalid AQS1 header')
    background,count=struct.unpack_from('<IB',raw,4)
    if count>16 or len(raw)!=82+16*count: raise ValueError('invalid AQS1 length')
    elements=[]
    for i in range(count):
        eid,kind,x,y,w,h,color=struct.unpack_from('<6HI',raw,9+16*i)
        if kind not in KINDS.values(): raise ValueError('invalid element kind')
        elements.append(dict(id=eid,kind=next(k for k,v in KINDS.items() if v==kind),x=x,y=y,w=w,h=h,color=color))
    fid,seed,color,*points=struct.unpack_from('<33sII16H',raw,9+16*count)
    if b'\0' not in fid or any(fid[fid.index(0):]): raise ValueError('invalid fixed ID padding')
    result=dict(schemaVersion=1,logicalCoordinates='u16-normalized',background=background,elements=elements,
                fish=dict(id=fid.split(b'\0')[0].decode('ascii'),seed=seed,color=color,outline=[points[i:i+2] for i in range(0,16,2)]))
    if encode(result)!=raw: raise ValueError('noncanonical AQS1')
    return result

def load_json(path):
    p=Path(path)
    if p.stat().st_size>MAX_JSON: raise ValueError('JSON file too large')
    with p.open('rb') as stream: return parse_json(stream.read(MAX_JSON+1))

def parse_json(raw):
    # Check byte count before parsing; reject duplicate keys and floats.
    if len(raw)>MAX_JSON: raise ValueError('JSON file too large')
    def unique(items):
        obj={}
        for k,v in items:
            if k in obj: raise ValueError('duplicate key')
            obj[k]=v
        return obj
    text=raw.decode('utf-8')
    depth=0; quoted=False; escaped=False
    for ch in text:
        if quoted:
            if escaped: escaped=False
            elif ch=='\\': escaped=True
            elif ch=='"': quoted=False
        elif ch=='"': quoted=True
        elif ch in '[{':
            depth+=1
            if depth>8: raise ValueError('JSON nesting too deep')
        elif ch in ']}': depth-=1
    result=json.loads(text,object_pairs_hook=unique,parse_constant=lambda _: (_ for _ in ()).throw(ValueError('nonfinite number')))
    encode(result)
    return result

def basic(fish_id='local-fish',seed=1):
    return dict(schemaVersion=1,logicalCoordinates='u16-normalized',background=0x103d58,
        elements=[dict(id=1,kind='seaweed',x=5000,y=48000,w=7000,h=17000,color=0x35a877),
                  dict(id=2,kind='rock',x=40000,y=57000,w=12000,h=7000,color=0x799499)],
        fish=dict(id=fish_id,seed=seed,color=0xf0b54c,
                  outline=[[0,10000],[16000,26000],[38000,8000],[65535,32768],[38000,57000],[16000,39000],[0,55000],[7000,32768]]))
