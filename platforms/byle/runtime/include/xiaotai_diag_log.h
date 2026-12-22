#ifndef XIAOTAI_DIAG_LOG_H
#define XIAOTAI_DIAG_LOG_H

#include <stdbool.h>
#include <stdint.h>

/* Snapshot ownership moves to the control task's publisher, never to media.
 * Units: rx=accepted packets, wr=20ms DAC frames; A-law q/peak/drop=bytes,
 * Opus q/peak/drop=packets. trp_rc != 0 marks unavailable transport counters. */
typedef struct {
    uint32_t at_ms, epoch, active, opus;
    int trp_rc;
    uint32_t down_rx, down_wr, down_drop, down_q, down_peak;
    uint64_t up_tx, up_bytes, nack, retx, sq_depth, sq_drop, unacked;
    uint32_t sp_cur, sp_peak;
    uint64_t sp_drop, gap_nack, repaired, jbuf_depth, jbuf_drop;
} xiaotai_netdiag_snapshot_t;

/* Single control-task producer/consumer. Busy means retain the current group;
 * do not replace it with a newer sample or advance its part number. */
bool xiaotai_diag_net_submit(const xiaotai_netdiag_snapshot_t *snapshot);
bool xiaotai_diag_net_pending(void);
/* Nonblocking event producers; false means the bounded outbox is full. The
 * caller retains its original sample and retries. No formatting on RX stack. */
/* epoch is the audio lifetime ID within this boot (not runtime generation). */
bool xiaotai_diag_memory_latch(uint32_t epoch, uint32_t at_ms,
                              uint32_t heap_free, uint32_t heap_min,
                              uint32_t physical_free);
bool xiaotai_diag_outbound_latch(uint32_t epoch, uint32_t at_ms,
                                int result, unsigned wechat, uint32_t call_tag);
typedef struct {
    uint32_t generation, pending_generation, at_ms, call_tag;
    unsigned outbound, stale, mismatch;
} xiaotai_diag_offer_t;
bool xiaotai_diag_offer_latch(const xiaotai_diag_offer_t *offer);
/* Correlation only; never emit the original call ID. Empty IDs map to zero. */
uint32_t xiaotai_diag_call_tag(const char *call_id);
/* Bounded application backlog overflow must be observable, never overwritten. */
void xiaotai_diag_event_overflow(void);
/* Control task, immediately after xiaotai_log_flush(): at most one short line.
 * Acceptance advances only after the existing logger has retained that line. */
void xiaotai_diag_log_poll(void);

#endif
