"""Air-only full duplex changes applied to the build copy of the pinned HM source."""
from pathlib import Path
def apply_ai_duplex(path:Path):
    s=path.read_text(encoding='utf8')
    def one(old,new):
        nonlocal s
        if s.count(old)!=1:raise ValueError(f'Unexpected HM AI context {old[:80]!r}')
        s=s.replace(old,new)
    one('#define AI_PLAY_BUDGET_MS 20U', '''/* Service a fresh ADC block every 20 ms even under RX bursts. */
#define AI_PLAY_BUDGET_MS 10U''')
    # 120 ms of compressed audio before the initial DAC push. Arm the
    # first-packet deadline even on a short phrase. Never stall capture.
    one('#define AI_PREROLL_SAMPLES 1280U /* 80 ms, two 40 ms slots as on Lite. */',
        '#define AI_PREROLL_SAMPLES 1920U /* Air: six 20 ms slots. */')
    one('#define AI_PREROLL_WAIT_MS 120U','#define AI_PREROLL_WAIT_MS 160U')
    one('uint32_t order, epoch, received_at;', 'uint32_t order, epoch, received_at, reply_at_rx;')
    one('        s_commands[i].received_at = tick();', '''        s_commands[i].reply_at_rx = s_reply_generation;
        s_commands[i].received_at = tick();''')
    one('static uint32_t s_reply_generation, s_key_interrupt_request, s_key_interrupt_generation;',
        '''static uint32_t s_reply_generation, s_key_interrupt_request, s_key_interrupt_generation;
/* Numeric only. These count Opus accepted during reply and actual PA queue
 * overlap separately. Neither control needs raw audio or transcript logs. */
static uint32_t s_duplex_tx,s_duplex_play_tx,s_duplex_remote_cuts;
static bool s_sent_in_reply;
static uint32_t s_user_groups,s_user_play,s_rounds,s_ends,s_cut_rx;
/* A FIFO ending normally is not an underrun. Count resumed submissions
 * within the same reply after the driver has reported a complete drain. */
static uint32_t s_resume_count,s_drain_generation,s_drain_since,s_resume_max;
static bool s_drain_seen;
static void interrupt_reply(bool cloud, uint32_t reply);''')
    one('    out[4]=s_played; out[5]=s_tx_drops; out[6]=s_rx_drops; out[7]=s_play_errors;',
        '''    out[4]=s_played; out[5]=s_tx_drops; out[6]=s_rx_drops; out[7]=s_play_errors;
    out[8]=s_duplex_tx;out[9]=s_duplex_play_tx;out[10]=s_duplex_remote_cuts;
    out[11]=s_user_groups;out[12]=s_user_play;out[13]=s_rounds;out[14]=s_ends;out[15]=s_cut_rx;
    out[16]=s_media_gap_max;out[17]=s_resume_count;out[18]=s_resume_max;''')
    one('    s_reply_generation=s_key_interrupt_request=0;', '''    s_reply_generation=s_key_interrupt_request=0;
    s_duplex_tx=s_duplex_play_tx=s_duplex_remote_cuts=0;
    s_user_groups=s_user_play=s_rounds=s_ends=s_cut_rx=0;
    s_drain_seen=false;s_resume_count=s_drain_since=s_drain_generation=s_resume_max=0;
    s_sent_in_reply=false;''')
    one('                ++s_reply_generation;', '''            {
                ++s_reply_generation;
                s_sent_in_reply=false;
            }''')
    one('''            /* The final audio can arrive after this marker. The media worker
             * reopens the microphone only after the queue and hardware drain. */''',
        '''            /* Final packets may follow. Drain the reply for UI purposes only. */''')
    one('''            /* An unsolicited cloud interruption must not cut the speaker.
             * A notification after the key press can mark the old boundary. */
            if (s_drop_interrupted_audio) s_interrupted_round_ended = true;''',
        '''            /* The current session's voice-interrupt notification can cut
             * a playing reply. Never reflect it back as another notification. */
            if (message->reply_at_rx == s_reply_generation) {
                if (s_drop_interrupted_audio) s_interrupted_round_ended = true;
                else interrupt_reply(true,message->reply_at_rx);
            }''')
    one('static void process_key_interrupt(void)','static void interrupt_reply(bool cloud, uint32_t reply)')
    one('''    uint32_t request = s_key_interrupt_request;
    s_key_interrupt_request = 0;
    bool current = request && s_want && request == s_request && request == s_running &&
                   s_key_interrupt_generation == s_reply_generation;''',
        '''    uint32_t request = cloud ? s_running : s_key_interrupt_request;
    if (!cloud) { s_key_interrupt_request=0; reply=s_key_interrupt_generation; }
    bool current = request && s_want && request == s_request && request == s_running &&
                   reply == s_reply_generation && !s_lost;
    if(cloud)current=current && s_sent_in_reply && s_ui.mic_enabled && s_ui.mic_gain;''')
    one('    bool notify_cloud = !s_reply_ended;', '''    bool notify_cloud = !cloud && !s_reply_ended;
    if(cloud)++s_duplex_remote_cuts;''')
    one('    s_interrupted_round_ended = s_reply_ended;', '    s_interrupted_round_ended = cloud || s_reply_ended;')
    one('            process_key_interrupt();','            interrupt_reply(false,0);')
    one('''    /* Bounded SDK look-ahead absorbs UI scheduling gaps. No recording blocks
     * this producer while a reply is buffered, playing or in tail protection. */''',
        '''    /* Leave time for synchronous PCM capture, echo processing and Opus. */''')
    one('''    if (playback_blocks_capture(effective_speaker, volume)) {
        if (!demo_ai_audio_is_ready(&s_lease)) { finish(AI_ERR_AUDIO); return; }
        if (s_ui.ai_state == TIRTC_AI_LISTENING && !s_prime_wait_hint)
            show(TIRTC_AI_SPEAKING,"AI 回复中");
        s_suppression_hint = true;
        (void)pause_capture();
        return;
    }''',
        '''    /* Audio ownership, mic mute and a remote terminal tail can stop capture.
     * Preroll, active playback and DMA tail cannot. */
    if (mic && mic_gain && playback_blocks_capture(effective_speaker,volume)) {
        if (!demo_ai_audio_is_ready(&s_lease)) { finish(AI_ERR_AUDIO); return; }
        if (s_ui.ai_state == TIRTC_AI_LISTENING && !s_prime_wait_hint)
            show(TIRTC_AI_SPEAKING,"AI 回复中");
        s_suppression_hint = true;
    }''')
    one('    if (!mic || playback_blocks_capture(speaker,volume)) {','    if (!mic) {')
    one('''        if(mic && s_ui.ai_state==TIRTC_AI_LISTENING) { s_suppression_hint=true; show(TIRTC_AI_SPEAKING,"播放收尾，暂缓收音"); }
''','')
    one('        if(!mic || !ready() || !route_current() || playback_blocks_capture(speaker,volume)) return;',
        '        if(!mic || !ready() || !route_current()) return;')
    one('''            s_tx++;
            if (s_suppression_hint || s_prime_wait_hint) {''',
        '''            s_tx++;
            bool during=playback_blocks_capture(speaker,volume);
            if(during && speaker && volume && !s_drop_interrupted_audio){
                ++s_duplex_tx;
                s_sent_in_reply=true;
                if(s_play_guard && s_play_continuing && pending(s_play_audio_until))++s_duplex_play_tx;
            }
            if (!during && (s_suppression_hint || s_prime_wait_hint)) {''')
    s=s.replace('playback_blocks_capture','air_reply_pending')
    one('static bool air_reply_pending(bool speaker, uint8_t volume)\n{',
        '''/* UI / measurement only. Never use this to suppress the microphone. */
static bool air_reply_pending(bool speaker, uint8_t volume)
{''')
    # The upstream status is only a playback display hint on this port.
    s=s.replace('s_suppression_hint','s_reply_ui_hint')
    # A cloud recognizer may open a new caption without an explicit interrupt.
    # Count only new user caption groups. Never print user or assistant words.
    one('        if (new_group) s_ui.ai_paragraph++;','''        if (new_group) s_ui.ai_paragraph++;
        if(new_group && !is_ai && text[0]){
            ++s_user_groups;
            if(s_play_guard && s_play_continuing && s_ui.speaker_enabled && s_ui.volume)
                ++s_user_play;
        }''')
    one('            resume_interrupted_downlink(true);','''            ++s_rounds;
            resume_interrupted_downlink(true);''')
    one('            s_reply_ended = s_interrupted_round_ended = true;','''            ++s_ends;
            s_reply_ended = s_interrupted_round_ended = true;''')
    one('            if (message->reply_at_rx == s_reply_generation) {','''            ++s_cut_rx;
            if (message->reply_at_rx == s_reply_generation) {''')
    one('        if(queued_audio_samples())s_rebuffers++;',"""        if(queued_audio_samples())s_rebuffers++;
        s_drain_seen=!s_reply_ended&&!s_drop_interrupted_audio;
        s_drain_generation=s_reply_generation;s_drain_since=now;""")
    one('            s_played++; s_play_guard=true; s_play_until=s_play_audio_until+120U;',"""            if(s_drain_seen){
                uint32_t dt=now-s_drain_since;
                if(dt&&s_drain_generation==s_reply_generation&&!s_reply_ended&&!s_drop_interrupted_audio){
                    ++s_resume_count;
                    if(dt>s_resume_max)s_resume_max=dt;
                }
                s_drain_seen=false;
            }
            s_played++; s_play_guard=true; s_play_until=s_play_audio_until+120U;""")
    one('    if(!speaker || !volume) { discard_audio_queue(); return true; }',
        '    if(!speaker || !volume) { s_drain_seen=false; discard_audio_queue(); return true; }')
    one('    if(cloud)++s_duplex_remote_cuts;','    s_drain_seen=false; if(cloud)++s_duplex_remote_cuts;')
    path.write_bytes(s.encode('utf8'))
