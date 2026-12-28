// SPDX-License-Identifier: MIT
/* Virtual capture supplies silence. Model the device controls as transactions
 * so host buses can exercise the same failure and ownership rules. */
#include "pcm_internal.h"
#include "xiaotai/port/os.h"
#include <string.h>

static const xiaotai_pcm_device_t *amp, *adc;
static uint32_t settle, frame_bytes;

const xiaotai_chip_cap_t *pcm_query(void)
{
    static const xiaotai_chip_cap_t cap = {
        sizeof(cap), XIAOTAI_CHIP_PCM, XIAOTAI_PCM_API_VERSION_MAJOR, XIAOTAI_PCM_API_VERSION_MINOR,
        XIAOTAI_PCM_API_VERSION_PATCH, PCM_MODES | XIAOTAI_PCM_TDM4 | PCM_ADC | PCM_AMP | XIAOTAI_PCM_VOLUME,
        PCM_LIMIT, sizeof(pcm_duplex), &pcm_duplex
    };
    return &cap;
}

int pcm_hw_basic(const xiaotai_stream_config_t *c)
{
    if (c->channels > 2 || (c->rate_hz != 8000 && c->rate_hz != 16000)) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (c->mode == XIAOTAI_PCM_CAPTURE) frame_bytes = 2 * c->channels;
    return 0;
}

int pcm_hw_validate(const xiaotai_pcm_duplex_config_t *c)
{
    return c->controller > 1 ? XIAOTAI_ERR_NOT_FOUND : 0;
}

int pcm_hw_open(const xiaotai_pcm_duplex_config_t *c)
{
    settle = c->settle_ms;
    frame_bytes = 2 * c->rx_slots;
    return 0;
}

int pcm_hw_capture(bool first)
{
    if (first && settle) xiaotai_delay_ms(settle);
    return 0;
}

int pcm_hw_control(uint32_t role, int value)
{
    const xiaotai_pcm_device_t *d = role == PCM_ADC ? adc : amp;
    const uint8_t data[] = {role == PCM_ADC ? 1 : role == PCM_AMP ? 2 : 3, (uint8_t)value};
    uint32_t ms = pcm_transfer_timeout();
    if (!ms) return XIAOTAI_ERR_TIMEOUT;
    return d->i2c->transfer(d->bus, d->address, data, sizeof(data), NULL, 0, ms);
}

int pcm_hw_start(const xiaotai_pcm_device_t *d)
{
    if (d->role == PCM_ADC) adc = d;
    else amp = d;
    return pcm_hw_control(d->role, d->role == PCM_ADC ? d->gain_db : 1);
}

int pcm_hw_close(bool rx, bool duplex, int64_t deadline_us)
{
    (void)deadline_us;
    if (rx || !duplex) return 0;
    if (amp) {
        int err = pcm_hw_control(PCM_AMP, 1);
        if (err) return err;
        amp = NULL;
    }
    if (adc) {
        int err = pcm_hw_control(PCM_ADC, 0);
        if (err) return err;
        adc = NULL;
    }
    return 0;
}

void pcm_hw_counters(xiaotai_pcm_status_t *status) { (void)status; }

int pcm_hw_read(void *dst, size_t size, size_t *done)
{
    *done = size < frame_bytes * 240 ? size : frame_bytes * 240;
    memset(dst, 0, *done);
    return 0;
}

int pcm_hw_write(const void *src, size_t size, size_t *done)
{
    (void)src;
    *done = size;
    return 0;
}
