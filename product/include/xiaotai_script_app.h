#ifndef XIAOTAI_SCRIPT_APP_H
#define XIAOTAI_SCRIPT_APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    XAP_WIDTH = 304, XAP_HEIGHT = 192, XAP_ID_SIZE = 6, XAP_SAVE_WORDS = 4,
    XAP_INSTRUCTION_MAX = 192, XAP_PACKAGE_MAX = 12 + 8 * XAP_INSTRUCTION_MAX,
    XAP_DRAW_MAX = 32, XAP_DRAW_PIXELS_MAX = 2 * XAP_WIDTH * XAP_HEIGHT,
    XAP_REGISTERS = 29, XAP_STEP_US = 1500,
};

typedef struct {
    const uint8_t *code;
    uint16_t count;
    char id[XAP_ID_SIZE];
} xap_program_t;

typedef struct {
    int32_t registers[XAP_REGISTERS];
} xap_state_t;

typedef struct {
    int32_t x, y, tick, remote;
    bool connected;
} xap_input_t;

typedef struct {
    uint16_t x, y, w, h;
    uint32_t color;
    bool rounded;
} xap_shape_t;

typedef struct {
    xap_shape_t scene[XAP_DRAW_MAX];
    size_t count;
    int32_t message;
    bool send;
} xap_frame_t;

typedef uint64_t (*xap_clock_fn)(void *context);

/** The caller verifies the pinned digest and keeps bytes immutable while open. */
bool xap_open(xap_program_t *program, const uint8_t *bytes, size_t size);

typedef enum {
    XAP_STEP_OK,
    XAP_STEP_INVALID_PROGRAM,
    XAP_STEP_INSTRUCTION_BUDGET,
    XAP_STEP_SHAPE_BUDGET,
    XAP_STEP_PIXEL_BUDGET,
    XAP_STEP_CPU_BUDGET,
    XAP_STEP_WALL_BUDGET,
} xap_step_result_t;

typedef struct {
    unsigned instructions, shapes;
    uint32_t pixels;
    uint64_t wall_us, cpu_us;
    bool has_cpu;
} xap_step_stats_t;

/** Failed steps leave state untouched and clear the scene and outgoing flag.
 * Supply a per-task CPU clock only when preempted time is excluded. The wall
 * deadline still limits publication latency. Both clocks use microseconds. */
xap_step_result_t xap_step_diagnosed(const xap_program_t *program, xap_state_t *state,
                                    const xap_input_t *input, xap_frame_t *frame,
                                    xap_clock_fn wall, xap_clock_fn cpu, void *context,
                                    xap_step_stats_t *stats);

bool xap_step(const xap_program_t *program, xap_state_t *state,
              const xap_input_t *input, xap_frame_t *frame,
              xap_clock_fn clock, void *context);

#endif
