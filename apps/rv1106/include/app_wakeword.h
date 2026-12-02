#ifndef APP_WAKEWORD_H
#define APP_WAKEWORD_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_WAKEWORD_SENSITIVITY_OFF = 0,
    APP_WAKEWORD_SENSITIVITY_HIGH = 1,
    APP_WAKEWORD_SENSITIVITY_MEDIUM = 2,
    APP_WAKEWORD_SENSITIVITY_LOW = 3
} AppWakewordSensitivity;

typedef enum {
    APP_WAKEWORD_OFF = 0,
    APP_WAKEWORD_WAITING, /* requested; waiting for online/bound/idle audio */
    APP_WAKEWORD_WARMUP,
    APP_WAKEWORD_LISTENING,
    APP_WAKEWORD_COOLDOWN,
    APP_WAKEWORD_ERROR,
    APP_WAKEWORD_STOPPED
} AppWakewordState;

typedef struct {
    int requested, ready, subscribed;
    int sensitivity; /* AppWakewordSensitivity; selected level, including pause. */
    float threshold; /* Single-window gate: HIGH=.70, MEDIUM=.85, LOW=.95; OFF=0. */
    AppWakewordState state;
    int error; /* negative errno; diagnostics only */
    float score;
    float max_score; /* Process-lifetime peak from valid inference results. */
    int pcm_peak; /* Last complete window, original PCM16 amplitude units. */
    float pcm_rms;
    int input_min, input_max; /* Last quantized model input. */
    uint64_t valid_samples; /* Fresh READY samples admitted to rolling windows. */
    uint64_t permission_generation;
    uint64_t inferences, triggered, rejected, gaps;
    uint64_t inference_total_us, inference_max_us; /* features + model + head */
    size_t arena_used, arena_capacity;
} AppWakewordSnapshot;

/* Single process service. A matching private v2 preference restores the
 * selected level; v1 ON migrates to MEDIUM. Genuine first use defaults to
 * MEDIUM only after binding with a private identity (explicit product choice).
 * A saved OFF, invalid/mismatched preference, or initialization marker without
 * a preference stays OFF. Unbinding revokes and persists OFF.
 * Lifecycle init/shutdown are main-thread serialized; other methods are safe
 * during its lifetime. Init failure affects only this optional service. */
int app_wakeword_init(const char *private_state_dir);
void app_wakeword_shutdown(void);

/* Small synchronous durable preference write. OFF first revokes all old wake
 * tokens before disk I/O. Enabling failure never grants capture permission.
 * Return 0 or negative errno. Call outside SDK/PCM callbacks. */
int app_wakeword_set_enabled(int enabled);
/* Explicit level selection; legacy set_enabled(1) selects MEDIUM. */
int app_wakeword_set_sensitivity(int sensitivity);

/* Fast atomic-only contextual update. idle is false during AI/calls/playback.
 * An idle transition pauses collection but does not invalidate an already
 * admitted wake token; offline/unbound transitions do invalidate it. */
void app_wakeword_set_context(int online, int bound, int idle);
/* SDK unbind callback: atomically revoke immediately; worker persists OFF.
 * A new binding cannot inherit the revoked permission. */
void app_wakeword_invalidate_binding(void);
/* Ordered credential-store barrier, outside MQTT/PCM callbacks. */
int app_wakeword_prepare_binding(int dirfd);
void app_wakeword_binding_authenticated(void);
void app_wakeword_snapshot(AppWakewordSnapshot *out);

#ifdef __cplusplus
}
#endif
#endif
