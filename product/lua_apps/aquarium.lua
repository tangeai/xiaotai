-- Procedural artwork and aquarium rules. A visit shares the latest fish position.
local rect=host.rect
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
local x,y,dir=110,92,1
local food={}
local last,carry,next_food=0,0,1
local peer_x,peer_y,peer_dir,peer_growth=nil,92,1,0
local home_x,home_y,home_dir,home_food,home_next
local generation,serial,round=0,0,0
local accepted,remote_scene,remote_food,remote_ack={},nil,nil,nil
local pending_food,food_id,repeats=nil,0,0
local last_food
local palette={
  {0x123853,0x1b4b69,0x103147,0x23535b},
  {0x274b49,0x326558,0x203d39,0x38574c},
  {0x3d355d,0x4e486f,0x30264b,0x49415d},
  {0x163449,0x20465a,0x102733,0x29515d},
}
local function send(kind,payload)
  serial=(serial+1)%256
  host.send(0x40000000 | kind<<28 | serial<<20 | payload)
end
local function receive(word,guest,ms)
  if word==nil or word<0x40000000 or word>0x7fffffff then return end
  local kind=(word>>28)&3
  if (kind==1 and not guest) or (kind==3 and guest) then return end
  local seq=(word>>20)&255
  local previous=accepted[kind]
  if previous then
    local delta=(seq-previous.seq)%256
    if delta==0 or (delta>=128 and ms-previous.at<3000) then return end
  end
  accepted[kind]={seq=seq,at=ms}
  local payload=word&0xfffff
  if kind==1 then
    remote_scene=payload
  elseif kind==3 then
    remote_ack=payload
  elseif kind==0 then
    peer_x=clamp((payload&255)*2,38,266)
    peer_y=clamp(((payload>>8)&127)*2,14,154)
    peer_dir=((payload>>15)&1)==1 and 1 or -1
    peer_growth=((payload>>16)&15)*4
  elseif kind==2 then
    local id=(payload>>15)&31
    local delta=last_food and (id-last_food)%32 or 1
    if delta>0 and delta<16 then
      last_food=id
      remote_food={x=clamp((payload&255)*2,38,266),y=clamp(((payload>>8)&127)*2,14,154),until_ms=ms+900}
    end
  end
end
local function fish(px,py,facing,progress,beat,guest)
  local g=clamp(progress,0,60)//6
  local body,fin=0xfbc178,0xef844f
  if guest then body,fin=0x9ae1de,0x497fd8 end
  local tail=px-10-facing*(8+g//2)
  rect(tail,py-8+(beat%4),10,16,fin,true)
  rect(tail-facing*3,py-4,7,8,fin,true)
  rect(px-16-g//2,py-8-g//2,32+g,16+g,body,true)
  rect(px-5,py+5,11,6,fin,true)
  rect(px+facing*8,py-5,4,4,0x172736,true)
  host.sprite(px+facing*8,py-5,2,2,1,0xffffff,"##..")
end
return function()
  local rtc=host.rtc
  local phase,invite,call,mic,intent,token,receipt,status=rtc.state()
  if intent==rtc.ACCEPT or intent==rtc.REJECT then rtc.respond(token,intent==rtc.ACCEPT)
  elseif intent==rtc.MUTE or intent==rtc.UNMUTE then host.audio.set_mic(token,intent==rtc.UNMUTE)
  elseif intent==rtc.LEAVE then rtc.leave(token)
  elseif intent and intent>0 then host.request(intent,token) end
  local ms,tx,ty,visit,peer,epoch,guest,ready=host.input()
  if not visit then epoch=0 end
  if epoch~=generation then
    if home_x then
      x,y,dir,food,next_food=home_x,home_y,home_dir,home_food,home_next
    end
    home_x,home_y,home_dir,home_food,home_next=nil,nil,nil,nil,nil
    generation,serial,round=epoch,0,0
    accepted,remote_scene,remote_food,remote_ack={},nil,nil,nil
    peer_x,peer_y,peer_dir,peer_growth=nil,92,1,0
    pending_food,last_food,repeats=nil,nil,0
  end
  if epoch~=0 then receive(peer,guest,ms) end
  local visiting=guest and remote_scene~=nil
  if visiting and not home_x then
    home_x,home_y,home_dir,home_food,home_next=x,y,dir,food,next_food
    x,y,dir=266,92,-1
    food={}
  end
  local own_palette=clamp(host.store(3),0,3)
  local event_x,event_y
  local progress=clamp(host.store(1),0,60)
  local dt=clamp(ms-last,0,80)
  last=ms
  carry=carry+dt
  local age=host.store(2)
  if carry>=1000 then
    age=clamp(age+1,0,864000)
    host.store(2,age)
    carry=carry-1000
  end
  if tx>=0 and tx<24 and ty<18 then
    if epoch==0 then
      own_palette=(own_palette+1)%4
      host.store(3,own_palette)
    end
  elseif tx>=0 then
    event_x,event_y=clamp(tx,38,266),clamp(ty,14,146)
    food[next_food]={x=event_x,y=event_y}
    next_food=next_food%3+1
  end
  local target_x,target_y=50+wave(ms//35,408),67+wave(ms//44,128)
  local target,best=nil,1000
  for i=1,3 do
    local f=food[i]
    if f then
      f.y=clamp(f.y+dt//18,14,154)
      local dx,dy=x-f.x,y-f.y
      local distance=(dx<0 and -dx or dx)+(dy<0 and -dy or dy)
      if distance<best then target,best=i,distance end
    end
  end
  if target then target_x,target_y=food[target].x,food[target].y end
  local move=dt//15
  x=x+clamp(target_x-x,-move,move)
  y=y+clamp(target_y-y,-move,move)
  if target_x~=x then dir=target_x>x and 1 or -1 end
  if target and x>=target_x-5 and x<=target_x+5 and y>=target_y-5 and y<=target_y+5 then
    progress=clamp(progress+1,0,60)
    host.store(1,progress)
    food[target]=nil
  end

  local growth=clamp(age//86400+progress//20,0,15)
  local night=age%86400>=43200
  local scene=own_palette | (night and 4 or 0) | growth<<3
  local shown=visiting and remote_scene or scene
  local colors=palette[(shown&3)+1]
  if shown&4~=0 then
    rect(0,0,304,192,0x10263d)
    rect(0,0,304,60,0x172e49)
  else
    rect(0,0,304,192,colors[1])
    rect(0,0,304,60,colors[2])
  end
  rect(0,150,304,42,colors[3])
  rect(0,174,304,18,colors[4],true)
  rect(6,5,12,8,colors[4],true)
  if invite and invite>0 then rect(140,7,24,6,0xf7ca71,true) end
  if call and call>0 then rect(281,7,15,6,mic and 0x67d499 or 0x536676,true) end
  if receipt and receipt>0 and status~=0 then rect(135,18,32,4,0xec877a,true) end
  growth=(shown>>3)&15
  for i=1,5 do
    local gx=20+54*(i-1)
    local sway=wave(ms//120+i*3,18)-4
    rect(gx,158-growth,5,18+growth,0x335e53,true)
    rect(gx+sway,145-growth,5,21+growth,0x4b9975,true)
    rect(gx+sway+6,150-growth,10,4,0x6aae81,true)
    rect(gx+5,177,16,7,0x3d6e70,true)
  end
  for i=1,4 do
    local bx=(i*67+ms//70)%290
    rect(bx,120-(ms//65+i*13)%80,3+i%2,4,0x3e7791,true)
  end
  fish(x,y,dir,progress,ms//70,visiting)
  for i=1,3 do
    local f=food[i]
    if f then rect(f.x-2,f.y-2,5,5,0xffd28a,true) end
  end

  if remote_food and ms<remote_food.until_ms and (not guest or visiting) then
    rect(remote_food.x-2,remote_food.y-2,5,5,0x91edcc,true)
  end
  if peer_x and (not guest or visiting) then
    fish(peer_x,peer_y,peer_dir,peer_growth,ms//70,not guest)
  end
  if event_x and epoch~=0 and (not guest or visiting) then
    food_id=(food_id+1)%32
    pending_food=event_x//2 | event_y//2<<8 | food_id<<15
    repeats=4
  end
  if ready and epoch~=0 and (not guest or visiting) then
    round=(round+1)%12
    if not guest and ((remote_ack~=scene and round%3~=0) or round==0) then
      send(1,scene)
    elseif guest and round%3==0 then
      send(3,shown)
    elseif repeats>0 then
      send(2,pending_food)
      repeats=repeats-1
    else
      send(0,x//2 | y//2<<8 | (dir>0 and 1 or 0)<<15 | (progress//4)<<16)
    end
  end

  rect(22,176,68,4,0x1c414a,true)
  rect(22,176,8+progress,4,0xffd28a,true)
end
