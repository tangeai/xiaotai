#include "xiaotai_script_app.h"

#include <limits.h>
#include <string.h>

enum {
    SET = 1, COPY, ADD, ADD_IMMEDIATE, DIVIDE, MODULO, IF_LESS, IF_EQUAL,
    JUMP, RECTANGLE, ROUNDED, SEND, MINIMUM,
    INPUT_X = 24, INPUT_Y, INPUT_TICK, INPUT_CONNECTED, INPUT_REMOTE,
};

static int32_t immediate(const uint8_t *op)
{
    uint32_t word = (uint32_t)op[4] | ((uint32_t)op[5] << 8) |
                    ((uint32_t)op[6] << 16) | ((uint32_t)op[7] << 24);
    return word <= INT32_MAX ? (int32_t)word : -1 - (int32_t)(UINT32_MAX - word);
}

bool xap_open(xap_program_t *program, const uint8_t *bytes, size_t size)
{
    *program = (xap_program_t){0};
    if (size < 12 || size > XAP_PACKAGE_MAX || memcmp(bytes, "XAP1", 4)) return false;
    uint16_t count = bytes[10] | ((uint16_t)bytes[11] << 8);
    if (!count || size != 12U + 8U * count) return false;
    for (unsigned i = 4; i < 10; i++) {
        if (bytes[i] < 'a' || bytes[i] > 'z') return false;
    }
    const uint8_t *code = bytes + 12;
    for (unsigned i = 0; i < count; i++) {
        const uint8_t *op = code + 8 * i;
        uint8_t a = op[1], b = op[2], c = op[3];
        int32_t value = immediate(op);
        if (a >= XAP_REGISTERS || b >= XAP_REGISTERS || c >= XAP_REGISTERS) return false;
        switch (op[0]) {
        case SET: case COPY: case ADD: case ADD_IMMEDIATE: case MINIMUM:
            if (a >= INPUT_X) return false;
            break;
        case DIVIDE: case MODULO:
            if (a >= INPUT_X || value <= 0) return false;
            break;
        case IF_LESS: case IF_EQUAL: case JUMP:
            if (value <= (int32_t)i || value > count) return false;
            break;
        case RECTANGLE: case ROUNDED:
            if (a + 3 >= XAP_REGISTERS || value < 0 || value > 0xffffff) return false;
            break;
        case SEND:
            break;
        default:
            return false;
        }
    }
    program->code = code;
    program->count = count;
    memcpy(program->id, bytes + 4, XAP_ID_SIZE);
    return true;
}

static int32_t add(int32_t a, int32_t b)
{
    if (b > 0 && a > INT32_MAX - b) return INT32_MAX;
    if (b < 0 && a < INT32_MIN - b) return INT32_MIN;
    return a + b;
}

static int32_t clip(int32_t coordinate, int32_t limit)
{
    if (coordinate < 0) return 0;
    return coordinate < limit ? coordinate : limit;
}

static xap_step_result_t draw(xap_frame_t *frame, const int32_t *r, uint32_t color, bool rounded,
                              xap_step_stats_t *stats)
{
    int32_t left = clip(r[0], XAP_WIDTH), top = clip(r[1], XAP_HEIGHT);
    int32_t right = clip(add(r[0], r[2]), XAP_WIDTH);
    int32_t bottom = clip(add(r[1], r[3]), XAP_HEIGHT);
    if (left >= right || top >= bottom) return XAP_STEP_OK;
    ++stats->shapes;
    stats->pixels += (right - left) * (bottom - top);
    if (stats->shapes > XAP_DRAW_MAX) return XAP_STEP_SHAPE_BUDGET;
    if (stats->pixels > XAP_DRAW_PIXELS_MAX) return XAP_STEP_PIXEL_BUDGET;
    frame->scene[frame->count++] = (xap_shape_t){
        .x = left, .y = top, .w = right - left, .h = bottom - top,
        .color = color, .rounded = rounded,
    };
    return XAP_STEP_OK;
}

static xap_step_result_t step_deadline(xap_step_stats_t *stats, xap_clock_fn wall, xap_clock_fn cpu,
                                       void *context, uint64_t wall_start, uint64_t cpu_start)
{
    if (cpu) stats->cpu_us = cpu(context) - cpu_start;
    stats->wall_us = wall(context) - wall_start;
    if (cpu && stats->cpu_us >= XAP_STEP_US) return XAP_STEP_CPU_BUDGET;
    if (stats->wall_us >= XAP_STEP_US) return XAP_STEP_WALL_BUDGET;
    return XAP_STEP_OK;
}

xap_step_result_t xap_step_diagnosed(const xap_program_t *program, xap_state_t *state,
                                    const xap_input_t *input, xap_frame_t *frame,
                                    xap_clock_fn wall, xap_clock_fn cpu, void *context,
                                    xap_step_stats_t *stats)
{
    const uint64_t wall_start = wall(context);
    const uint64_t cpu_start = cpu ? cpu(context) : 0;
    *stats = (xap_step_stats_t){.has_cpu = cpu != NULL};
    frame->count = 0;
    frame->send = false;
    if (!program->code || !program->count) return XAP_STEP_INVALID_PROGRAM;
    if (program->count > XAP_INSTRUCTION_MAX) return XAP_STEP_INSTRUCTION_BUDGET;

    xap_state_t next = *state;
    int32_t *r = next.registers;
    r[INPUT_X] = input->x;
    r[INPUT_Y] = input->y;
    r[INPUT_TICK] = input->tick;
    r[INPUT_CONNECTED] = input->connected;
    r[INPUT_REMOTE] = input->connected ? input->remote : -1;
    xap_step_result_t result;
    for (unsigned pc = 0; pc < program->count;) {
        if (stats->instructions == XAP_INSTRUCTION_MAX) {
            result = XAP_STEP_INSTRUCTION_BUDGET;
            goto work_limit;
        }
        if ((stats->instructions & 7U) == 0) {
            result = step_deadline(stats, wall, cpu, context, wall_start, cpu_start);
            if (result != XAP_STEP_OK) goto failed;
        }
        ++stats->instructions;
        const uint8_t *op = program->code + 8 * pc++;
        unsigned a = op[1], b = op[2], c = op[3];
        int32_t value = immediate(op);
        switch (op[0]) {
        case SET: r[a] = value; break;
        case COPY: r[a] = r[b]; break;
        case ADD: r[a] = add(r[b], r[c]); break;
        case ADD_IMMEDIATE: r[a] = add(r[b], value); break;
        case DIVIDE: r[a] = r[b] / value; break;
        case MODULO: r[a] = r[b] % value; break;
        case IF_LESS: if (r[a] < r[b]) pc = (unsigned)value; break;
        case IF_EQUAL: if (r[a] == r[b]) pc = (unsigned)value; break;
        case JUMP: pc = (unsigned)value; break;
        case RECTANGLE: case ROUNDED:
            result = draw(frame, r + a, (uint32_t)value, op[0] == ROUNDED, stats);
            if (result != XAP_STEP_OK) goto work_limit;
            break;
        case SEND:
            if (input->connected) {
                frame->send = true;
                frame->message = r[a];
            }
            break;
        case MINIMUM: r[a] = r[b] < r[c] ? r[b] : r[c]; break;
        default:
            result = XAP_STEP_INVALID_PROGRAM;
            goto work_limit;
        }
    }
    result = step_deadline(stats, wall, cpu, context, wall_start, cpu_start);
    if (result != XAP_STEP_OK) goto failed;
    *state = next;
    return XAP_STEP_OK;

work_limit:
    (void)step_deadline(stats, wall, cpu, context, wall_start, cpu_start);
failed:
    frame->count = 0;
    frame->send = false;
    return result;
}

bool xap_step(const xap_program_t *program, xap_state_t *state,
              const xap_input_t *input, xap_frame_t *frame,
              xap_clock_fn clock, void *context)
{
    xap_step_stats_t stats;
    return xap_step_diagnosed(program, state, input, frame, clock, NULL, context, &stats) == XAP_STEP_OK;
}
