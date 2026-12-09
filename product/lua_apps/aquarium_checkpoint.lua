local function clamp(v,lo,hi)
  if v<lo then return lo end
  if v>hi then return hi end
  return v
end
local function wave(t,p)
  local h=p//2
  local n=t%p
  return n<h and n or p-n
end
-- Checkpoint words 48–54 identify the fish, the shared habitat, and arrival.
-- Words 55–58 carry the displayed positions and directions during crossing.
if host.checkpoint_role == 2 then
local rect,batch=host.rect,host.rect_batch
local template,layer=host.rect_template,host.rect_layer
local sway={}
for i=0,32 do sway[i]=wave(i,18)-4 end
local palette={
  {0x123853,0x1b4b69,0x103147,0x23535b},
  {0x274b49,0x326558,0x203d39,0x38574c},
  {0x3d355d,0x4e486f,0x30264b,0x49415d},
  {0x163449,0x20465a,0x102733,0x29515d},
}
local function backdrop(shown)
  local colors=palette[(shown&3)+1]
  local night=shown&4~=0
  return template(0,0,304,192,night and 0x10263d or colors[1],false,
    0,0,304,60,night and 0x172e49 or colors[2],false,0,150,304,42,colors[3],false,
    0,174,304,18,colors[4],true,6,5,12,8,colors[4],true)
end
local function plants(g)
  return template(0,158-g,5,18+g,0x335e53,true,0,145-g,5,21+g,0x4b9975,true,
    6,150-g,10,4,0x6aae81,true,5,177,16,7,0x3d6e70,true)
end
local function fish_shape(g,facing,guest)
  local body,fin=0xfbc178,0xef844f
  if guest then body,fin=0x9ae1de,0x497fd8 end
  local tail=-10-facing*(8+g//2)
  return template(tail,-8,10,16,fin,true,
    tail-facing*3,-4,7,8,fin,true,-16-g//2,-8-g//2,32+g,16+g,body,true,
    -5,5,11,6,fin,true,facing*8,-5,4,4,0x172736,true,
    facing*8,-5,2,1,0xffffff,false)
end
local landscape,weeds,ll,lg=backdrop(0),plants(0),0,0
local ft,fk={fish_shape(0,1,false),fish_shape(0,-1,false)},{0,0}
local function fish(px,py,facing,progress,beat,guest,slot)
  local g=clamp(progress,0,60)//6
  local index=slot+(facing>0 and 0 or 1)
  local key=g+(guest and 11 or 0)
  if fk[index]~=key then
    ft[index],fk[index]=fish_shape(g,facing,guest),key
  end
  layer(ft[index],px,py,0,beat%4,1)
end
return function(w)
  local ms,shown,progress=w[5],w[42],w[43]
  local visible,visiting,guest=w[47]&1~=0,w[47]&2~=0,w[47]&4~=0
  local key=shown&7
  if ll~=key then landscape,ll=backdrop(key),key end
  layer(landscape,0,0,0,0,0)
  if w[44]~=0 then rect(140,7,24,6,0xf7ca71,true) end
  if w[45]~=0 then rect(281,7,15,6,w[45]==2 and 0x67d499 or 0x536676,true) end
  if w[46]~=0 then rect(135,18,32,4,0xec877a,true) end
  local growth=(shown>>3)&15
  if lg~=growth then weeds,lg=plants(growth),growth end
  local t=ms//120%18
  host.rect_strip(weeds,20,0,54,6,sway[t+3],sway[t+6],sway[t+9],sway[t+12],sway[t+15])
  local bx,by=ms//70,ms//65
  for i=1,4 do
    rect((i*67+bx)%290,120-(by+i*13)%80,3+i%2,4,0x3e7791,true)
  end
  fish(w[55],w[3],w[56],progress,bx,visiting,1)
  for i=9,11 do
    local f=w[i]
    if f~=0 then rect((f&511)-2,(f>>9)-2,5,5,0xffd28a,true) end
  end
  if w[32]~=0 and ms<w[33] and visible then
    local f=w[32]
    rect((f&511)-2,(f>>9)-2,5,5,0x91edcc,true)
  end
  if w[57]~=0 and visible then
    fish(w[57],w[39],w[58],w[41],bx,not guest,3)
  end
  batch(22,176,68,4,0x1c414a,true,22,176,8+progress,4,0xffd28a,true)
end,1
end

if host.checkpoint_role~=1 then return nil end
local store=host.store
local function send(w,kind,payload)
  w[20]=(w[20]+1)&255
  host.send(0x40000000 | kind<<28 | w[20]<<20 | payload)
end

local function receive(w,word,guest,ms,role)
  if not word then return end
  -- The optional appearance word is outside the legacy motion/scene range.
  if role~=0 and word>>25==16 then
    local species,progress=word&3,(word>>2)&63
    if species>2 or progress>60 then return end
    if w[48]==0 then w[51],w[59]=ms,w[2] end
    w[41],w[48],w[49],w[50]=progress,species+1,(word>>8)&1023,(word>>18)&127
    return
  end
  if word>>30~=1 then return end
  local kind=(word>>28)&3
  if kind==1 and not guest or kind==3 and guest then return end
  local seq=(word>>20)&255
  local pv=w[22+kind]
  if pv>0 then
    local dl=(seq-(pv-1))&255
    if dl==0 or (dl>=128 and ms-w[26+kind]<3000) then return end
  end
  w[22+kind]=seq+1
  w[26+kind]=ms
  local pl=word&0xfffff
  if kind==1 then
    w[30]=pl+1
  elseif kind==3 then
    w[31]=pl+1
  elseif kind==0 then
    w[38]=clamp((pl&255)*2,38,266)
    w[39]=clamp(((pl>>8)&127)*2,14,154)
    w[40]=((pl>>15)&1)==1 and 1 or -1
    if w[48]==0 then w[41]=((pl>>16)&15)*4 end
  else
    local id=(pl>>15)&31
    local dl=w[34]>0 and ((id-(w[34]-1))&31) or 1
    if dl>0 and dl<16 then
      w[34]=id+1
      w[32]=clamp((pl&255)*2,38,266) | clamp(((pl>>8)&127)*2,14,154)<<9
      w[33]=clamp(ms+900,0,2147483647)
    end
  end
end

return function(w)
  local _,invite,call,mic,intent,token,receipt,status=host.rtc.state()
  local ms,tx,ty,visit,wire,epoch,guest,ready,seed,role=host.input()
  if not visit then epoch=0 end
  if epoch>=2147483648 then epoch=epoch-4294967296 end
  local progress,age_saved,pal=host.saved()
  if w[1]==0 then
    w[1],w[2],w[3],w[4],w[7],w[8]=1,110,92,1,9,age_saved
  end
  if epoch~=w[19] then
    if w[15]~=0 then
      w[2],w[3],w[4],w[7]=w[15],w[16],w[17],w[18]
      w[9],w[10],w[11]=w[12],w[13],w[14]
      w[15]=0
    end
    w[19],w[20],w[21]=epoch,0,0
    for i=22,41 do w[i]=0 end
    for i=48,51 do w[i]=0 end
  end
  if epoch~=0 then receive(w,wire,guest,ms,role) end
  local visiting=guest and w[30]~=0
  local visible=not guest or visiting
  if epoch~=0 and visible and w[22]==0 then
    local vx=clamp(266-wave(ms//35,408),38,266)
    w[40]=vx<w[38] and -1 or 1
    w[38],w[39]=vx,clamp(67+wave(ms//44,128),14,154)
  end
  if visiting and w[15]==0 then
    w[15],w[16],w[17],w[18]=w[2],w[3],w[4],w[7]
    w[12],w[13],w[14]=w[9],w[10],w[11]
    w[2],w[3],w[4]=266,92,-1
    w[9],w[10],w[11]=0,0,0
  end

  pal=clamp(pal,0,3)
  progress=clamp(progress,0,60)
  local dt=ms-w[5]
  w[5]=ms
  local carry=w[6]+(dt>0 and dt or 0)
  local age=clamp(w[8]+carry//1000,0,864000)
  w[6],w[8]=carry%1000,age
  dt=clamp(dt,0,80)
  if age~=age_saved then store(2,age,true) end
  if tx>=0 and tx<24 and ty<18 then
    if epoch==0 then pal=(pal+1)%4 store(3,pal) end
  elseif tx>=0 then
    local fx,fy=clamp(tx,38,266),clamp(ty,14,146)
    local slot=w[7]
    w[slot]=fx | fy<<9
    w[7]=9+(slot-8)%3
    if epoch~=0 and visible then
      w[35]=(w[35]+1)&31
      w[36]=fx//2 | fy//2<<8 | w[35]<<15
      w[37]=1
    end
  end

  local x,y=w[2],w[3]
  local ux,uy=50+wave(ms//35,408),67+wave(ms//44,128)
  local tg,best=0,1000
  for i=9,11 do
    local f=w[i]
    if f~=0 then
      local fx,fy=f&511,clamp((f>>9)+dt//18,14,154)
      w[i]=fx | fy<<9
      local dx,dy=x-fx,y-fy
      local d=(dx<0 and -dx or dx)+(dy<0 and -dy or dy)
      if d<best then tg,best=i,d end
    end
  end
  if tg~=0 then ux,uy=w[tg]&511,w[tg]>>9 end
  local mv=dt//15
  x=x+clamp(ux-x,-mv,mv)
  y=y+clamp(uy-y,-mv,mv)
  w[2],w[3]=x,y
  if ux~=x then w[4]=ux>x and 1 or -1 end
  if tg~=0 and x>=ux-5 and x<=ux+5 and y>=uy-5 and y<=uy+5 then
    progress=clamp(progress+1,0,60)
    store(1,progress)
    w[tg]=0
  end
  local growth=clamp(age//86400+progress//20,0,15)
  local scene=pal | (age%86400>=43200 and 4 or 0) | growth<<3
  local shown=visiting and w[30]-1 or scene
  -- The host provides the habitat. Each fish keeps the appearance and growth
  -- last reported by its owning device. A call with an older peer stays local.
  w[53],w[54]=seed%3+1,0
  w[55],w[56],w[57],w[58]=x,w[4],w[38],w[40]
  if w[48]~=0 then
    local crossing=650
    local elapsed=ms-w[51]
    local arrival=clamp(elapsed-crossing,0,crossing)
    if role==2 and elapsed<crossing then
      w[55],w[56],w[57]=w[59]+(360-w[59])*elapsed//crossing,1,0
    else
      if role==2 then w[54],shown=w[49]+1,w[50] end
      local slot=role==2 and 55 or 57
      if arrival<crossing then
        w[slot],w[slot+1]=360-(360-w[slot])*arrival//crossing,-1
      end
    end
  end
  if intent and intent>0 then
    host.request(intent,token)
  elseif ready and epoch~=0 and visible then
    local round=(w[21]+1)%12
    w[21]=round
    if role~=0 and round%6==1 then
      host.send(0x20000000 | (w[53]-1) | progress<<2 | (seed&1023)<<8 | scene<<18)
    elseif role==0 and not guest and ((w[31]~=scene+1 and round%3~=0) or round==0) then
      send(w,1,scene)
    elseif guest and round%3==0 then
      send(w,3,shown)
    elseif w[37]~=0 then
      send(w,2,w[36])
      w[37]=0
    else
      send(w,0,x//2 | y//2<<8 | (w[4]>0 and 1 or 0)<<15 | (progress//4)<<16)
    end
  end
  w[42],w[43]=shown,progress
  w[44]=invite and invite>0 and 1 or 0
  w[45]=call and call>0 and (mic and 2 or 1) or 0
  w[46]=receipt and receipt>0 and status~=0 and status~=-7 and 1 or 0
  w[47]=(visible and 1 or 0) | (visiting and 2 or 0) | (guest and 4 or 0)
  return w
end,1
