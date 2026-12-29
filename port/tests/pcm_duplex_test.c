// SPDX-License-Identifier: MIT
#include "bus_host.h"
#include "xiaotai/port/pcm.h"
#include <assert.h>
#include <stddef.h>
#include <string.h>

#define AMP XIAOTAI_PCM_EXTERNAL_AMP
#define ADC XIAOTAI_PCM_EXTERNAL_ADC
#define ARG XIAOTAI_ERR_INVALID_ARG
#define SIZE XIAOTAI_ERR_INVALID_SIZE
#define STATE XIAOTAI_ERR_INVALID_STATE
#define UNSUPPORTED XIAOTAI_ERR_NOT_SUPPORTED
#define BUSY XIAOTAI_ERR_BUSY

struct xiaotai_i2c { int error, calls; };
static int transfer(xiaotai_i2c_t *bus, uint32_t address, const uint8_t *tx, uint32_t bytes,
                    uint8_t *rx, uint32_t count, uint32_t ms)
{
    assert((address == 54 || address == 64) && tx && bytes && !rx && !count && ms);
    ++bus->calls;
    return bus->error;
}

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_PCM);
    const uint32_t features = AMP | ADC | XIAOTAI_PCM_VOLUME | XIAOTAI_PCM_DUPLEX | XIAOTAI_PCM_TDM4;
    assert(cap && cap->minor >= 2 && (cap->features & features) == features);
    const xiaotai_pcm_duplex_ops_t *p = cap->ops;
    assert(cap->ops_size >= sizeof(*p));
    const xiaotai_stream_ops_t *io = &p->base.stream;
    const xiaotai_pcm_duplex_config_t tdm = {
        sizeof(tdm), 0, 0, 0, 1, 2, 3, 4, 8000, 256, 16, 4, 15, 5, 2, 6, 240, 0, AMP | ADC
    };
    xiaotai_pcm_duplex_config_t c;
    xiaotai_stream_t *tx = NULL, *rx = NULL;
    uint32_t align = 99;
#define REJECT(field, value, code) do { c = tdm; c.field = value; \
    assert(p->open_duplex(&c, &tx, &align) == code && !tx && align == 99); } while (0)
    REJECT(struct_size, 1, SIZE);
    REJECT(settle_ms, UINT32_MAX, ARG);
    REJECT(rate_hz, UINT32_MAX, SIZE);
    REJECT(rate_hz, 44100, UNSUPPORTED);
    REJECT(dma_frames, UINT32_MAX, SIZE);
    REJECT(dma_descriptors, 0, ARG);
    REJECT(sample_bits, 24, ARG);
    REJECT(ws_pin, 1, ARG);
    REJECT(mclk_pin, -1, ARG);
    REJECT(bclk_pin, -1, ARG);
    REJECT(ws_pin, -1, ARG);
    REJECT(din_pin, -1, ARG);
    REJECT(dout_pin, -1, ARG);
    REJECT(mclk_pin, 1, ARG);
    REJECT(din_pin, tdm.dout_pin, ARG);
    REJECT(rx_slots, 3, ARG);
    REJECT(rx_mask, 7, ARG);
    REJECT(mic_mask, 2, ARG);
    REJECT(reference_mask, 10, ARG);
    REJECT(endpoint, 1, XIAOTAI_ERR_NOT_FOUND);
    REJECT(external, 1, UNSUPPORTED);
#undef REJECT
    xiaotai_stream_config_t basic = {sizeof(basic), 0, XIAOTAI_PCM_PLAYBACK, XIAOTAI_FORMAT_S16LE, 0, 0, 16000, 2};
    assert(!io->open(&basic, &tx, &align));
    assert(p->open_duplex(&tdm, &rx, &align) == BUSY);
    assert(p->base.set_volume(tx, 50) == UNSUPPORTED && p->set_amp(tx, 0, 0) == STATE);
    assert(!io->close(tx, 100));
    basic.mode = XIAOTAI_PCM_CAPTURE;
    assert(!io->open(&basic, &rx, &align) && p->base.set_volume(rx, 50) == ARG);
    assert(!io->close(rx, 100));
    c = tdm;
    c.rx_slots = 2;
    c.rx_mask = 3;
    c.mic_mask = 1;
    assert(p->open_duplex(&c, &tx, &align) == ARG);
    c.external = 0;
    assert(!p->open_duplex(&c, &tx, &align) && align == 2);
    assert(io->open(&basic, &rx, &align) == BUSY);
    assert(p->base.set_volume(tx, 50) == STATE);
    assert(!p->open_capture(tx, &rx, &align));
    assert(p->base.set_volume(tx, 50) == UNSUPPORTED && p->base.set_volume(rx, 50) == ARG);
    assert(p->set_gain(tx, 0) == UNSUPPORTED && p->set_amp(tx, 0, 0) == UNSUPPORTED);
    assert(io->close(tx, 100) == BUSY && p->base.set_volume(tx, 50) == STATE);
    assert(!io->close(rx, 100) && !io->close(tx, 100));

    xiaotai_i2c_t bus = {0};
    const xiaotai_i2c_ops_t i2c = {.transfer = transfer};
    xiaotai_pcm_device_t d = {sizeof(d), AMP, 0, 54, 100000, 15, &bus, &i2c};
    assert(!p->open_duplex(&tdm, &tx, &align));
    assert(!p->bind_device(tx, &d) && p->bind_device(tx, &d) == BUSY);
    d.role = ADC;
    assert(p->bind_device(tx, &d) == ARG);
    d.address = 64;
    d.gain_db = 31;
    assert(p->bind_device(tx, &d) == ARG);
    d.gain_db = 29;
    assert(!p->bind_device(tx, &d) && !bus.calls);
    d.gain_db = 0;
    assert(p->start_device(tx, ADC) == STATE && p->open_capture(tx, &rx, &align) == STATE);
    assert(!p->start_device(tx, AMP) && !p->start_device(tx, ADC));
    assert(p->base.set_volume(tx, 50) == STATE && p->set_gain(tx, 10) == STATE);
    assert(!p->open_capture(tx, &rx, &align));
    xiaotai_pcm_status_t st = {.struct_size = sizeof(st)};
    assert(!p->status(tx, &st) && st.known == (AMP | ADC) && st.mic_gain_db == 27);
    assert(!p->set_gain(tx, 0) && !p->status(tx, &st) && st.mic_gain_db == 0);
    assert(!p->set_gain(tx, 30) && !p->status(tx, &st) && st.mic_gain_db == 30);
    assert(!p->set_gain(tx, 25) && !p->status(tx, &st) && st.mic_gain_db == 24);
    assert(p->set_gain(tx, -1) == ARG && p->set_gain(tx, 31) == ARG);
    assert(!p->set_amp(tx, 1, 1) && !p->base.set_volume(tx, 75));
    int calls = bus.calls;
    assert(!p->set_amp(tx, 1, 1) && calls == bus.calls);
    bus.error = XIAOTAI_ERR_TIMEOUT;
    assert(p->set_amp(tx, 1, 0) == bus.error && p->set_gain(tx, 3) == bus.error);
    assert(!p->status(tx, &st) && st.known == XIAOTAI_PCM_VOLUME && st.percent == 75);
    assert(!st.enabled && !st.muted && !st.mic_gain_db);
    assert(p->base.set_volume(tx, 25) == bus.error && !p->status(tx, &st) && !st.known && !st.percent);
    bus.error = 0;
    assert(!p->set_amp(tx, 1, 1) && !p->set_gain(tx, 25) && !p->base.set_volume(tx, 75));

    xiaotai_loan_t *loan = NULL;
    const uint8_t *data = NULL;
    xiaotai_buffer_t b = {.struct_size = sizeof(b)};
    assert(!io->acquire(rx, &loan, &data, &b, 1) && b.bytes && !(b.bytes % 8) && !((uintptr_t)data % align));
    assert(io->acquire(rx, &loan, &data, &b, 1) == BUSY);
    assert(io->close(rx, 100) == BUSY && !io->release(loan) && !io->close(rx, 100));
    assert(!p->open_capture(tx, &rx, &align));
    assert(!p->status(tx, &st) && st.mic_gain_db == 24 && st.enabled && st.muted);
    uint16_t samples[4] = {0};
    data = (const uint8_t *)samples;
    xiaotai_job_t *job = NULL;
#define SEND(ptr) io->submit(tx, ptr, &b, NULL, NULL, 0, &job)
    b.bytes = 4;
    b.capacity = 6;
    assert(SEND(data) == SIZE && !job);
    b.capacity = 8;
    assert(SEND(data + 1) == ARG);
    assert(!SEND(data) && SEND(data) == BUSY);
    int result = -1;
    uint32_t produced = 1;
    assert(!io->wait(job, 1, &result, &produced) && !result && !produced);
    assert(!SEND(data) && !io->close(rx, 100));
    assert(io->close(tx, 100) == BUSY && SEND(data) == STATE && !io->cancel(job, 1));
    bus.error = XIAOTAI_FAIL;
    assert(io->close(tx, 100) == XIAOTAI_FAIL && p->base.set_volume(tx, 50) == STATE);
    assert(p->open_duplex(&tdm, &rx, &align) == BUSY);
    bus.error = 0;
    assert(!io->close(tx, 100));
    assert(!p->open_duplex(&tdm, &tx, &align));
    d.role = AMP;
    d.address = 54;
    assert(!p->bind_device(tx, &d));
    bus.error = XIAOTAI_FAIL;
    assert(p->start_device(tx, AMP) == XIAOTAI_FAIL && p->status(tx, &st) == STATE);
    bus.error = 0;
    assert(!io->close(tx, 100));
    return 0;
}
