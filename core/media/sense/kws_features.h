#ifndef XT_KWS_FEATURES_H
#define XT_KWS_FEATURES_H

#include <stddef.h>
#include "xt_wake_profile.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Shared input contract. Output quantization is generated for the verified pair. */
#define KWS_FEATURE_SAMPLE_RATE 16000u
#define KWS_FEATURE_PCM_SAMPLES 16192u
#define KWS_FEATURE_USED_SAMPLES 16032u
#define KWS_FEATURE_FRAMES 98u
#define KWS_FEATURE_MELS 32u
#define KWS_FEATURE_INPUT_SIZE (KWS_FEATURE_FRAMES * KWS_FEATURE_MELS)
#define KWS_FEATURE_OUTPUT_SIZE 256u
#define KWS_FEATURE_INPUT_SCALE 0.05042155832052231f
#define KWS_FEATURE_INPUT_ZERO (-128)
#define KWS_FEATURE_OUTPUT_SCALE XT_WAKE_OUTPUT_SCALE
#define KWS_FEATURE_OUTPUT_ZERO XT_WAKE_OUTPUT_ZERO

/* Caller-owned scratch. Initialize one instance per concurrent worker.
 * float_mel holds log-mel energies until the window maximum is known. */
typedef struct kws_features {
    float real[512];
    float imag[512];
    float twiddle_real[256];
    float twiddle_imag[256];
    float power[257];
    float float_mel[KWS_FEATURE_INPUT_SIZE];
    uint16_t reversed[512];
    uint16_t first_bin[KWS_FEATURE_MELS];
    uint16_t end_bin[KWS_FEATURE_MELS];
    uint32_t initialized;
} kws_features_t;

/* Return 0 or -1 for invalid arguments/uninitialized workspace.
 * Input PCM must be native int16 values, 16 kHz mono, no normalization.
 * Counts must exactly match the constants above. The final 160 PCM samples
 * intentionally follow the upstream buffer convention and are not consumed.
 * Buffers must not overlap with each other or the workspace.
 * Extraction assumes the default round-to-nearest FP environment. */
int kws_features_init(kws_features_t *workspace);
int kws_features_extract(kws_features_t *workspace,
                         const int16_t *pcm, size_t pcm_samples,
                         int8_t *model_input, size_t input_size);

/* Apply only the paired v9.3 MultiProto head to dequantized backbone output.
 * A zero-norm embedding has a defined finite score: sigmoid(FC_B).
 * Invalid arguments leave *probability untouched. */
int kws_features_score(const int8_t *model_output, size_t output_size,
                       float *probability);

#ifdef __cplusplus
}
#endif
#endif
