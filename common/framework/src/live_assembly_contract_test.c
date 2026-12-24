// SPDX-License-Identifier: MIT
/* Compile only. Both M33 audits discover this unit via common/framework/src. */
#include "xiaotai/app_start.h"
#include "xiaotai/live_assembly.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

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
typedef xiaotai_err_t (*xiaotai_expected_pump_start_fn)(uint64_t, uint8_t, uint8_t);
typedef xiaotai_err_t (*xiaotai_expected_pump_stop_fn)(uint64_t);
typedef xiaotai_err_t (*xiaotai_expected_prepare_fn)(uint32_t *, xiaotai_live_display_t *);
typedef xiaotai_err_t (*xiaotai_expected_pump_get_fn)(xiaotai_live_pump_t *);
typedef xiaotai_err_t (*xiaotai_expected_net_live_module_fn)(const char *, xiaotai_module_t *);
typedef xiaotai_err_t (*xiaotai_expected_live_ui_app_fn)(xiaotai_application_t *);
typedef xiaotai_err_t (*xiaotai_expected_live_console_app_fn)(xiaotai_application_t *);

/* Conflicting types or missing C linkage must fail in a standalone unit. */
xiaotai_err_t xiaotai_live_ui_install(const xiaotai_live_display_t *);
xiaotai_err_t xiaotai_live_business_install(xiaotai_live_snapshot_fn, const xiaotai_live_pump_t *);
#ifdef __cplusplus
}
#endif

/* Contract version and text buffer bounds. */
CHECK(XIAOTAI_LIVE_ASSEMBLY_VERSION == 1U, "assembly version");
CHECK(XIAOTAI_LIVE_SETUP_NAME_MAX == 33U, "setup name max");
CHECK(XIAOTAI_LIVE_SETUP_ADDRESS_MAX == 48U, "setup address max");

/* Neutral key edge bits for xiaotai_live_input_t.keys. */
CHECK(XIAOTAI_LIVE_KEY_PRESSED == (1U << 5), "key pressed bit");
CHECK(XIAOTAI_LIVE_KEY_RELEASED == (1U << 6), "key released bit");
CHECK(XIAOTAI_LIVE_KEY_VOL_UP_PRESSED == (1U << 7), "vol up pressed bit");
CHECK(XIAOTAI_LIVE_KEY_VOL_UP_RELEASED == (1U << 8), "vol up released bit");
CHECK(XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED == (1U << 9), "vol down pressed bit");
CHECK(XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED == (1U << 10), "vol down released bit");
CHECK((XIAOTAI_LIVE_KEY_PRESSED & XIAOTAI_LIVE_KEY_RELEASED) == 0U, "key bits disjoint");
CHECK((XIAOTAI_LIVE_KEY_VOL_UP_PRESSED & XIAOTAI_LIVE_KEY_VOL_UP_RELEASED) == 0U,
      "vol up key bits disjoint");
CHECK((XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED & XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED) == 0U,
      "vol down key bits disjoint");
CHECK(((XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_RELEASED) &
       (XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_UP_RELEASED |
        XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED)) == 0U,
      "main and volume key bits disjoint");
CHECK(((XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_UP_RELEASED) &
       (XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED)) == 0U,
      "vol up and vol down key bits disjoint");
CHECK(XIAOTAI_LIVE_KEY_PRESSED != 0U && XIAOTAI_LIVE_KEY_RELEASED != 0U &&
      XIAOTAI_LIVE_KEY_VOL_UP_PRESSED != 0U && XIAOTAI_LIVE_KEY_VOL_UP_RELEASED != 0U &&
      XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED != 0U && XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED != 0U,
      "key bits nonzero");
CHECK((XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_RELEASED) == ((1U << 5) | (1U << 6)),
      "key bits mask");
CHECK((XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_RELEASED |
       XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_UP_RELEASED |
       XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED) ==
          ((1U << 5) | (1U << 6) | (1U << 7) | (1U << 8) | (1U << 9) | (1U << 10)),
      "all key bits mask");
CHECK((~XIAOTAI_LIVE_KEY_PRESSED) > 0 && (~XIAOTAI_LIVE_KEY_RELEASED) > 0 &&
      (~XIAOTAI_LIVE_KEY_VOL_UP_PRESSED) > 0 && (~XIAOTAI_LIVE_KEY_VOL_UP_RELEASED) > 0 &&
      (~XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED) > 0 && (~XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED) > 0,
      "key bits unsigned");
CHECK(sizeof(XIAOTAI_LIVE_KEY_PRESSED) <= sizeof(((xiaotai_live_input_t *)0)->keys) &&
      sizeof(XIAOTAI_LIVE_KEY_RELEASED) <= sizeof(((xiaotai_live_input_t *)0)->keys) &&
      sizeof(XIAOTAI_LIVE_KEY_VOL_UP_PRESSED) <= sizeof(((xiaotai_live_input_t *)0)->keys) &&
      sizeof(XIAOTAI_LIVE_KEY_VOL_UP_RELEASED) <= sizeof(((xiaotai_live_input_t *)0)->keys) &&
      sizeof(XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED) <= sizeof(((xiaotai_live_input_t *)0)->keys) &&
      sizeof(XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED) <= sizeof(((xiaotai_live_input_t *)0)->keys),
      "key bits fit keys mask");
CHECK((uint32_t)(XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_RELEASED |
                 XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_UP_RELEASED |
                 XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED) ==
          (XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_RELEASED |
           XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_UP_RELEASED |
           XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED),
      "key bits exact in uint32_t");
CHECK_EXPR_TYPE(((xiaotai_live_input_t *)0)->keys | XIAOTAI_LIVE_KEY_PRESSED |
                    XIAOTAI_LIVE_KEY_RELEASED | XIAOTAI_LIVE_KEY_VOL_UP_PRESSED |
                    XIAOTAI_LIVE_KEY_VOL_UP_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED |
                    XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED,
                uint32_t);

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
CHECK(offsetof(xiaotai_live_display_t, width) == 0 &&
      offsetof(xiaotai_live_display_t, height) == 2 &&
      offsetof(xiaotai_live_display_t, strip_rows) == 4 &&
      offsetof(xiaotai_live_display_t, swap_bytes) == 6 &&
      offsetof(xiaotai_live_display_t, present) == 8 &&
      offsetof(xiaotai_live_display_t, poll) == 8 + sizeof(xiaotai_expected_present_fn) &&
      sizeof(xiaotai_live_display_t) == 8 + sizeof(xiaotai_expected_present_fn) +
                                        sizeof(xiaotai_expected_poll_fn) &&
      ALIGNOF(xiaotai_live_display_t) == ALIGNOF(xiaotai_expected_present_fn), "display layout");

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

#ifdef __cplusplus
extern "C" {
#endif
/* Conflicting linkage or signatures must fail in a standalone unit. */
void xiaotai_app_start(const char *, void (*)(void));
xiaotai_err_t xiaotai_hal_live_prepare(uint32_t *, xiaotai_live_display_t *);
xiaotai_err_t xiaotai_net_live_snapshot(xiaotai_live_network_t *);
xiaotai_err_t xiaotai_net_live_pump_get(xiaotai_live_pump_t *);
xiaotai_err_t xiaotai_net_live_module(const char *, xiaotai_module_t *);
xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *);
xiaotai_err_t xiaotai_live_console_app(xiaotai_application_t *);
#ifdef __cplusplus
}
#endif
