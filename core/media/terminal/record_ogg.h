/* SPDX-License-Identifier: MIT */
#ifndef XIAOTAI_REC_OGG_H
#define XIAOTAI_REC_OGG_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* 16 kbit/s CBR, 20 ms, mono. The capture worker supplies one extra
 * encoded drain frame for the encoder delay. It is trimmed by the EOS GP. */
#define REC_RATE 16000U
#define REC_FRAME 320U
#define REC_FPS 50U
#define REC_BYTES 40U
#define REC_OGG_HEADERS 93U
#define REC_SLOTS 64U
#define REC_MAX_FRAMES (REC_SLOTS * REC_CLIP)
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

/* Normalize a verified legacy page sequence. The caller owns the file
 * cursor and decides which prefix and encoder drain to retain. */
bool rec_ogg_join(uint8_t *data, size_t length, uint32_t serial, bool last, bool drain,
                  bool has_prefix, uint32_t offset, unsigned slot, uint32_t *next_page);
#endif
