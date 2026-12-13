#pragma once
#include <stdint.h>
#include <stdbool.h>
typedef struct desktop_aec desktop_aec_t;
#ifdef __cplusplus
extern "C" {
#endif
#if XIAOTAI_DESKTOP_AEC
desktop_aec_t *desktop_aec_create(int rate);
void desktop_aec_destroy(desktop_aec_t *aec);
void desktop_aec_render(desktop_aec_t *aec, const int16_t *pcm, int count, int queued_bytes, uint64_t now);
void desktop_aec_capture(desktop_aec_t *aec, int16_t *pcm, int available_bytes, uint64_t now);
#else
#define desktop_aec_create(rate) NULL
#define desktop_aec_destroy(aec) ((void)0)
#define desktop_aec_render(...) ((void)0)
#define desktop_aec_capture(...) ((void)0)
#endif

#ifdef __cplusplus
}
#endif
