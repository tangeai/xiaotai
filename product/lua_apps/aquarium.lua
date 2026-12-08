local rect,batch,store=host.rect,host.rect_batch,host.store
local template,layer=host.rect_template,host.rect_layer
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
local sway={}
for i=0,32 do sway[i]=wave(i,18)-4 end
local x,y,dir=110,92,1
local food={}
local last,carry,next_food=0,0,1
local age_pending
local peer={}
local home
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
  serial=(serial+1)&255
  host.send(0x40000000 | kind<<28 | serial<<20 | payload)
end
local function receive(word,guest,ms)
  if word==nil or word<0x40000000 or word>0x7fffffff then return end
  local kind=(word>>28)&3
  if kind==1 and not guest or kind==3 and guest then return end
  local seq=(word>>20)&255
  local previous=accepted[kind]
  if previous then
    local delta=(seq-previous.seq)&255
    if delta==0 or (delta>=128 and ms-previous.at<3000) then return end
  end
  accepted[kind]={seq=seq,at=ms}
  local payload=word&0xfffff
  if kind==1 then
    remote_scene=payload
  elseif kind==3 then
    remote_ack=payload
  elseif kind==0 then
    peer.x=clamp((payload&255)*2,38,266)
    peer.y=clamp(((payload>>8)&127)*2,14,154)
    peer.dir=((payload>>15)&1)==1 and 1 or -1
    peer.growth=((payload>>16)&15)*4
  elseif kind==2 then
    local id=(payload>>15)&31
    local delta=last_food and ((id-last_food)&31) or 1
    if delta>0 and delta<16 then
      last_food=id
      remote_food={x=clamp((payload&255)*2,38,266),y=clamp(((payload>>8)&127)*2,14,154),expires=ms+900}
    end
  end
end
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
local landscape,weeds,last_landscape,last_growth=backdrop(0),plants(0),0,0
local fish_templates,fish_keys={fish_shape(0,1,false),fish_shape(0,-1,false)},{0,0}
local function fish(px,py,facing,progress,beat,guest,slot)
  local g=clamp(progress,0,60)//6
  local index=slot+(facing>0 and 0 or 1)
  local key=g+(guest and 11 or 0)
  if fish_keys[index]~=key then
    fish_templates[index],fish_keys[index]=fish_shape(g,facing,guest),key
  end
  layer(fish_templates[index],px,py,0,beat%4,1)
end
local defer=host.defer_draw
return function()
  local _,invite,call,mic,intent,token,receipt,status=host.rtc.state()
  if intent and intent>0 then host.request(intent,token) end
  local ms,tx,ty,visit,wire,epoch,guest,ready=host.input()
  if not visit then epoch=0 end
  if epoch~=generation then
    if home then x,y,dir,food,next_food=home[1],home[2],home[3],home[4],home[5] end
    home=nil
    generation,serial,round=epoch,0,0
    accepted,remote_scene,remote_food,remote_ack={},nil,nil,nil
    peer.x=nil
    pending_food,last_food,repeats=nil,nil,0
  end
  if epoch~=0 then receive(wire,guest,ms) end
  local visiting=guest and remote_scene~=nil
  local visible=not guest or visiting
  if visiting and not home then
    home={x,y,dir,food,next_food}
    x,y,dir=266,92,-1
    food={}
  end
  local progress,age_saved,own_palette=host.saved()
  own_palette=clamp(own_palette,0,3)
  local event_x,event_y
  progress=clamp(progress,0,60)
  local dt=ms-last
  last=ms
  carry=carry+(dt>0 and dt or 0)
  dt=clamp(dt,0,80)
  local age=age_pending or age_saved
  if carry>=1000 then
    age=clamp(age+carry//1000,0,864000)
    carry=carry%1000
  end
  age_pending=age
  if age~=age_saved then store(2,age,true) end
  if tx>=0 and tx<24 and ty<18 then
    if epoch==0 then
      own_palette=(own_palette+1)%4
      store(3,own_palette)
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
  local pellet=food[target]
  if pellet then target_x,target_y=pellet.x,pellet.y end
  local move=dt//15
  x=x+clamp(target_x-x,-move,move)
  y=y+clamp(target_y-y,-move,move)
  if target_x~=x then dir=target_x>x and 1 or -1 end
  if target and x>=target_x-5 and x<=target_x+5 and y>=target_y-5 and y<=target_y+5 then
    progress=clamp(progress+1,0,60)
    store(1,progress)
    food[target]=nil
  end
  local growth=clamp(age//86400+progress//20,0,15)
  local scene=own_palette | (age%86400>=43200 and 4 or 0) | growth<<3
  local shown=visiting and remote_scene or scene
  if event_x and epoch~=0 and visible then
    food_id=(food_id+1)&31
    pending_food=event_x//2 | event_y//2<<8 | food_id<<15
    repeats=4
  end
  if ready and epoch~=0 and visible then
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
  if defer() then return end
  local key=shown&7
  if last_landscape~=key then landscape,last_landscape=backdrop(key),key end
  layer(landscape,0,0,0,0,0)
  if invite and invite>0 then rect(140,7,24,6,0xf7ca71,true) end
  if call and call>0 then rect(281,7,15,6,mic and 0x67d499 or 0x536676,true) end
  if receipt and receipt>0 and status~=0 then rect(135,18,32,4,0xec877a,true) end
  local growth=(shown>>3)&15
  if last_growth~=growth then weeds,last_growth=plants(growth),growth end
  local t=ms//120%18
  host.rect_strip(weeds,20,0,54,6,sway[t+3],sway[t+6],sway[t+9],sway[t+12],sway[t+15])
  local bx,by=ms//70,ms//65
  for i=1,4 do
    rect((i*67+bx)%290,120-(by+i*13)%80,3+i%2,4,0x3e7791,true)
  end
  fish(x,y,dir,progress,bx,visiting,1)
  for i=1,3 do
    local f=food[i]
    if f then rect(f.x-2,f.y-2,5,5,0xffd28a,true) end
  end
  if remote_food and ms<remote_food.expires and visible then
    rect(remote_food.x-2,remote_food.y-2,5,5,0x91edcc,true)
  end
  if peer.x and visible then
    fish(peer.x,peer.y,peer.dir,peer.growth,bx,not guest,3)
  end
  batch(22,176,68,4,0x1c414a,true,22,176,8+progress,4,0xffd28a,true)
end
