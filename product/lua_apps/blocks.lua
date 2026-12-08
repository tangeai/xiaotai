local x,y=24,24
return function()
  local ms,tx,ty=host.input()
  if tx>=0 then
    x=tx<280 and tx or 280
    y=ty<168 and ty or 168
  end
  host.rect(0,0,304,192,0x14223c)
  host.rect(x,y,24,24,ms%1000<500 and 0x70e887 or 0x6bcaff,true)
end
