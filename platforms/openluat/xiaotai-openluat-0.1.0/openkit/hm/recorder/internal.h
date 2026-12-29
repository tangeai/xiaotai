/* SPDX-License-Identifier: MIT */
#ifndef HM_REC_INTERNAL_H
#define HM_REC_INTERNAL_H
#include "recorder.h"
#include "device_binding.h"
#include <stddef.h>

/* The device owns pending takes. Only audio leaves the local journal. */
#define REC_RATE 16000U
#define REC_FRAME 320U
#define REC_FPS 50U
#define REC_BYTES 40U
#define REC_MINUTE (60U * REC_FPS)
#include "ogg.h"
#define REC_SLOTS 64U
#define REC_MAX_FRAMES (REC_SLOTS * REC_CLIP)
#define REC_BATCH 100U /* legacy two-second storage records */
#define REC_OWNER 16U
/* Keep the on-disk record limit readable by earlier HM builds. */
#define REC_COMMIT_FRAMES 25U
#define REC_FLUSH_FRAMES 37U  /* staging capacity; commit at most 25 live frames */
#define REC_QUEUE_DEPTH 8U    /* transient Flash stalls only */
#define CLIPS_PER_MINUTE (REC_MINUTE / REC_CLIP)
#define REC_SPACE (44U * 1024U)
#define REC_RESERVE (384U * 1024U)
typedef struct {
    uint32_t id[2], seq, frames;
    unsigned slot;
    bool legacy; /* first-generation 60 s packet journal */
    bool cache;  /* private packet storage, never an independent upload */
    bool journal;
    bool damaged_crc; /* complete packets recovered with a failed batch CRC */
    uint32_t bytes; /* length of committed log prefix */
} rec_file_t;
typedef struct {
    rec_file_t file[REC_SLOTS];
    unsigned count;
    uint32_t frames;
    uint8_t owner[REC_OWNER];
    bool rolled, recovered, damaged, rebound, adding, retrying;
    uint64_t fragments; /* journal files interrupted before their first commit */
    bool staged_tail, damaged_copy;
    rec_file_t pending;
    uint32_t original_bytes; /* damaged Ogg, explicit salvage upload only */
} rec_store_t;

#define REC_SCHEME_BYTES 65U
typedef struct {
    uint32_t id[2], seq, start, count;
    uint32_t revision_hi, revision_lo;
    uint32_t ack; /* matching server receipt was validated */
    /* V2 binds a lookup after a lost response to the original meeting. */
    uint32_t version_hi, version_lo;
    char scheme[REC_SCHEME_BYTES];
    uint8_t reserved[3];
} rec_cursor_t;

typedef struct {
    uint16_t start, frames;
    uint8_t data[(REC_FLUSH_FRAMES+1U)*REC_BYTES];
} rec_batch_t;

bool rec_begin_store(rec_store_t *s);
bool rec_write_batch(rec_store_t *s, const rec_batch_t *batch);
bool rec_finish_store(rec_store_t *s, void (*progress)(unsigned,unsigned));
bool rec_purge_files(void);
bool rec_files_exist(void);
/* One logical file. A paused take may still be backed by private blocks. */
typedef struct {
    const rec_store_t *store;
    int fd;
    unsigned slot, start;
    uint32_t offset, legacy_page;
    uint8_t *raw, *page;
} rec_reader_t;
/* Older files each contain their own OpusHead and OpusTags. */
#define REC_OGG_HEADERS 93U
bool rec_join_legacy(rec_reader_t *r, size_t length, uint32_t serial, bool last);
size_t rec_recording_bytes(const rec_store_t *s);
bool rec_reader_open(rec_reader_t *r, const rec_store_t *s);
bool rec_reader_next(void *arg, const uint8_t **bytes, size_t *size);
bool rec_reader_close(rec_reader_t *r);

/* Single filesystem owner, including the upload checkpoint. */
bool rec_scan(rec_store_t *s, const uint8_t owner[REC_OWNER]);
bool rec_drop_first(rec_store_t *s);
bool rec_load(const rec_file_t *file, uint8_t *packets);
bool rec_checkpoint(const rec_cursor_t *cursor);
bool rec_resume(rec_cursor_t *cursor, bool *exists);
bool rec_read_cursor(rec_cursor_t *cursor, bool *exists, bool *corrupt);
bool rec_reset_checkpoint(void);

typedef enum {
    REC_OK, REC_DISABLED, REC_OFFLINE, REC_IO, REC_INVALID, REC_QUOTA,
    REC_TRANSPORT, REC_REJECTED, REC_NO_MEMORY, REC_CHANGED, REC_INTERRUPTED,
    REC_FORMAT, REC_LIMIT, REC_PARAMETER, REC_OLD_PARTIAL,
    REC_CONFLICT, REC_DAMAGED_FILE, REC_UNAVAILABLE
} rec_result_t;
rec_result_t rec_upload(rec_store_t *s);
bool rec_cancelled(void);
void rec_progress(unsigned percent);
#endif
