# Same aquarium package rules as the Lua reference.
rect,batch=host.rect,host.rect_batch
template,layer=host.rect_template,host.rect_layer
food = [None, None, None]
accepted = [None, None, None, None]
x,y,direction = 110,92,1
last,carry,next_food = 0,0,0
age_pending=None
epoch,serial,turn,food_id,repeats = 0,0,0,0,0
home,peer,room,remote_food,ack,pending,last_food = (None,)*7
palettes = ((0x123853,0x1b4b69,0x103147,0x23535b),
            (0x274b49,0x326558,0x203d39,0x38574c),
            (0x3d355d,0x4e486f,0x30264b,0x49415d),
            (0x163449,0x20465a,0x102733,0x29515d))

def clamp(v,l,h):
    return l if v<l else h if v>h else v

def wave(t,p):
    n=t%p
    return n if n<p//2 else p-n

def send(kind,value):
    global serial
    serial=(serial+1)%256
    host.send(0x40000000 | kind<<28 | serial<<20 | value)

def receive(word,guest,ms):
    global peer,room,remote_food,ack,last_food
    if word is None or word<0x40000000 or word>0x7fffffff: return
    kind=(word>>28)&3
    if (kind==1 and not guest) or (kind==3 and guest): return
    seq=(word>>20)&255
    old=accepted[kind]
    if old is not None:
        diff=(seq-old[0])%256
        if diff==0 or (diff>=128 and ms-old[1]<3000): return
    accepted[kind]=(seq,ms)
    p=word&0xfffff
    if kind==1: room=p
    elif kind==3: ack=p
    elif kind==0:
        peer=(clamp((p&255)*2,38,266),clamp(((p>>8)&127)*2,14,154),
              1 if p&32768 else -1,((p>>16)&15)*4)
    else:
        ident=(p>>15)&31
        diff=1 if last_food is None else (ident-last_food)%32
        if 0<diff<16:
            last_food=ident
            remote_food=(clamp((p&255)*2,38,266),clamp(((p>>8)&127)*2,14,154),ms+900)

def backdrop(shown):
    colors=palettes[shown&3]
    return template(0,0,304,192,0x10263d if shown&4 else colors[0],False,
        0,0,304,60,0x172e49 if shown&4 else colors[1],False,
        0,150,304,42,colors[2],False,0,174,304,18,colors[3],True,
        6,5,12,8,colors[3],True)

def plants(g):
    return template(0,158-g,5,18+g,0x335e53,True,0,145-g,5,21+g,0x4b9975,True,
        6,150-g,10,4,0x6aae81,True,5,177,16,7,0x3d6e70,True)

def fish_shape(g,facing,guest):
    body,fin=(0x9ae1de,0x497fd8) if guest else (0xfbc178,0xef844f)
    tail=-10-facing*(8+g//2)
    return template(tail,-8,10,16,fin,True,
        tail-facing*3,-4,7,8,fin,True,-16-g//2,-8-g//2,32+g,16+g,body,True,
        -5,5,11,6,fin,True,facing*8,-5,4,4,0x172736,True,
        facing*8,-5,2,1,0xffffff,False)

landscape,last_landscape=backdrop(0),0
weeds,last_growth=plants(0),0
fish_templates=[fish_shape(0,1,False),fish_shape(0,-1,False),None,None]
fish_keys=[0,0,None,None]

def fish(x,y,facing,n,beat,guest,slot):
    g=clamp(n,0,60)//6
    index=slot+(0 if facing>0 else 1)
    key=g+(11 if guest else 0)
    if fish_keys[index]!=key:
        fish_templates[index],fish_keys[index]=fish_shape(g,facing,guest),key
    layer(fish_templates[index],x,y,0,beat%4,1)

def step():
    global x,y,direction,last,carry,next_food,epoch,serial,turn,food_id,repeats,age_pending
    global home,peer,room,remote_food,ack,pending,last_food,food,accepted
    global landscape,last_landscape,weeds,last_growth
    rtc=host.rtc
    state=rtc.state()
    invite=call=intent=token=receipt=status=0
    mic=False
    if state is not None:
        phase,invite,call,mic,intent,token,receipt,status=state
        if intent>0: host.request(intent,token)

    ms,tx,ty,online,wire,generation,guest,ready=host.input()
    if not online: generation=0
    if generation!=epoch:
        if home is not None: x,y,direction,food,next_food=home
        home=peer=room=remote_food=ack=pending=last_food=None
        accepted=[None,None,None,None]
        epoch,serial,turn,repeats=generation,0,0,0
    if epoch: receive(wire,guest,ms)
    visiting=guest and room is not None
    if visiting and home is None:
        home=(x,y,direction,food,next_food)
        x,y,direction=266,92,-1
        food=[None,None,None]
    own=clamp(host.store(3),0,3)
    progress=clamp(host.store(1),0,60)
    elapsed=ms-last if ms>=last else 0
    delta=clamp(elapsed,0,80)
    last=ms
    carry+=elapsed
    age_saved=host.store(2)
    age=age_saved if age_pending is None else age_pending
    if carry>=1000:
        age=clamp(age+carry//1000,0,864000)
        carry%=1000
    age_pending=age
    if age!=age_saved: host.store(2,age,True)
    ex=ey=None
    if tx>=0 and tx<24 and ty<18:
        if not epoch:
            own=(own+1)%4
            host.store(3,own)
    elif tx>=0:
        ex,ey=clamp(tx,38,266),clamp(ty,14,146)
        food[next_food]=[ex,ey]
        next_food=(next_food+1)%3

    tx,ty=50+wave(ms//35,408),67+wave(ms//44,128)
    target,best=None,1000
    for i in range(3):
        f=food[i]
        if f is not None:
            f[1]=clamp(f[1]+delta//18,14,154)
            distance=abs(x-f[0])+abs(y-f[1])
            if distance<best: target,best=i,distance
    if target is not None: tx,ty=food[target]
    move=delta//15
    x+=clamp(tx-x,-move,move)
    y+=clamp(ty-y,-move,move)
    if tx!=x: direction=1 if tx>x else -1
    if target is not None and abs(x-tx)<=5 and abs(y-ty)<=5:
        progress=clamp(progress+1,0,60)
        host.store(1,progress)
        food[target]=None

    growth=clamp(age//86400+progress//20,0,15)
    scene=own | (4 if age%86400>=43200 else 0) | growth<<3
    shown=room if visiting else scene
    key=shown&7
    if last_landscape!=key:
        landscape,last_landscape=backdrop(key),key
    layer(landscape,0,0,0,0,0)
    if invite: rect(140,7,24,6,0xf7ca71,True)
    if call: rect(281,7,15,6,0x67d499 if mic else 0x536676,True)
    if receipt and status: rect(135,18,32,4,0xec877a,True)
    growth=(shown>>3)&15
    if last_growth!=growth:
        weeds,last_growth=plants(growth),growth
    sway_tick=ms//120
    for i in range(1,6):
        layer(weeds,20+54*(i-1),0,wave(sway_tick+i*3,18)-4,0,6)
    bx,by=ms//70,ms//65
    for i in range(1,5):
        rect((i*67+bx)%290,120-(by+i*13)%80,3+i%2,4,0x3e7791,True)
    fish(x,y,direction,progress,bx,visiting,0)
    for f in food:
        if f is not None: rect(f[0]-2,f[1]-2,5,5,0xffd28a,True)
    if remote_food is not None and ms<remote_food[2] and (not guest or visiting):
        rect(remote_food[0]-2,remote_food[1]-2,5,5,0x91edcc,True)
    if peer is not None and (not guest or visiting):
        fish(peer[0],peer[1],peer[2],peer[3],bx,not guest,2)
    if ex is not None and epoch and (not guest or visiting):
        food_id=(food_id+1)%32
        pending=ex//2 | ey//2<<8 | food_id<<15
        repeats=4
    if ready and epoch and (not guest or visiting):
        turn=(turn+1)%12
        if not guest and ((ack!=scene and turn%3!=0) or turn==0): send(1,scene)
        elif guest and turn%3==0: send(3,shown)
        elif repeats:
            send(2,pending)
            repeats-=1
        else: send(0,x//2 | y//2<<8 | (1 if direction>0 else 0)<<15 | (progress//4)<<16)
    batch(22,176,68,4,0x1c414a,True,22,176,8+progress,4,0xffd28a,True)
