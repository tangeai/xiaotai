#include "vision_monitor.h"
#include "vision_camera.h"
#include "vision_flame.h"
#include "vision_person.h"
#include "vision_rules.h"
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define SAMPLE_MS 250
#define CAMERA_START_MS 2500
#define RGB_BYTES (VISION_CAMERA_WIDTH * VISION_CAMERA_HEIGHT * 3u)
#define PERSON_MODEL "/userdata/tirtc/vision/yolov5.rknn"

static struct {
    pthread_mutex_t lock;
    pthread_cond_t wake;
    pthread_t thread;
    int started, stopping, wake_ready;
    unsigned generation;
    VisionMonitorSnapshot view;
} monitor = {.lock = PTHREAD_MUTEX_INITIALIZER};

static uint64_t monotonic_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (unsigned)t.tv_nsec / 1000000;
}

static int current(unsigned generation) {
    return monitor.generation == generation && monitor.view.enabled && !monitor.stopping;
}

static int publish(unsigned generation, VisionMonitorSnapshot view) {
    pthread_mutex_lock(&monitor.lock);
    int valid = current(generation);
    if (valid) {
        view.enabled = 1;
        monitor.view = view;
    }
    pthread_mutex_unlock(&monitor.lock);
    return valid;
}

static int wait_session(unsigned generation, unsigned ms) {
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += ms / 1000;
    deadline.tv_nsec += (long)(ms % 1000) * 1000000;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&monitor.lock);
    while (current(generation)) {
        if (pthread_cond_timedwait(&monitor.wake, &monitor.lock, &deadline)) break;
    }
    int valid = current(generation);
    pthread_mutex_unlock(&monitor.lock);
    return valid;
}

static uint8_t clip_byte(int n) { return n < 0 ? 0 : n > 255 ? 255 : (uint8_t)n; }

static void nv12_to_rgb(const uint8_t *nv12, uint8_t *rgb) {
    const uint8_t *chroma = nv12 + VISION_CAMERA_WIDTH * VISION_CAMERA_HEIGHT;
    for (unsigned y = 0; y < VISION_CAMERA_HEIGHT; y++) {
        const uint8_t *uv = chroma + y / 2 * VISION_CAMERA_WIDTH;
        for (unsigned x = 0; x < VISION_CAMERA_WIDTH; x += 2) {
            int u = (int)uv[x] - 128, v = (int)uv[x + 1] - 128;
            int r = 409 * v + 128, g = -100 * u - 208 * v + 128, b = 516 * u + 128;
            for (unsigned i = 0; i < 2; i++) {
                int y8 = 298 * ((int)*nv12++ - 16);
                *rgb++ = clip_byte((y8 + r) >> 8);
                *rgb++ = clip_byte((y8 + g) >> 8);
                *rgb++ = clip_byte((y8 + b) >> 8);
            }
        }
    }
}

static unsigned percent(float score) {
    return (unsigned)(score * 100 + .5f);
}

static void run_monitor(unsigned generation) {
    uint8_t *frames = malloc(VISION_NV12_BYTES + RGB_BYTES);
    if (!frames) {
        publish(generation, (VisionMonitorSnapshot){.state = VISION_ERROR, .error = -ENOMEM});
        return;
    }
    uint8_t *rgb = frames + VISION_NV12_BYTES;
    VisionRules rules;
    VisionFlame flame;
    vision_rules_reset(&rules);
    vision_flame_reset(&flame);
    VisionPerson *model = NULL;
    int model_error = 0, model_attempted = 0;
    uint64_t frame_deadline = monotonic_ms() + CAMERA_START_MS;
    uint64_t first = 0, last = 0, compute_ms = 0;
    uint64_t flame_motion_frames = 0, flame_evidence_frames = 0, flame_confirmed_frames = 0;
    uint64_t same_source_fire_ms = 0;
    unsigned samples = 0, camera_failures = 0;
    for (;;) {
        int rc = rv1106_vision_camera_frame(frames);
        unsigned delay = 35;
        uint64_t now = monotonic_ms();
        if (rc == -EBUSY) {
            vision_rules_reset(&rules);
            vision_flame_reset(&flame);
            same_source_fire_ms = 0;
            if (!publish(generation, (VisionMonitorSnapshot){.state = VISION_PAUSED})) break;
            frame_deadline = now + CAMERA_START_MS;
            camera_failures = 0;
            delay = SAMPLE_MS;
        } else if (rc) {
            if (rc != -EAGAIN || now >= frame_deadline) {
                rv1106_vision_camera_close(0);
                if (++camera_failures >= 2) {
                    publish(generation, (VisionMonitorSnapshot){
                        .state = VISION_ERROR, .error = rc == -EAGAIN ? -ETIMEDOUT : rc
                    });
                    break;
                }
                vision_rules_reset(&rules);
                vision_flame_reset(&flame);
                same_source_fire_ms = 0;
                if (!publish(generation, (VisionMonitorSnapshot){.state = VISION_STARTING})) break;
                frame_deadline = now + CAMERA_START_MS;
                delay = SAMPLE_MS;
            }
        } else {
            camera_failures = 0;
            frame_deadline = now + CAMERA_START_MS;
            if (!model_attempted) {
                model_error = vision_person_open(&model, PERSON_MODEL);
                model_attempted = 1;
            }
            nv12_to_rgb(frames, rgb);
            VisionBox people[VISION_MAX_PEOPLE];
            int count = model ? vision_person_run(model, rgb, VISION_CAMERA_WIDTH,
                                                  VISION_CAMERA_HEIGHT, people) : 0;
            if (count < 0) {
                model_error = count;
                vision_person_close(model);
                model = NULL;
                count = 0;
            }
            float flame_score = vision_flame_update(&flame, rgb, VISION_CAMERA_WIDTH, VISION_CAMERA_HEIGHT);
            vision_rules_update(&rules, now, people, (size_t)count, flame_score);
            int flame_confirmed = vision_flame_confirm_alarm(&flame, now);
            if (!flame.alarm_same_source) same_source_fire_ms = 0;
            if (flame_confirmed) same_source_fire_ms = now;
            flame_motion_frames += (flame.activity & 1u) != 0;
            flame_evidence_frames += flame_score > 0.0f;
            flame_confirmed_frames += flame_confirmed;
            if (!publish(generation, (VisionMonitorSnapshot){
                    .state = VISION_ACTIVE, .flame_available = 1, .fall_available = model != NULL,
                    .flame_candidate_percent = percent(flame.candidate_score),
                    .flame_evidence_percent = percent(flame_score),
                    .flame_alarm_frames = flame.alarm_frames,
                    .fall_percent = percent(rules.fall_score),
                    .flame_detected = rules.flame_detected || flame_confirmed,
                    .fall_suspected = rules.fall_suspected,
                    .flame_confirmed = flame_confirmed,
                    .fall_confirmed = model != NULL && rules.fall_confirmed,
                    .sample_ms = now,
                    .same_source_fire_ms = same_source_fire_ms,
                    .frames = (uint64_t)samples + 1,
                    .flame_motion_frames = flame_motion_frames,
                    .flame_evidence_frames = flame_evidence_frames,
                    .flame_confirmed_frames = flame_confirmed_frames,
                    .error = model_error
                })) break;
            if (!samples) first = now;
            last = now;
            samples++;
            uint64_t elapsed = monotonic_ms() - now;
            compute_ms += elapsed;
            delay = elapsed < SAMPLE_MS ? SAMPLE_MS - (unsigned)elapsed : 1;
        }
        if (!wait_session(generation, delay)) break;
    }
    rv1106_vision_camera_close(1);
    if (samples) fprintf(stderr, "vision: frames=%u span_ms=%llu compute_avg_ms=%llu person_result=%d\n",
                         samples, (unsigned long long)(last - first),
                         (unsigned long long)(compute_ms / samples), model_error);
    vision_person_close(model);
    free(frames);
}

static void *monitor_thread(void *unused) {
    (void)unused;
    pthread_mutex_lock(&monitor.lock);
    while (!monitor.stopping) {
        while (!monitor.view.enabled && !monitor.stopping)
            pthread_cond_wait(&monitor.wake, &monitor.lock);
        if (monitor.stopping) break;
        unsigned generation = monitor.generation;
        pthread_mutex_unlock(&monitor.lock);
        run_monitor(generation);
        pthread_mutex_lock(&monitor.lock);
        while (current(generation)) pthread_cond_wait(&monitor.wake, &monitor.lock);
    }
    pthread_mutex_unlock(&monitor.lock);
    return NULL;
}

void vision_monitor_set_enabled(int enabled) {
    pthread_mutex_lock(&monitor.lock);
    if (monitor.stopping || !!enabled == monitor.view.enabled) goto done;
    if (enabled && !monitor.wake_ready) {
        pthread_condattr_t attr;
        int rc = pthread_condattr_init(&attr);
        if (!rc) {
            rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
            if (!rc) rc = pthread_cond_init(&monitor.wake, &attr);
            pthread_condattr_destroy(&attr);
        }
        if (rc) {
            monitor.view = (VisionMonitorSnapshot){.state = VISION_ERROR, .error = -rc};
            goto done;
        }
        monitor.wake_ready = 1;
    }
    monitor.generation++;
    monitor.view = (VisionMonitorSnapshot){.state = enabled ? VISION_STARTING : VISION_OFF,
                                          .enabled = !!enabled};
    if (enabled && !monitor.started) {
        int rc = pthread_create(&monitor.thread, NULL, monitor_thread, NULL);
        if (rc) monitor.view = (VisionMonitorSnapshot){.state = VISION_ERROR, .error = -rc};
        else monitor.started = 1;
    }
    if (monitor.wake_ready) pthread_cond_broadcast(&monitor.wake);
done:
    pthread_mutex_unlock(&monitor.lock);
}

void vision_monitor_snapshot(VisionMonitorSnapshot *out) {
    pthread_mutex_lock(&monitor.lock);
    *out = monitor.view;
    pthread_mutex_unlock(&monitor.lock);
}

void vision_monitor_shutdown(void) {
    pthread_mutex_lock(&monitor.lock);
    monitor.stopping = 1;
    monitor.generation++;
    monitor.view = (VisionMonitorSnapshot){0};
    if (monitor.wake_ready) pthread_cond_broadcast(&monitor.wake);
    pthread_mutex_unlock(&monitor.lock);
    if (monitor.started) pthread_join(monitor.thread, NULL);
}
