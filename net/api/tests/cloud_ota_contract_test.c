// SPDX-License-Identifier: MIT
/* Compile only: consume the standalone header without a service backend. */
#include "xiaotai/cloud_ota.h"

#ifdef __cplusplus
#include <type_traits>
#define CHECK_TYPE(expr, type) static_assert(std::is_same<decltype(expr), type>::value, #expr)
#else
#define CHECK_TYPE(expr, type) _Static_assert(_Generic((expr), type: 1, default: 0), #expr)
#endif

typedef xiaotai_cloud_ota_result (*query_fn)(xiaotai_cloud_service_session *, uint64_t,
    const xiaotai_cloud_ota_query_fields *, uint32_t, xiaotai_cloud_ota_candidate *);
typedef xiaotai_err_t (*chunk_fn)(void *, uint32_t, const uint8_t *, uint32_t);
typedef xiaotai_cloud_ota_result (*download_fn)(xiaotai_cloud_service_session *,
    const xiaotai_cloud_ota_candidate *, chunk_fn, void *, uint32_t);
typedef xiaotai_cloud_ota_result (*cancel_fn)(xiaotai_cloud_service_session *, uint64_t);
CHECK_TYPE(&xiaotai_cloud_ota_query, query_fn);
CHECK_TYPE(&xiaotai_cloud_ota_download, download_fn);
CHECK_TYPE(&xiaotai_cloud_ota_cancel, cancel_fn);

#define FIELD(record, field, type) CHECK_TYPE(&((record *)0)->field, type *)
typedef uint8_t digest[32];
typedef char model[48];
typedef char version_text[24];
FIELD(xiaotai_cloud_ota_query_fields, board_model, model);
FIELD(xiaotai_cloud_ota_query_fields, chip_model, model);
FIELD(xiaotai_cloud_ota_query_fields, firmware_family, model);
FIELD(xiaotai_cloud_ota_query_fields, firmware_version, version_text);
FIELD(xiaotai_cloud_ota_query_fields, build_number, uint32_t);
FIELD(xiaotai_cloud_ota_query_fields, max_image_bytes, uint32_t);
FIELD(xiaotai_cloud_ota_candidate, generation, uint64_t);
FIELD(xiaotai_cloud_ota_candidate, ref, xiaotai_cloud_ota_ref);
FIELD(xiaotai_cloud_ota_candidate, firmware_version, version_text);
FIELD(xiaotai_cloud_ota_candidate, build_number, uint32_t);
FIELD(xiaotai_cloud_ota_candidate, image_bytes, uint32_t);
FIELD(xiaotai_cloud_ota_candidate, sha256, digest);

/* Duplicate result values would prevent a consumer distinguishing outcomes. */
void cloud_ota_contract_cases(xiaotai_cloud_ota_result result)
{
    switch (result) {
    case XIAOTAI_CLOUD_OTA_OK:
    case XIAOTAI_CLOUD_OTA_NO_UPDATE:
    case XIAOTAI_CLOUD_OTA_AVAILABLE:
    case XIAOTAI_CLOUD_OTA_BUSY:
    case XIAOTAI_CLOUD_OTA_MISMATCH:
    case XIAOTAI_CLOUD_OTA_TIMEOUT:
    case XIAOTAI_CLOUD_OTA_CANCELLED:
    case XIAOTAI_CLOUD_OTA_INVALID_ARG:
    case XIAOTAI_CLOUD_OTA_INVALID_STATE:
    case XIAOTAI_CLOUD_OTA_NOT_SUPPORTED:
    case XIAOTAI_CLOUD_OTA_NOT_ALLOWED:
    case XIAOTAI_CLOUD_OTA_NO_MEM:
    case XIAOTAI_CLOUD_OTA_TRANSFER_FAILED:
    case XIAOTAI_CLOUD_OTA_SINK_FAILED:
        break;
    }
}
