"""Read only numeric counters from a single local WHIP calltest run."""
import argparse,json,re,sys
from pathlib import Path
from media_contract import media_contract
from wx_rates import COUNTERS, summarize

def counters(files):
    for path in files:
        for line in Path(path).read_text(encoding='utf8',errors='ignore').splitlines():
            m=re.fullmatch(r'\[XT\] ([\w.]+) (-?\d+)',line)
            if m:
                yield m[1],int(m[2])

FIELD_METRICS = ('q_end q_min q_max q_changes q_failure q_fallback q_ms jpeg_goal '
                 'jpeg_in_band jpeg_over jpeg_max jpeg_sum jpeg_count rx_age_total '
                 'rx_age_max rx_late rx_gap tx_early tx_late tx_min received_bytes').split()

def report(files,version,expected=None,seconds=55,extended=True):
    contract = media_contract(version)
    adaptive=contract >= (0,6,61)
    if expected is None:expected=4 if adaptive else 3
    stress=contract >= (0,6,28)
    monitored=contract >= (0,6,29)
    ram_only=contract >= (0,6,31)
    sensor_checks=contract >= (0,6,35)
    asym=contract >= (0,6,39)
    cellular_fixture=contract >= (0,6,41)
    size_checks=contract >= (0,6,43)
    rate_checks=contract >= (0,6,44)
    delayed=contract >= (0,6,48)
    if stress:seconds=75
    issues=[]
    rows=[]
    row={}
    samples=[]
    stages=[]
    ident=False
    loop=done=term=last_reset=None
    top_time=0
    for key,value in counters(files):
        if key.startswith('app.') and re.match(r'app\.\d+\.',key):
            if key!='app.'+version:
                raise ValueError('mixed or incorrect application versions')
            ident=True
        elif key=='app.reset':
            last_reset=value
            if value==225:issues.append('exception reset')
        elif key=='diag.ct_loop':loop=value
        elif key=='diag.ct_result':term=value
        elif key=='live.uptime':
            if top_time and value<top_time:issues.append('uptime went backwards')
            top_time=value
        elif key=='live.end.storage':
            issues.append('health checkpoint failure')
        elif key.startswith('live.end.'):
            row['end_'+key[9:]]=value
        elif key.startswith('live.sensor.') and sensor_checks:
            name=key[12:]
            if name in ('w','h','sof','eof','dma','error','short','reject','max_ms','checked','changed','enc_us','age_us','rotation','turned','turn_errors','turn_us'):
                row.setdefault('sensor_'+name,[]).append(value)
        elif key.startswith('live.wire.'):
            row['wire_'+key[10:]]=value
        elif key.startswith('live.video.'):
            name=key[11:]
            if name in ('tx','rx','tx_skip'):row['media_'+name]=value
            if name in FIELD_METRICS or name in COUNTERS or name in ('first_w','first_h','tx_skip','rx_err','stale','stop','camera','canceled','expired','bytes','peak_jpeg','backlog','tx_gap','slow','held','qos','send_error','pre_skip','net_stalls','net_gap','net_burst','target','rx_target','dec_ms','enc_ms','send_ms','smooth','tx_w','tx_h','tx_quality','queue_error','memory_skip','enc_error'):
                row[name]=value
        elif key.startswith('live.ct.'):
            k=key[8:]
            if k=='round':row={};samples=[];stages=[]
            if k=='done':done=value
            if k=='shown':samples.append(value)
            if k=='part':stages.append(value)
            if k=='max_block':row['low_block']=min(value,row.get('low_block',value))
            row[k]=value
            if k!='result':continue
            def check(ok,message):
                if not ok:issues.append('round %d %s'%(len(rows)+1,message))
            num=row.get('round_done',0)
            check(num==len(rows)+1,'incomplete or missing record')
            video=2<=num<expected+2
            length=row.get('length',0)
            check(length>=1000*(seconds if video else 8),'too short')
            for counter in ('result','phase','sdk_error','send_err','socket_err','bad','lost','late',
                            'rx_invalid','pcm_empty','pcm_full','audio_drop','ports'):
                check(row.get(counter)==0,counter)
            check(row.get('closed')==2,'connection teardown')
            check(row.get('audio_20ms',0)>=length//23,'audio transmit timing')
            check(row.get('audio_out',0)>=length//23,'playback timing')
            check(row.get('peer_audio',0)+5>=row.get('audio_20ms',1),'uplink audio delivery')
            check(row.get('audio_rx',0)+2>=row.get('audio_in',3),'downlink audio delivery')
            if extended:
                check(row.get('tone_samples',0)>=14*length,'decoded test tone missing')
                if video and num==3:
                    check(row.get('toggle')==4 and row.get('paused_tx')==0 and row.get('paused_audio',0)>=110 and
                          row.get('paused_lcd',0)>=10 and row.get('resumed_tx',0)>=20,'camera toggle')
            stats=dict(round=num,kind='video' if video else 'voice',duration_ms=length,
                       approximation_busy_pct=round(100*(1-row.get('idle',0)/max(1,row.get('ticks',1))),2),
                       heap_free_after_bytes=row.get('free'),min_sampled_free_block_bytes=row.get('low_block'),
                       audio_sent_20ms=row.get('audio_20ms'),audio_peer_20ms=row.get('peer_audio'),
                       audio_in_40ms=row.get('audio_in'),audio_recv_40ms=row.get('audio_rx'),
                       audio_play_20ms=row.get('audio_out'),audio_dropped=row.get('audio_drop'),
                       input_overflow=row.get('pcm_full'),playback_underrun=row.get('pcm_empty'),
                       decoded_tone_samples=row.get('tone_samples'),socket_errors=row.get('socket_err'),
                       session_handles_closed=row.get('closed'),ports_remaining=row.get('ports'),status=row.get('result'))
            check(row.get('state')==7 and row.get('conn_err')==0 and row.get('last_err')==0,'connection state')
            check(row.get('peer_send_a')==row.get('audio_in'),'downlink packet count')
            check(row.get('ticks',0)>0 and 0<=row.get('idle',-1)<=row.get('ticks',0),'load counters')
            if stress:
                check(row.get('fresh',0)>=row.get('alaw',1)==row.get('audio_20ms',2),'encoded frame match')
                check(row.get('alaw_bad',-1)==0,'G.711 mismatch')
                check(0<row.get('max_audio_ms',0)<=100,'audio timing gap')
                stats.update(mic_clocked_blocks=row.get('fresh'),g711_checked_20ms=row.get('alaw'),
                             g711_mismatch=row.get('alaw_bad'),max_uplink_timestamp_step_ms=row.get('max_audio_ms'),
                             uplink_steps_over_50ms=row.get('audio_gaps'))
            if monitored:
                check(row.get('end_stage')==(4 if video else 3),'call closure checkpoint')
                check(row.get('end_up',0)>0 and row.get('end_down',0)>0 and row.get('end_drop')==0,'audio monitor')
                if ram_only:
                    check(row.get('end_stale')==0 and row.get('audio_gaps')==0,'delayed PCM')
                stats['end_counters']={name[4:]:val for name,val in row.items() if name.startswith('end_')}
            if delayed:
                check(row.get('delay_bad')==0 and row.get('delay_left')==0,'UDP delay queue failure')
                check(row.get('delay_put')==row.get('delay_sent'),'UDP delay write mismatch')
                if num==2:
                    check(row.get('delay_ms')==25 and row.get('delay_full',0)>=1000,'missing real 25 ms delays')
                stats['loop_delay']={k[6:]:v for k,v in row.items() if k.startswith('delay_')}
                if video:
                    check(row.get('wire_fail')==0 and row.get('wire_partial')==0,'socket write failure')
                    check(row.get('wire_tx',0)>1000 and row.get('wire_in',0)>100000,'low loopback traffic')
                    stats['wire']={k[5:]:v for k,v in row.items() if k.startswith('wire_')}
            if video:
                count=row.get('lcd',0)
                tx=row.get('tx',0)
                rx=row.get('rx',0)
                check((row.get('first_w'),row.get('first_h'))==(320,240),'picture dimensions')
                check(row.get('rx_err')==0 and row.get('camera')==0 and row.get('stop')==0,'camera/receiver')
                check(tx>=length//200 and row.get('peer_video',0)+2>=tx,'uplink counts')
                field=adaptive and num==5
                check(row.get('peer_send_v')==row.get('in') and row.get('in',0)>=length//(110 if field else 85),'downlink counts')
                if field:
                    check(row.get('in',0)<=length//104+1 and row.get('received_bytes',0)>=row['in']*10720,'field arrival count and size')
                    check(row.get('net_stalls',0)>=20 and row.get('net_burst',0)>=10,'field burst input')
                    stats['field_jitter']=True
                check(count>=length//180 and rx>=count,'render rate')
                check(len(samples)>=seconds//3 and all(a<b for a,b in zip(samples,samples[1:])),'render progress')
                check(set(range(10,20)).issubset(stages),'camera lifecycle incomplete')
                if extended:
                    check(abs(row.get('direct',0)-count)<=2 and 0<row.get('draw_gap',0)<1000,'screen stall')
                stats.update(jpeg_sent=tx,jpeg_peer=row.get('peer_video'),tx_skipped=row.get('tx_skip'),
                             jpeg_received=row.get('in'),jpeg_render_submissions=rx,older_jpeg_replaced=row.get('stale'),
                             jpeg_errors=row.get('rx_err'),lcd_frames=count,display_max_gap_ms=row.get('draw_gap'),
                             sent_fps=round(1000*tx/max(1,length),2),lcd_fps=round(1000*count/max(1,length),2))
                if stress:
                    check(row.get('send_error')==0 and row.get('bytes',0)>tx*32,'JPEG transfer')
                    check(count>=(length*745//100000 if asym else 8*length//1000) and row.get('draw_gap',9999)<500,'sustained motion')
                    if num>=3 and not field:check(row.get('up_bytes',0)>=tx*8704,'load floor')
                    if num!=3:check(row.get('tx_gap',9999)<500,'uplink stalled')
                    if monitored:
                        check(row.get('expired')==0 and row.get('canceled') in (0,1),'inbound timing')
                        check(abs(row.get('end_lcd',-100)-count)<=3,'display counter')
                        stats.update(canceled_during_close=row.get('canceled'),expired_inbound=row.get('expired'))
                    stats.update(jpeg_encoded_bytes=row.get('bytes'),synthetic_transmit_bytes=row.get('up_bytes'),
                                 loop_payload_kbps=round(8*row.get('up_bytes',0)/max(1,length),2),
                                 max_encoded_bytes=row.get('peak_jpeg'),max_queued_bytes=row.get('backlog'),
                                 max_send_gap_including_camera_off_ms=row.get('tx_gap'),deferred_audio=row.get('qos'),
                                 deferred_network=row.get('held'),send_errors=row.get('send_error'),
                                 average_draw_ms=round(row.get('paint_ms',0)/max(1,row.get('direct',0)),2))
                if asym:
                    check((row.get('target'),row.get('rx_target'))==(12,8),'asymmetric cadence configuration')
                    check(7.45<=stats['lcd_fps']<=8.05 and 7.45<=1000*rx/length<=8.05,'8 fps decode/display')
                    check((10.0 if num==3 else 11.2)<=stats['sent_fps']<=12.05,'12 fps TX')
                    check(row.get('draw_gap',9999)<(475 if field else 350),'LCD gap')
                    stats.update(target_tx_fps=12,target_decode_fps=8,decode_fps=round(1000*rx/length,2),
                                 rx_callback_max_gap_ms=row.get('net_gap'),rx_stalls=row.get('net_stalls'),
                                 rx_bursts=row.get('net_burst'),skipped_before_encode=row.get('pre_skip'))
                if size_checks:
                    dims = (320,240,18) if adaptive else (320,240,28) if rate_checks else (192,144,28)
                    check((row.get('tx_w'),row.get('tx_h'),row.get('tx_quality'))==dims,'uplink dimensions/quality')
                    check(all(row.get(k)==0 for k in ('queue_error','memory_skip','enc_error')),'video producer errors')
                    stats.update(encoder_width=row.get('tx_w'),encoder_height=row.get('tx_h'),quality=row.get('tx_quality'),
                                 queue_errors=row.get('queue_error'),memory_skips=row.get('memory_skip'),encoder_errors=row.get('enc_error'))
                if rate_checks:
                    try:
                        # CT and the worker sample the last GUI flip at
                        # different instants. Use the worker's final counters.
                        final = dict(row)
                        for k in ('tx','rx','tx_skip'):
                            if 'media_'+k in row:final[k]=row['media_'+k]
                        check(abs(final['tx']-tx)<=1 and abs(final['rx']-rx)<=1 and
                              abs(final['shown']-count)<=2,'end-of-call sample skew')
                        stats['rates']=summarize(final,peer_received=row.get('peer_video'),duration_ms=length)
                        stats['media_counters']={k:row[k] for k in COUNTERS if k in row}
                        check(final['send_calls']==final['tx'],'send API failure')
                        check(final['dec_calls']==final['dec_ok'],'decode failure')
                    except (ValueError,KeyError) as e:
                        check(False, 'rate accounting '+str(e))
                if cellular_fixture:
                    if num==4:check(row.get('backlog',0)>=19501,'missing field queue pressure')
                    stats.update(queue_floor_fixture_bytes=19501 if num==4 else 0,
                                 smoothed_burst_pairs=row.get('smooth'),max_preencode_and_encode_ms=row.get('enc_ms'),
                                 max_decode_and_post_ms=row.get('dec_ms'),max_send_call_ms=row.get('send_ms'))
                if adaptive:
                    qc={k:row[k] for k in FIELD_METRICS if k in row}
                    stats['adaptive']=qc
                    check(len(qc)==len(FIELD_METRICS),'incomplete pacing counters')
                    check(row.get('jpeg_count')==row.get('enc_ok') and row.get('jpeg_sum',0)>=row.get('bytes',1),'encoder byte accounting')
                    check(row.get('q_failure')==0 and row.get('q_fallback')==0,'encoder reconfiguration failure')
                    check(9<=row.get('q_min',0)<=18<=row.get('q_max',99)<=32 and
                          9<=row.get('q_end',0)<=32 and row.get('q_changes',99)<=24,'quality bounds')
                    stats['mean_encoded_bytes']=round(row.get('jpeg_sum',0)/max(1,row.get('jpeg_count',0)),1)
                    stats['mean_submitted_bytes']=round(row.get('bytes',0)/max(1,row.get('media_tx',tx)),1)
                    stats['mean_rx_age_ms']=round(row.get('rx_age_total',0)/max(1,rx),1)
                if sensor_checks:
                    sensors={k[7:]:v for k,v in row.items() if k.startswith('sensor_')}
                    segments=2 if num==3 else 1
                    for field in ('w','h','sof','eof','dma','error','short','reject','max_ms','checked','changed','enc_us','age_us'):
                        check(len(sensors.get(field,[]))==((1+row.get('q_changes',0)) if field in ('checked','changed','enc_us','age_us') else segments),
                              'incomplete sensor '+field)
                    check(sensors.get('w')==[320]*segments and sensors.get('h')==[240]*segments,'DMA dimensions')
                    if adaptive:
                        check(sensors.get('rotation')==[180]*segments and sum(sensors.get('turned',[]))>=tx and
                              sensors.get('turn_errors')==[0]*segments,'camera orientation')
                    check(sum(sensors.get('checked',[]))>=tx and sum(sensors.get('dma',[]))>=tx,'DMA samples')
                    check(not any(sensors.get('changed',[])),'buffer changed during encode')
                    check(not any(sensors.get('error',[])),'sensor transfer error')
                    check(sum(sensors.get('reject',[]))<=max(2,tx//100),'unstable sensor sync')
                    check(row.get('peer_video')==row.get('charts',-1) and row.get('chart_err')==0,'reassembled chart')
                    check(row.get('probes',0)>=(tx+23)//24 and row.get('probe_err')==0,'local camera JPEG decode')
                    stats.update(sensor=sensors,charts_verified=row.get('charts'),chart_errors=row.get('chart_err'),
                                 camera_jpeg_probes=row.get('probes'),camera_jpeg_errors=row.get('probe_err'))
                if row.get('toggle'):
                    stats['camera_switch']={key:row.get(key) for key in ['paused_tx','paused_lcd','paused_audio','resumed_tx']}
            else:
                check(row.get('tx')==row.get('in')==row.get('rx')==row.get('lcd')==0,'video during voice call')
            rows.append(stats)
            row={};samples=[];stages=[]
        elif key=='diag.ap' and value==5:issues.append('AP assertion')
        elif key=='live.ui.err' and value:issues.append('display error')
    if not ident or last_reset is None or not top_time:issues.append('missing boot or uptime')
    if len(rows)!=expected+2 or loop!=0 or term!=0 or done!=0:issues.append('incomplete or unsuccessful run')
    return dict(application=version,mode='calltest',scope='Synthetic WeChat invitation, two local TiRTC WHIP peers on loopback, no cloud or speaker test',
                pass_all=not issues,issues=issues,uptime_ms=top_time,reset_reason=last_reset,rounds=rows)

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('logs',type=Path,nargs='+')
    parser.add_argument('--version',required=True)
    parser.add_argument('--output',type=Path)
    args=parser.parse_args()
    result=report(args.logs,args.version)
    data=json.dumps(result,indent=2,ensure_ascii=False)
    if args.output:args.output.write_text(data+'\n',encoding='utf8')
    else:print(data)
    if not result['pass_all']:sys.exit(1)

if __name__=='__main__':
    main()
