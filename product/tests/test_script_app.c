#include "xiaotai_script_app.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint64_t fake_time;
static bool delayed;

static uint64_t clock_us(void *context)
{
    (void)context;
    fake_time += delayed ? 2000 : 1;
    return fake_time;
}

static size_t read_package(const char *path, uint8_t *bytes)
{
    FILE *file = fopen(path, "rb");
    assert(file);
    size_t size = fread(bytes, 1, XAP_PACKAGE_MAX, file);
    assert(!ferror(file) && fgetc(file) == EOF);
    fclose(file);
    return size;
}

typedef struct {
    uint64_t wall, cpu, wall_delta, cpu_delta;
} clocks_t;

static uint64_t budget_wall(void *arg)
{
    clocks_t *clocks = arg;
    return clocks->wall += clocks->wall_delta;
}

static uint64_t budget_cpu(void *arg)
{
    clocks_t *clocks = arg;
    return clocks->cpu += clocks->cpu_delta;
}

static void assert_budget(xap_program_t *program, clocks_t clocks, xap_step_result_t reason,
                          unsigned instructions, unsigned shapes, unsigned pixels)
{
    xap_state_t state = {0}, before = state;
    const xap_input_t input = {.x = -1, .y = -1};
    xap_frame_t frame = {.count = 1, .send = true};
    xap_step_stats_t stats;
    assert(xap_step_diagnosed(program, &state, &input, &frame, budget_wall, budget_cpu,
                              &clocks, &stats) == reason);
    assert(stats.instructions == instructions && stats.shapes == shapes && stats.pixels == pixels);
    assert(stats.has_cpu);
    assert((stats.cpu_us >= XAP_STEP_US) == (reason == XAP_STEP_CPU_BUDGET));
    assert((stats.wall_us >= XAP_STEP_US) == (reason == XAP_STEP_WALL_BUDGET));
    assert(!frame.count && !frame.send && !memcmp(&before, &state, sizeof(state)));
}

static void test_budgets(void)
{
    uint8_t code[2 + XAP_DRAW_MAX + 1][8] = {
        {1, 2, 0, 0, 1}, {1, 3, 0, 0, 1},
    };
    for (unsigned i = 2; i < sizeof(code) / sizeof(*code); i++) code[i][0] = 10;
    xap_program_t p = {0};
    assert_budget(&p, (clocks_t){0}, XAP_STEP_INVALID_PROGRAM, 0, 0, 0);
    p.code = &code[0][0];
    p.count = XAP_INSTRUCTION_MAX + 1;
    assert_budget(&p, (clocks_t){0}, XAP_STEP_INSTRUCTION_BUDGET, 0, 0, 0);
    // The public loader rejects this backward jump. The runtime limit still
    // bounds a damaged in-memory program even if validation was bypassed.
    const uint8_t loop[] = {9, 0, 0, 0, 0, 0, 0, 0};
    p.code = loop;
    p.count = 1;
    assert_budget(&p, (clocks_t){0}, XAP_STEP_INSTRUCTION_BUDGET, XAP_INSTRUCTION_MAX, 0, 0);
    const uint8_t bad_opcode[] = {255, 0, 0, 0, 0, 0, 0, 0};
    p.code = bad_opcode;
    assert_budget(&p, (clocks_t){0}, XAP_STEP_INVALID_PROGRAM, 1, 0, 0);
    p.code = &code[0][0];
    p.count = sizeof(code) / sizeof(*code);
    assert_budget(&p, (clocks_t){0}, XAP_STEP_SHAPE_BUDGET, 35, 33, 33);
    code[0][4] = 48;
    code[0][5] = 1;
    code[1][4] = 192;
    p.count = 5;
    assert_budget(&p, (clocks_t){0}, XAP_STEP_PIXEL_BUDGET, 5, 3, 3 * XAP_WIDTH * XAP_HEIGHT);
    assert_budget(&p, (clocks_t){.wall_delta = 1500, .cpu_delta = 1}, XAP_STEP_WALL_BUDGET, 0, 0, 0);
    assert_budget(&p, (clocks_t){.wall_delta = 1, .cpu_delta = 1500}, XAP_STEP_CPU_BUDGET, 0, 0, 0);
    // A working SEND followed by a final wall miss must not publish.
    const uint8_t send[] = {12, 0, 0, 0, 0, 0, 0, 0};
    p.code = send;
    p.count = 1;
    xap_state_t state = {0};
    const xap_input_t input = {.connected = true, .x = -1, .y = -1};
    xap_frame_t frame;
    clocks_t clocks = {.wall_delta = 750};
    xap_step_stats_t stats;
    assert(xap_step_diagnosed(&p, &state, &input, &frame, budget_wall, NULL, &clocks,
                              &stats) == XAP_STEP_WALL_BUDGET);
    assert(stats.instructions == 1 && !stats.has_cpu && !frame.send && !frame.count);

}

int main(int argc, char **argv)
{
    assert(argc == 3);
    test_budgets();
    uint8_t blocks[XAP_PACKAGE_MAX], aquarium[XAP_PACKAGE_MAX];
    size_t block_size = read_package(argv[1], blocks);
    size_t aquarium_size = read_package(argv[2], aquarium);
    xap_program_t program;
    xap_state_t state = {0};
    xap_frame_t frame = {0};
    xap_input_t input = {.x = -1, .y = -1};
    assert(xap_open(&program, blocks, block_size));
    assert(!memcmp(program.id, "blocks", 6));
    assert(xap_step(&program, &state, &input, &frame, clock_us, NULL));
    size_t block_count = frame.count;
    assert(block_count >= 2);
    input.x = 121;
    input.y = 47;
    assert(xap_step(&program, &state, &input, &frame, clock_us, NULL));
    assert(frame.scene[1].x == 121 && frame.scene[1].y == 47);

    assert(xap_open(&program, aquarium, aquarium_size));
    memset(&state, 0, sizeof(state));
    input.x = input.y = -1;
    assert(xap_step(&program, &state, &input, &frame, clock_us, NULL));
    assert(frame.count > block_count);
    size_t home_count = frame.count;
    input.x = 121;
    input.y = 47;
    assert(xap_step(&program, &state, &input, &frame, clock_us, NULL));
    assert(frame.count > home_count && state.registers[0] == 0 && !frame.send);
    input.x = input.y = -1;
    for (int i = 0; i < 40; ++i) {
        input.tick++;
        assert(xap_step(&program, &state, &input, &frame, clock_us, NULL));
    }
    assert(state.registers[0] == 1 && frame.count == home_count);
    xap_state_t restarted = {0};
    memcpy(restarted.registers, state.registers, sizeof(int32_t) * XAP_SAVE_WORDS);
    input.connected = true;
    input.remote = 150;
    assert(xap_step(&program, &restarted, &input, &frame, clock_us, NULL));
    assert(restarted.registers[0] == 1 && frame.count > home_count && frame.send);
    delayed = true;
    xap_state_t before = restarted;
    assert(!xap_step(&program, &restarted, &input, &frame, clock_us, NULL));
    assert(!memcmp(&before, &restarted, sizeof(before)));
    assert(!frame.count && !frame.send);

    delayed = false;
    uint8_t flood[] = {
        'X','A','P','1','a','l','l','r','e','d',5,0,
        1, 2, 0, 0, 48, 1, 0, 0, /* width 304 */
        1, 3, 0, 0, 192, 0, 0, 0,
        10, 0, 0, 0, 0, 0, 0, 0,
        10, 0, 0, 0, 0, 0, 0, 0,
        10, 0, 0, 0, 0, 0, 0, 0,
    };
    assert(xap_open(&program, flood, sizeof(flood)));
    memset(&state, 0, sizeof(state));
    assert(!xap_step(&program, &state, &input, &frame, clock_us, NULL));
    assert(!frame.count && !frame.send && state.registers[2] == 0);

    assert(!xap_open(&program, aquarium, aquarium_size - 1));
    aquarium[12] = 255;
    assert(!xap_open(&program, aquarium, aquarium_size));
    assert(xap_open(&program, blocks, block_size));
    blocks[12] = 9; /* An unconditional backward branch. */
    memset(&blocks[13], 0, 7);
    assert(!xap_open(&program, blocks, block_size));
    printf("XAP state %zu bytes, frame %zu bytes, packages %zu/%zu bytes\n",
           sizeof(state), sizeof(frame), block_size, aquarium_size);
}
