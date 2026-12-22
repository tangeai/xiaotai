// SPDX-License-Identifier: MIT
/* xiaotai/hal.h over a stub board (xiaotai/board_ops.h): bring-up once and
 * remembered, queries gated until it succeeded, roles, output claims, needs
 * derived from the parts and the capability check that stops on a missing
 * part. Built twice: HAL_TEST_FAIL makes the board's init() fail. */
#include "xiaotai/board_ops.h"
#include "xiaotai/hal.h"
#include "xiaotai/hal_audio_aec.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int s_init_calls;
static int s_nested_result = -2;
static const xiaotai_display_t *s_display_during_init = (const xiaotai_display_t *)1;

static const xiaotai_audio_input_t s_mic = {.desc = {.encoding = XIAOTAI_CODEC_PCM16, .rate_hz = 16000, .channels = 1}};
static const xiaotai_audio_output_t s_speaker = {.desc = {.encoding = XIAOTAI_CODEC_PCM16, .rate_hz = 16000}};
static const xiaotai_display_t s_screen = {.desc = {.width = 480, .height = 480, .touch = true}};
static const xiaotai_input_t s_inputs[] = {
    {.desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "main"}},
    {.desc = {.kind = XIAOTAI_INPUT_SLIDER, .role = "volume"}},
};
static const xiaotai_output_t s_outputs[] = {
    {.desc = {.kind = XIAOTAI_OUTPUT_LIGHT, .role = "status"}},
    {.desc = {.kind = XIAOTAI_OUTPUT_RELAY, .role = "door.front"}},
};
static const xiaotai_measurement_t s_room = {.desc = {.kind = XIAOTAI_MEASURE_TEMPERATURE, .role = "room"}};

static xiaotai_err_t board_init(void *ctx)
{
    assert(ctx == &s_init_calls);
    ++s_init_calls;
    /* Re-entry and queries while the bring-up runs. */
    s_nested_result = xiaotai_hal_init();
    s_display_during_init = xiaotai_hal_display(0);
#ifdef HAL_TEST_FAIL
    return XIAOTAI_FAIL;
#else
    return XIAOTAI_OK;
#endif
}

static const xiaotai_audio_input_t *board_mic(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? &s_mic : NULL;
}

static const xiaotai_audio_output_t *board_speaker(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? &s_speaker : NULL;
}

static const xiaotai_display_t *board_display(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? &s_screen : NULL;
}

static const xiaotai_input_t *board_input(void *ctx, size_t index)
{
    (void)ctx;
    return index < sizeof(s_inputs) / sizeof(s_inputs[0]) ? &s_inputs[index] : NULL;
}

static const xiaotai_output_t *board_output(void *ctx, size_t index)
{
    (void)ctx;
    return index < sizeof(s_outputs) / sizeof(s_outputs[0]) ? &s_outputs[index] : NULL;
}

static const xiaotai_measurement_t *board_measurement(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? &s_room : NULL;
}

static void board_report(void *ctx, xiaotai_hal_write_fn_t write, void *write_ctx)
{
    (void)ctx;
    write(write_ctx, "pmu=ok");
    write(write_ctx, "i2c0=idle");
}

static const xiaotai_board_ops_t s_board = {
    .identity = {.model = "test-board", .revision = "v1"},
    .init = board_init,
    .audio_input = board_mic,
    .audio_output = board_speaker,
    .display = board_display,
    .input = board_input,
    .output = board_output,
    /* No camera and no network: the capability check must notice. */
    .measurement = board_measurement,
    .report = board_report,
    .ctx = &s_init_calls,
};

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }

static int s_lines;
static void count_line(void *ctx, const char *line)
{
    assert(ctx == &s_lines && line && *line);
    ++s_lines;
}

static void before_init(void)
{
    xiaotai_board_identity_t identity = {0};
    xiaotai_hal_identity(&identity);
    assert(identity.model && strcmp(identity.model, "test-board") == 0);
    xiaotai_hal_identity(NULL);
    assert(!xiaotai_hal_audio_input(0) && !xiaotai_hal_display(0) && !xiaotai_hal_input_by_role("main"));
    xiaotai_hal_report(count_line, &s_lines);
    assert(s_lines == 0);
    assert(xiaotai_hal_needs() == 0);
    uint32_t missing = 0;
    assert(xiaotai_hal_require(XIAOTAI_NEED_DISPLAY, &missing) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(missing == XIAOTAI_NEED_DISPLAY);
    assert(xiaotai_hal_require(0, &missing) == XIAOTAI_OK && missing == 0);
}

static void claims(void)
{
    static xiaotai_output_claim_t bad = {.family = "door.front", .owner = "lock"};
    static xiaotai_output_claim_t empty_owner = {.family = "door", .owner = ""};
    static xiaotai_output_claim_t door = {.family = "door", .owner = "lock"};
    static xiaotai_output_claim_t again = {.family = "door", .owner = "lock"};
    static xiaotai_output_claim_t rival = {.family = "door", .owner = "alarm"};
    assert(xiaotai_hal_output_claim(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_output_claim(&bad) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_output_claim(&empty_owner) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_output_claim(&door) == XIAOTAI_OK);
    assert(xiaotai_hal_output_claim(&again) == XIAOTAI_OK);
    assert(xiaotai_hal_output_claim(&rival) == XIAOTAI_ERR_INVALID_STATE);
    assert(strcmp(xiaotai_hal_output_owner(&s_outputs[1]), "lock") == 0);
    assert(xiaotai_hal_output_owner(&s_outputs[0]) == NULL);
    assert(xiaotai_hal_output_owner(NULL) == NULL);
}

#ifndef HAL_TEST_FAIL
static void ready(void)
{
    assert(xiaotai_hal_audio_input(0) == &s_mic && !xiaotai_hal_audio_input(1));
    assert(xiaotai_hal_audio_output(0) == &s_speaker);
    assert(xiaotai_hal_display(0) == &s_screen);
    assert(!xiaotai_hal_camera(0) && !xiaotai_hal_network(0));
    assert(xiaotai_hal_input_by_role("main") == &s_inputs[0]);
    assert(xiaotai_hal_input_by_role("volume") == &s_inputs[1]);
    assert(xiaotai_hal_input_by_role("absent") == NULL && xiaotai_hal_input_by_role(NULL) == NULL);
    assert(xiaotai_hal_output_by_role("door.front") == &s_outputs[1]);
    assert(xiaotai_hal_measurement_by_role("room") == &s_room);

    const uint32_t expected = XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_PCM_IN | XIAOTAI_NEED_AUDIO_OUT |
                              XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_TOUCH | XIAOTAI_NEED_KEY | XIAOTAI_NEED_LIGHT |
                              XIAOTAI_NEED_RELAY | XIAOTAI_NEED_DOOR_LOCK;
    assert(xiaotai_hal_needs() == expected);

    uint32_t missing = 1;
    assert(xiaotai_hal_require(XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_AUDIO_IN, &missing) == XIAOTAI_OK && missing == 0);
    /* A product that needs a camera and a network on this board stops here. */
    assert(xiaotai_hal_require(XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_CAMERA | XIAOTAI_NEED_NETWORK, &missing) ==
           XIAOTAI_ERR_NOT_SUPPORTED);
    assert(missing == (XIAOTAI_NEED_CAMERA | XIAOTAI_NEED_NETWORK));
    assert(xiaotai_hal_require(XIAOTAI_NEED_CAMERA, NULL) == XIAOTAI_ERR_NOT_SUPPORTED);

    xiaotai_hal_report(count_line, &s_lines);
    assert(s_lines == 2);
    xiaotai_hal_report(NULL, NULL);
}
#else
static void failed(void)
{
    assert(!xiaotai_hal_audio_input(0) && !xiaotai_hal_display(0) && !xiaotai_hal_output_by_role("door.front"));
    assert(xiaotai_hal_needs() == 0);
    xiaotai_hal_report(count_line, &s_lines);
    assert(s_lines == 0);
    xiaotai_board_identity_t identity = {0};
    xiaotai_hal_identity(&identity);
    assert(strcmp(identity.model, "test-board") == 0);
}
#endif

int main(void)
{
    before_init();
#ifdef HAL_TEST_FAIL
    const xiaotai_err_t expected = XIAOTAI_FAIL;
#else
    const xiaotai_err_t expected = XIAOTAI_OK;
#endif
    assert(xiaotai_hal_init() == expected);
    assert(s_init_calls == 1);
    assert(s_nested_result == XIAOTAI_ERR_INVALID_STATE);
    assert(s_display_during_init == NULL);
    assert(xiaotai_hal_init() == expected && s_init_calls == 1);
#ifdef HAL_TEST_FAIL
    failed();
#else
    ready();
#endif
    /* The ordinary host build must never advertise the test backend. */
    const xiaotai_hal_audio_aec_config_t config = {16000, 16};
    xiaotai_hal_audio_aec_caps_t caps;
    xiaotai_hal_audio_aec_t *stream = (xiaotai_hal_audio_aec_t *)1;
    const int unavailable = expected == XIAOTAI_OK ? XIAOTAI_ERR_NOT_SUPPORTED : XIAOTAI_ERR_INVALID_STATE;
    assert(xiaotai_hal_audio_aec_query(&config, &caps) == unavailable);
    assert(xiaotai_hal_audio_aec_open(&config, &stream) == unavailable && !stream);
    claims();
    puts("hal: ok");
    return 0;
}
