"""BR28 test 190. Transform only a pinned extracted SDK member in the link staging area."""
import hashlib,re,os
MEMBER='74ae7434ecf2dd3d73fb42cc2519e6a6962c72387a0fa9b0171300ca84d49320'
def patch(ir,src,label,rows):
    if not label.endswith('lnwifi.a:wifi_liangniu.c.o'):return ir
    if hashlib.sha256(src.read_bytes()).hexdigest()!=MEMBER:
        raise ValueError("Unexpected Wi-Fi SDK input")
    def once(a,b):
        nonlocal ir
        if ir.count(a)!=1:raise ValueError(('wifi190 contract',a,ir.count(a)))
        ir=ir.replace(a,b)
    def note(slot,val,dbg):
        return f'  call void @xbb9_note(i32 {slot}, i32 {val}), !dbg !{dbg}\n'
    arm='  store volatile i1 true, i1* @wifi_txing_flag, align 4\n'
    off='  store volatile i1 false, i1* @wifi_txing_flag, align 4\n'
    once('  store i1 true, i1* @wifi_txing_flag, align 4\n','')
    once('  store i1 false, i1* @wifi_txing_flag, align 4\n',off+note(4,'%38',1259))
    once('  %2 = load i1, i1* @wifi_txing_flag','  %2 = load volatile i1, i1* @wifi_txing_flag')
    # ISR does no new calls. Count qualified edges, one writer.
    edge='  %7 = tail call i32 @os_sem_post(%struct.OS_SEM* nonnull @wait_uart_tx_en_sem)'
    once(edge,'  %seq = load volatile i32, i32* @srdy190, align 4\n  %next = add i32 %seq, 1\n  store volatile i32 %next, i32* @srdy190, align 4\n'+edge)
    # Arm before checking the level. The original GPIO check repeats after every wait.
    check='  %4 = tail call fastcc zeroext i8 @is_wifi_tx_en() #11, !dbg !1202'
    once(check,arm+check)
    lead='  %7 = tail call i32 @os_sem_pend(%struct.OS_SEM* nonnull @wait_uart_tx_en_sem, i32 10) #12, !dbg !1205\n'
    once(lead,lead.replace('tail call','call')+off+note(0,'%7',1205))
    idle='  %11 = tail call i32 @os_sem_pend(%struct.OS_SEM* nonnull @uart_tx_sem, i32 0)'
    once(idle,off+idle)
    # Single consumer. Discard an old edge only while disarmed, before a fresh transfer.
    send='  tail call void @wifi_tx_data(i8* getelementptr inbounds ([125 x i8]'
    once(send,'  %reset = call i32 @os_sem_set(%struct.OS_SEM* nonnull @wait_uart_tx_en_sem, i16 zeroext 0), !dbg !1225\n  %before190 = load volatile i32, i32* @srdy190, align 4\n'+arm+send.replace('tail call','call'))
    done='  %23 = tail call i32 @os_sem_pend(%struct.OS_SEM* nonnull @uart_tx_end_sem, i32 2) #12, !dbg !1227\n'
    once(done,done.replace('tail call','call')+'  %after190 = load volatile i32, i32* @srdy190, align 4\n  %early190 = sub i32 %after190, %before190\n'+note(1,'%19',1227)+note(2,'%23',1227)+note(3,'%early190',1227)+note(8,'%reset',1227))
    once('  %38 = tail call i32 @os_sem_pend','  %38 = call i32 @os_sem_pend')
    once('  %12 = icmp eq i32 %11, 0, !dbg !639',note(5,'%11',639)+'  %12 = icmp eq i32 %11, 0, !dbg !639')
    once('  %19 = tail call i32 (i8*, ...) @printf(i8* getelementptr inbounds ([12 x i8], [12 x i8]* @.str.23',note(6,'%8',652)+'  %19 = tail call i32 (i8*, ...) @printf(i8* getelementptr inbounds ([12 x i8], [12 x i8]* @.str.23')
    once('  tail call void @os_time_dly(i32 1) #12, !dbg !644','  %stall190 = call i32 @xbb7_stage(i32 13), !dbg !644\n  call void @os_time_dly(i32 1) #12, !dbg !644\n  call void @xbb7_restore(i32 %stall190), !dbg !644')
    if os.environ.get('XIAOTAI_BR28_AUDIO_197')=='1':
        chunk='  %19 = tail call i32 @cbuf_read(%struct._cbuffer* nonnull @wifi_tx_cbuffer'
        once(chunk,note(9,'%12',1222)+chunk)
        once(note(2,'%23',1227),note(2,'%23',1227)+note(10,'%23',1227))
        rows.append(dict(kind='tx197',name='uart-depth',input=label))
    if os.environ.get('XIAOTAI_BR28_AUDIO_200')=='1':
        irq='  %1 = tail call i32 @os_sem_post(%struct.OS_SEM* nonnull @uart_tx_end_sem)'
        once(irq,'  %dmaN = load volatile i32, i32* @dma200, align 4\n  %dmaNext = add i32 %dmaN, 1\n  store volatile i32 %dmaNext, i32* @dma200, align 4\n'+irq)
        tx=send.replace('tail call','call')
        once(tx,'  %dmaBefore = load volatile i32, i32* @dma200, align 4\n'+tx)
        anchor='  %early190 = sub i32 %after190, %before190\n'
        once(anchor,anchor+'  %dmaAfter = load volatile i32, i32* @dma200, align 4\n  %dmaDelta = sub i32 %dmaAfter, %dmaBefore\n  call void @br28_dma200(i32 %dmaDelta,i32 %23,i32 %early190,i32 %19), !dbg !1227\n')
        ready='  %38 = call i32 @os_sem_pend(%struct.OS_SEM* nonnull @wait_uart_tx_en_sem, i32 2) #12, !dbg !1259\n'
        once(ready,ready+'  call void @br28_ready200(i32 %38), !dbg !1259\n')
        ir+='\n@dma200 = internal global i32 0, align 4\ndeclare void @br28_dma200(i32,i32,i32,i32)\ndeclare void @br28_ready200(i32)\n'
        rows.append(dict(kind='dma200',name='uart-dma',input=label,sha256=MEMBER))
    if os.environ.get('XIAOTAI_BR28_AUDIO_201')=='1':
        tx='  %4 = add i32 %2, 5, !dbg !400\n'
        rx='  switch i8 %2, label %44 ['
        once(tx,'  %txcmd201 = zext i8 %0 to i32\n  call void @br28_power201(i32 0,i32 %txcmd201), !dbg !400\n'+tx)
        once(rx,'  %rxcmd201 = zext i8 %2 to i32\n  call void @br28_power201(i32 1,i32 %rxcmd201), !dbg !506\n'+rx)
        ir+='\ndeclare void @br28_power201(i32,i32)\n'
        rows.append(dict(kind='power201',name='wifi-commands',input=label,sha256=MEMBER))
    if os.environ.get('XIAOTAI_BR28_AUDIO_203')=='1':
        if os.environ.get('XIAOTAI_BR28_AUDIO_200')!='1':
            raise ValueError('203 requires DMA observation')
        anchor='  call void @br28_dma200(i32 %dmaDelta,i32 %23,i32 %early190,i32 %19), !dbg !1227\n'
        once(anchor,anchor+'  call void @br28_wire203(i8* getelementptr inbounds ([125 x i8], [125 x i8]* @tx_buf, i32 0, i32 0),i32 %19,i32 %23,i32 %dmaDelta), !dbg !1227\n')
        ir+='\ndeclare void @br28_wire203(i8*,i32,i32,i32)\n'
        crc='  %17 = tail call fastcc zeroext i16 @crc_16(i8* %14, i32 %8) #11, !dbg !420\n'
        once(crc,crc+'  %crc203 = zext i16 %17 to i32\n  call void @br28_stamp203(i32 %txcmd201,i32 %crc203), !dbg !420\n')
        ir+='\ndeclare void @br28_stamp203(i32,i32)\n'
        rows.append(dict(kind='wire203',name='uart-tx-crc',input=label,sha256=MEMBER))
    if os.environ.get('XIAOTAI_BR28_AUDIO_206')=='1':
        if os.environ.get('XIAOTAI_BR28_AUDIO_203')!='1':
            raise ValueError('206 requires the verified wire observer')
        # Only the one UART consumer can defer. Reuse the SDK repost block
        # to sample SRDY again before touching the ring or starting DMA.
        read='  %19 = tail call i32 @cbuf_read(%struct._cbuffer* nonnull @wifi_tx_cbuffer, i8* getelementptr inbounds ([125 x i8], [125 x i8]* @tx_buf, i32 0, i32 0), i32 %18)'
        once(read, '  %limit206 = call i32 @br28_uart206(%struct._cbuffer* nonnull @wifi_tx_cbuffer, i32 %18, i32 %12), !dbg !1222\n'
                   '  %again206 = icmp eq i32 %limit206, 0\n'
                   '  br i1 %again206, label %43, label %read206\n\nread206:\n'+read.replace('i32 %18)', 'i32 %limit206)'))
        ir+='\ndeclare i32 @br28_uart206(%struct._cbuffer*,i32,i32)\n'
        rows.append(dict(kind='pace206',name='uart-frame-boundary',input=label,sha256=MEMBER))
    rows.append(dict(kind='srdy190',name='lnWIFIUartTxTask',input=label,sha256=MEMBER))
    return ir+'\n@srdy190 = internal global i32 0, align 4\ndeclare i32 @os_sem_set(%struct.OS_SEM*, i16 zeroext)\ndeclare void @xbb9_note(i32,i32)\ndeclare i32 @xbb7_stage(i32)\ndeclare void @xbb7_restore(i32)\n'
