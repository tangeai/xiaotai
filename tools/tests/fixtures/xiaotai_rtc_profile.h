#ifndef XIAOTAI_RTC_PROFILE_H
#define XIAOTAI_RTC_PROFILE_H

#include <stddef.h>
#include <stdint.h>

/* Legacy test inputs only. Never include in the standalone library or firmware. */
int br28_wx197_wait(void);
void br28_select198(unsigned timeout_ms);
void br28_service_note(unsigned kind, unsigned elapsed);
void *tgtrp_stats_begin(size_t size);
void tgtrp_stats_end(int status);
#define TIRTC_RTC_WAIT(ms) br28_wx197_wait()
#define TIRTC_RTC_OBSERVE_WAIT br28_select198
#define rtc_port_service_note br28_service_note
#define TGTRP_STATS_BEGIN tgtrp_stats_begin
#define TGTRP_STATS_END tgtrp_stats_end
#define TGTRP_CALL_RETAINED_BYTES (24u * 1024u)
#define TGTRP_CALL_HISTORY_MS 240u

/* Keep the existing firmware ABI at the port boundary. No callbacks are
 * registered or dispatched through a mutable table on the audio path. */
int br28_wx198_active(void);
void br28_admit198(unsigned, unsigned);
void br28_request198(unsigned, unsigned, unsigned);
void br28_remove198(unsigned, unsigned);
void br28_history197(unsigned, unsigned);
void br28_packet198(unsigned);
void br28_packet199(unsigned, unsigned, unsigned, unsigned, unsigned);
void br28_peer199(unsigned, unsigned, unsigned, unsigned, unsigned);
void br28_tx197_begin(unsigned, unsigned, unsigned, unsigned, unsigned);
void br28_tx197_end(int);
unsigned br28_back202(unsigned, unsigned);
int br28_copy200_allow(unsigned);
void br28_copy200_done(unsigned, int);
int br28_idle201_allow(unsigned);

/* The firmware exports the original link names. Only this adapter uses
 * them; transport sources use the role-based names below. */
#define TGTRP_AUDIO_GAP_MS 5u
#define TGTRP_AUDIO_GAP_LIMIT 3u
int br28_paced206(void);

/* Preserve the three independent counter groups in the existing firmware. */
#define tgtrp_observe_path(...) br28_peer199(0, __VA_ARGS__)
#define tgtrp_observe_loss(...) br28_peer199(1, __VA_ARGS__)
#define tgtrp_observe_traffic(...) br28_peer199(2, __VA_ARGS__)
#define tgtrp_observe_lookup(found, distance) br28_history197((found) ? 0 : 1, (distance))
#define tgtrp_observe_nack br28_request198

#define tgtrp_observe_repair xiaotai_observe_repair
static inline void xiaotai_observe_repair(int accepted, int pending)
{
    br28_history197(accepted ? 2 : pending ? 3 : 4, 0);
}

/* Evaluate queue state before reporting removal. Arguments may read the
 * frame. Each expression is consumed once, before the caller frees it. */
#define tgtrp_observe_eviction(id, queued) do { \
    br28_history197(5, (queued)); \
    br28_remove198((id), 4); \
} while (0)
#define tgtrp_observe_prune(id, age, queued, reason) do { \
    br28_history197(6, (age)); \
    if (queued) br28_history197(7, 0); \
    br28_remove198((id), (reason)); \
} while (0)
#define TGTRP_RETIRE_ACKED 5u
#define TGTRP_RETIRE_BELOW_WATERMARK 6u
#define tgtrp_observe_retire br28_remove198
#define tgtrp_observe_first_packet br28_packet198
#define tgtrp_observe_packet br28_packet199
#define tgtrp_observe_admit br28_admit198
#define tgtrp_observe_tx_begin br28_tx197_begin
#define tgtrp_observe_tx_end br28_tx197_end
#define tgtrp_observe_copy br28_copy200_done
#define TGTRP_REDUNDANCY_REASON "call_loss"
#define TGTRP_SEND_ATTRIBUTE __attribute__((noinline))

/* Product selects the extra protection and allowed history distance.
 * The protocol still owns the referenced frame and validates it at send. */
#define tgtrp_audio_policy_copy_allowed br28_copy200_allow
#define tgtrp_audio_policy_idle_allowed br28_idle201_allow
#define tgtrp_audio_policy_history_ms() (br28_wx198_active() ? TGTRP_CALL_HISTORY_MS : TGTRP_HISTORY_AGE_MS)
#define tgtrp_audio_policy_space_idle br28_wx198_active
#define tgtrp_audio_policy_space_packet br28_paced206

/* A true result asks the sender for the predecessor of its normal
 * candidate. The adapter never holds a pointer into transport history. */
#define tgtrp_audio_policy_prefer_older(current) (br28_back202((current), 0) == 2u)
#define tgtrp_audio_policy_prefer_older_idle(current) (br28_back202((current), 1) == 1u)

#define TGTRP_AUDIO_RETAINED_LIMIT() \
    (br28_wx198_active() ? TGTRP_CALL_RETAINED_BYTES : TGTRP_RETAINED_BYTES)
#define tgtrp_audio_policy_feedback_enabled(limit) \
    ((limit) == TGTRP_CALL_RETAINED_BYTES && br28_wx198_active())

/* The transport owns one zero-initialized value per session. Use only
 * scalar feedback; packet ownership and protocol checks stay in the core. */
#define XIAOTAI_NACK_WINDOW_MS 8000u
typedef struct {
    uint8_t repeat_pending, bundle_pending;
    uint32_t repeat_at, bundle_at;
} xiaotai_feedback_t;
#define TGTRP_FEEDBACK_STATE xiaotai_feedback_t

static inline void tgtrp_feedback_nack(xiaotai_feedback_t *s, uint32_t now,
                                      int legacy, int compatible, int percent)
{
    if (legacy) {
        s->repeat_pending = 1;
        s->repeat_at = now;
    } else if (compatible && percent == 100) {
        s->bundle_pending = 1;
        s->bundle_at = now;
    }
}

static inline int tgtrp_feedback_repeat(xiaotai_feedback_t *s, uint32_t now,
                                        size_t limit, int percent)
{
    if (!s->repeat_pending || percent != 100 || !tgtrp_audio_policy_feedback_enabled(limit))
        return 0;
    if (now - s->repeat_at >= XIAOTAI_NACK_WINDOW_MS) s->repeat_pending = 0;
    return s->repeat_pending;
}

static inline int tgtrp_feedback_bundle(xiaotai_feedback_t *s, uint32_t now,
                                        int compatible, int percent)
{
    if (!s->bundle_pending) return -1;
    s->bundle_pending = compatible && percent == 100 &&
        now - s->bundle_at < XIAOTAI_NACK_WINDOW_MS && br28_wx198_active();
    return percent == 100 ? s->bundle_pending : -1;
}
#endif
