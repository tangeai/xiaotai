#ifndef XIAOTAI_COMPAT_MODULES_OPUS_H
#define XIAOTAI_COMPAT_MODULES_OPUS_H

/* Standard Opus API consumed by xiaotai_audio.c. The implementation is the
 * pi32v2 build in apps/bylesdk/audio_app/lib_opus_byle.a. */

#include <stdint.h>

typedef int16_t opus_int16;
typedef int32_t opus_int32;

typedef struct OpusEncoder OpusEncoder;
typedef struct OpusDecoder OpusDecoder;

#define OPUS_OK 0
#define OPUS_APPLICATION_VOIP 2048
#define OPUS_SIGNAL_VOICE 3001

#define OPUS_SET_BITRATE(value) 4002, (opus_int32)(value)
#define OPUS_SET_COMPLEXITY(value) 4010, (opus_int32)(value)
#define OPUS_SET_SIGNAL(value) 4024, (opus_int32)(value)

OpusEncoder *opus_encoder_create(opus_int32 sample_rate, int channels,
                                 int application, int *error);
OpusDecoder *opus_decoder_create(opus_int32 sample_rate, int channels,
                                 int *error);
int opus_encoder_ctl(OpusEncoder *encoder, int request, ...);
int opus_encode(OpusEncoder *encoder, const opus_int16 *pcm, int frame_size,
                unsigned char *data, opus_int32 max_data_bytes);
int opus_decode(OpusDecoder *decoder, const unsigned char *data,
                opus_int32 length, opus_int16 *pcm, int frame_size,
                int decode_fec);
int opus_packet_get_nb_samples(const unsigned char packet[], opus_int32 length,
                               opus_int32 sample_rate);
int opus_encoder_get_size(int channels);
int opus_decoder_get_size(int channels);

#endif
