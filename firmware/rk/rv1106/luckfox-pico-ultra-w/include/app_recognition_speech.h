#ifndef APP_RECOGNITION_SPEECH_H
#define APP_RECOGNITION_SPEECH_H
#include "app_recognition.h"

/* Application-owned, single-process worker. No SDK instances or microphone
 * readers. Runtime start/stop/shutdown belong to the orderly control thread;
 * all UI methods and offer/monitor/snapshot are bounded and nonblocking. */
int app_recognition_speech_init(void);
void app_recognition_speech_shutdown(void);
int app_recognition_speech_runtime_start(const AppRecognitionRuntimeConfig *config);
void app_recognition_speech_runtime_stop(void);
void app_recognition_speech_monitor(int enabled);
/* Model-owned priority gate: any non-idle/non-stream business suppresses speech,
 * even if its callbacks never navigate away from the monitor page. */
void app_recognition_speech_business(int active);
/* Only pass a locally registered task AFTER identity and revision merging.
 * created_mono_ms must be the local task creation timestamp, not cloud time. */
void app_recognition_speech_offer(const AppRecognitionTask *task);
/* Populates only the speech_* members of an existing service snapshot. */
void app_recognition_speech_snapshot(AppRecognitionSnapshot *out);
/* Service-owned atomic reservation. Called by the speech worker outside its
 * lock; protects a partly captured/uploading event from playback invalidation. */
int app_recognition_speech_reserve_capture(void);
void app_recognition_speech_release_capture(void);

/* These are also declared by the public recognition API. Voice preference
 * alone never starts monitoring. Entering the page never replays old tasks. */
int app_recognition_set_speech_enabled(int enabled);
int app_recognition_replay(void);
void app_recognition_stop_speech(void);
void app_recognition_set_page_visible(int visible);
#endif
