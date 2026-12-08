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
local guest_x,guest_y,guest_dir,guest_growth=nil,92,1,0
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
  local ms,tx,ty,visit,peer=host.input()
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
  if tx>=0 then
    food[next_food]={x=clamp(tx,38,266),y=clamp(ty,14,146)}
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

  rect(0,0,304,192,age%86400<43200 and 0x123853 or 0x10263d)
  rect(0,0,304,60,0x1b4b69)
  rect(0,150,304,42,0x103147)
  rect(0,174,304,18,0x23535b,true)
  for i=1,5 do
    local gx=20+54*(i-1)
    local sway=wave(ms//120+i*3,18)-4
    local growth=clamp(age//86400,0,10)+progress//20
    rect(gx,158-growth,5,18+growth,0x335e53,true)
    rect(gx+sway,145-growth,5,21+growth,0x4b9975,true)
    rect(gx+sway+6,150-growth,10,4,0x6aae81,true)
    rect(gx+5,177,16,7,0x3d6e70,true)
  end
  for i=1,4 do
    local bx=(i*67+ms//70)%290
    rect(bx,120-(ms//65+i*13)%80,3+i%2,4,0x3e7791,true)
  end
  fish(x,y,dir,progress,ms//70,false)
  for i=1,3 do
    local f=food[i]
    if f then rect(f.x-2,f.y-2,5,5,0xffd28a,true) end
  end

  if visit then
    local f=target and food[target]
    if f and ms//200%2==1 then
      host.send(0x1000000 | f.x | f.y<<9)
    else
      host.send(x | y<<9 | (dir>0 and 1 or 0)<<17 | progress<<18)
    end
    if peer~=nil and peer>=0 and peer<0x1020000 then
      local px=clamp(peer&511,38,266)
      local py=clamp((peer>>9)&255,14,154)
      if peer>=0x1000000 then
        rect(px-2,py-2,5,5,0x91edcc,true)
      else
        guest_x=guest_x or 266
        guest_x=guest_x+clamp(px-guest_x,-move*3,move*3)
        guest_y=guest_y+clamp(py-guest_y,-move*3,move*3)
        guest_dir=((peer>>17)&1)==1 and 1 or -1
        guest_growth=(peer>>18)&63
      end
    end
  elseif guest_x then
    guest_x=guest_x+move*3
    if guest_x>266 then guest_x=nil end
  end
  if guest_x then fish(guest_x,guest_y,guest_dir,guest_growth,ms//70,true) end

  rect(22,176,68,4,0x1c414a,true)
  rect(22,176,8+progress,4,0xffd28a,true)
end
