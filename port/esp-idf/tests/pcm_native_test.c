// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#ifdef HOSTED_FORCED_HEADER
#error "PCM SDK forced include leaked to a consumer"
#endif
#include "pcm_channels.h"
#include "pcm_internal.h"
#include "xiaotai_mem_host.h"
#include <pthread.h>
#include <stdio.h>
#include <sched.h>
#include <stdatomic.h>
#include "bus_host.h"
#include "streams_idf.h"
#include <assert.h>
#include <string.h>
#define AMP XIAOTAI_PCM_EXTERNAL_AMP
#define ADC XIAOTAI_PCM_EXTERNAL_ADC
#define tx tx_channel
#define rx rx_channel

static int read_error, write_error, slow_disable;
static size_t offset;
static bool short_dma;
static size_t bulk_samples;
static const uint16_t samples[4] = {1, 3, 2, 4};
static unsigned delays;

/* Model a partly consumed buffer, a queued pointer, and an EOF ISR
 * preempted on the other CPU just before queue insertion. */
static bool partial, queued, pending_eof;
static uint16_t generation;
static atomic_llong now;
#ifdef CONFIG_ESP_IPC_ENABLE
#include "esp_private/esp_ipc.h"
static int ipc_error;
unsigned caller_cpu;
static unsigned lag_ms, busy_ms, posts;
static void (*late)(void *);
static void *late_arg;
static void complete_ipc(void)
{
    queued |= pending_eof;
    pending_eof = false;
    late(late_arg);
    late = NULL;
}
int esp_ipc_call_nonblocking(uint32_t cpu, void (*callback)(void *), void *arg)
{
    assert(cpu == 1 - caller_cpu && !rx.info.is_enabled && tx.info.is_enabled && !late);
    if (ipc_error) return ipc_error;
    if (busy_ms) return ESP_FAIL;
    ++posts;
    late = callback;
    late_arg = arg;
    if (!lag_ms) complete_ipc();
    return 0;
}
#endif

static atomic_int restart;
static atomic_uint tx_jobs;
static _Thread_local bool check_tx;
static _Thread_local uint16_t next_word;

int64_t xiaotai_time_us(void) { return now; }

void xiaotai_delay_ms(uint32_t ms)
{
#ifdef CONFIG_ESP_IPC_ENABLE
    if (ms == 1) {
        if (lag_ms == 150 || busy_ms == 120) {
            unsigned count = atomic_load(&tx_jobs);
            while (atomic_load(&tx_jobs) == count) sched_yield();
        }
        now += 1000;
        if (busy_ms) --busy_ms;
        if (lag_ms && !--lag_ms) complete_ipc();
        return;
    }
#endif
    assert(ms == 30 && tx.info.is_enabled && !rx.info.is_enabled);
    ++delays;
}

int i2s_channel_enable(i2s_chan_handle_t ch)
{
    channel_t *p = (channel_t *)ch;
    assert(p->live && !ch->is_enabled);
    ++p->enables;
    if (p == &rx) queued = false; /* IDF resets msg_queue on enable. */
    if (!p->enable_error) ch->is_enabled = true;
    return p->enable_error;
}

int i2s_channel_disable(i2s_chan_handle_t ch)
{
    channel_t *p = (channel_t *)ch;
    assert(p->live && ch->is_enabled);
    ++p->disables;
    if (p == &rx && generation) {
        partial = false;
#ifdef CONFIG_ESP_IPC_ENABLE
        pending_eof = true;
#endif
    }
    if (p == &rx && atomic_load(&restart) == 1) {
        atomic_store(&restart, 2);
        while (atomic_load(&restart) == 2) sched_yield();
    }
    if (slow_disable) now += 1500;
    if (!p->disable_error) ch->is_enabled = false;
    return p->disable_error;
}

int i2s_channel_get_info(i2s_chan_handle_t ch, i2s_chan_info_t *info)
{
    *info = *ch;
    return 0;
}

int i2s_channel_read(i2s_chan_handle_t ch, void *data, size_t size, size_t *done, uint32_t ms)
{
    assert(ch == &rx.info && ch->is_enabled && size >= 8 && !ms);
    if (short_dma) {
        *done = 4;
        return read_error;
    }
    if (read_error) return read_error;
    if (generation) {
        const size_t words = rx.config.dma_frame_num * (ch->mode == I2S_COMM_MODE_STD ? 2U : 4U);
        const bool wide = ch->mode == I2S_COMM_MODE_STD && rx.std.slot_cfg.bits == 32;
        *done = words * (wide ? 4 : 2);
        assert(size >= *done);
        uint16_t first = partial || queued || pending_eof ? 0xf000 : generation;
        for (size_t i = 0; i < words; ++i) {
            if (wide) ((uint32_t *)data)[i] = ((uint32_t)(first + i) << 16) | 0xffffU;
            else ((uint16_t *)data)[i] = first + i;
        }
        partial = queued = true;
        return ESP_ERR_TIMEOUT;
    }
    memcpy(data, samples, 8);
    *done = 8;
    return ESP_ERR_TIMEOUT;
}

int i2s_channel_write(i2s_chan_handle_t ch, const void *data, size_t size, size_t *done, uint32_t ms)
{
    assert(ch == &tx.info && ch->is_enabled && !ms);
    if (tx.std.slot_cfg.bits == 32) {
        const uint32_t *slots = data;
        if (short_dma) {
            *done = 4;
            return 0;
        }
        if (bulk_samples) {
            assert(size == (bulk_samples == 66 ? 256 : 8));
            for (size_t i = 0; i < size / 4; ++i)
                assert(slots[i] == (uint32_t)(0x8000 + 66 - bulk_samples--) << 16);
            *done = size;
            return 0;
        }
        assert(check_tx && size == 2 * (8 - offset));
        for (unsigned i = 0; i < 2; ++i) {
            assert(slots[i] == (uint32_t)next_word << 16);
            ++next_word;
        }
        offset += 4;
        *done = 8;
        return 0;
    }
    assert(size == 8 - offset);
    if (check_tx) {
        const uint16_t *words = data;
        assert(words[0] == next_word && words[1] == (uint16_t)(next_word + 1));
        next_word += 2;
    } else assert(data == (const uint8_t *)samples + offset);
    *done = write_error && offset ? 0 : 4;
    offset += *done;
    return write_error;
}

static const xiaotai_pcm_duplex_ops_t *p;
static const xiaotai_pcm_ops_t *io;
static xiaotai_stream_t *out, *in;
static uint32_t align;
static xiaotai_pcm_duplex_config_t c = {
    sizeof(c), 0, 1, 0, 1, 2, 3, 4, 16000, 256, 16, 2, 3, 1, 2, 6, 240, 0, 0
};

static void *writer(void *unused)
{
    (void)unused;
    while (atomic_load(&restart) < 2) sched_yield();
    /* Closing RX cannot shorten the TX control transfer budget. */
    assert(pcm_transfer_timeout() == 100);
    const xiaotai_buffer_t b = {.struct_size = sizeof(b), .bytes = 8, .capacity = 8};
    check_tx = true;
    uint16_t seq = next_word = 0xfffe;
    for (;;) {
        uint16_t marker[4];
        for (int i = 0; i < 4; ++i) marker[i] = seq++;
        xiaotai_job_t *job = NULL;
        offset = 0;
        int err = io->submit(out, (const uint8_t *)marker, &b, NULL, NULL, 0, &job);
        if (err == XIAOTAI_ERR_INVALID_STATE) break;
        assert(!err);
        int result;
        uint32_t produced;
        assert(!io->wait(job, 1, &result, &produced) && !result && !produced);
        atomic_fetch_add(&tx_jobs, 1);
        atomic_store(&restart, 3);
    }
    return NULL;
}

static void first_dma(void)
{
    xiaotai_buffer_t b = {.struct_size = sizeof(b)};
    xiaotai_loan_t *loan = NULL;
    const uint8_t *data = NULL;
    generation += 32;
    assert(!io->acquire(in, &loan, &data, &b, 1));
    assert(b.bytes == 2U * c.rx_slots * c.dma_frames);
    for (size_t i = 0; i < b.bytes / 2; ++i) assert(((const uint16_t *)data)[i] == generation + i);
    assert(!io->release(loan));
}

static void restart_during_playback(void)
{
    assert(!p->open_duplex(&c, &out, &align) && !p->open_capture(out, &in, &align));
    write_error = 0;
    unsigned clocks = tx.enables;
    first_dma();
    atomic_store(&restart, 1);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, writer, NULL));
    for (int n = 0; n < 64; ++n) {
#ifdef CONFIG_ESP_IPC_ENABLE
        caller_cpu = n % 2;
#endif
        assert(!io->close(in, 1));
        assert(!p->open_capture(out, &in, &align));
        first_dma();
        assert(tx.enables == clocks && tx.info.is_enabled);
    }
#ifdef CONFIG_ESP_IPC_ENABLE
    /* Expiry must not release the handle or let an old callback acknowledge
     * a later restart. Retry on the opposite CPU while TX is still active. */
    const unsigned before = posts;
    int64_t start = now;
    lag_ms = 150;
    assert(io->close(in, 100) == XIAOTAI_ERR_TIMEOUT);
    fprintf(stderr, "slots=%u IPC elapsed_us=%lld\n", c.rx_slots, (long long)(now - start));
    assert(now - start == 100000 && late && !rx.info.is_enabled);
    assert(p->open_capture(out, &in, &align) == XIAOTAI_ERR_BUSY);
    caller_cpu ^= 1;
    assert(!io->close(in, 100) && !late && posts == before + 1 && now - start == 150000);
    assert(!p->open_capture(out, &in, &align));
    first_dma();
    start = now;
    busy_ms = 120;
    assert(io->close(in, 100) == XIAOTAI_ERR_TIMEOUT && now - start == 100000);
    assert(!late && posts == before + 1);
    assert(!io->close(in, 100) && posts == before + 2 && now - start == 120000);
    assert(!p->open_capture(out, &in, &align));
    first_dma();
    assert(tx.info.is_enabled && tx.enables == clocks);
#endif
    assert(!io->close(in, 1));
    rx.enable_error = ESP_ERR_NO_MEM;
    assert(p->open_capture(out, &in, &align) == XIAOTAI_ERR_NO_MEM);
    assert(!pthread_join(thread, NULL));
    assert(tx.info.is_enabled && !rx.info.is_enabled);
    rx.enable_error = 0;
    assert(p->open_capture(out, &in, &align) == XIAOTAI_ERR_INVALID_STATE);
    assert(!io->close(out, 1));
    assert(!p->open_duplex(&c, &out, &align) && !p->open_capture(out, &in, &align));
    first_dma();
#ifdef CONFIG_ESP_IPC_ENABLE
    ipc_error = ESP_ERR_INVALID_STATE;
    assert(io->close(in, 1) == XIAOTAI_ERR_INVALID_STATE && !rx.info.is_enabled);
    ipc_error = 0;
#endif
    assert(!io->close(in, 1) && !io->close(out, 1));
    generation = 0;
}

static void invalid_before_allocation(void)
{
    xiaotai_pcm_duplex_config_t bad = c;
    xiaotai_mem_host_fail_nth(1);
    bad.controller = 2;
    assert(p->open_duplex(&bad, &out, &align) == XIAOTAI_ERR_NOT_FOUND);
    bad = c;
    bad.dma_descriptors = 1;
    assert(p->open_duplex(&bad, &out, &align) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_mem_host_fail_pending());
    assert(p->open_duplex(&c, &out, &align) == XIAOTAI_ERR_NO_MEM);
}

static void channels(void)
{
    rx.create_error = ESP_ERR_NO_MEM;
    tx.delete_error = ESP_ERR_TIMEOUT;
    assert(p->open_duplex(&c, &out, &align) == XIAOTAI_ERR_NO_MEM && !out && tx.live);
    assert(p->open_duplex(&c, &out, &align) == XIAOTAI_ERR_BUSY && !out);
    rx.create_error = tx.delete_error = 0;
    rx.init_error = 937;
    assert(p->open_duplex(&c, &out, &align) == XIAOTAI_FAIL && !tx.live && !rx.live);
    rx.init_error = 0;
    assert(!p->open_duplex(&c, &out, &align));
    assert(tx.config.id == 1 && tx.config.role == I2S_ROLE_MASTER && tx.config.auto_clear);
    assert(rx.config.role == I2S_ROLE_SLAVE && rx.config.dma_desc_num == 6 && rx.config.dma_frame_num == 240);
    assert(tx.std.slot_cfg.bits == 16 && tx.std.slot_cfg.slots == 2 && tx.std.slot_cfg.ws_width == 16);
    assert(rx.std.slot_cfg.slot_bit_width == 16 && rx.std.gpio_cfg.mclk == -1 && rx.std.gpio_cfg.din == 3);
    assert(tx.std.gpio_cfg.dout == 4 && tx.std.gpio_cfg.din == -1 && !rx.info.is_enabled);
    rx.info.bclk_hz++;
    assert(p->open_capture(out, &in, &align) == XIAOTAI_ERR_INVALID_RESPONSE && !in);
    assert(!io->close(out, 1));
    assert(!p->open_duplex(&c, &out, &align));
    rx.enable_error = ESP_ERR_NO_MEM;
    assert(p->open_capture(out, &in, &align) == XIAOTAI_ERR_NO_MEM && !in);
    rx.enable_error = 0;
    assert(!io->close(out, 1));
    for (int i = 0; i < 2; ++i) {
        assert(!p->open_duplex(&c, &out, &align) && !p->open_capture(out, &in, &align));
        xiaotai_buffer_t b = {.struct_size = sizeof(b)};
        xiaotai_loan_t *loan = NULL;
        const uint8_t *data = NULL;
        assert(!io->acquire(in, &loan, &data, &b, 1) && b.bytes == 8 && !memcmp(data, samples, 8));
        assert(!io->release(loan));
        xiaotai_job_t *job = NULL;
        offset = 0;
        write_error = ESP_ERR_TIMEOUT;
        int result = 99;
        uint32_t produced = 99;
        assert(!io->submit(out, (const uint8_t *)samples, &b, NULL, NULL, 0, &job));
        assert(io->wait(job, 0, &result, &produced) == XIAOTAI_ERR_TIMEOUT && offset == 4 && result == 99);
        write_error = i ? 999 : 0;
        assert(!io->wait(job, 1, &result, &produced) && result == (i ? XIAOTAI_FAIL : 0) && !produced);
        if (!i) {
            read_error = 999;
            assert(io->acquire(in, &loan, &data, &b, 1) == XIAOTAI_FAIL);
            read_error = 0;
        }
        assert(io->acquire(in, &loan, &data, &b, 1) == XIAOTAI_ERR_INVALID_STATE);
        assert(io->submit(out, (const uint8_t *)samples, &b, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_STATE);
        rx.disable_error = ESP_ERR_TIMEOUT;
        assert(io->close(in, 1) == XIAOTAI_ERR_TIMEOUT);
        rx.disable_error = 0;
        slow_disable = 1;
        assert(io->close(in, 1) == XIAOTAI_ERR_TIMEOUT && !rx.info.is_enabled);
        slow_disable = 0;
        assert(!io->close(in, 1));
        rx.delete_error = ESP_ERR_NO_MEM;
        assert(io->close(out, 1) == XIAOTAI_ERR_NO_MEM && tx.info.is_enabled);
        rx.delete_error = 0;
        tx.disable_error = ESP_ERR_TIMEOUT;
        assert(io->close(out, 1) == XIAOTAI_ERR_TIMEOUT && !rx.live);
        tx.disable_error = 0;
        tx.delete_error = ESP_ERR_TIMEOUT;
        assert(io->close(out, 1) == XIAOTAI_ERR_TIMEOUT && !tx.info.is_enabled);
        tx.delete_error = 0;
        assert(!io->close(out, 1) && !tx.live);
    }
}

#ifdef CONFIG_CODEC_ES7210_SUPPORT
#include "es7210_adc.h"
#include "esp_codec_dev_defaults.h"
static unsigned deletes, stops, mutes, gains;
static const audio_codec_if_t *stop_fault, *last_deleted;
static int fail_stop, fail_delete, fail_mute, fail_gain, fail_reg, fail_fs, fail_enable;
static bool muted, corrupt;
static float db;
static uint8_t reg06[2];
static int transfer(xiaotai_i2c_t *bus, uint32_t address, const uint8_t *data, uint32_t n,
                    uint8_t *dst, uint32_t count, uint32_t ms)
{
    assert(bus && address == 54 && data && ms && tx.info.is_enabled);
    if (*data == fail_reg) return XIAOTAI_ERR_TIMEOUT;
    if (*data == 4) assert(n == 3 && (data[2] & 3) == 3);
    else if (*data == 5) assert(n == 3 && (data[2] & 0x10));
    else {
        assert(*data == 6 && muted && gains >= 2);
        if (count) {
            assert(n == 1 && count == 2);
            memcpy(dst, reg06, 2);
            if (corrupt && (reg06[1] & 0x20)) dst[1] ^= 1;
        } else {
            assert(n == 3 && data[1] == 0x3c && data[2] == 0x23);
            memcpy(reg06, data + 1, 2);
        }
    }
    return 0;
}
static int mute(const audio_codec_if_t *h, bool value)
{
    assert(h);
    ++mutes;
    if (!fail_mute) muted = value;
    return fail_mute;
}
static int enable(const audio_codec_if_t *h, bool value)
{
    assert(h && tx.info.is_enabled && !rx.info.is_enabled);
    if (value) return fail_enable;
    ++stops;
    return !stop_fault || h == stop_fault ? fail_stop : 0;
}
static int set_fs(const audio_codec_if_t *h, esp_codec_dev_sample_info_t *fs)
{
    assert(h && fs->bits_per_sample == 16 && fs->sample_rate == 8000 && fs->mclk_multiple == 256);
    if (fs->channel == 2) {
        assert(muted);
        reg06[0] = 0x3c;
        reg06[1] = 3;
    } else assert(fs->channel == 4);
    return fail_fs;
}
static int gain(const audio_codec_if_t *h, int mask, float value)
{
    assert(h);
    if (mask == ES7210_SEL_MIC3) assert(value == 0);
    else assert(mask == (ES7210_SEL_MIC1 | ES7210_SEL_MIC2) && (value == 27 || value == 24));
    ++gains;
    return fail_gain;
}
static int volume(const audio_codec_if_t *h, float value) { assert(h); db = value; return 0; }
static const audio_codec_if_t dac = {mute, enable, set_fs, gain, volume};
static const audio_codec_if_t mic = {mute, enable, set_fs, gain, volume};

const audio_codec_if_t *es7210_codec_new(es7210_codec_cfg_t *cfg)
{
    assert(cfg->mic_selected == 15 && cfg->mclk_src == ES7210_MCLK_FROM_PAD && cfg->mclk_div == 256);
    return &mic;
}
const audio_codec_if_t *aw88298_codec_new(aw88298_codec_cfg_t *cfg)
{
    const audio_codec_ctrl_if_t *ctrl = cfg->ctrl_if;
    audio_codec_ctrl_info_t info;
    assert(ctrl->is_open(ctrl) && !ctrl->get_info(ctrl, &info) && info.i2c.addr == 108);
    assert(cfg->hw_gain.pa_gain == 15 && cfg->reset_pin == -1);
    assert(cfg->hw_gain.pa_voltage > 0 && cfg->hw_gain.pa_voltage == cfg->hw_gain.codec_dac_voltage);
    uint8_t data[2] = {0};
    if (ctrl->write_reg(ctrl, 4, 1, data, 2) || ctrl->write_reg(ctrl, 5, 1, data, 2)) return NULL;
    return &dac;
}
int audio_codec_delete_codec_if(const audio_codec_if_t *h)
{
    assert(h == &mic || h == &dac);
    last_deleted = h;
    ++deletes;
    return fail_delete;
}

static int start(void)
{
    static const xiaotai_i2c_ops_t ops = {.transfer = transfer};
    xiaotai_pcm_device_t d = {sizeof(d), AMP, 0, 54, 100000, 15, (xiaotai_i2c_t *)&ops, &ops};
    assert(!p->open_duplex(&c, &out, &align));
    assert(tx.std.slot_cfg.ws_width == 32 && tx.std.slot_cfg.slot_bit_width == 32);
    assert(tdm.slot_cfg.total_slot == 4 && tdm.slot_cfg.ws_width == 32 && tdm.slot_cfg.slot_bit_width == 16);
    assert(tdm.slot_cfg.left_align && tdm.slot_cfg.slot_mask == 15 && tdm.gpio_cfg.din == 3);
    if (c.external & AMP) {
        assert(!p->bind_device(out, &d));
        int err = p->start_device(out, AMP);
        if (err) return err;
    }
    d.role = ADC;
    d.address = 64;
    d.gain_db = 29;
    assert(!p->bind_device(out, &d));
    int err = p->start_device(out, ADC);
    return err ? err : p->open_capture(out, &in, &align);
}
static void devices(void)
{
    c.external = ADC;
#ifdef CONFIG_CODEC_AW88298_SUPPORT
    c.external |= AMP;
    fail_reg = 5;
    assert(start() == XIAOTAI_ERR_TIMEOUT && !io->close(out, 1));
    fail_reg = 0;
    corrupt = true;
    assert(start() == XIAOTAI_ERR_INVALID_RESPONSE && !io->close(out, 1));
    corrupt = false;
#endif
    fail_fs = ESP_CODEC_DEV_WRITE_FAIL;
    assert(start() == XIAOTAI_FAIL && !io->close(out, 1));
    fail_fs = 0;
    fail_enable = ESP_CODEC_DEV_WRITE_FAIL;
    assert(start() == XIAOTAI_FAIL && !io->close(out, 1));
    fail_enable = 0;
    fail_gain = ESP_CODEC_DEV_WRITE_FAIL;
    assert(start() == XIAOTAI_FAIL && !io->close(out, 1));
    fail_gain = 0;
    assert(!start() && delays == 1);
    xiaotai_pcm_status_t st = {.struct_size = sizeof(st)};
    assert(!p->status(out, &st) && st.mic_gain_db == 27);
    assert(!p->set_gain(out, 25) && !p->status(out, &st) && st.mic_gain_db == 24);
#ifdef CONFIG_CODEC_AW88298_SUPPORT
    assert(!p->base.set_volume(out, 0) && db == -96);
    assert(!p->base.set_volume(out, 71) && db == -14.5f);
    assert(!p->set_amp(out, 1, 0) && !muted);
    unsigned before = mutes;
    assert(!p->set_amp(out, 1, 0) && mutes == before);
    fail_mute = ESP_CODEC_DEV_WRITE_FAIL;
    assert(p->set_amp(out, 1, 1) == XIAOTAI_FAIL && !p->status(out, &st) && !(st.known & AMP));
#endif
    assert(!tx.event(&tx.info, NULL, tx.ctx));
    *(uint32_t *)rx.ctx = UINT32_MAX;
    assert(!rx.event(&rx.info, NULL, rx.ctx) && !p->status(out, &st) && !st.rx_overruns);
    assert(!rx.event(&rx.info, NULL, rx.ctx));
    unsigned clocks = tx.enables;
    assert(!io->close(in, 1) && !p->open_capture(out, &in, &align));
    assert(!p->status(out, &st) && st.rx_overruns == 1 && st.tx_underruns == 1);
    assert(delays == 1 && tx.enables == clocks);
    assert(!io->close(in, 1));
    unsigned base = deletes;
#ifdef CONFIG_CODEC_AW88298_SUPPORT
    unsigned stopped = stops;
    fail_delete = ESP_CODEC_DEV_NO_MEM; /* The earlier mute error wins. */
    assert(io->close(out, 1) == XIAOTAI_FAIL && tx.info.is_enabled);
    assert(stops == stopped + 1 && deletes == base + 1 && last_deleted == &mic);
    fail_mute = fail_delete = 0;
#endif
    fail_stop = ESP_CODEC_DEV_WRITE_FAIL;
    assert(io->close(out, 1) == XIAOTAI_FAIL && tx.info.is_enabled);
    fail_stop = 0;
    fail_delete = ESP_CODEC_DEV_WRITE_FAIL;
    unsigned total = base + ((c.external & AMP) ? 2U : 1U);
    assert(io->close(out, 1) == XIAOTAI_FAIL && tx.info.is_enabled && deletes == total);
    fail_delete = 0;
    assert(!io->close(out, 1) && deletes == total && !rx.live && !tx.live);
}
#ifdef CONFIG_CODEC_AW88298_SUPPORT
static void partial_teardown(void)
{
    unsigned base = deletes;
    assert(!start() && !io->close(in, 1));
    stop_fault = &mic;
    fail_stop = ESP_CODEC_DEV_WRITE_FAIL;
    assert(io->close(out, 1) == XIAOTAI_FAIL && tx.info.is_enabled);
    assert(deletes == base + 1 && last_deleted == &dac);
    fail_stop = 0;
    stop_fault = NULL;
    assert(!io->close(out, 1) && deletes == base + 2 && last_deleted == &mic);

    fail_mute = ESP_CODEC_DEV_WRITE_FAIL;
    assert(start() == XIAOTAI_FAIL);
    unsigned before = mutes, stopped = stops;
    assert(!io->close(out, 1) && !rx.live && !tx.live);
    assert(mutes == before && stops == stopped && deletes == base + 3 && last_deleted == &dac);
}
#endif
#endif

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_PCM);
    const uint32_t required = XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK | XIAOTAI_PCM_DUPLEX;
    assert(cap && cap->minor == 3 && cap->limit >= 4 && (cap->features & required) == required);
    p = cap->ops;
    assert(p && cap->ops_size >= sizeof(*p) && p->open_duplex && p->open_capture && p->status);
    io = &p->base.stream;
    channels();
    restart_during_playback();
    invalid_before_allocation();
    assert(cap->features & XIAOTAI_PCM_STEREO_64FS);
    c.endpoint = XIAOTAI_PCM_ENDPOINT_STEREO_64FS;
    xiaotai_stream_config_t basic = {.struct_size = sizeof(basic), .endpoint = c.endpoint,
        .mode = XIAOTAI_PCM_PLAYBACK, .format = XIAOTAI_FORMAT_S16LE, .rate_hz = 16000, .channels = 2};
    xiaotai_stream_t *other = NULL;
    assert(io->open(&basic, &other, &align) == XIAOTAI_ERR_NOT_FOUND);
    basic.endpoint = 0;
    xiaotai_pcm_duplex_config_t bad = c;
    bad.rate_hz = UINT32_MAX / 64 + 1;
    bad.mclk_multiple = 1;
    assert(p->open_duplex(&bad, &other, &align) == XIAOTAI_ERR_INVALID_SIZE);
#define INVALID(field, value) do { bad = c; bad.field = value; \
    assert(p->open_duplex(&bad, &other, &align) == XIAOTAI_ERR_INVALID_ARG); } while (0)
    INVALID(rx_slots, 4);
    INVALID(rx_mask, 1);
    INVALID(external, AMP);
    INVALID(mic_mask, 0);
    INVALID(mic_mask, 4);
    INVALID(reference_mask, 1);
    INVALID(reference_mask, 3);
    INVALID(reference_mask, 4);
#undef INVALID
    assert(!p->open_duplex(&c, &out, &align));
    assert(io->open(&basic, &other, &align) == XIAOTAI_ERR_BUSY);
    bad = c;
    bad.endpoint = 0;
    assert(p->open_duplex(&bad, &other, &align) == XIAOTAI_ERR_BUSY);
    assert(!io->close(out, 1));
    assert(!p->open_duplex(&bad, &out, &align));
    assert(p->open_duplex(&c, &other, &align) == XIAOTAI_ERR_BUSY);
    assert(!io->close(out, 1));
    c.reference_mask = 0;
    assert(!p->open_duplex(&c, &out, &align));
    assert(tx.std.slot_cfg.bits == 32 && rx.std.slot_cfg.bits == 32);
    assert(tx.std.slot_cfg.ws_width == 32 && rx.std.slot_cfg.ws_width == 32);
    assert(tx.info.bclk_hz == 1024000 && rx.info.bclk_hz == 1024000);
    assert(!p->open_capture(out, &in, &align));
    uint16_t words[66];
    for (unsigned i = 0; i < 66; ++i) words[i] = 0x8000 + i;
    size_t done = 0;
    bulk_samples = 66;
    assert(!pcm_hw_write(words, sizeof(words), &done) && done == sizeof(words) && !bulk_samples);
    short_dma = true;
    assert(pcm_hw_write(words, 4, &done) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(pcm_hw_read(words, 8, &done) == XIAOTAI_ERR_INVALID_RESPONSE);
    read_error = ESP_ERR_NO_MEM;
    assert(pcm_hw_read(words, 8, &done) == XIAOTAI_ERR_NO_MEM);
    read_error = 0;
    short_dma = false;
    assert(!io->close(in, 1));
    rx.info.bclk_hz = 512000;
    assert(p->open_capture(out, &in, &align) == XIAOTAI_ERR_INVALID_RESPONSE && !rx.info.is_enabled);
    assert(!io->close(out, 1));
    assert(!p->open_duplex(&c, &out, &align));
    rx.info.bclk_hz = 512000;
    assert(p->open_capture(out, &in, &align) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(!io->close(out, 1));
    restart_during_playback();
    c.endpoint = 0;
    c.reference_mask = 2;
    c.rx_slots = 4;
    c.rx_mask = 15;
    c.mic_mask = 5;
#if SOC_I2S_SUPPORTS_TDM
    restart_during_playback();
#endif
    c.rate_hz = 8000;
    c.settle_ms = 30;
#ifndef CONFIG_CODEC_AW88298_SUPPORT
    assert(!(cap->features & (AMP | XIAOTAI_PCM_VOLUME)));
#endif
#ifdef CONFIG_CODEC_ES7210_SUPPORT
    devices();
#ifdef CONFIG_CODEC_AW88298_SUPPORT
    partial_teardown();
#endif
#else
    assert(!(cap->features & (ADC | XIAOTAI_PCM_TDM4)));
    assert(p->open_duplex(&c, &out, &align) == XIAOTAI_ERR_NOT_SUPPORTED);
#endif
    return 0;
}
