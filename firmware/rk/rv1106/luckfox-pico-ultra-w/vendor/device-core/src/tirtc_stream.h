/** \file tirtc_stream.h
 * \brief TiRTC streaming module — passive server mode (on_conn_accepted).
 *
 * Sends encoded audio and optional video from the product media source.
 */

#ifndef TIRTC_STREAM_H
#define TIRTC_STREAM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Register stream handlers with the process-wide TiRTC runtime. */
int stream_service_register(void);

/** Configure and activate stream service resources. Returns -EBUSY if active;
 * stop completes old connection owners before a new service epoch starts. */
int stream_service_start(const char *video_path, const char *audio_path,
                         const char *audio_format, const char *video_format);

/** Stop/join the producer and retire every peer exactly once after its in-flight
 * sends/subscriptions finish. Call from the control thread, never an SDK callback. */
void stream_service_stop(void);

/** True while the stream service owns the current session. */
int stream_is_active(void);

/* Process-lifetime, saturating counters; start/stop never reset them. Compare
 * deltas only within a stable media_generation and connection/subscription set.
 * Source packets count successful source reads, even without a subscriber for
 * that media. Send counters count each peer separately. "accepted" is a
 * nonnegative result of an actually attempted SDK send, NOT acknowledgement of
 * remote receipt or decoding. Privacy-suppressed packets count only as skipped;
 * accepted/busy/failed counts exclude them, regardless of the wrapper result.
 * Counts refer to upstream media; pending connections and downlink subscriptions
 * are excluded. No connection handles or credentials are exposed. */
typedef struct {
    int service_active;
    uint64_t media_generation;
    unsigned connection_count;
    unsigned audio_subscriber_count;
    unsigned video_subscriber_count;
    uint64_t source_audio_packets;
    uint64_t source_video_packets;
    uint64_t accepted_audio_sends;
    uint64_t accepted_video_sends;
    uint64_t busy_audio_sends;
    uint64_t busy_video_sends;
    uint64_t failed_audio_sends;
    uint64_t failed_video_sends;
    uint64_t skipped_audio_sends;
    uint64_t skipped_video_sends;
    uint64_t last_source_video_monotonic_ms;
} StreamServiceStats;

/* Safe before service initialization. Takes only the short connection-state
 * mutex; does not access SDK handles or call media/SDK functions. NULL is a no-op. */
void stream_service_get_stats(StreamServiceStats *out);
/* Returns false if a viewer is active or starting. Release a successful
 * reservation after the foreground arbiter's begin has returned. */
int stream_service_reserve_idle(void);
void stream_service_release_idle(void);

/* Control thread: finish retained peer cleanup when the deferred queue was full,
 * then consume one runtime media failure for this generation. Peer cleanup may
 * wait for that peer's in-flight send and disconnect it; it never stops/joins the
 * producer or releases coordinator resources. Not a nonblocking diagnostic API. */
int stream_service_take_media_failure(uint64_t *generation);

#ifdef __cplusplus
}
#endif

#endif /* TIRTC_STREAM_H */
