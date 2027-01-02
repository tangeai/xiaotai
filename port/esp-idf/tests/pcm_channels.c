// SPDX-License-Identifier: MIT
#include "pcm_channels.h"
#undef NDEBUG
#include <assert.h>
#include "fpu_mock.h"
channel_t tx_channel, rx_channel;

int i2s_new_channel(const i2s_chan_config_t *cfg, i2s_chan_handle_t *tx, i2s_chan_handle_t *rx)
{
    EXPECT_WORKER();
    channel_t *p = tx ? &tx_channel : &rx_channel;
    assert(!p->live && (!!tx != !!rx));
    if (p->create_error) return p->create_error;
    p->live = 1;
    p->config = *cfg;
    p->info = (i2s_chan_info_t){.dir = tx ? I2S_DIR_TX : I2S_DIR_RX};
    *(tx ? tx : rx) = &p->info;
    return 0;
}

int i2s_del_channel(i2s_chan_handle_t ch)
{
    EXPECT_WORKER();
    channel_t *p = (channel_t *)ch;
    assert(p->live && !ch->is_enabled);
    ++p->deletes;
    if (!p->delete_error) p->live = 0;
    return p->delete_error;
}

int i2s_channel_init_std_mode(i2s_chan_handle_t ch, const i2s_std_config_t *cfg)
{
    EXPECT_WORKER();
    channel_t *p = (channel_t *)ch;
    p->std = *cfg;
    ch->mode = I2S_COMM_MODE_STD;
    ch->bclk_hz = cfg->clk_cfg.rate_hz * 2 * cfg->slot_cfg.slot_bit_width;
    ch->mclk_hz = cfg->clk_cfg.rate_hz * cfg->clk_cfg.mclk_multiple;
    return p->init_error;
}

#if SOC_I2S_SUPPORTS_TDM
i2s_tdm_config_t tdm;
int i2s_channel_init_tdm_mode(i2s_chan_handle_t ch, const i2s_tdm_config_t *cfg)
{
    EXPECT_WORKER();
    assert(ch == &rx_channel.info);
    tdm = *cfg;
    ch->mode = I2S_COMM_MODE_TDM;
    ch->bclk_hz = tx_channel.std.clk_cfg.rate_hz * cfg->slot_cfg.total_slot * cfg->slot_cfg.slot_bit_width;
    return rx_channel.init_error;
}
#endif

int i2s_channel_register_event_callback(i2s_chan_handle_t ch, const i2s_event_callbacks_t *events, void *ctx)
{
    EXPECT_WORKER();
    channel_t *p = (channel_t *)ch;
    p->event = ch->dir == I2S_DIR_RX ? events->on_recv_q_ovf : events->on_send_q_ovf;
    p->ctx = ctx;
    return 0;
}
