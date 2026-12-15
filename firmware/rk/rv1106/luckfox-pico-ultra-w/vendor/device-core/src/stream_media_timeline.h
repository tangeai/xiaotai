#ifndef STREAM_MEDIA_TIMELINE_H
#define STREAM_MEDIA_TIMELINE_H

#include <stdint.h>

typedef struct {
    double audio_pts_ms;
    double video_pts_ms;
    int audio_was_enabled;
    int video_was_enabled;
} StreamMediaTimeline;

void stream_media_timeline_init(StreamMediaTimeline *timeline);
int stream_media_timeline_observe(StreamMediaTimeline *timeline,
                                  int has_video, int audio_subscribed,
                                  int video_subscribed, int64_t elapsed_ms,
                                  int *audio_started, int *video_started);
double stream_media_timeline_target(const StreamMediaTimeline *timeline,
                                    int has_video);
int stream_media_timeline_next_is_audio(const StreamMediaTimeline *timeline,
                                        int has_video);
void stream_media_timeline_advance_audio(StreamMediaTimeline *timeline,
                                         double duration_ms);
void stream_media_timeline_advance_video(StreamMediaTimeline *timeline,
                                         double duration_ms);

/* After a successful potentially blocking read, remove a presentation-clock
 * lag greater than 250ms. Measure the lag using enabled tracks only, then move
 * both supplied clocks by the same positive amount. Returns 1 when rebased.
 * This does not establish capture freshness; the source must reject old data. */
int stream_media_timeline_rebase_after_read(double *audio_pts_ms,
                                           double *video_pts_ms,
                                           int audio_enabled, int video_enabled,
                                           int64_t elapsed_ms);

#endif
