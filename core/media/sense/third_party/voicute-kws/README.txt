Fixed source and license scope
=============================
Upstream: https://github.com/voicute/onnx-wakeword
Commit: 8002ba9a14d80c0f71447920d3f1c8ee986b1432

mel_filterbank.h comes from esp32/idf/voicute/mel_filterbank.h. Only the
first line's comment was transcoded from GBK to UTF-8. The numerical data
is unchanged. In provenance.json, sha256 covers the upstream file and
repository_sha256 covers the UTF-8 copy with LF endings. The portable
C module in core/media/sense/kws_features.c follows mel_extractor.c and
kws_postprocess.h at the same revision; it replaces ESP-DSP with a local
radix-2 FFT, explicit caller-owned scratch, and validated buffer lengths.
The source and constant table are covered by the included upstream MIT
license. provenance.json records URLs and SHA-256 hashes.

Model and head.h have separate terms. The optional profiles select either
the repository's Voice R2 pair or the licensed external v9.3 pair.
See docs/boards/luckfox-pico-ultra-w/README.md and port/linux/rv1106/tools/wake_profiles.json.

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

The feature API performs no capture/inference/network/AI actions and does
not allocate. Initialize one workspace per worker. Static data are const;
score is reentrant. Application owns timing, thresholds, privacy settings,
session arbitration, cooldown, and lifecycle reset. No such policy is hidden
inside this low-level numeric adapter.
