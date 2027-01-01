78/xiaozhi-wake v0.2.3 (MIT)
https://github.com/78/xiaozhi-wake/commit/1f78092c90296c6e5c38625522ee0d9111d89275

Unmodified C99 inference sources, filter bank tables, public headers and LICENSE.
See provenance.json for individual hashes. No demos, training pipeline or weights
are included. This import is not linked into any runtime.

From the repository root, fetch both pinned models to a local build directory:
  python3 tools/firmware/fetch_xiaozhi_wake_models.py --cache-dir build/xzwk

To generate one read-only C translation unit from a verified cache entry:
  python3 tools/firmware/fetch_xiaozhi_wake_models.py --cache-dir build/xzwk \
    --offline --model xzwk-v1-tiny.xzwk --embed-out build/xzwk/model.c

Omit --offline to fetch a missing model. A corrupt entry is removed and the
command fails. Retry to fetch it again. Link only one generated file per build.
It exports const unsigned char xiaozhi_wake_model[] (16-byte aligned) and
const size_t xiaozhi_wake_model_size. Keep all build outputs out of Git.
