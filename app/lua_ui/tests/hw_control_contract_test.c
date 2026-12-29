// SPDX-License-Identifier: MIT
#include "xiaotai/lua_ui.h"
#include "xiaotai/lua_ui.h"

#ifdef __cplusplus
#include <type_traits>
#define CHECK_TYPE(expr, type) static_assert(std::is_same<decltype(expr), type>::value, #expr)
#define CHECK static_assert
extern "C" {
#else
#define CHECK_TYPE(expr, type) _Static_assert(_Generic((expr), type: 1, default: 0), #expr)
#define CHECK _Static_assert
#endif

typedef xiaotai_hw_ctrl_cmd_t Command;
typedef xiaotai_hw_ctrl_ack_t Reply;
CHECK_TYPE(&lua_ui_has_hw_control, bool (*)(const lua_ui_t *));
CHECK_TYPE(&lua_ui_hw_control, bool (*)(void *, const Command *, Reply *));
bool lua_ui_has_hw_control(const lua_ui_t *);
bool lua_ui_hw_control(void *, const Command *, Reply *);

#ifdef __cplusplus
}
#endif

#ifdef XIAOTAI_HW_CTRL_CMD_ID
#error "the UI must not import the cloud command interface"
#endif
CHECK_TYPE(((Command *)0)->action, xiaotai_hw_ctrl_action_t);
CHECK_TYPE(((Command *)0)->seq, uint64_t);
CHECK_TYPE(((Command *)0)->ts_ms, uint64_t);
CHECK_TYPE(((Command *)0)->generation, uint64_t);
CHECK_TYPE(((Reply *)0)->generation, uint64_t);
CHECK_TYPE(((Reply *)0)->active, bool);
CHECK_TYPE(((Reply *)0)->ok, bool);
CHECK(XIAOTAI_HW_CTRL_MESSAGE_CHARS_MAX == 160U && sizeof(((Reply *)0)->message) == 641U,
      "160 Unicode scalars and terminator");
