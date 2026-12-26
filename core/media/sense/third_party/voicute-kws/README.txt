Fixed source and license scope
=============================
Upstream: https://github.com/voicute/onnx-wakeword
Commit: 8002ba9a14d80c0f71447920d3f1c8ee986b1432

The local wake word profiles reuse the existing mel_filterbank.h named
in provenance.json. Verify repository_sha256 on the UTF-8 file with LF
endings. The upstream hash is for esp32/idf/voicute/mel_filterbank.h at
the commit above. Only the first comment differs (GBK to UTF-8, EXACT
to exact). The coefficients and their order are unchanged.

The algorithm references are mel_extractor.c and kws_postprocess.h from
the same commit. The portable implementation uses a radix-2 FFT and a
caller-owned workspace in place of ESP-DSP. Only the files listed in
provenance.json are covered by this record. Retain the accompanying MIT
license in source and application distributions.

Model and head.h have separate terms. The optional profiles select either
the repository's Voice R2 pair or the licensed external v9.3 pair.
See wake_profiles.json in this directory for the model and head hashes.

Contract
========
16,000 Hz mono PCM16, native int16 values. No normalization/pre-emphasis.
98 windows x 512 samples, hop 160. Complete buffer 16,192 samples follows
upstream; frames only read samples [0,16032). The trailing 160 are unused.
Use the exported MEL_WINDOW and MEL_W exactly, not a generic Mel library.
Float features: power -> Mel -> 10log10(max(power,1e-10)) -> clamp to global
max minus 80 dB -> /10+2. Model input layout [1,98,32], 3,136 int8 values,
scale 0.05042155832052231 and zero point -128. Rounding uses lrintf under
the default round-to-nearest floating-point environment; no fast-math.

Backbone output [1,256] int8. External v9.3 uses scale 0.057021960616111755,
zero -70. Voice R2 uses scale 0.049928437918424606, zero -78.
Head: dequantize -> L2 normalize (+1e-12) -> prototype dot / ABS_TEMP ->
FC_W/FC_B -> sigmoid. Header and model must stay paired.
