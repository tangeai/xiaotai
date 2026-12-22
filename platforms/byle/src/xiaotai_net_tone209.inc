/* Only audio_control changes the owned prompt. The SDK can deliver a delayed
 * completion on app_core, including synchronously from a stop. Never wait or
 * take audio_control in that callback. Never use the global tone_play_stop. */
static atomic_uint net209_owner;
static struct {
    unsigned serial, kind, index, attempts;
    uint32_t start, due, adc, gate, feed;
} net209;

static void net209_end(void *priv, int flag)
{
    (void)flag;
    unsigned serial = (unsigned)(uintptr_t)priv;
    atomic_compare_exchange_strong(&net209_owner, &serial, 0U);
}

int xiaotai_board_tone_active(void)
{
    return tone_get_status() != TONE_STOP;
}

int xiaotai_board_net_prompt(unsigned kind)
{
    static const unsigned char ids[] = {
        IDEX_TONE_NONE, IDEX_TONE_WIFI_SET, IDEX_TONE_NET_DCONN,
        IDEX_TONE_NET_BUSY, IDEX_TONE_NET_CONN, IDEX_TONE_WIFI_FAIL
    };
    if (!kind || kind >= sizeof(ids)) return -1;
    if (s_audio.started || s_audio.dac_open || xiaotai_board_tone_active()) return 1;
    if (++net209.serial == 0) ++net209.serial;
    net209.kind = kind;
    net209.index = ids[kind];
    net209.attempts = 0;
    net209.due = 500U;
    atomic_store(&net209_owner, net209.serial);
    int rc = tone_play_index_with_callback(ids[kind], 0, net209_end,
                                           (void *)(uintptr_t)net209.serial);
    if (rc) {
        atomic_store(&net209_owner, 0U);
        net209.kind = 0;
        return -1;
    }
    net209.start = rtos_get_time();
#ifdef XIAOTAI_203D1
    net209.adc = xiaotai_kws_counts.adc;
    net209.gate = xiaotai_kws_counts.gate;
    net209.feed = xiaotai_kws_counts.feed;
#endif
    return 0;
}

static void net209_clear(void)
{
    atomic_store(&net209_owner, 0U);
    net209.kind = 0;
}

void xiaotai_board_net_stop(void)
{
    if (atomic_load(&net209_owner) && xiaotai_board_tone_active())
        (void)tone_play_stop_by_index(net209.index);
    net209_clear();
}

void xiaotai_board_net_watch(uint32_t now)
{
    unsigned kind = net209.kind;
    if (!kind) return;
    uint32_t age = now - net209.start;
    if (!atomic_load(&net209_owner) || !xiaotai_board_tone_active()) {
        X202("tone_end", kind, (int)age);
        net209_clear();
        return;
    }
    if (age < net209.due || net209.attempts >= 2U) return;
    /* Bundled MP3 lengths in ms: setup 4968, down 1584, busy 2160,
     * connected 1512, failure 5760. Keep setup/failure speech intact. */
    static const uint16_t limit[] = {0, 6800, 3400, 4000, 3300, 7600};
    int decoding = tone_get_dec_status() != TONE_STOP;
    int blocked = 0;
#ifdef XIAOTAI_203D1
    uint32_t adc = xiaotai_kws_counts.adc - net209.adc;
    uint32_t gate = xiaotai_kws_counts.gate - net209.gate;
    blocked = adc >= 64U && gate + 1U >= adc && xiaotai_kws_counts.feed == net209.feed;
#endif
    /* Status bits: 1 list present, 2 decoder active, 4 all ADC frames gated. */
    X202("tone_probe", kind, 1 | (decoding << 1) | (blocked << 2));
    if (!net209.attempts && age < limit[kind] &&
        !(kind == NET204_UP && age >= 2500U && blocked && !decoding)) {
        net209.due = kind == NET204_UP && age < 2500U ? 2500U : limit[kind];
        return;
    }
    if (atomic_load(&net209_owner) != net209.serial) return;
    ++net209.attempts;
    net209.due = age + 400U;
    X202("tone_timeout", kind, (int)age);
    int rc = tone_play_stop_by_index(net209.index);
    int active = xiaotai_board_tone_active();
    X202("tone_stop", kind, rc ? rc : active);
    (void)rc;
    if (!active || !atomic_load(&net209_owner)) net209_clear();
}
