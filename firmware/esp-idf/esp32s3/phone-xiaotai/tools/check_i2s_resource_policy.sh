#!/usr/bin/env bash
# custom-esp32s3-phone 板卡契约:双 I2S 裸驱动(无 codec)。
# 本板麦克风(INMP441,I2S0 RX,32bit)与功放(MAX98357A,I2S1 TX,16bit)
# 是两组独立引脚的器件,不能共享一个控制器的 BCLK/WS——硬件决定双端口。
set -euo pipefail

project_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$project_dir/tools/repository.sh"
repo_dir="$(xiaotai_find_repository_root "$project_dir")"
source_file="$project_dir/components/starter_media/src/starter_media.c"
adapter_file="$repo_dir/boards/custom/esp32s3-phone/board_adapter.c"
board_config="$repo_dir/boards/custom/esp32s3-phone/board_config.h"
source_compact="$(tr -d '[:space:]' < "$source_file")"
adapter_compact="$(tr -d '[:space:]' < "$adapter_file")"
board_compact="$(tr -d '[:space:]' < "$board_config")"

if [[ "$board_compact" != *'#defineMIC_I2S_PORTI2S_NUM_0'* ||
      "$board_compact" != *'#defineSPK_I2S_PORTI2S_NUM_1'* ]]; then
    echo "FAIL: custom board must use I2S0 for mic and I2S1 for speaker" >&2
    exit 1
fi

for token in \
    'i2s_new_channel(&rx_cfg,NULL,&s_mic_chan)' \
    'i2s_new_channel(&tx_cfg,&s_spk_chan,NULL)' \
    'I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT,I2S_SLOT_MODE_STEREO)' \
    'I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,I2S_SLOT_MODE_STEREO)' \
    'ring_write(&s_ref_ring,chunk,320)' \
    'XIAOTAI_CAPTURE_MIC_PLAYBACK_REFERENCE'; do
    if [[ "$adapter_compact" != *"$token"* ]]; then
        echo "FAIL: missing dual-I2S board audio invariant: $token" >&2
        exit 1
    fi
done

# 播放参考必须走软件延迟线(AEC 契约),且参考线要有预填
if ! rg -q 'ref_ring_reprime' "$adapter_file"; then
    echo "FAIL: AEC reference delay ring must be primed at init" >&2
    exit 1
fi

for token in \
    's_audio_adapter->write_pcm(' \
    's_audio_adapter->read_pcm('; do
    if [[ "$source_compact" != *"$token"* ]]; then
        echo "FAIL: media must consume the board audio adapter: $token" >&2
        exit 1
    fi
done

if rg -q 'esp_codec_dev|i2s_tdm_config_t' "$adapter_file"; then
    echo "FAIL: this board has no codec chip; codec_dev/TDM usage is a board mismatch" >&2
    exit 1
fi

echo "PASS: dual-I2S INMP441/MAX98357A board contract; software AEC reference delay line"
