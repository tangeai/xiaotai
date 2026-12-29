"""Stage an app-only tree, leaving inputs and the vendor BSP untouched."""
import shutil,sys
from pathlib import Path
from extend_hal import edit,put,ROOT
def sync(src,dst,pattern='*'):
    for f in src.rglob(pattern):
        if f.is_file():put(f,dst/f.relative_to(src))
def stage(customer):
    # Copy reference product code, never modify the pristine checkout.
    sync(ROOT/'hm',customer/'product/hm')
    script=customer/'tools/app_build.py'
    s=script.read_text(encoding='utf8')
    if 'from product_build import' not in s:
        i=s.index("    for file in sorted((ROOT/'product')")
        j=s.index("    elf=out/",i)
        s=s[:i]+"    from product_build import compile_app\n    objs.extend(compile_app(arm,flags,out))\n"+s[j:]
        script.write_text(s,encoding='utf8')
    edit(script,"        if name in api['data']:",'''        # The product supplies its own strdup/strndup, using the same heap.
        if name in ('strdup','strndup'):continue
        if name=='mbedtls_md_info_from_type':name='air_md_from_base'
        if name in ('lwip_sendmsg','lwip_recvfrom','lwip_recv','lwip_select'):name='base_'+name
        if name in api['data']:''')
    put(ROOT/'tools/product_build.py',customer/'tools/product_build.py')
    put(ROOT/'tools/opus_build.py',customer/'tools/opus_build.py')
    # Startup counters and media statistics are deliberately numeric; no IDs or text.
    main=customer/'product/hm/user_main.c'
    edit(main,'enum app_service {','extern void air_service(unsigned, int);\nenum app_service {')
    edit(main,'    s_service_result[service] = result;',
              '    if (!report_change || s_service_result[service]!=result) air_service(service,result);\n    s_service_result[service] = result;')
    ai=customer/'product/hm/ai/tirtc_ai.c'
    edit(ai,'void tirtc_ai_publish(void)', '''void air_ai_counts(uint32_t *out)
{
    liot_rtos_enter_critical();
    out[0]=s_ui.ai_state; out[1]=s_ui.ai_active; out[2]=s_tx; out[3]=s_rx_frames;
    out[4]=s_played; out[5]=s_tx_drops; out[6]=s_rx_drops; out[7]=s_play_errors;
    liot_rtos_exit_critical();
}
void tirtc_ai_publish(void)''')
    edit(customer/'product/hm/media/opus_codec.c','#define DEMO_AI_OPUS_COMPLEXITY  3',
         '#define DEMO_AI_OPUS_COMPLEXITY  0 /* Cortex-M3, 20 ms frames */')
    # This port keeps RX DMA running. Never queue paused or muted microphone
    # samples for a later turn; drain continuously and at the resume barrier.
    edit(ai,'    } else account_capture_pause();','''    } else {
        account_capture_pause();
        if(demo_ai_audio_discard_capture(&s_lease)){ finish(AI_ERR_AUDIO); return false; }
    }''')
    edit(ai,'        account_capture_pause(); s_capture_paused=false;', '''        account_capture_pause();
        if(demo_ai_audio_discard_capture(&s_lease)){finish(AI_ERR_AUDIO);return;}
        s_capture_paused=false;''')
    rt=customer/'product/hm/runtime/tirtc_runtime.c'
    # Keep the original HM reference untouched. This switch applies to
    # TiRTC routing only. No SIM identifiers are inspected for this policy.
    edit(rt,'#define DEMO_TIRTC_RESTRICTED_NETWORK 1',
         '#include "air_sim.h"\n#define DEMO_TIRTC_RESTRICTED_NETWORK AIR_TIRTC_RESTRICTED_SIM')
    edit(rt,'                                 "restricted-network");',
         '                                 "restricted-network");\n'
         '        air_report_sim_policy(restricted_network,ret);')
    edit(rt,'    (void)target_bitrate_bps;', '''    if(stream_id==1&&target_bitrate_bps){
        extern void air_bwe_note(uint32_t);
        liot_rtos_enter_critical();
        if(hconn&&s_connection.active==hconn&&s_connection.owner==DEMO_TIRTC_OWNER_WECHAT)
            air_bwe_note(target_bitrate_bps);
        liot_rtos_exit_critical();
    }''')
    ctl=customer/'product/hm/calls/tirtc_calls.c'
    # A close event with error=0 need not be a UI hangup. Separate the
    # source flags before begin_close_from turns stop_requested on itself.
    edit(ctl,' phase_t previous;uint32_t session,generation;bool video_started,remote_end;',
        ' phase_t previous;uint32_t session,generation;bool video_started,remote_end,was_remote,was_stop;int was_lost;')
    edit(ctl,' s_callbacks=false;s_phase=C_CLOSING;',
        ' was_remote=s_remote_end;was_stop=s_stop_requested;was_lost=s_lost;\n s_callbacks=false;s_phase=C_CLOSING;')
    edit(ctl,' s_final_error=error;s_cleanup_at=tick();s_cleanup_next=tick();liot_rtos_exit_critical();',
         ' s_final_error=error;s_cleanup_at=tick();s_cleanup_next=tick();liot_rtos_exit_critical();\n'
         ' if(s_ui.wechat){extern void air_close_event(int,int,int,int,int);\n'
         '  air_close_event(was_remote||remote,was_stop,was_lost,error,was_remote?1:was_lost?2:remote?3:was_stop?4:error?5:6);}')
    calls=customer/'product/hm/calls/calls_audio.c'
    if 'void air_call_counts(' not in calls.read_text(encoding='utf8'):
        with calls.open('a',encoding='utf8') as f:
            f.write('''
void air_call_counts(uint32_t *out){
    liot_rtos_enter_critical();
    out[0]=s_sent;out[1]=s_received;out[2]=s_played;out[3]=s_drops;
    liot_rtos_exit_critical();
}
''')
    edit(customer/'product/hm/calls/dev_opus_codec.c','#define CALLS_DEV_OPUS_COMPLEXITY  3',
         '#define CALLS_DEV_OPUS_COMPLEXITY  0 /* Air full duplex */')
    # Keep the HM control column and supply a complete QVGA image to it.
    ui=customer/'product/hm/ui/tirtc_ui.c'
    edit(ui,'#define FRAME_W 256U','#define FRAME_W 320U')
    edit(ui,'    lv_area_t viewport;', '''    if (!square && frame_w == 320 && frame_h == 240) {
        if (!tirtc_port_present_call_video(frame, false)) return false;
        lcd_frame_seq=frame_seq;
        tirtc_ui_platform_lock(); ++video_stats.lcd_frames; tirtc_ui_platform_unlock();
        return true;
    }
    lv_area_t viewport;''')
    # The previous one-line replacement matched identical code in an inactive #else branch.
    edit(ui, 'if (zoom < zy) zoom = zy;', 'if (zoom > zy) zoom = zy; /* fit QVGA */')
    edit(ui,'unsigned zoom = ((view_w + 1U) * 256 + frame_w - 1U) / frame_w;',
            'unsigned zoom = (view_w * 256U + frame_w / 2U) / frame_w;')
    edit(ui,'unsigned zy = ((view_h + 1U) * 256 + frame_h - 1U) / frame_h;',
            'unsigned zy = (view_h * 256U + frame_h / 2U) / frame_h;')
    edit(ui,'    lv_area_t viewport;', '    if (!square) return false; /* Direct port requires a full QVGA source. */\n    lv_area_t viewport;')
    edit(ui,'if (native_view && !geometry_changed && present_call_view(square))',
         'if ((native_view || (frame_w == 320 && frame_h == 240)) && !geometry_changed && present_call_view(square))')
    from hm_hooks import extend
    extend(customer/'product/hm')
    from air_fullscreen import patch_views
    patch_views(customer/'product/hm')
    from air_duplex import apply_ai_duplex
    apply_ai_duplex(ai)
    from pack_bg import pack
    pack(customer/'product/hm')
    sync(ROOT/'app',customer/'product')
    # This runs in the customer application build only. Leave both the
    # installed BSP and the pristine HAL build tree byte-identical.
    for n in ('square_codec.c','square_abi.h'):
        put(ROOT/'board'/n,customer/'product/air'/n)
    # Keep the physical microphone DC-rejection corner close to the
    # established 16 kHz path when working at the G.711 sample rate.
    # Only the two 8 kHz branches in the *build copy* change. The vendored
    # source, the 16 kHz MDF, and the modem/base remain untouched.
    mdf=customer/'product/third_party/luat_speexdsp/libspeexdsp/mdf.c'
    body=mdf.read_bytes()
    before=b'st->notch_radius = QCONST16(.9, 15);'
    if body.count(before)!=2:raise ValueError('Unexpected Speex DC filter configuration')
    # 0.982 squared gives 0.964324 over twice the sample interval.
    mdf.write_bytes(body.replace(before,b'st->notch_radius = QCONST16(.9643, 15);'))
    put(ROOT/'tests/hardware/loop.c',customer/'product/diagnostics/loop.c')
    put(ROOT/'app/compat/device_metadata.h',customer/'product/hm/platform/device_metadata.h')
    import os
    if os.getenv('AIR_MODE')=='calltest':
        import callbench
        callbench.stage(customer)
if __name__=='__main__':stage(Path(sys.argv[1]))
