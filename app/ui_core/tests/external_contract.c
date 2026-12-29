// SPDX-License-Identifier: MIT
#include "xiaotai/ui.h"
#include "xiaotai/key_gesture.h"

_Static_assert(XIAOTAI_KEY_ID_MAIN == 0 && XIAOTAI_KEY_ID_VOL_UP == 1 && XIAOTAI_KEY_ID_VOL_DOWN == 2 &&
               XIAOTAI_KEY_ID_PTT == 3 && XIAOTAI_KEY_ID_CALL == 4, "existing key ids");
_Static_assert(XIAOTAI_KEY_ID_AUX1 == 5 && XIAOTAI_KEY_ID_AUX2 == 6 && XIAOTAI_KEY_ID_COUNT == 7,
               "seven standard keys");
_Static_assert(sizeof(((xiaotai_key_gesture_state_t *)0)->slots) == 7U * sizeof(xiaotai_key_slot_t),
               "one slot per key");
_Static_assert(XIAOTAI_KEY_EVENTS_MAX >= XIAOTAI_KEY_ID_COUNT, "simultaneous key edges");

typedef xiaotai_err_t (*register_fn_t)(const xiaotai_ui_surface_t *, const xiaotai_ui_pointer_ops_t *);
typedef xiaotai_err_t (*step_fn_t)(size_t);
typedef xiaotai_err_t (*close_fn_t)(void);
typedef xiaotai_err_t (*read_fn_t)(void *, xiaotai_ui_pointer_sample_t *);
typedef void (*tap_fn_t)(int32_t);
typedef xiaotai_err_t (*tap_register_fn_t)(const char *, tap_fn_t);

_Static_assert(XIAOTAI_UI_EXTERNAL_MAX_READS == 8U, "pointer batch limit");
_Static_assert(_Generic(&xiaotai_ui_external_register, register_fn_t: 1, default: 0), "register");
_Static_assert(_Generic(&xiaotai_ui_external_step, step_fn_t: 1, default: 0), "step");
_Static_assert(_Generic(&xiaotai_ui_external_close, close_fn_t: 1, default: 0), "close");
_Static_assert(_Generic(((xiaotai_ui_pointer_ops_t *)0)->read, read_fn_t: 1, default: 0), "read");

_Static_assert(_Generic((xiaotai_ui_physical_tap_fn_t)0, tap_fn_t: 1, default: 0), "physical tap");
_Static_assert(_Generic(&xiaotai_ui_physical_tap_register, tap_register_fn_t: 1, default: 0), "tap register");

/* Unevaluated calls only. No provider or engine implementation is linked. */
extern const xiaotai_ui_surface_t surface;
xiaotai_err_t read_sample(void *ctx, xiaotai_ui_pointer_sample_t *out);
_Static_assert(_Generic(xiaotai_ui_external_register(
                           &surface, &(const xiaotai_ui_pointer_ops_t){.read = read_sample}),
                       xiaotai_err_t: 1, default: 0), "with pointer");
_Static_assert(_Generic(xiaotai_ui_external_register(&surface, NULL),
                       xiaotai_err_t: 1, default: 0), "without pointer");
_Static_assert(_Generic(xiaotai_ui_external_step(0), xiaotai_err_t: 1, default: 0), "no reads");
_Static_assert(_Generic(xiaotai_ui_external_step(XIAOTAI_UI_EXTERNAL_MAX_READS),
                       xiaotai_err_t: 1, default: 0), "full batch");
_Static_assert(_Generic(xiaotai_ui_external_close(), xiaotai_err_t: 1, default: 0), "close call");
