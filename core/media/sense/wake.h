// SPDX-License-Identifier: MIT
#pragma once
#include "capture.h"

#if defined(XT_WAKE_MODEL) && defined(XT_WAKE_XIAOZHI)
#error "Voicute and xiaozhi wake backends are mutually exclusive"
#endif

#if !defined(_WIN32) && (defined(__GNUC__) || defined(__clang__))
#define XT_WAKE_PRIVATE __attribute__((visibility("hidden")))
#else
#define XT_WAKE_PRIVATE
#endif
typedef struct {
    uint64_t valid_samples, inferences, gaps, total_us, max_us, triggered;
    unsigned threshold_ppm;
    int error, peak, input_min, input_max;
    float score, max_score, rms, threshold;
    bool ready, warmed, cooldown;
    size_t used, capacity;
} xiaotai_media_wake_status_t;
XT_WAKE_PRIVATE void xt_wake_configure(unsigned threshold_ppm,xiaotai_media_wake_status_t *view);
XT_WAKE_PRIVATE void xt_wake_feed(const SensePcmFrame *frame,xiaotai_media_wake_status_t *view);
XT_WAKE_PRIVATE void xt_wake_suspend(void);

#if defined(XT_WAKE_XIAOZHI)
extern XT_WAKE_PRIVATE const unsigned char xiaozhi_wake_model[];
extern XT_WAKE_PRIVATE const size_t xiaozhi_wake_model_size;
typedef struct {
    const char *const *words;
    size_t count;  /* Zero disables the product list. */
    const char *override;
} xt_wake_words_t;

/* The observer owns configuration and feeding. Borrow the model until close. */
XT_WAKE_PRIVATE void xt_xiaozhi_configure(const void *model, size_t size, xt_wake_words_t words,
                                          unsigned ppm, xiaotai_media_wake_status_t *view);
#endif
