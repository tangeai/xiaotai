#define LOG_MODULE "media-rx"
#include "common.h"
#include "media_rx_log.h"

void media_rx_log_reset(MediaRxLog *log) {
    if (!log) return;
    pthread_mutex_lock(&log->lock);
    log->sink_errors = 0;
    log->last_sink_error_ms = 0;
    pthread_mutex_unlock(&log->lock);
}

int media_rx_log_note_sink_error(MediaRxLog *log, const char *session,
                                 const TIRTCFRAMEINFO *frame, int video,
                                 int result, MediaRxNotice *notice) {
    if (!log || !frame || !notice || result >= 0) return 0;
    int64_t current = now_ms();
    pthread_mutex_lock(&log->lock);
    uint64_t count = ++log->sink_errors;
    int emit = count == 1 || current - log->last_sink_error_ms >= 5000;
    if (emit) log->last_sink_error_ms = current;
    pthread_mutex_unlock(&log->lock);
    if (!emit) return 0;
    memset(notice, 0, sizeof(*notice));
    snprintf(notice->session, sizeof(notice->session), "%s", session ? session : "");
    notice->count = count;
    notice->media = frame->media;
    notice->flags = frame->flags;
    notice->length = frame->length;
    notice->video = video;
    notice->sink_result = result;
    return 1;
}

void media_rx_log_emit(void *context, const void *data, size_t length) {
    (void)context;
    if (!data || length != sizeof(MediaRxNotice)) return;
    const MediaRxNotice *notice = data;
    LOG_W("%s 下行媒体提交失败: video=%d result=%d failures=%llu media=%u flags=%u bytes=%u",
          notice->session, notice->video, notice->sink_result,
          (unsigned long long)notice->count, notice->media,
          notice->flags, notice->length);
}
