/* SPDX-License-Identifier: MIT */
#ifndef HM_REC_OGG_H
#define HM_REC_OGG_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* 16 kbit/s CBR, 20 ms, mono. The capture worker supplies one extra
 * encoded drain frame for the encoder delay. It is trimmed by the EOS GP. */
#define REC_CLIP (15U * REC_FPS)
#define REC_DRAIN_SAMPLES 104U
#define REC_OGG_MAX 32000U
/* A recording has exactly one OpusHead, one OpusTags and one end trim.
 * Internal chunks start on whole Ogg seconds, independent of pause timing. */
size_t rec_piece_size(unsigned frames, uint32_t offset, bool last);
bool rec_piece_valid(const uint8_t *data, size_t size, unsigned frames, uint32_t serial,
                     uint32_t first, bool last);
size_t rec_stream_size(uint32_t frames);
size_t rec_stream_piece(uint8_t *dst, size_t capacity, const uint8_t *packets,
                        uint32_t offset, unsigned frames, uint32_t serial, bool last);

size_t rec_packet_piece(uint8_t *dst, size_t cap, const uint8_t *packets, uint32_t offset,
                        unsigned frames, uint32_t serial, bool last);
size_t rec_ogg_size(unsigned frames, bool drain);
unsigned rec_ogg_frames(size_t size);
bool rec_ogg_valid(const uint8_t *data, size_t size, unsigned frames, uint32_t serial);
#endif
