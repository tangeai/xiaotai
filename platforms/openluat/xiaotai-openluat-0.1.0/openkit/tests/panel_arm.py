def check_panel(m):
    # Use the product ELF's own LCD callback setup, substituting only the
    # physical GPIO, LSPI controller and pixels on the external interface.
    u=m.u
    panel=m.syms['panel']
    flag=bytes(u.mem_read(panel+28,1))
    pixels=struct.pack('<8H',0xf800,0x07e0,0x001f,0xffe0,0x07ff,0xf81f,0xffff,0)
    source=0x20004000
    expected_low=False
    blocks=[]
    routes=[]
    hooks=[]
    def bind(symbol,fn):
        pc=m.syms[symbol]&~1
        hooks.append(u.hook_add(UC_HOOK_CODE,fn,begin=pc,end=pc))
    def accept(uc,pc,size,data):
        uc.reg_write(UC_ARM_REG_R0,0)
        uc.reg_write(UC_ARM_REG_PC,uc.reg_read(UC_ARM_REG_LR))
    def intercept(uc,pc,size,data):
        routes.append(pc)
        y2,buffer=struct.unpack('<II',uc.mem_read(uc.reg_read(UC_ARM_REG_SP),8))
        y1=uc.reg_read(UC_ARM_REG_R2)
        need(uc.reg_read(UC_ARM_REG_R0)==panel and y1<=y2<480,'Bad LCD call')
        need(uc.reg_read(UC_ARM_REG_R1)==4 and uc.reg_read(UC_ARM_REG_R3)==11,'Bad LCD x')
        need(buffer%4==0,'Unaligned LSPI source')
        if expected_low:
            need(0x0c0b0000 <= buffer and buffer+(y2-y1+1)*len(pixels)<=0x0c400000,
                 'High PSRAM was forwarded to LSPI')
        rows=y2-y1+1
        blocks.append((y1,rows,bytes(uc.mem_read(buffer,rows*len(pixels)))))
        accept(uc,pc,size,data)
    try:
        bind('GPIO_IomuxEC7XX',accept)
        bind('LSPI_Setup',accept)
        m.call('luat_lcd_IF_init',panel)
        u.mem_write(panel+28,b'\1')
        for route in ('luat_lcd_draw','luat_lcd_IF_draw'):
            if route in m.syms:bind(route,intercept)
        height=32
        # Vary every row so duplicated, skipped and byte-swapped rows fail.
        chart=b''.join(pixels[i%8*2:]+pixels[:i%8*2] for i in range(height+1))
        u.mem_write(source,chart)
        need(m.call('xt_screen_write',4,2,8,height+1,source)==0,'Panel rejected chart')
        need(routes and len(set(routes))==1,'Inconsistent panel callback')
        direct=routes[0]==(m.syms['luat_lcd_IF_draw']&~1)
        expected=[(2,32,chart[:512]),(34,1,chart[512:])] if direct else [
                  (2,16,chart[:256]),(18,16,chart[256:512]),(34,1,chart[512:])]
        need(blocks==expected,'RGB565 order or stripe mismatch')
        if direct:
            blocks.clear()
            u.mem_write(source+2,chart)
            need(m.call('xt_screen_write',4,2,8,3,source+2)==0,'Unaligned RGB565 source rejected')
            if 'xt_system_heap_bytes' in m.syms:
                need(blocks==[(2,3,chart[:48])],'Aligned stripe copy mismatch')
                for address in (0x0c400000,0x0c400002,0x0c600000-len(chart)):
                    blocks.clear()
                    expected_low=True
                    saved=bytes(u.mem_read(address,len(chart)))
                    u.mem_write(address,chart)
                    need(m.call('xt_screen_write',4,2,8,height+1,address)==0,'App RAM rejected')
                    need(blocks==expected,'High app to low LSPI pixel or row mismatch')
                    need(bytes(u.mem_read(address,len(chart)))==chart,'Source pixels modified')
                    u.mem_write(address,saved)
                expected_low=False
            else:
                need(blocks==[(2+i,1,chart[i*16:i*16+16]) for i in range(3)],'Aligned line copy mismatch')
        for args in [(316,2,8,1,source),(0,479,8,2,source),(0,1,8,1,0)]:
            need(m.call('xt_screen_write',*args)==(0xffffffff-201),'Invalid LCD input accepted')
        return pixels.hex()
    finally:
        for hook in hooks:u.hook_del(hook)
        u.mem_write(panel+28,flag)
