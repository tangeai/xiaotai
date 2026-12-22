/* BR28 verification PCM: one allocation per unbound phase. This is not the
 * TiRTC STREAM path. Phase/lease changes use audio_control; pump never needs
 * that lock. An outstanding producer lease pins the ring across HTTP waits.
 * active pins it until the pump's LAST ring/DAC access, even after timeout. */
#define STREAM_RING_SAMPLES 8192U
#define STREAM_PREROLL_SAMPLES AUDIO_MAX_FRAME_SAMPLES
#define STREAM_PUMP_IDLE_MS 5U
#define STREAM_DRAIN_MS 400U
#define STREAM_TASK_STACK 6144U

static int16_t *s_stream_ring;
static atomic_uint s_stream_written, s_stream_consumed;
static atomic_bool s_stream_active, s_stream_dac_open;
static atomic_bool s_stream_abort, s_stream_producer_done;
static atomic_bool s_stream_pump_started;
static bool s_binding_phase_open;        /* audio_control */
static atomic_bool s_binding_producer_admit;
static atomic_uint s_binding_generation;
static atomic_bool s_binding_manual;
static unsigned s_binding_producer_refs; /* audio_control, at most one */
static beken_semaphore_t s_stream_wake;

int xiaotai_audio_binding_enter(void)
{
    if (!audio_control_enter(true)) return BK_ERR_BUSY;
    int rc = BK_OK;
    if (!s_binding_phase_open) {
        if (s_stream_ring || s_binding_producer_refs || atomic_load(&s_stream_active)) {
            audio_control_leave();
            return BK_ERR_BUSY;
        }
        s_binding_phase_open = true;
    }
    if (!s_stream_ring) {
        s_stream_ring = os_malloc(STREAM_RING_SAMPLES * sizeof(int16_t));
        if (!s_stream_ring) rc = BK_ERR_NO_MEM;
        BK_LOGI(TAG,"XBR event=enter g=%u bytes=%u rc=%d\n",
                atomic_load(&s_binding_generation), s_stream_ring ? 16384U : 0U, rc);
    }
    audio_control_leave();
    return rc;
}

uint32_t xiaotai_audio_binding_producer_acquire(bool manual)
{
    if (!audio_control_enter(true)) return 0U;
    uint32_t g = 0U;
    if (s_binding_phase_open && s_stream_ring && !s_binding_producer_refs &&
        !atomic_load(&s_stream_active)) {
        g = atomic_load(&s_binding_generation) + 1U;
        if (!g) g = 1U;
        atomic_store(&s_binding_manual, manual);
        atomic_store(&s_binding_generation, g);
        s_binding_producer_refs = 1U;
        atomic_store(&s_binding_producer_admit, true);
        BK_LOGI(TAG,"XBR event=acquire g=%u refs=1\n", g);
    }
    audio_control_leave();
    return g;
}

/* Called only by the producer after ALL HTTP and begin/write/end use ends.
 * A lock timeout does not silently drop the acknowledgement: caller retries. */
bool xiaotai_audio_binding_producer_release(uint32_t g)
{
    if (!audio_control_enter(true)) return false;
    if (g && g == atomic_load(&s_binding_generation) && s_binding_producer_refs) {
        atomic_store(&s_binding_producer_admit, false);
        s_binding_producer_refs = 0U;
        if (atomic_load(&s_stream_active)) atomic_store(&s_stream_abort, true);
        BK_LOGI(TAG,"XBR event=producer_done g=%u active=%u\n",
                g,(unsigned)atomic_load(&s_stream_active));
    }
    audio_control_leave();
    return true;
}

/* The binding actor serializes cancel/close with job submission. It must retry
 * on BUSY before publishing another attempt or enabling the media service. */
static int binding_stream_revoke(bool close_phase)
{
    if (!audio_control_enter(true)) return BK_ERR_BUSY;
    if (close_phase) s_binding_phase_open = false;
    atomic_store(&s_binding_producer_admit, false);
    atomic_store(&s_stream_abort, true);
    if (atomic_load(&s_stream_pump_started)) (void)rtos_set_semaphore(&s_stream_wake);
    BK_LOGI(TAG,"XBR event=%s g=%u refs=%u active=%u bytes=%u\n",
            close_phase ? "close" : "cancel", atomic_load(&s_binding_generation),
            s_binding_producer_refs,(unsigned)atomic_load(&s_stream_active),
            s_stream_ring ? 16384U : 0U);
    audio_control_leave();
    return BK_OK;
}

int xiaotai_audio_binding_cancel(void) { return binding_stream_revoke(false); }
int xiaotai_audio_binding_close(void) { return binding_stream_revoke(true); }

bool xiaotai_audio_binding_cleanup_ready(void)
{
    if (!audio_control_enter(true)) return false;
    bool ready = !s_binding_phase_open && !s_binding_producer_refs &&
        !atomic_load(&s_stream_active) && !atomic_load(&s_stream_dac_open);
    if (ready && s_stream_ring) {
        os_free(s_stream_ring);
        s_stream_ring = NULL;
        atomic_store(&s_stream_written, 0U);
        atomic_store(&s_stream_consumed, 0U);
        BK_LOGI(TAG,"XBR event=free g=%u bytes=16384 refs=0 active=0 dac=0\n",
                atomic_load(&s_binding_generation));
    }
    audio_control_leave();
    return ready;
}

static bool binding_stream_lease_valid(uint32_t g)
{
    return g && g == atomic_load(&s_binding_generation) &&
        atomic_load(&s_binding_producer_admit);
}

static size_t stream_occupancy(void)
{
    return (size_t)(atomic_load(&s_stream_written) - atomic_load(&s_stream_consumed));
}

static int stream_dac_write(const int16_t *samples, size_t count)
{
    size_t consumed = 0U;
    unsigned waited_ms = 0U;
    while (consumed < count) {
        if (atomic_load(&s_stream_abort)) return BK_FAIL;
        size_t chunk = count - consumed;
        if (chunk > AUDIO_MAX_FRAME_SAMPLES) chunk = AUDIO_MAX_FRAME_SAMPLES;
        int rc = xiaotai_board_prompt_audio_write(samples + consumed, chunk);
        if (rc < 0 || (size_t)rc > chunk * sizeof(int16_t) || (rc & 1) != 0 ||
            waited_ms >= 500U) return BK_FAIL;
        if (rc == 0) {
            rtos_delay_milliseconds(10);
            waited_ms += 10U;
            continue;
        }
        waited_ms = 0U;
        consumed += (size_t)rc / sizeof(int16_t);
    }
    return BK_OK;
}

static int stream_pump_block(size_t count)
{
    int16_t block[AUDIO_MAX_FRAME_SAMPLES];
    if (!count || count > AUDIO_MAX_FRAME_SAMPLES) return BK_ERR_PARAM;
    size_t offset = atomic_load(&s_stream_consumed) % STREAM_RING_SAMPLES;
    size_t first = STREAM_RING_SAMPLES - offset;
    if (first > count) first = count;
    memcpy(block, s_stream_ring + offset, first * sizeof(int16_t));
    if (first < count) memcpy(block + first, s_stream_ring, (count - first) * sizeof(int16_t));
    int rc = stream_dac_write(block, count);
    if (rc == BK_OK) atomic_fetch_add(&s_stream_consumed, count);
    return rc;
}

static void stream_pump_finish(void)
{
    if (atomic_load(&s_stream_dac_open)) {
        xiaotai_board_prompt_audio_stop();
        atomic_store(&s_stream_dac_open, false);
    }
    BK_LOGI(TAG,"XBR event=pump_done g=%u abort=%u\n",
            atomic_load(&s_binding_generation),(unsigned)atomic_load(&s_stream_abort));
    /* Release publication MUST follow every ring/DAC access. No stale done
     * semaphore can acknowledge a later generation: begin waits on active. */
    atomic_store(&s_stream_active, false);
}

/* One iteration, shared by native worker and host interleaving replays. */
static void stream_pump_service(void)
{
    if (!atomic_load(&s_stream_active)) return;
    if (atomic_load(&s_stream_abort)) { stream_pump_finish(); return; }
    size_t ready = stream_occupancy();
    bool done = atomic_load(&s_stream_producer_done);
    if (!atomic_load(&s_stream_dac_open)) {
        if (ready < STREAM_PREROLL_SAMPLES && !done) return;
        if (!ready) { stream_pump_finish(); return; }
        if (xiaotai_board_prompt_audio_start(atomic_load(&s_binding_manual)) != BK_OK) {
            atomic_store(&s_stream_abort, true);
            stream_pump_finish();
            return;
        }
        atomic_store(&s_stream_dac_open, true);
        BK_LOGI(TAG,"stream prompt DAC started rate=8000 channels=1\n");
    }
    size_t block = AUDIO_MAX_FRAME_SAMPLES;
    if (ready < block) { if (!done) return; block = ready; }
    if (!block) {
        /* Preserve the existing normal DAC drain; abort never frees early. */
        rtos_delay_milliseconds(STREAM_DRAIN_MS);
        stream_pump_finish();
    } else if (stream_pump_block(block) != BK_OK) {
        atomic_store(&s_stream_abort, true);
        stream_pump_finish();
    }
}

static void stream_pump_task(beken_thread_arg_t argument)
{
    (void)argument;
    for (;;) {
        if (!atomic_load(&s_stream_active)) {
            (void)rtos_get_semaphore(&s_stream_wake, BEKEN_WAIT_FOREVER);
            continue;
        }
        unsigned before = atomic_load(&s_stream_consumed);
        stream_pump_service();
        if (atomic_load(&s_stream_active) && before == atomic_load(&s_stream_consumed))
            rtos_delay_milliseconds(STREAM_PUMP_IDLE_MS);
    }
}

static bool stream_pump_start(void)
{
    if (atomic_load(&s_stream_pump_started)) return true;
    if (rtos_init_semaphore(&s_stream_wake, 0) != BK_OK) return false;
    int rc = rtos_create_thread(NULL, 4, "xiaotai_prompt_pump", stream_pump_task,
                                STREAM_TASK_STACK, NULL);
    if (rc != BK_OK) { rtos_deinit_semaphore(&s_stream_wake); return false; }
    atomic_store(&s_stream_pump_started, true);
    return true;
}

int xiaotai_audio_stream_prompt_begin(uint32_t g)
{
    if (!audio_control_enter(false)) return BK_ERR_BUSY;
    int rc = BK_OK;
    if (!binding_stream_lease_valid(g) || !s_stream_ring ||
        !s_binding_producer_refs || !s_binding_phase_open || s_running ||
        atomic_load(&s_prompt_active) || atomic_load(&s_stream_active)) rc = BK_ERR_BUSY;
    else if (!stream_pump_start()) rc = BK_ERR_NO_MEM;
    else {
        atomic_store(&s_stream_written, 0U);
        atomic_store(&s_stream_consumed, 0U);
        atomic_store(&s_stream_abort, false);
        atomic_store(&s_stream_producer_done, false);
        atomic_store(&s_stream_active, true);
        (void)rtos_set_semaphore(&s_stream_wake);
    }
    audio_control_leave();
    return rc;
}

int xiaotai_audio_stream_prompt_write(uint32_t g, const int16_t *samples, size_t count)
{
    if (!samples || !count || !binding_stream_lease_valid(g) ||
        !atomic_load(&s_stream_active)) return BK_ERR_PARAM;
    size_t written = 0U;
    uint32_t progress = rtos_get_time();
    while (written < count) {
        if (!binding_stream_lease_valid(g) || atomic_load(&s_stream_abort)) return BK_FAIL;
        size_t space = STREAM_RING_SAMPLES - stream_occupancy();
        if (!space) {
            if ((uint32_t)(rtos_get_time() - progress) >= 2000U) {
                atomic_store(&s_stream_abort, true);
                return BK_FAIL;
            }
            rtos_delay_milliseconds(10);
            continue;
        }
        size_t take = count - written;
        if (take > space) take = space;
        size_t offset = atomic_load(&s_stream_written) % STREAM_RING_SAMPLES;
        size_t first = STREAM_RING_SAMPLES - offset;
        if (first > take) first = take;
        memcpy(s_stream_ring + offset, samples + written, first * sizeof(int16_t));
        if (first < take) memcpy(s_stream_ring, samples + written + first, (take - first) * sizeof(int16_t));
        atomic_fetch_add(&s_stream_written, take);
        written += take;
        progress = rtos_get_time();
    }
    return BK_OK;
}

void xiaotai_audio_stream_prompt_end(uint32_t g)
{
    if (!g || g != atomic_load(&s_binding_generation)) return;
    atomic_store(&s_stream_producer_done, true);
    uint32_t start = rtos_get_time();
    while (atomic_load(&s_stream_active)) {
        if ((uint32_t)(rtos_get_time() - start) >= 6000U) {
            atomic_store(&s_stream_abort, true);
            BK_LOGW(TAG,"XBR event=drain_timeout g=%u active=1 retained=1\n",g);
            return; /* Only the pump may publish inactive or close its DAC. */
        }
        rtos_delay_milliseconds(STREAM_PUMP_IDLE_MS);
    }
}
