// SPDX-License-Identifier: MIT
/* Compile-only checks for shared values and the provider ABI. */
#include "xiaotai/ota_writer.h"
#if defined(XIAOTAI_OTA_API_VERSION_MAJOR) || defined(XIAOTAI_CHIP_API_VERSION_MAJOR)
#error "ota_writer.h must not expose device operations"
#endif
#include "xiaotai/live_types.h"
#include "xiaotai/app_start.h"
#include "xiaotai/desk_assembly.h"
#include "xiaotai/ui_contract.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(XIAOTAI_DISPLAY_SWAP_BYTES) || defined(XIAOTAI_PIXEL_RGB565)
#error "live_types.h must not include hal.h"
#endif

#if defined(XIAOTAI_PCMA_RATE_HZ) || defined(XIAOTAI_VIDEO_AREA_MAX)
#error "live_types.h must not include media headers"
#endif

/* After checking value-header isolation, verify each provider's declaration. */
#include "xiaotai/business_live.h"
#include "xiaotai/console_live.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/media_live.h"
#include "xiaotai/net_api_live.h"
#include "xiaotai/net_live.h"
#include "xiaotai/ui_live.h"

#ifdef __cplusplus
#define CHECK static_assert
#define ALIGNOF alignof
template <typename A, typename B>
struct xiaotai_live_same_type {
    static constexpr bool value = false;
};
template <typename A>
struct xiaotai_live_same_type<A, A> {
    static constexpr bool value = true;
};
#define CHECK_FIELD_TYPE(struct_type, field, expected_type) \
    static_assert(xiaotai_live_same_type<decltype(((struct_type *)0)->field), expected_type>::value, \
                  #struct_type "." #field " type")
#define CHECK_ARRAY_FIELD(struct_type, field, elem_type, count) \
    static_assert(xiaotai_live_same_type<decltype(((struct_type *)0)->field), elem_type[count]>::value, \
                  #struct_type "." #field " array")
#define CHECK_TYPEDEF_TYPE(alias_type, expected_type) \
    static_assert(xiaotai_live_same_type<alias_type, expected_type>::value, #alias_type " type")
#define CHECK_EXPR_TYPE(expr, expected_type) \
    static_assert(xiaotai_live_same_type<decltype(expr), expected_type>::value, #expr " type")
#else
#define CHECK _Static_assert
#define ALIGNOF _Alignof
#define CHECK_FIELD_TYPE(struct_type, field, expected_type) \
    _Static_assert(_Generic((((struct_type *)0)->field), expected_type: 1, default: 0), \
                   #struct_type "." #field " type")
#define CHECK_ARRAY_FIELD(struct_type, field, elem_type, count) \
    _Static_assert(sizeof(((struct_type *)0)->field) == sizeof(elem_type) * (count) && \
                   _Generic(&(((struct_type *)0)->field), elem_type (*)[count]: 1, default: 0), \
                   #struct_type "." #field " array")
#define CHECK_TYPEDEF_TYPE(alias_type, expected_type) \
    _Static_assert(_Generic(((alias_type *)0), expected_type *: 1, default: 0), #alias_type " type")
#define CHECK_EXPR_TYPE(expr, expected_type) \
    _Static_assert(_Generic((expr), expected_type: 1, default: 0), #expr " type")
#endif

#ifdef __cplusplus
extern "C" {
#endif
typedef xiaotai_err_t (*xiaotai_expected_present_fn)(uint16_t, uint16_t, uint16_t, uint16_t,
                                                     const uint16_t *);
typedef xiaotai_err_t (*xiaotai_expected_poll_fn)(xiaotai_live_input_t *);
typedef xiaotai_err_t (*xiaotai_expected_snapshot_fn)(xiaotai_live_network_t *);
typedef xiaotai_err_t (*xiaotai_expected_saved_fn)(bool *);
typedef xiaotai_live_boot_network_t (*xiaotai_expected_boot_network_fn)(void);
typedef xiaotai_err_t (*xiaotai_expected_pump_start_fn)(uint64_t, uint8_t, uint8_t);
typedef xiaotai_err_t (*xiaotai_expected_pump_stop_fn)(uint64_t);
typedef xiaotai_err_t (*xiaotai_expected_prepare_fn)(uint32_t *, xiaotai_live_display_t *);
typedef xiaotai_err_t (*xiaotai_expected_pump_get_fn)(xiaotai_live_pump_t *);
typedef xiaotai_err_t (*xiaotai_expected_net_live_module_fn)(const char *, xiaotai_module_t *);
typedef xiaotai_err_t (*xiaotai_expected_live_ui_app_fn)(xiaotai_application_t *);
typedef xiaotai_err_t (*xiaotai_expected_live_console_app_fn)(xiaotai_application_t *);
typedef bool (*xiaotai_expected_video_acquire_fn)(void *, uint32_t, xiaotai_live_video_frame_t *);
typedef void (*xiaotai_expected_video_release_fn)(void *, const xiaotai_live_video_frame_t *);
typedef xiaotai_err_t (*xiaotai_expected_video_ui_install_fn)(const xiaotai_live_video_source_t *);
typedef xiaotai_err_t (*xiaotai_expected_media_video_source_get_fn)(xiaotai_live_video_source_t *);

typedef int (*xiaotai_expected_surface_open_fn)(xiaotai_ui_surface_t *);
typedef void (*xiaotai_expected_surface_close_fn)(void);
typedef xiaotai_err_t (*xiaotai_expected_video_generation_fn)(uint64_t, bool, uint64_t, uint64_t *);
typedef xiaotai_err_t (*xiaotai_expected_video_copy_fn)(
    uint64_t, const xiaotai_ui_surface_buffer_t *, uint8_t, bool, uint64_t *, bool *);
typedef xiaotai_err_t (*xiaotai_expected_surface_install_fn)(
    const xiaotai_ui_surface_t *, xiaotai_expected_video_generation_fn, xiaotai_expected_video_copy_fn);
typedef xiaotai_err_t (*xiaotai_expected_accel_loan_fn)(xiaotai_hal_live_accel_t *);

/* Conflicting types or missing C linkage must fail in a standalone unit. */
xiaotai_err_t xiaotai_live_ui_install(const xiaotai_live_display_t *);
xiaotai_err_t xiaotai_live_business_install(xiaotai_live_snapshot_fn, const xiaotai_live_pump_t *);
xiaotai_err_t xiaotai_live_video_ui_install(const xiaotai_live_video_source_t *);
xiaotai_err_t xiaotai_media_live_video_source_get(xiaotai_live_video_source_t *);
#ifdef __cplusplus
}
#endif

/* Optional writer: check the factory without requiring a linked provider. */
typedef xiaotai_err_t (*expected_query_fn)(xiaotai_ota_writer_caps_t *);
typedef xiaotai_err_t (*expected_begin_fn)(const xiaotai_ota_image_t *, xiaotai_ota_txn_t **);
typedef xiaotai_err_t (*expected_write_fn)(xiaotai_ota_txn_t *, uint32_t, const uint8_t *,
                                           uint32_t, uint32_t);
typedef xiaotai_err_t (*expected_verify_fn)(xiaotai_ota_txn_t *, uint32_t);
typedef xiaotai_err_t (*expected_finish_fn)(xiaotai_ota_txn_t *);
typedef const xiaotai_ota_writer_t *(*expected_writer_factory_fn)(void);
CHECK_FIELD_TYPE(xiaotai_ota_writer_caps_t, max_image_bytes, uint32_t);
CHECK_FIELD_TYPE(xiaotai_ota_writer_caps_t, max_chunk_bytes, uint32_t);
CHECK_FIELD_TYPE(xiaotai_ota_image_t, image_bytes, uint32_t);
CHECK_ARRAY_FIELD(xiaotai_ota_image_t, sha256, uint8_t, 32);
CHECK_TYPEDEF_TYPE(xiaotai_ota_txn_t, struct xiaotai_ota_txn);
CHECK_FIELD_TYPE(xiaotai_ota_writer_t, query, expected_query_fn);
CHECK_FIELD_TYPE(xiaotai_ota_writer_t, begin, expected_begin_fn);
CHECK_FIELD_TYPE(xiaotai_ota_writer_t, write, expected_write_fn);
CHECK_FIELD_TYPE(xiaotai_ota_writer_t, verify, expected_verify_fn);
CHECK_FIELD_TYPE(xiaotai_ota_writer_t, stage, expected_finish_fn);
CHECK_FIELD_TYPE(xiaotai_ota_writer_t, abort, expected_finish_fn);
CHECK_EXPR_TYPE(&xiaotai_hal_ota_writer, expected_writer_factory_fn);
#ifdef __cplusplus
extern "C" const xiaotai_ota_writer_t *xiaotai_hal_ota_writer(void);
#endif

/* Boot observation is optional and does not extend the existing writer table. */
typedef xiaotai_ota_boot_result_t (*expected_boot_read_fn)(const xiaotai_ota_release_t *);
typedef xiaotai_err_t (*expected_boot_record_fn)(xiaotai_ota_txn_t *, const xiaotai_ota_release_t *);
typedef const xiaotai_ota_observer_t *(*expected_observer_factory_fn)(void);
CHECK_ARRAY_FIELD(xiaotai_ota_release_t, version, char, 24);
CHECK_FIELD_TYPE(xiaotai_ota_release_t, build_number, uint32_t);
CHECK_FIELD_TYPE(xiaotai_ota_observer_t, read, expected_boot_read_fn);
CHECK_FIELD_TYPE(xiaotai_ota_observer_t, record, expected_boot_record_fn);
CHECK_EXPR_TYPE(&xiaotai_hal_ota_observer, expected_observer_factory_fn);
CHECK(XIAOTAI_OTA_BOOT_UNKNOWN == 0 && XIAOTAI_OTA_BOOT_UNSUPPORTED == 1 &&
      XIAOTAI_OTA_BOOT_NORMAL == 2 && XIAOTAI_OTA_BOOT_TRIAL_PENDING == 3 &&
      XIAOTAI_OTA_BOOT_TRIAL_CONFIRMED == 4 && XIAOTAI_OTA_BOOT_ROLLED_BACK == 5,
      "OTA boot observations");
#ifdef __cplusplus
extern "C" const xiaotai_ota_observer_t *xiaotai_hal_ota_observer(void);
#endif

/* Contract version and text buffer bounds. */
CHECK(XIAOTAI_LIVE_ASSEMBLY_VERSION == 1U, "assembly version");
CHECK(XIAOTAI_LIVE_SETUP_NAME_MAX == 33U, "setup name max");
CHECK(XIAOTAI_LIVE_SETUP_ADDRESS_MAX == 48U, "setup address max");

/* Neutral key edge bits for xiaotai_live_input_t.keys (7 standard user keys, bits 5..18). */
CHECK(XIAOTAI_LIVE_KEY_PRESSED == (1U << 5), "key pressed bit");
CHECK(XIAOTAI_LIVE_KEY_RELEASED == (1U << 6), "key released bit");
CHECK(XIAOTAI_LIVE_KEY_VOL_UP_PRESSED == (1U << 7), "vol up pressed bit");
CHECK(XIAOTAI_LIVE_KEY_VOL_UP_RELEASED == (1U << 8), "vol up released bit");
CHECK(XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED == (1U << 9), "vol down pressed bit");
CHECK(XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED == (1U << 10), "vol down released bit");
CHECK(XIAOTAI_LIVE_KEY_PTT_PRESSED == (1U << 11), "ptt pressed bit");
CHECK(XIAOTAI_LIVE_KEY_PTT_RELEASED == (1U << 12), "ptt released bit");
CHECK(XIAOTAI_LIVE_KEY_CALL_PRESSED == (1U << 13), "call pressed bit");
CHECK(XIAOTAI_LIVE_KEY_CALL_RELEASED == (1U << 14), "call released bit");
CHECK(XIAOTAI_LIVE_KEY_AUX1_PRESSED == (1U << 15), "aux1 pressed bit");
CHECK(XIAOTAI_LIVE_KEY_AUX1_RELEASED == (1U << 16), "aux1 released bit");
CHECK(XIAOTAI_LIVE_KEY_AUX2_PRESSED == (1U << 17), "aux2 pressed bit");
CHECK(XIAOTAI_LIVE_KEY_AUX2_RELEASED == (1U << 18), "aux2 released bit");

#define LIVE_IS_SINGLE_BIT(b) ((b) != 0U && (((b) & ((b) - 1U)) == 0U))

#define LIVE_KEY_MAIN_MASK     (XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_RELEASED)
#define LIVE_KEY_VOL_UP_MASK   (XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_UP_RELEASED)
#define LIVE_KEY_VOL_DOWN_MASK (XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED)
#define LIVE_KEY_PTT_MASK      (XIAOTAI_LIVE_KEY_PTT_PRESSED | XIAOTAI_LIVE_KEY_PTT_RELEASED)
#define LIVE_KEY_CALL_MASK     (XIAOTAI_LIVE_KEY_CALL_PRESSED | XIAOTAI_LIVE_KEY_CALL_RELEASED)
#define LIVE_KEY_AUX1_MASK     (XIAOTAI_LIVE_KEY_AUX1_PRESSED | XIAOTAI_LIVE_KEY_AUX1_RELEASED)
#define LIVE_KEY_AUX2_MASK     (XIAOTAI_LIVE_KEY_AUX2_PRESSED | XIAOTAI_LIVE_KEY_AUX2_RELEASED)
#define LIVE_KEY_ALL_EDGE_MASK                                                                             \
    (LIVE_KEY_MAIN_MASK | LIVE_KEY_VOL_UP_MASK | LIVE_KEY_VOL_DOWN_MASK | LIVE_KEY_PTT_MASK |              \
     LIVE_KEY_CALL_MASK | LIVE_KEY_AUX1_MASK | LIVE_KEY_AUX2_MASK)
#define LIVE_KEY_ALL_EDGE_SUM                                                                              \
    (XIAOTAI_LIVE_KEY_PRESSED + XIAOTAI_LIVE_KEY_RELEASED + XIAOTAI_LIVE_KEY_VOL_UP_PRESSED +              \
     XIAOTAI_LIVE_KEY_VOL_UP_RELEASED + XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED +                                \
     XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED + XIAOTAI_LIVE_KEY_PTT_PRESSED + XIAOTAI_LIVE_KEY_PTT_RELEASED +   \
     XIAOTAI_LIVE_KEY_CALL_PRESSED + XIAOTAI_LIVE_KEY_CALL_RELEASED + XIAOTAI_LIVE_KEY_AUX1_PRESSED +      \
     XIAOTAI_LIVE_KEY_AUX1_RELEASED + XIAOTAI_LIVE_KEY_AUX2_PRESSED + XIAOTAI_LIVE_KEY_AUX2_RELEASED)

CHECK(XIAOTAI_LIVE_INPUT_MORE == (1U << 31) && (XIAOTAI_LIVE_INPUT_MORE & LIVE_KEY_ALL_EDGE_MASK) == 0,
      "buffered input hint is independent of all key edges");
CHECK(LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_PRESSED) && LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_RELEASED) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_VOL_UP_PRESSED) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_VOL_UP_RELEASED) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_PTT_PRESSED) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_PTT_RELEASED) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_CALL_PRESSED) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_CALL_RELEASED) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_AUX1_PRESSED) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_AUX1_RELEASED) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_AUX2_PRESSED) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_AUX2_RELEASED),
      "each key edge bit is a single nonzero bit");

/* Real non-overlapping accumulation across all 7 key pairs + exact sum == union. */
#define LIVE_KEY_ACC1 (LIVE_KEY_MAIN_MASK)
#define LIVE_KEY_ACC2 (LIVE_KEY_ACC1 | LIVE_KEY_VOL_UP_MASK)
#define LIVE_KEY_ACC3 (LIVE_KEY_ACC2 | LIVE_KEY_VOL_DOWN_MASK)
#define LIVE_KEY_ACC4 (LIVE_KEY_ACC3 | LIVE_KEY_PTT_MASK)
#define LIVE_KEY_ACC5 (LIVE_KEY_ACC4 | LIVE_KEY_CALL_MASK)
#define LIVE_KEY_ACC6 (LIVE_KEY_ACC5 | LIVE_KEY_AUX1_MASK)

CHECK((XIAOTAI_LIVE_KEY_PRESSED & XIAOTAI_LIVE_KEY_RELEASED) == 0U &&
      (XIAOTAI_LIVE_KEY_VOL_UP_PRESSED & XIAOTAI_LIVE_KEY_VOL_UP_RELEASED) == 0U &&
      (XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED & XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED) == 0U &&
      (XIAOTAI_LIVE_KEY_PTT_PRESSED & XIAOTAI_LIVE_KEY_PTT_RELEASED) == 0U &&
      (XIAOTAI_LIVE_KEY_CALL_PRESSED & XIAOTAI_LIVE_KEY_CALL_RELEASED) == 0U &&
      (XIAOTAI_LIVE_KEY_AUX1_PRESSED & XIAOTAI_LIVE_KEY_AUX1_RELEASED) == 0U &&
      (XIAOTAI_LIVE_KEY_AUX2_PRESSED & XIAOTAI_LIVE_KEY_AUX2_RELEASED) == 0U,
      "pressed/released pair bits disjoint");
CHECK((LIVE_KEY_ACC1 & LIVE_KEY_VOL_UP_MASK) == 0U &&
      (LIVE_KEY_ACC2 & LIVE_KEY_VOL_DOWN_MASK) == 0U &&
      (LIVE_KEY_ACC3 & LIVE_KEY_PTT_MASK) == 0U &&
      (LIVE_KEY_ACC4 & LIVE_KEY_CALL_MASK) == 0U &&
      (LIVE_KEY_ACC5 & LIVE_KEY_AUX1_MASK) == 0U &&
      (LIVE_KEY_ACC6 & LIVE_KEY_AUX2_MASK) == 0U,
      "all 7 key edge masks pairwise disjoint");
CHECK(LIVE_KEY_ALL_EDGE_SUM == LIVE_KEY_ALL_EDGE_MASK,
      "all 14 key edge bits pairwise disjoint (sum == union)");
CHECK(LIVE_KEY_MAIN_MASK == ((1U << 5) | (1U << 6)), "main key bits mask");
CHECK(LIVE_KEY_ALL_EDGE_MASK == 0x0007FFE0U, "all 14 key edge bits cover bits 5..18");
CHECK((LIVE_KEY_ALL_EDGE_MASK & ~0x0007FFE0U) == 0U, "no out-of-range key edge bits");
CHECK((~XIAOTAI_LIVE_KEY_PRESSED) > 0 && (~XIAOTAI_LIVE_KEY_RELEASED) > 0 &&
      (~XIAOTAI_LIVE_KEY_VOL_UP_PRESSED) > 0 && (~XIAOTAI_LIVE_KEY_VOL_UP_RELEASED) > 0 &&
      (~XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED) > 0 && (~XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED) > 0 &&
      (~XIAOTAI_LIVE_KEY_PTT_PRESSED) > 0 && (~XIAOTAI_LIVE_KEY_PTT_RELEASED) > 0 &&
      (~XIAOTAI_LIVE_KEY_CALL_PRESSED) > 0 && (~XIAOTAI_LIVE_KEY_CALL_RELEASED) > 0 &&
      (~XIAOTAI_LIVE_KEY_AUX1_PRESSED) > 0 && (~XIAOTAI_LIVE_KEY_AUX1_RELEASED) > 0 &&
      (~XIAOTAI_LIVE_KEY_AUX2_PRESSED) > 0 && (~XIAOTAI_LIVE_KEY_AUX2_RELEASED) > 0,
      "key edge bits unsigned");
CHECK(sizeof(LIVE_KEY_ALL_EDGE_MASK) <= sizeof(((xiaotai_live_input_t *)0)->keys),
      "key edge bits fit keys mask");
CHECK((uint32_t)LIVE_KEY_ALL_EDGE_MASK == LIVE_KEY_ALL_EDGE_MASK, "key edge bits exact in uint32_t");
CHECK_EXPR_TYPE(((xiaotai_live_input_t *)0)->keys | LIVE_KEY_ALL_EDGE_MASK, uint32_t);

/* Declared key capability bits for xiaotai_live_display_t.declared_keys (bits 0..7). */
CHECK(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT == (1U << 0), "key caps explicit bit");
CHECK(XIAOTAI_LIVE_KEY_CAP_MAIN == (1U << 1), "key cap main bit");
CHECK(XIAOTAI_LIVE_KEY_CAP_VOL_UP == (1U << 2), "key cap vol up bit");
CHECK(XIAOTAI_LIVE_KEY_CAP_VOL_DOWN == (1U << 3), "key cap vol down bit");
CHECK(XIAOTAI_LIVE_KEY_CAP_PTT == (1U << 4), "key cap ptt bit");
CHECK(XIAOTAI_LIVE_KEY_CAP_CALL == (1U << 5), "key cap call bit");
CHECK(XIAOTAI_LIVE_KEY_CAP_AUX1 == (1U << 6), "key cap aux1 bit");
CHECK(XIAOTAI_LIVE_KEY_CAP_AUX2 == (1U << 7), "key cap aux2 bit");

#define LIVE_KEY_CAP_KEYS_MASK                                                                             \
    (XIAOTAI_LIVE_KEY_CAP_MAIN | XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN |             \
     XIAOTAI_LIVE_KEY_CAP_PTT | XIAOTAI_LIVE_KEY_CAP_CALL | XIAOTAI_LIVE_KEY_CAP_AUX1 |                    \
     XIAOTAI_LIVE_KEY_CAP_AUX2)
#define LIVE_KEY_CAP_ALL_MASK (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | LIVE_KEY_CAP_KEYS_MASK)
#define LIVE_KEY_CAP_ALL_SUM                                                                               \
    (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT + XIAOTAI_LIVE_KEY_CAP_MAIN + XIAOTAI_LIVE_KEY_CAP_VOL_UP +            \
     XIAOTAI_LIVE_KEY_CAP_VOL_DOWN + XIAOTAI_LIVE_KEY_CAP_PTT + XIAOTAI_LIVE_KEY_CAP_CALL +                \
     XIAOTAI_LIVE_KEY_CAP_AUX1 + XIAOTAI_LIVE_KEY_CAP_AUX2)

CHECK(LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_CAP_MAIN) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_CAP_VOL_UP) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_CAP_VOL_DOWN) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_CAP_PTT) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_CAP_CALL) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_CAP_AUX1) &&
      LIVE_IS_SINGLE_BIT(XIAOTAI_LIVE_KEY_CAP_AUX2),
      "each key cap bit is a single nonzero bit");
CHECK(LIVE_KEY_CAP_ALL_MASK == 0xFFU, "all 8 key cap bits cover bits 0..7");
CHECK((LIVE_KEY_CAP_ALL_MASK & ~0xFFU) == 0U, "no out-of-range key cap bits");
/* EXPLICIT alone uniquely expresses keys: [] (0 keys), distinct from legacy 0U zero-init. */
CHECK(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT != 0U, "explicit zero-key distinct from legacy 0");
CHECK((XIAOTAI_LIVE_KEY_CAPS_EXPLICIT & LIVE_KEY_CAP_KEYS_MASK) == 0U,
      "explicit bit disjoint from key cap bits");
CHECK(LIVE_KEY_CAP_ALL_SUM == LIVE_KEY_CAP_ALL_MASK,
      "all 8 key cap bits pairwise disjoint (sum == union)");
CHECK((~XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) > 0 && (~LIVE_KEY_CAP_KEYS_MASK) > 0, "key cap bits unsigned");
CHECK(sizeof(LIVE_KEY_CAP_ALL_MASK) <= sizeof(((xiaotai_live_display_t *)0)->declared_keys),
      "key cap bits fit declared_keys");
CHECK((uint32_t)LIVE_KEY_CAP_ALL_MASK == LIVE_KEY_CAP_ALL_MASK, "key cap bits exact in uint32_t");
CHECK_EXPR_TYPE(((xiaotai_live_display_t *)0)->declared_keys | LIVE_KEY_CAP_ALL_MASK, uint32_t);

/* Input value struct: fields, types, layout and alignment. */
CHECK_FIELD_TYPE(xiaotai_live_input_t, keys, uint32_t);
CHECK_FIELD_TYPE(xiaotai_live_input_t, x, uint16_t);
CHECK_FIELD_TYPE(xiaotai_live_input_t, y, uint16_t);
CHECK_FIELD_TYPE(xiaotai_live_input_t, down, bool);
CHECK(offsetof(xiaotai_live_input_t, keys) == 0 &&
      offsetof(xiaotai_live_input_t, x) == 4 &&
      offsetof(xiaotai_live_input_t, y) == 6 &&
      offsetof(xiaotai_live_input_t, down) == 8 &&
      sizeof(xiaotai_live_input_t) == 12 &&
      ALIGNOF(xiaotai_live_input_t) == ALIGNOF(uint32_t), "input layout");

/* Display value struct: fields, callback signatures, layout and alignment. */
CHECK_FIELD_TYPE(xiaotai_live_display_t, width, uint16_t);
CHECK_FIELD_TYPE(xiaotai_live_display_t, height, uint16_t);
CHECK_FIELD_TYPE(xiaotai_live_display_t, strip_rows, uint16_t);
CHECK_FIELD_TYPE(xiaotai_live_display_t, swap_bytes, bool);
CHECK_FIELD_TYPE(xiaotai_live_display_t, present, xiaotai_expected_present_fn);
CHECK_FIELD_TYPE(xiaotai_live_display_t, poll, xiaotai_expected_poll_fn);
CHECK_FIELD_TYPE(xiaotai_live_display_t, declared_keys, uint32_t);
CHECK_FIELD_TYPE(xiaotai_live_display_t, no_touch, bool);
#define LIVE_DISPLAY_ALIGN                                                                                 \
    (ALIGNOF(xiaotai_expected_present_fn) > ALIGNOF(uint32_t) ? ALIGNOF(xiaotai_expected_present_fn)       \
                                                              : ALIGNOF(uint32_t))
#define LIVE_DISPLAY_RAW_SIZE                                                                              \
    (8U + sizeof(xiaotai_expected_present_fn) + sizeof(xiaotai_expected_poll_fn) + sizeof(uint32_t) + sizeof(bool))
#define LIVE_DISPLAY_ALIGNED_SIZE                                                                          \
    (((LIVE_DISPLAY_RAW_SIZE + LIVE_DISPLAY_ALIGN - 1U) / LIVE_DISPLAY_ALIGN) * LIVE_DISPLAY_ALIGN)
CHECK(offsetof(xiaotai_live_display_t, width) == 0 &&
      offsetof(xiaotai_live_display_t, height) == 2 &&
      offsetof(xiaotai_live_display_t, strip_rows) == 4 &&
      offsetof(xiaotai_live_display_t, swap_bytes) == 6 &&
      offsetof(xiaotai_live_display_t, present) == 8 &&
      offsetof(xiaotai_live_display_t, poll) == 8 + sizeof(xiaotai_expected_present_fn) &&
      offsetof(xiaotai_live_display_t, declared_keys) ==
          8 + sizeof(xiaotai_expected_present_fn) + sizeof(xiaotai_expected_poll_fn) &&
      offsetof(xiaotai_live_display_t, no_touch) == LIVE_DISPLAY_RAW_SIZE - sizeof(bool) &&
      sizeof(xiaotai_live_display_t) == LIVE_DISPLAY_ALIGNED_SIZE &&
      ALIGNOF(xiaotai_live_display_t) == LIVE_DISPLAY_ALIGN, "display layout");

/* Legacy zero-initialization leaves declared_keys == 0U (unspecified, non-EXPLICIT);
 * EXPLICIT keyless board keeps geometry/callbacks zeroed with declared_keys == EXPLICIT. */
#ifdef __cplusplus
constexpr xiaotai_live_display_t xiaotai_live_display_legacy_zero{};
constexpr xiaotai_live_display_t xiaotai_live_display_explicit_keyless{
    0U, 0U, 0U, false, nullptr, nullptr, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT, true,
};
CHECK(xiaotai_live_display_legacy_zero.width == 0U &&
      xiaotai_live_display_legacy_zero.height == 0U &&
      xiaotai_live_display_legacy_zero.strip_rows == 0U &&
      !xiaotai_live_display_legacy_zero.swap_bytes &&
      xiaotai_live_display_legacy_zero.present == nullptr &&
      xiaotai_live_display_legacy_zero.poll == nullptr &&
      !xiaotai_live_display_legacy_zero.no_touch &&
      xiaotai_live_display_legacy_zero.declared_keys == 0U &&
      (xiaotai_live_display_legacy_zero.declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) == 0U,
      "legacy zero-init display fields");
CHECK(xiaotai_live_display_explicit_keyless.width == 0U &&
      xiaotai_live_display_explicit_keyless.height == 0U &&
      xiaotai_live_display_explicit_keyless.strip_rows == 0U &&
      !xiaotai_live_display_explicit_keyless.swap_bytes &&
      xiaotai_live_display_explicit_keyless.present == nullptr &&
      xiaotai_live_display_explicit_keyless.poll == nullptr &&
      xiaotai_live_display_explicit_keyless.no_touch &&
      xiaotai_live_display_explicit_keyless.declared_keys == XIAOTAI_LIVE_KEY_CAPS_EXPLICIT &&
      (xiaotai_live_display_explicit_keyless.declared_keys & LIVE_KEY_CAP_KEYS_MASK) == 0U,
      "explicit keyless display fields");
constexpr xiaotai_live_video_frame_t xiaotai_live_video_frame_zero{};
constexpr xiaotai_live_video_source_t xiaotai_live_video_source_zero{};
CHECK(xiaotai_live_video_frame_zero.pixels == nullptr &&
      xiaotai_live_video_frame_zero.size == 0U &&
      xiaotai_live_video_frame_zero.width == 0U &&
      xiaotai_live_video_frame_zero.height == 0U &&
      xiaotai_live_video_frame_zero.stride_bytes == 0U &&
      xiaotai_live_video_frame_zero.rotation_deg == 0U &&
      !xiaotai_live_video_frame_zero.swap_bytes &&
      xiaotai_live_video_frame_zero.sequence == 0U &&
      xiaotai_live_video_frame_zero.token == nullptr,
      "zero-init video frame fields");
CHECK(xiaotai_live_video_source_zero.ctx == nullptr &&
      xiaotai_live_video_source_zero.acquire == nullptr &&
      xiaotai_live_video_source_zero.release == nullptr,
      "zero-init video source fields");
#endif

/* Exported runtime verifier: inspects actual field values in both C11 and C++17
 * without leaving unneeded internal-linkage declarations under Apple Clang. */
#ifdef __cplusplus
extern "C"
#endif
bool xiaotai_live_assembly_contract_check_init(void);

#ifdef __cplusplus
extern "C"
#endif
bool xiaotai_live_assembly_contract_check_init(void)
{
#ifdef __cplusplus
    const xiaotai_live_display_t legacy_zero{};
    const xiaotai_live_display_t explicit_keyless{
        0U, 0U, 0U, false, nullptr, nullptr, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT, true,
    };
    const xiaotai_live_video_frame_t video_frame_zero{};
    const xiaotai_live_video_source_t video_source_zero{};
#else
    const xiaotai_live_display_t legacy_zero = {0};
    const xiaotai_live_display_t legacy_designated = {.width = 320U, .height = 240U};
    const xiaotai_live_display_t explicit_keyless = {
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT,
        .no_touch = true,
    };
    const xiaotai_live_video_frame_t video_frame_zero = {0};
    const xiaotai_live_video_source_t video_source_zero = {0};
    if (legacy_designated.width != 320U || legacy_designated.height != 240U ||
        legacy_designated.strip_rows != 0U || legacy_designated.swap_bytes ||
        legacy_designated.present != NULL || legacy_designated.poll != NULL ||
        legacy_designated.declared_keys != 0U ||
        (legacy_designated.declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) != 0U) {
        return false;
    }
#endif
    if (legacy_zero.width != 0U || legacy_zero.height != 0U || legacy_zero.strip_rows != 0U ||
        legacy_zero.swap_bytes || legacy_zero.present != NULL || legacy_zero.poll != NULL ||
        legacy_zero.declared_keys != 0U || legacy_zero.no_touch ||
        (legacy_zero.declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) != 0U) {
        return false;
    }
    if (explicit_keyless.width != 0U || explicit_keyless.height != 0U ||
        explicit_keyless.strip_rows != 0U || explicit_keyless.swap_bytes ||
        explicit_keyless.present != NULL || explicit_keyless.poll != NULL ||
        explicit_keyless.declared_keys != XIAOTAI_LIVE_KEY_CAPS_EXPLICIT || !explicit_keyless.no_touch ||
        (explicit_keyless.declared_keys & LIVE_KEY_CAP_KEYS_MASK) != 0U) {
        return false;
    }
    if (video_frame_zero.pixels != NULL || video_frame_zero.size != 0U ||
        video_frame_zero.width != 0U || video_frame_zero.height != 0U ||
        video_frame_zero.stride_bytes != 0U || video_frame_zero.rotation_deg != 0U ||
        video_frame_zero.swap_bytes || video_frame_zero.sequence != 0U ||
        video_frame_zero.token != NULL) {
        return false;
    }
    if (video_source_zero.ctx != NULL || video_source_zero.acquire != NULL ||
        video_source_zero.release != NULL) {
        return false;
    }
    return true;
}

#ifdef XIAOTAI_LIVE_ASSEMBLY_CONTRACT_RUN_MAIN
int main(void) { return xiaotai_live_assembly_contract_check_init() ? 0 : 1; }
#endif

/* Network snapshot struct and callback typedef. */
CHECK_FIELD_TYPE(xiaotai_live_network_t, generation, uint32_t);
CHECK_FIELD_TYPE(xiaotai_live_network_t, up, bool);
CHECK_FIELD_TYPE(xiaotai_live_network_t, ipv4, bool);
CHECK_FIELD_TYPE(xiaotai_live_network_t, held, bool);
CHECK_FIELD_TYPE(xiaotai_live_network_t, pending, bool);
CHECK_FIELD_TYPE(xiaotai_live_network_t, provisioning, uint8_t);
CHECK_ARRAY_FIELD(xiaotai_live_network_t, setup_name, char, 33);
CHECK_ARRAY_FIELD(xiaotai_live_network_t, setup_address, char, 48);
CHECK(offsetof(xiaotai_live_network_t, generation) == 0 &&
      offsetof(xiaotai_live_network_t, up) == 4 &&
      offsetof(xiaotai_live_network_t, ipv4) == 5 &&
      offsetof(xiaotai_live_network_t, held) == 6 &&
      offsetof(xiaotai_live_network_t, pending) == 7 &&
      offsetof(xiaotai_live_network_t, provisioning) == 8 &&
      offsetof(xiaotai_live_network_t, setup_name) == 9 &&
      offsetof(xiaotai_live_network_t, setup_address) == 42 &&
      sizeof(xiaotai_live_network_t) == 92 &&
      ALIGNOF(xiaotai_live_network_t) == ALIGNOF(uint32_t), "network layout");
CHECK_TYPEDEF_TYPE(xiaotai_live_snapshot_fn, xiaotai_expected_snapshot_fn);

/* Media frame pump control callbacks. */
CHECK_FIELD_TYPE(xiaotai_live_pump_t, start, xiaotai_expected_pump_start_fn);
CHECK_FIELD_TYPE(xiaotai_live_pump_t, stop, xiaotai_expected_pump_stop_fn);
CHECK(offsetof(xiaotai_live_pump_t, start) == 0 &&
      offsetof(xiaotai_live_pump_t, stop) == sizeof(xiaotai_expected_pump_start_fn) &&
      sizeof(xiaotai_live_pump_t) == sizeof(xiaotai_expected_pump_start_fn) +
                                     sizeof(xiaotai_expected_pump_stop_fn) &&
      ALIGNOF(xiaotai_live_pump_t) == ALIGNOF(xiaotai_expected_pump_start_fn), "pump layout");

/* Static boot providers table: ABI version/size prefix, fields, layout and alignment. */
CHECK_FIELD_TYPE(xiaotai_live_providers_t, version, uint16_t);
CHECK_FIELD_TYPE(xiaotai_live_providers_t, size, uint16_t);
CHECK_FIELD_TYPE(xiaotai_live_providers_t, prepare, xiaotai_expected_prepare_fn);
CHECK_FIELD_TYPE(xiaotai_live_providers_t, snapshot, xiaotai_live_snapshot_fn);
CHECK_FIELD_TYPE(xiaotai_live_providers_t, pump, xiaotai_live_pump_t);
CHECK(offsetof(xiaotai_live_providers_t, version) == 0 &&
      offsetof(xiaotai_live_providers_t, size) == 2 &&
      offsetof(xiaotai_live_providers_t, prepare) == ALIGNOF(xiaotai_expected_prepare_fn) &&
      offsetof(xiaotai_live_providers_t, snapshot) ==
          offsetof(xiaotai_live_providers_t, prepare) + sizeof(xiaotai_expected_prepare_fn) &&
      offsetof(xiaotai_live_providers_t, pump) ==
          offsetof(xiaotai_live_providers_t, snapshot) + sizeof(xiaotai_live_snapshot_fn) &&
      sizeof(xiaotai_live_providers_t) ==
          offsetof(xiaotai_live_providers_t, pump) + sizeof(xiaotai_live_pump_t) &&
      sizeof(xiaotai_live_providers_t) <= UINT16_MAX &&
      ALIGNOF(xiaotai_live_providers_t) == ALIGNOF(xiaotai_expected_prepare_fn), "providers layout");

typedef void (*xiaotai_expected_app_start_fn)(const char *, void (*)(void));
CHECK_EXPR_TYPE(&xiaotai_app_start, xiaotai_expected_app_start_fn);

/* Desktop console entry: build facts are values only, in one fixed layout. */
CHECK_FIELD_TYPE(xiaotai_app_info_t, heading, const char *);
CHECK_FIELD_TYPE(xiaotai_app_info_t, product, const char *);
CHECK_FIELD_TYPE(xiaotai_app_info_t, tier, const char *);
CHECK_FIELD_TYPE(xiaotai_app_info_t, interaction, const char *);
CHECK_FIELD_TYPE(xiaotai_app_info_t, board, const char *);
CHECK_FIELD_TYPE(xiaotai_app_info_t, board_title, const char *);
CHECK_FIELD_TYPE(xiaotai_app_info_t, board_revision, const char *);
CHECK_FIELD_TYPE(xiaotai_app_info_t, chip, const char *);
CHECK_FIELD_TYPE(xiaotai_app_info_t, version, const char *);
CHECK_FIELD_TYPE(xiaotai_app_info_t, build, uint32_t);
CHECK_FIELD_TYPE(xiaotai_app_info_t, needs, uint32_t);
CHECK(offsetof(xiaotai_app_info_t, heading) == 0 &&
      offsetof(xiaotai_app_info_t, build) == 9U * sizeof(const char *) &&
      sizeof(xiaotai_app_info_t) == 9U * sizeof(const char *) + 2U * sizeof(uint32_t), "app info layout");
CHECK(sizeof(struct xiaotai_app_info) == sizeof(xiaotai_app_info_t), "app info tag");
typedef int (*xiaotai_expected_app_run_console_fn)(const xiaotai_app_info_t *);
CHECK_EXPR_TYPE(&xiaotai_app_run_console, xiaotai_expected_app_run_console_fn);

/* Desk business boot assembly: two callbacks in, one chat entry out. */
typedef void (*xiaotai_expected_desk_say_fn)(const char *, void *);
typedef xiaotai_err_t (*xiaotai_expected_desk_publish_fn)(const char *, size_t, void *);
CHECK_FIELD_TYPE(xiaotai_desk_front_t, say, xiaotai_expected_desk_say_fn);
CHECK_FIELD_TYPE(xiaotai_desk_front_t, publish, xiaotai_expected_desk_publish_fn);
CHECK_FIELD_TYPE(xiaotai_desk_front_t, ctx, void *);
CHECK(sizeof(struct xiaotai_desk_front) == sizeof(xiaotai_expected_desk_say_fn) +
                                           sizeof(xiaotai_expected_desk_publish_fn) + sizeof(void *),
      "desk front layout");
CHECK_FIELD_TYPE(xiaotai_desk_chat_entry_t, name, const char *);
CHECK_FIELD_TYPE(xiaotai_desk_chat_entry_t, profile, const char *);
CHECK_FIELD_TYPE(xiaotai_desk_chat_entry_t, start, const char *);
CHECK(sizeof(struct xiaotai_desk_chat_entry) == 3U * sizeof(const char *), "desk chat entry layout");
typedef xiaotai_err_t (*xiaotai_expected_desk_start_fn)(const xiaotai_app_info_t *, const xiaotai_desk_front_t *,
                                                        xiaotai_desk_chat_entry_t *);
CHECK_EXPR_TYPE(&xiaotai_desk_assembly_start, xiaotai_expected_desk_start_fn);

/* Struct tag presence and single-shot install symbols. */
CHECK(sizeof(struct xiaotai_live_input) == sizeof(xiaotai_live_input_t), "input tag");
CHECK(sizeof(struct xiaotai_live_display) == sizeof(xiaotai_live_display_t), "display tag");
CHECK(sizeof(struct xiaotai_live_network) == sizeof(xiaotai_live_network_t), "network tag");
CHECK(sizeof(struct xiaotai_live_pump) == sizeof(xiaotai_live_pump_t), "pump tag");
CHECK(sizeof(struct xiaotai_live_providers) == sizeof(xiaotai_live_providers_t), "providers tag");
CHECK(sizeof(&xiaotai_live_ui_install) > 0, "ui install symbol");
CHECK(sizeof(&xiaotai_live_business_install) > 0, "business install symbol");

/* Exported provider symbols and exact signatures (must match providers table). */
CHECK_EXPR_TYPE(&xiaotai_hal_live_prepare, xiaotai_expected_prepare_fn);
CHECK_EXPR_TYPE(&xiaotai_net_live_snapshot, xiaotai_live_snapshot_fn);
CHECK_EXPR_TYPE(&xiaotai_net_live_snapshot, xiaotai_expected_snapshot_fn);
typedef xiaotai_err_t (*xiaotai_expected_profiles_fn)(xiaotai_ui_wifi_view_t *, xiaotai_ui_network_view_t *);
typedef xiaotai_err_t (*xiaotai_expected_row_fn)(uint64_t, uint16_t, xiaotai_ui_wifi_row_t *);
typedef xiaotai_err_t (*xiaotai_expected_submit_fn)(uint64_t, uint32_t, const xiaotai_ui_wifi_profile_t *);
typedef xiaotai_err_t (*xiaotai_expected_retry_fn)(void);
CHECK_EXPR_TYPE(&xiaotai_net_live_profiles, xiaotai_expected_profiles_fn);
CHECK_EXPR_TYPE(&xiaotai_net_live_profile_row, xiaotai_expected_row_fn);
CHECK_EXPR_TYPE(&xiaotai_net_live_profile_submit, xiaotai_expected_submit_fn);
CHECK_EXPR_TYPE(&xiaotai_net_live_retry, xiaotai_expected_retry_fn);
CHECK_EXPR_TYPE(&xiaotai_net_live_boot_wifi_saved, xiaotai_expected_saved_fn);
CHECK_EXPR_TYPE(&xiaotai_net_live_boot_network, xiaotai_expected_boot_network_fn);
CHECK(XIAOTAI_LIVE_BOOT_NET_PENDING == 0 && XIAOTAI_LIVE_BOOT_NET_SAVED == 1 &&
      XIAOTAI_LIVE_BOOT_NET_LAUNCHER == 2 && XIAOTAI_LIVE_BOOT_NET_IMPORTED == 3 &&
      XIAOTAI_LIVE_BOOT_NET_NONE == 4 && XIAOTAI_LIVE_BOOT_NET_ERROR == 5,
      "boot network source values");
#ifdef __cplusplus
extern "C" xiaotai_live_boot_network_t xiaotai_net_live_boot_network(void);
#endif
CHECK_EXPR_TYPE(&xiaotai_net_live_pump_get, xiaotai_expected_pump_get_fn);
CHECK(sizeof(&xiaotai_hal_live_prepare) > 0, "hal live prepare symbol");
CHECK(sizeof(&xiaotai_net_live_snapshot) > 0, "net live snapshot symbol");
CHECK(sizeof(&xiaotai_net_live_pump_get) > 0, "net live pump get symbol");

/* Exported production module/application descriptor providers and exact signatures. */
CHECK(sizeof(xiaotai_module_t) > 0, "framework module type visible");
CHECK(sizeof(xiaotai_application_t) > 0, "framework application type visible");
CHECK_EXPR_TYPE(&xiaotai_net_live_module, xiaotai_expected_net_live_module_fn);
CHECK_EXPR_TYPE(&xiaotai_live_ui_app, xiaotai_expected_live_ui_app_fn);
CHECK_EXPR_TYPE(&xiaotai_live_console_app, xiaotai_expected_live_console_app_fn);
CHECK(sizeof(&xiaotai_net_live_module) > 0, "net live module symbol");
CHECK(sizeof(&xiaotai_live_ui_app) > 0, "live ui app symbol");
CHECK(sizeof(&xiaotai_live_console_app) > 0, "live console app symbol");

/* Borrowed live video frame contract: fields, layout, source callbacks and wiring prototypes. */
CHECK_FIELD_TYPE(xiaotai_live_video_frame_t, pixels, const uint8_t *);
CHECK_FIELD_TYPE(xiaotai_live_video_frame_t, size, size_t);
CHECK_FIELD_TYPE(xiaotai_live_video_frame_t, width, uint16_t);
CHECK_FIELD_TYPE(xiaotai_live_video_frame_t, height, uint16_t);
CHECK_FIELD_TYPE(xiaotai_live_video_frame_t, stride_bytes, uint32_t);
CHECK_FIELD_TYPE(xiaotai_live_video_frame_t, rotation_deg, uint16_t);
CHECK_FIELD_TYPE(xiaotai_live_video_frame_t, swap_bytes, bool);
CHECK_FIELD_TYPE(xiaotai_live_video_frame_t, sequence, uint32_t);
CHECK_FIELD_TYPE(xiaotai_live_video_frame_t, token, void *);
CHECK(offsetof(xiaotai_live_video_frame_t, pixels) == 0 &&
      offsetof(xiaotai_live_video_frame_t, size) == sizeof(const uint8_t *) &&
      offsetof(xiaotai_live_video_frame_t, width) == sizeof(const uint8_t *) + sizeof(size_t) &&
      offsetof(xiaotai_live_video_frame_t, height) ==
          offsetof(xiaotai_live_video_frame_t, width) + 2U &&
      offsetof(xiaotai_live_video_frame_t, stride_bytes) ==
          offsetof(xiaotai_live_video_frame_t, width) + 4U &&
      offsetof(xiaotai_live_video_frame_t, rotation_deg) ==
          offsetof(xiaotai_live_video_frame_t, width) + 8U &&
      offsetof(xiaotai_live_video_frame_t, swap_bytes) ==
          offsetof(xiaotai_live_video_frame_t, width) + 10U &&
      offsetof(xiaotai_live_video_frame_t, sequence) ==
          offsetof(xiaotai_live_video_frame_t, width) + 12U &&
      offsetof(xiaotai_live_video_frame_t, token) ==
          offsetof(xiaotai_live_video_frame_t, width) + 16U &&
      sizeof(xiaotai_live_video_frame_t) ==
          offsetof(xiaotai_live_video_frame_t, token) + sizeof(void *) &&
      sizeof(struct xiaotai_live_video_frame) == sizeof(xiaotai_live_video_frame_t),
      "video frame layout");

CHECK_FIELD_TYPE(xiaotai_live_video_source_t, ctx, void *);
CHECK_FIELD_TYPE(xiaotai_live_video_source_t, acquire, xiaotai_expected_video_acquire_fn);
CHECK_FIELD_TYPE(xiaotai_live_video_source_t, release, xiaotai_expected_video_release_fn);
CHECK(offsetof(xiaotai_live_video_source_t, ctx) == 0 &&
      offsetof(xiaotai_live_video_source_t, acquire) == sizeof(void *) &&
      offsetof(xiaotai_live_video_source_t, release) ==
          sizeof(void *) + sizeof(xiaotai_expected_video_acquire_fn) &&
      sizeof(xiaotai_live_video_source_t) ==
          sizeof(void *) + sizeof(xiaotai_expected_video_acquire_fn) +
          sizeof(xiaotai_expected_video_release_fn) &&
      sizeof(struct xiaotai_live_video_source) == sizeof(xiaotai_live_video_source_t),
      "video source layout");

CHECK_TYPEDEF_TYPE(xiaotai_live_video_generation_fn, xiaotai_expected_video_generation_fn);
CHECK_EXPR_TYPE(&xiaotai_live_business_video_generation, xiaotai_expected_video_generation_fn);
CHECK_TYPEDEF_TYPE(xiaotai_live_video_copy_fn, xiaotai_expected_video_copy_fn);
CHECK_EXPR_TYPE(&xiaotai_live_surface_open, xiaotai_expected_surface_open_fn);
CHECK_EXPR_TYPE(&xiaotai_live_surface_close, xiaotai_expected_surface_close_fn);
CHECK_EXPR_TYPE(&xiaotai_live_ui_surface_uninstall, xiaotai_expected_surface_close_fn);
CHECK_EXPR_TYPE(&xiaotai_media_live_video_copy, xiaotai_expected_video_copy_fn);
CHECK_EXPR_TYPE(&xiaotai_live_ui_surface_install, xiaotai_expected_surface_install_fn);
CHECK_EXPR_TYPE(&xiaotai_live_video_ui_install, xiaotai_expected_video_ui_install_fn);
CHECK_EXPR_TYPE(&xiaotai_media_live_video_source_get, xiaotai_expected_media_video_source_get_fn);
CHECK_EXPR_TYPE(&xiaotai_hal_live_accel_borrow, xiaotai_expected_accel_loan_fn);
CHECK_EXPR_TYPE(&xiaotai_hal_live_accel_release, xiaotai_expected_accel_loan_fn);
CHECK(sizeof(&xiaotai_live_video_ui_install) > 0, "live video ui install symbol");
CHECK(sizeof(&xiaotai_media_live_video_source_get) > 0, "media live video source get symbol");
CHECK(sizeof(&xiaotai_hal_live_accel_borrow) > 0, "live accel borrow symbol");
CHECK(sizeof(&xiaotai_hal_live_accel_release) > 0, "live accel release symbol");

#ifdef __cplusplus
extern "C" {
#endif
/* Conflicting linkage or signatures must fail in a standalone unit. */
int xiaotai_live_surface_open(xiaotai_ui_surface_t *);
void xiaotai_live_surface_close(void);
void xiaotai_live_ui_surface_uninstall(void);
xiaotai_err_t xiaotai_live_business_video_generation(uint64_t, bool, uint64_t, uint64_t *);
xiaotai_err_t xiaotai_media_live_video_copy(
    uint64_t, const xiaotai_ui_surface_buffer_t *, uint8_t, bool, uint64_t *, bool *);
xiaotai_err_t xiaotai_live_ui_surface_install(
    const xiaotai_ui_surface_t *, xiaotai_expected_video_generation_fn, xiaotai_expected_video_copy_fn);
void xiaotai_app_start(const char *, void (*)(void));
int xiaotai_app_run_console(const xiaotai_app_info_t *);
xiaotai_err_t xiaotai_desk_assembly_start(const xiaotai_app_info_t *, const xiaotai_desk_front_t *,
                                          xiaotai_desk_chat_entry_t *);
xiaotai_err_t xiaotai_hal_live_prepare(uint32_t *, xiaotai_live_display_t *);
xiaotai_err_t xiaotai_net_live_snapshot(xiaotai_live_network_t *);
xiaotai_err_t xiaotai_net_live_profiles(xiaotai_ui_wifi_view_t *, xiaotai_ui_network_view_t *);
xiaotai_err_t xiaotai_net_live_profile_row(uint64_t, uint16_t, xiaotai_ui_wifi_row_t *);
xiaotai_err_t xiaotai_net_live_profile_submit(uint64_t, uint32_t, const xiaotai_ui_wifi_profile_t *);
xiaotai_err_t xiaotai_net_live_retry(void);
xiaotai_err_t xiaotai_net_live_pump_get(xiaotai_live_pump_t *);
xiaotai_err_t xiaotai_net_live_module(const char *, xiaotai_module_t *);
xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *);
xiaotai_err_t xiaotai_live_console_app(xiaotai_application_t *);
xiaotai_err_t xiaotai_hal_live_accel_borrow(xiaotai_hal_live_accel_t *);
xiaotai_err_t xiaotai_hal_live_accel_release(xiaotai_hal_live_accel_t *);
#ifdef __cplusplus
}
#endif
