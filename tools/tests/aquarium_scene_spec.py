"""Offline aquarium scene asset compiled into host renderer data."""
from pathlib import Path
import struct
import sys


def aquarium():
    expressions = {}
    nodes = []
    timeline = {}

    def op(kind, a=0, b=0, c=0):
        return expressions.setdefault((kind,a,b,c), len(expressions))

    def v(value): return op("CONST",value)
    def w(index): return op("WORD",index-1)
    def add(a,b): return op("ADD",a,b)
    def sub(a,b): return op("SUB",a,b)
    def mul(a,b): return op("MUL",a,b)
    def div(a,b): return op("DIV",a,b)
    def mod(a,b): return op("MOD",a,b)
    def mask(a,b): return op("MASK",a,b)
    def lt(a,b): return op("LT",a,b)
    def choose(test,yes,no): return op("CHOOSE",test,yes,no)
    def all_of(a,b): return choose(a,b,v(0))

    def wave(value,period):
        n=mod(value,v(period))
        return choose(lt(n,v(period//2)),n,sub(v(period),n))

    def rect(visible,x,y,width,height,color,rounded=True):
        nodes.append((visible,x,y,width,height,color,int(rounded)))

    def box(visible,x,y,width,height,color,rounded=True):
        rect(visible,v(x),v(y),v(width),v(height),color,rounded)

    on=v(1)
    ms,shown,progress=w(5),w(42),w(43)
    palette=mask(shown,v(3))
    night=mask(shown,v(4))
    visible,visiting,guest=(mask(w(47),v(flag)) for flag in (1,2,4))

    def color(values):
        return choose(lt(palette,v(2)),
                      choose(lt(palette,v(1)),v(values[0]),v(values[1])),
                      choose(lt(palette,v(3)),v(values[2]),v(values[3])))

    water=color((0x123853,0x274b49,0x3d355d,0x163449))
    surface=color((0x1b4b69,0x326558,0x4e486f,0x20465a))
    gravel=color((0x103147,0x203d39,0x30264b,0x102733))
    sand=color((0x23535b,0x38574c,0x49415d,0x29515d))
    box(on,0,0,304,192,choose(night,v(0x10263d),water),False)
    box(on,0,0,304,60,choose(night,v(0x172e49),surface),False)
    box(on,0,150,304,42,gravel,False)
    box(on,0,174,304,18,sand)
    box(on,6,5,12,8,sand)
    box(w(44),140,7,24,6,v(0xf7ca71))
    box(w(45),281,7,15,6,choose(lt(w(45),v(2)),v(0x536676),v(0x67d499)))
    box(w(46),135,18,32,4,v(0xec877a))
    growth=mask(div(shown,v(8)),v(15))
    t=mod(div(ms,v(120)),v(18))
    for i in range(5):
        anchor=v(20+i*54)
        sway=sub(wave(add(t,v(3+i*3)),18),v(4))
        shifted=add(anchor,sway)
        timeline[shifted]=(120,18,3+i*3,9,1,20+i*54-4)
        rect(on,anchor,sub(v(158),growth),v(5),add(v(18),growth),v(0x335e53))
        rect(on,shifted,sub(v(145),growth),v(5),add(v(21),growth),v(0x4b9975))
        rect(on,add(shifted,v(6)),sub(v(150),growth),v(10),v(4),v(0x6aae81))
        timeline[add(shifted,v(6))]=(120,18,3+i*3,9,1,20+i*54+2)
        rect(on,add(anchor,v(5)),v(177),v(16),v(7),v(0x3d6e70))

    bx,by=div(ms,v(70)),div(ms,v(65))
    for i in range(1,5):
        x=mod(add(v(i*67),bx),v(290))
        y=sub(v(120),mod(add(by,v(i*13)),v(80)))
        timeline[x]=(70,290,i*67,0,1,0)
        timeline[y]=(65,80,i*13,0,-1,120)
        rect(on,x,y,v(3+i%2),v(4),v(0x3e7791))

    def fish(show, x, y, facing, progress_word, blue):
        clipped=choose(lt(progress_word,v(0)),v(0),choose(lt(v(60),progress_word),v(60),progress_word))
        g=div(clipped,v(6))
        half=div(g,v(2))
        tail=sub(v(-10),mul(facing,add(v(8),half)))
        fin=choose(blue,v(0x497fd8),v(0xef844f))
        body=choose(blue,v(0x9ae1de),v(0xfbc178))
        eye_x,eye_y=add(x,mul(facing,v(8))),sub(y,v(5))
        rect(show,add(x,tail),add(sub(y,v(8)),mod(bx,v(4))),v(10),v(16),fin)
        rect(show,add(x,sub(tail,mul(facing,v(3)))),sub(y,v(4)),v(7),v(8),fin)
        rect(show,sub(sub(x,v(16)),half),sub(sub(y,v(8)),half),add(v(32),g),add(v(16),g),body)
        rect(show,sub(x,v(5)),add(y,v(5)),v(11),v(6),fin)
        rect(show,eye_x,eye_y,v(4),v(4),v(0x172736))
        rect(show,eye_x,eye_y,v(2),v(1),v(0xffffff),False)

    fish(on,w(2),w(3),w(4),progress,visiting)
    timeline[mod(bx,v(4))]=(70,4,0,0,1,0)

    def food(show,word,color_value):
        rect(show,sub(mask(word,v(511)),v(2)),sub(div(word,v(512)),v(2)),v(5),v(5),v(color_value))

    for i in range(9,12):
        food(w(i),w(i),0xffd28a)
    food(all_of(w(32),all_of(lt(ms,w(33)),visible)),w(32),0x91edcc)
    fish(all_of(w(38),visible),w(38),w(39),w(40),w(41),choose(guest,v(0),v(1)))
    box(on,22,176,68,4,v(0x1c414a))
    rect(on,v(22),v(176),add(v(8),progress),v(4),v(0xffd28a))
    return expressions,nodes,timeline


OPS=("CONST","WORD","ADD","SUB","MUL","DIV","MOD","MASK","LT","CHOOSE")


def scene_binary(expressions,nodes):
    data=b"SCN1"+struct.pack("<HH",len(expressions),len(nodes))
    data+=b"".join(struct.pack("<Biii",OPS.index(op),a,b,c) for op,a,b,c in expressions)
    return data+b"".join(struct.pack("<6HB",*node) for node in nodes)


def timeline_binary(expressions,nodes,timeline):
    ordered=list(expressions)
    occupied={a for op,a,_,_ in ordered if op=="WORD"}
    unused=iter(sorted(set(range(64))-occupied))
    graph={}
    groups={}
    bindings={}
    for index,(step,period,offset,fold,slope,bias) in sorted(timeline.items()):
        slot=next(unused)
        groups.setdefault((step,period),[]).append((slot,offset,fold,slope,bias))
        bindings[index]=slot

    def remap(index):
        op,a,b,c=ordered[index]
        if index in bindings:
            item=("WORD",bindings[index],0,0)
        elif op in ("CONST","WORD"):
            item=(op,a,b,c)
        else:
            item=(op,remap(a),remap(b),remap(c) if op=="CHOOSE" else c)
        return graph.setdefault(item,len(graph))

    optimized=[tuple(remap(i) for i in node[:6])+node[6:] for node in nodes]
    assert len(bindings)==19
    data=b"TML1"+struct.pack("<BB",4,len(groups))
    for (step,period),channels in groups.items():
        data+=struct.pack("<HHB",step,period,len(channels))
        data+=b"".join(struct.pack("<BHHbi",*channel) for channel in channels)
    return data+scene_binary(graph,optimized)


def lua_asset(path,data):
    Path(path).write_text('return "'+"".join(f"\\{byte:03d}" for byte in data)+'"\n')


if __name__ == "__main__":
    expressions,nodes,timeline=aquarium()
    if len(sys.argv)>=4 and sys.argv[2]=="--lua-asset":
        lua_asset(sys.argv[3],scene_binary(expressions,nodes))
    if len(sys.argv)==6 and sys.argv[4]=="--timeline-asset":
        lua_asset(sys.argv[5],timeline_binary(expressions,nodes,timeline))
    expr = "".join(f"    {{SC_{op}, {a}, {b}, {c}}},\n" for op,a,b,c in expressions)
    rects = "".join("    {"+", ".join(map(str,node))+"},\n" for node in nodes)
    Path(sys.argv[1]).write_text(f"static const scene_expr_t aquarium_expr[]={{\n{expr}}};\n"
                                f"static const scene_node_t aquarium_nodes[]={{\n{rects}}};\n")
