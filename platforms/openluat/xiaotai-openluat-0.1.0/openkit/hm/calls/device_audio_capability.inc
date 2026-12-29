/* SPDX-License-Identifier: MIT
 * Optional device video-call audio on stream 10. Each direction starts with
 * Opus and switches to 16 kHz A-law only after its own versioned request
 * is acknowledged on the same live connection. Legacy peers ignore it.
 */
#define DEV_AUDIO_CAP_ID 0x6a32U
#define DEV_AUDIO_CAP_WINDOW_MS 4000U
#define DEV_AUDIO_CAP_RETRY_MS 500U
#define DEV_AUDIO_CAP_ATTEMPTS 8U
static const uint8_t dev_audio_cap_prefix[8]={'T','A','1','6',1,10,1,20};
static struct {
    uint32_t generation, session, began, last_request, word, nonce;
    uint32_t reply_word, reply_nonce, last_reply;
    tirtc_conn_t connection;
    unsigned attempts, replies, accepted;
    bool awaiting, ack, enabled, reply_pending;
} s_dev_audio_cap;

static void dev_audio_cap_payload(uint8_t out[12],uint32_t nonce)
{
    memcpy(out,dev_audio_cap_prefix,sizeof(dev_audio_cap_prefix));
    for (unsigned i=0;i<4U;++i) out[8U+i]=(uint8_t)(nonce>>(8U*i));
}
static bool dev_audio_cap_current(uint32_t gen)
{
    return gen && s_dev_audio_cap.generation==gen && s_generation==gen && s_session==s_dev_audio_cap.session &&
        s_dev_audio_cap.connection==s_connection && callback_current(s_connection) && s_phase==C_ACTIVE &&
        !s_stop_requested && s_owner==DEMO_TIRTC_OWNER_DEV_CHAT && !s_ui.wechat &&
        s_ui.type==TIRTC_CALL_VIDEO;
}
bool tirtc_dev_call_alaw16_tx(uint32_t gen)
{
    liot_rtos_enter_critical();
    const bool ok=s_dev_audio_cap.enabled && dev_audio_cap_current(gen);
    liot_rtos_exit_critical();
    return ok;
}
static void dev_audio_cap_begin(void)
{
    if (s_owner!=DEMO_TIRTC_OWNER_DEV_CHAT || s_ui.wechat || s_ui.type!=TIRTC_CALL_VIDEO) return;
    const uint32_t nonce=liot_true_rand();
    if (!nonce) return; /* Opus remains available. */
    liot_rtos_enter_critical();
    if (s_owned && s_callbacks && s_owner==DEMO_TIRTC_OWNER_DEV_CHAT && !s_ui.wechat &&
        s_phase==C_ACTIVE && s_ui.type==TIRTC_CALL_VIDEO && s_connection && !s_stop_requested) {
        memset(&s_dev_audio_cap,0,sizeof(s_dev_audio_cap));
        s_dev_audio_cap.generation=s_generation;s_dev_audio_cap.connection=s_connection;s_dev_audio_cap.session=s_session;
        s_dev_audio_cap.nonce=nonce;s_dev_audio_cap.began=tick();
        unsigned sn=(nonce^s_generation^s_session)&0xffffU;
        s_dev_audio_cap.word=MAKE_CMDW(DEV_AUDIO_CAP_ID,sn?sn:1U);
    }
    liot_rtos_exit_critical();
}
/* Called under the command callback's existing critical section. */
static void dev_audio_cap_received(tirtc_conn_t conn,uint32_t word,const void *data,uint32_t length)
{
    if (GET_CMD(word)!=DEV_AUDIO_CAP_ID || !GET_SN(word) || !data || length!=12U ||
        !dev_audio_cap_current(s_generation) || conn!=s_dev_audio_cap.connection) return;
    const uint8_t *p=data;
    if (memcmp(p,dev_audio_cap_prefix,sizeof(dev_audio_cap_prefix))) return;
    uint32_t nonce=0;
    for (unsigned i=0;i<4U;++i) nonce|=((uint32_t)p[8U+i])<<(8U*i);
    if (!nonce) return;
    if (word&RESPONSE_BIT) {
        if (word==(s_dev_audio_cap.word|RESPONSE_BIT) && nonce==s_dev_audio_cap.nonce &&
            (s_dev_audio_cap.awaiting || s_dev_audio_cap.accepted) && tick()-s_dev_audio_cap.began<DEV_AUDIO_CAP_WINDOW_MS) {
            s_dev_audio_cap.ack=true;
            if (s_dev_audio_cap.accepted) s_dev_audio_cap.enabled=true;
        }
    } else {
        s_dev_audio_cap.reply_word=word|RESPONSE_BIT;
        s_dev_audio_cap.reply_nonce=nonce;
        s_dev_audio_cap.reply_pending=true;
    }
}
static void dev_audio_cap_poll(void)
{
    uint32_t word=0,nonce=0;
    bool request=false;
    liot_rtos_enter_critical();
    const uint32_t now=tick(),gen=s_dev_audio_cap.generation;
    if (dev_audio_cap_current(gen)) {
        if (s_dev_audio_cap.reply_pending && (!s_dev_audio_cap.replies || now-s_dev_audio_cap.last_reply>=100U)) {
            word=s_dev_audio_cap.reply_word;nonce=s_dev_audio_cap.reply_nonce;s_dev_audio_cap.reply_pending=false;
            s_dev_audio_cap.last_reply=now;++s_dev_audio_cap.replies;
        } else if (!s_dev_audio_cap.enabled && now-s_dev_audio_cap.began<DEV_AUDIO_CAP_WINDOW_MS &&
                   s_dev_audio_cap.attempts<DEV_AUDIO_CAP_ATTEMPTS &&
                   (!s_dev_audio_cap.attempts || now-s_dev_audio_cap.last_request>=DEV_AUDIO_CAP_RETRY_MS)) {
            word=s_dev_audio_cap.word;nonce=s_dev_audio_cap.nonce;s_dev_audio_cap.last_request=now;++s_dev_audio_cap.attempts;
            s_dev_audio_cap.awaiting=true;request=true;
        }
    }
    liot_rtos_exit_critical();
    if (!word) return;
    uint8_t out[12];dev_audio_cap_payload(out,nonce);
    int rc=demo_tirtc_send_command(DEMO_TIRTC_OWNER_DEV_CHAT,gen,word,out,sizeof(out));
    liot_rtos_enter_critical();
    if (request && dev_audio_cap_current(gen)) {
        s_dev_audio_cap.awaiting=false;
        if (rc>0) ++s_dev_audio_cap.accepted;
        if (!s_dev_audio_cap.accepted) s_dev_audio_cap.ack=false;
        s_dev_audio_cap.enabled=s_dev_audio_cap.accepted && s_dev_audio_cap.ack;
    }
    liot_rtos_exit_critical();

}
static void dev_audio_cap_end(void)
{
    liot_rtos_enter_critical();
    memset(&s_dev_audio_cap,0,sizeof(s_dev_audio_cap));
    liot_rtos_exit_critical();
}
