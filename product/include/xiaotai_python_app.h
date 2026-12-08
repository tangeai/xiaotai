#ifndef XIAOTAI_PYTHON_APP_H
#define XIAOTAI_PYTHON_APP_H
#include "xiaotai_script_host.h"

lua_app_result_t python_app_open(void *arena, void *stack_top, const lua_app_package_t *package,
                                 lua_app_clock_t clock, void *context, script_load_stats_t *stats);
void python_app_set_stack_top(void *top);
lua_app_result_t python_app_step(const lua_app_input_t *input,
                                const int32_t saved[LUA_APP_SAVE_WORDS],lua_app_frame_t *out,
                                script_load_stats_t *budget);
void python_app_close(void);
size_t python_app_peak(void);
size_t python_app_used(void);
#endif
