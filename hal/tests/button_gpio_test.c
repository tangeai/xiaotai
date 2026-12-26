// SPDX-License-Identifier: MIT
/* Host ASan+UBSan+LSan tests for portable L5 button_gpio adapter
 * (hal/adapters/button_gpio.c) over unified L7 GPIO 1.1 (XIAOTAI_CHIP_GPIO). */
/* The test drives the two threads through assertions, even in Release. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bus_host.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/drivers/button_gpio.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/gpio.h"

extern void xiaotai_button_gpio_test_reset(void);
extern void xiaotai_button_gpio_test_set_query(xiaotai_chip_query_t fn);
extern void xiaotai_button_gpio_test_set_time(int64_t (*fn)(void));

static int64_t s_now_us = 1000000;
static int64_t fake_time_us(void) { return s_now_us; }

/* --------------------------------------------------- mock GPIO capability */

struct mock_gpio_handle {
    uint32_t pin;
    uint32_t dir;
    bool open;
};

static struct mock_gpio_handle s_mock_handle;
static uint32_t s_mock_close_calls;
static unsigned s_mock_reads;
static xiaotai_err_t s_mock_open_rc = XIAOTAI_OK;
static bool s_mock_open_leaks_handle;
static xiaotai_err_t s_mock_read_rc = XIAOTAI_OK;
static uint32_t s_mock_read_level = 1U;

static xiaotai_err_t mock_open(uint32_t pin, uint32_t dir, uint32_t initial,
                               uint32_t timeout_ms, xiaotai_gpio_t **out)
{
    (void)timeout_ms;
    assert(initial == 0U);
    if (s_mock_open_rc != XIAOTAI_OK) {
        if (s_mock_open_leaks_handle && out) {
            s_mock_handle = (struct mock_gpio_handle){.pin = pin, .dir = dir, .open = true};
            *out = (xiaotai_gpio_t *)&s_mock_handle;
        }
        return s_mock_open_rc;
    }
    s_mock_handle = (struct mock_gpio_handle){.pin = pin, .dir = dir, .open = true};
    *out = (xiaotai_gpio_t *)&s_mock_handle;
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_read(xiaotai_gpio_t *h, uint32_t *level, uint32_t timeout_ms)
{
    (void)timeout_ms;
    const struct mock_gpio_handle *m = (const struct mock_gpio_handle *)h;
    assert(m == &s_mock_handle && m->open);
    ++s_mock_reads;
    if (s_mock_read_rc != XIAOTAI_OK) return s_mock_read_rc;
    *level = s_mock_read_level;
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_close(xiaotai_gpio_t *h)
{
    struct mock_gpio_handle *m = (struct mock_gpio_handle *)h;
    assert(m == &s_mock_handle);
    m->open = false;
    ++s_mock_close_calls;
    return XIAOTAI_OK;
}

static xiaotai_gpio_ops_t s_mock_ops = {
    .open = mock_open,
    .read = mock_read,
    .close = mock_close,
};

static xiaotai_chip_cap_t s_mock_cap;
static bool s_mock_return_null;

static const xiaotai_chip_cap_t *mock_query(uint32_t id)
{
    if (id != XIAOTAI_CHIP_GPIO || s_mock_return_null) return NULL;
    return &s_mock_cap;
}

static void reset_mock_cap(void)
{
    s_mock_return_null = false;
    s_mock_close_calls = 0U;
    s_mock_reads = 0U;
    s_mock_open_rc = XIAOTAI_OK;
    s_mock_open_leaks_handle = false;
    s_mock_read_rc = XIAOTAI_OK;
    s_mock_read_level = 1U;
    memset(&s_mock_handle, 0, sizeof(s_mock_handle));
    s_mock_ops = (xiaotai_gpio_ops_t){
        .open = mock_open,
        .read = mock_read,
        .close = mock_close,
    };
    s_mock_cap = (xiaotai_chip_cap_t){
        .struct_size = sizeof(xiaotai_chip_cap_t),
        .id = XIAOTAI_CHIP_GPIO,
        .major = 1U,
        .minor = 1U,
        .patch = 0U,
        .features = XIAOTAI_GPIO_PULL,
        .limit = 0U,
        .ops_size = sizeof(xiaotai_gpio_ops_t),
        .ops = &s_mock_ops,
    };
}

typedef struct {
    char lines[4][128];
    size_t count;
} report_capture_t;

static void capture_line(void *ctx, const char *line)
{
    report_capture_t *cap = (report_capture_t *)ctx;
    if (cap->count < 4U) {
        snprintf(cap->lines[cap->count++], sizeof(cap->lines[0]), "%s", line);
    }
}

/* -------------------------------------------------------------- test cases */

static void test_invalid_args_and_cap_validation(void)
{
    xiaotai_button_gpio_test_reset();
    const xiaotai_input_t *in = (const xiaotai_input_t *)(uintptr_t)0x1;
    const xiaotai_button_gpio_config_t valid = {
        .pin = 4, .active_low = true, .pullup = true, .role = "main", .debounce_ms = 20U,
    };

    assert(xiaotai_button_gpio_create(NULL, &in) == XIAOTAI_ERR_INVALID_ARG && in == NULL);
    assert(xiaotai_button_gpio_create(&valid, NULL) == XIAOTAI_ERR_INVALID_ARG);

    xiaotai_button_gpio_config_t bad = valid;
    bad.pin = -1;
    assert(xiaotai_button_gpio_create(&bad, &in) == XIAOTAI_ERR_INVALID_ARG && in == NULL);

    bad = valid;
    bad.role = NULL;
    assert(xiaotai_button_gpio_create(&bad, &in) == XIAOTAI_ERR_INVALID_ARG && in == NULL);

    bad = valid;
    bad.role = "";
    assert(xiaotai_button_gpio_create(&bad, &in) == XIAOTAI_ERR_INVALID_ARG && in == NULL);

    bool pressed = false;
    assert(xiaotai_button_gpio_pressed(NULL, &pressed) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_button_gpio_report(NULL, capture_line, NULL);

    /* Capability validation failures via mock query */
    xiaotai_button_gpio_test_set_query(mock_query);

    reset_mock_cap();
    s_mock_return_null = true;
    assert(xiaotai_button_gpio_create(&valid, &in) == XIAOTAI_ERR_NOT_SUPPORTED && in == NULL);

    reset_mock_cap();
    s_mock_cap.minor = 0U; /* GPIO 1.0 without pull support */
    assert(xiaotai_button_gpio_create(&valid, &in) == XIAOTAI_ERR_NOT_SUPPORTED && in == NULL);

    reset_mock_cap();
    s_mock_cap.features = 0U; /* missing XIAOTAI_GPIO_PULL */
    assert(xiaotai_button_gpio_create(&valid, &in) == XIAOTAI_ERR_NOT_SUPPORTED && in == NULL);

    reset_mock_cap();
    s_mock_cap.major = 2U;
    assert(xiaotai_button_gpio_create(&valid, &in) == XIAOTAI_ERR_NOT_SUPPORTED && in == NULL);

    reset_mock_cap();
    s_mock_cap.struct_size = sizeof(xiaotai_chip_cap_t) - 1U;
    assert(xiaotai_button_gpio_create(&valid, &in) == XIAOTAI_ERR_NOT_SUPPORTED && in == NULL);

    reset_mock_cap();
    s_mock_cap.ops_size = sizeof(xiaotai_gpio_ops_t) - 1U;
    assert(xiaotai_button_gpio_create(&valid, &in) == XIAOTAI_ERR_NOT_SUPPORTED && in == NULL);

    reset_mock_cap();
    s_mock_ops.read = NULL;
    assert(xiaotai_button_gpio_create(&valid, &in) == XIAOTAI_ERR_NOT_SUPPORTED && in == NULL);

    /* Defensive rollback if open() returns error while populating *out */
    reset_mock_cap();
    s_mock_open_rc = XIAOTAI_FAIL;
    s_mock_open_leaks_handle = true;
    assert(xiaotai_button_gpio_create(&valid, &in) == XIAOTAI_FAIL && in == NULL);
    assert(s_mock_close_calls == 1U && !s_mock_handle.open);

    /* Transient read error during poll holds stable state rather than false edge */
    reset_mock_cap();
    s_mock_read_level = 1U; /* released */
    assert(xiaotai_button_gpio_create(&valid, &in) == XIAOTAI_OK && in != NULL);
    assert(s_mock_handle.dir == XIAOTAI_GPIO_INPUT_PULL_UP);
    assert(in->open(in->self) == XIAOTAI_OK);
    s_mock_read_rc = XIAOTAI_ERR_TIMEOUT;
    assert(in->poll(in->self) == 0U);
    assert(in->poll(in->self) == 0U);
    assert(in->poll(in->self) == 0U);
    assert(xiaotai_button_gpio_pressed(in, &pressed) == XIAOTAI_OK && !pressed);

    xiaotai_button_gpio_test_reset();
}

static void test_host_pull_rollback_and_eight_button_limit(void)
{
    xiaotai_button_gpio_test_reset();

    /* Real host port: pullup=true -> PULL_UP, pullup=false -> NO_PULL */
    const xiaotai_button_gpio_config_t pull_on = {
        .pin = 1, .active_low = true, .pullup = true, .role = "main", .debounce_ms = 20U,
    };
    const xiaotai_button_gpio_config_t pull_off = {
        .pin = 2, .active_low = false, .pullup = false, .role = "aux1", .debounce_ms = 20U,
    };
    const xiaotai_input_t *b1 = NULL;
    const xiaotai_input_t *b2 = NULL;
    assert(xiaotai_button_gpio_create(&pull_on, &b1) == XIAOTAI_OK && b1 != NULL);
    assert(bus_host_pin_dir(1U) == XIAOTAI_GPIO_INPUT_PULL_UP);
    assert(xiaotai_button_gpio_create(&pull_off, &b2) == XIAOTAI_OK && b2 != NULL);
    assert(bus_host_pin_dir(2U) == XIAOTAI_GPIO_INPUT_NO_PULL);

    /* Pull-up setup failure rolls back cleanly: pin is NOT reserved, retry succeeds */
    bus_host_pin_fail(3U, XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_button_gpio_config_t retry_cfg = {
        .pin = 3, .active_low = true, .pullup = true, .role = "vol_up", .debounce_ms = 20U,
    };
    const xiaotai_input_t *b3 = NULL;
    assert(xiaotai_button_gpio_create(&retry_cfg, &b3) == XIAOTAI_ERR_NOT_SUPPORTED && b3 == NULL);
    assert(xiaotai_button_gpio_create(&retry_cfg, &b3) == XIAOTAI_OK && b3 != NULL);
    assert(bus_host_pin_dir(3U) == XIAOTAI_GPIO_INPUT_PULL_UP);

    /* Fill up to 8 buttons total; 9th must fail with XIAOTAI_ERR_NO_MEM */
    const xiaotai_input_t *more[6] = {NULL};
    static const char *roles[6] = {"vol_down", "ptt", "call", "aux2", "extra1", "extra2"};
    for (int i = 0; i < 5; ++i) {
        const xiaotai_button_gpio_config_t cfg = {
            .pin = 4 + i, .active_low = true, .pullup = (i % 2 == 0), .role = roles[i],
        };
        assert(xiaotai_button_gpio_create(&cfg, &more[i]) == XIAOTAI_OK && more[i] != NULL);
    }
    /* Now 8 buttons exist (pins 1..8). 9th on pin 9 must fail with NO_MEM. */
    const xiaotai_button_gpio_config_t ninth = {
        .pin = 9, .active_low = true, .pullup = true, .role = roles[5],
    };
    assert(xiaotai_button_gpio_create(&ninth, &more[5]) == XIAOTAI_ERR_NO_MEM && more[5] == NULL);

    xiaotai_button_gpio_test_reset();
}

static void test_debounce_edges_boot_held_and_report(void)
{
    xiaotai_button_gpio_test_reset();
    s_now_us = 1000000;
    xiaotai_button_gpio_test_set_time(fake_time_us);

    /* Pin 10: active-low, default debounce (50 ms) */
    const xiaotai_button_gpio_config_t main_cfg = {
        .pin = 10, .active_low = true, .pullup = true, .role = "main", .debounce_ms = 0U,
    };
    const xiaotai_input_t *btn = NULL;
    assert(xiaotai_button_gpio_create(&main_cfg, &btn) == XIAOTAI_OK);
    assert(btn->desc.kind == XIAOTAI_INPUT_BUTTON);
    assert(strcmp(btn->desc.role, "main") == 0);
    assert(btn->desc.events == (XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED));

    /* Poll before open() returns 0 */
    assert(btn->poll(btn->self) == 0U);

    /* Pull-up starts high (released). Open and verify pressed == false. */
    bool pressed = true;
    assert(btn->open(btn->self) == XIAOTAI_OK);
    assert(xiaotai_button_gpio_pressed(btn, &pressed) == XIAOTAI_OK && !pressed);

    /* Short 20 ms glitch must not trigger PRESSED */
    bus_host_edge(10U, 0U);
    s_now_us += 10000;
    assert(btn->poll(btn->self) == 0U);
    s_now_us += 10000;
    assert(btn->poll(btn->self) == 0U);
    bus_host_edge(10U, 1U);
    s_now_us += 10000;
    assert(btn->poll(btn->self) == 0U);

    /* Sustained hold for 50 ms emits PRESSED exactly once */
    bus_host_edge(10U, 0U);
    for (int i = 0; i < 5; ++i) {
        s_now_us += 10000;
        assert(btn->poll(btn->self) == 0U); /* 1st poll detects edge (held_ms=0), next 4 accumulate 40ms */
    }
    s_now_us += 10000;
    assert(btn->poll(btn->self) == XIAOTAI_INPUT_PRESSED);
    s_now_us += 10000;
    assert(btn->poll(btn->self) == 0U);
    assert(xiaotai_button_gpio_pressed(btn, &pressed) == XIAOTAI_OK && pressed);

    /* Late poll (e.g. 200 ms elapsed after release) counts real elapsed time up to 1000 ms */
    bus_host_edge(10U, 1U);
    s_now_us += 10000;
    assert(btn->poll(btn->self) == 0U); /* candidate changes, held_ms = 0 */
    s_now_us += 200000;                 /* 200 ms later -> exceeds 50 ms debounce */
    assert(btn->poll(btn->self) == XIAOTAI_INPUT_RELEASED);

    /* Report output check */
    report_capture_t cap = {0};
    xiaotai_button_gpio_report(btn, capture_line, &cap);
    assert(cap.count == 1U);
    assert(strstr(cap.lines[0], "button main on gpio 10 (active low):") != NULL);
    assert(strstr(cap.lines[0], "open, 1 presses 1 releases") != NULL);

    /* Pin 11: held at boot -> releasing arms without emitting RELEASED */
    const xiaotai_button_gpio_config_t held_cfg = {
        .pin = 11, .active_low = true, .pullup = true, .role = "call", .debounce_ms = 20U,
    };
    const xiaotai_input_t *held = NULL;
    assert(xiaotai_button_gpio_create(&held_cfg, &held) == XIAOTAI_OK);
    bus_host_edge(11U, 0U); /* held down before open() */
    assert(held->open(held->self) == XIAOTAI_OK);
    assert(xiaotai_button_gpio_pressed(held, &pressed) == XIAOTAI_OK && pressed);

    bus_host_edge(11U, 1U); /* release -> arms silently */
    s_now_us += 10000;
    assert(held->poll(held->self) == 0U);
    s_now_us += 30000;
    assert(held->poll(held->self) == 0U);

    bus_host_edge(11U, 0U); /* subsequent press -> emits PRESSED */
    s_now_us += 10000;
    assert(held->poll(held->self) == 0U);
    s_now_us += 30000;
    assert(held->poll(held->self) == XIAOTAI_INPUT_PRESSED);

    xiaotai_button_gpio_test_reset();
}

static const xiaotai_input_t *s_main;

static const xiaotai_input_t *board_input(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? s_main : NULL;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {
        .identity = {.model = "button-test", .revision = "v1"}, .input = board_input,
    };
    return &board;
}

static uint32_t live_poll(const xiaotai_live_display_t *live, uint32_t level)
{
    s_now_us += 10000;
    s_mock_read_level = level;
    const unsigned before = s_mock_reads;
    xiaotai_live_input_t sample = {0};
    assert(live->poll(&sample) == XIAOTAI_OK);
    assert(s_mock_reads == before + 1U);
    return sample.keys;
}

static void test_live_start_without_first_sample(void)
{
    reset_mock_cap();
    xiaotai_button_gpio_test_set_query(mock_query);
    xiaotai_button_gpio_test_set_time(fake_time_us);
    const xiaotai_button_gpio_config_t cfg = {
        .pin = 4, .active_low = true, .pullup = true, .role = "main", .debounce_ms = 20U,
    };
    assert(xiaotai_button_gpio_create(&cfg, &s_main) == XIAOTAI_OK && s_mock_reads == 0U);

    /* Even if open and every startup poll time out, keep the live input usable. */
    s_mock_read_rc = XIAOTAI_ERR_TIMEOUT;
    uint32_t needs = 0;
    xiaotai_live_display_t live = {0};
    assert(xiaotai_hal_live_prepare(&needs, &live) == XIAOTAI_OK);
    assert((needs & XIAOTAI_NEED_KEY) && live.poll && s_mock_reads == 21U);
    s_mock_read_rc = XIAOTAI_FAIL;
    for (unsigned i = 0; i < 8; ++i) assert(live_poll(&live, i & 1U) == 0U);

    /* The first valid sample is held. Even a late poll must not invent a press. */
    s_mock_read_rc = XIAOTAI_OK;
    s_now_us += 500000;
    for (unsigned i = 0; i < 4; ++i) assert(live_poll(&live, 0U) == 0U);
    assert(live_poll(&live, 1U) == 0U); /* one released sample cannot arm */
    for (unsigned i = 0; i < 3; ++i) assert(live_poll(&live, 0U) == 0U);
    for (unsigned i = 0; i < 3; ++i) assert(live_poll(&live, 1U) == 0U);

    /* A failed sample interrupts a candidate, not the last confirmed state. */
    assert(live_poll(&live, 0U) == 0U);
    assert(live_poll(&live, 0U) == 0U);
    s_mock_read_rc = XIAOTAI_ERR_TIMEOUT;
    assert(live_poll(&live, 0U) == 0U);
    s_mock_read_rc = XIAOTAI_OK;
    assert(live_poll(&live, 0U) == 0U);
    assert(live_poll(&live, 0U) == 0U);
    assert(live_poll(&live, 0U) == XIAOTAI_LIVE_KEY_PRESSED);
    s_mock_read_rc = XIAOTAI_FAIL;
    for (unsigned i = 0; i < 4; ++i) assert(live_poll(&live, 1U) == 0U);
    s_mock_read_rc = XIAOTAI_OK;
    assert(live_poll(&live, 1U) == 0U);
    assert(live_poll(&live, 1U) == 0U);
    assert(live_poll(&live, 1U) == XIAOTAI_LIVE_KEY_RELEASED);
    assert(live_poll(&live, 1U) == 0U);
}

static void test_reopen_waits_for_valid_baseline(void)
{
    reset_mock_cap();
    xiaotai_button_gpio_test_set_query(mock_query);
    xiaotai_button_gpio_test_set_time(fake_time_us);
    const xiaotai_button_gpio_config_t cfg = {
        .pin = 5, .active_low = false, .role = "main", .debounce_ms = 20U,
    };
    const xiaotai_input_t *key = NULL;
    assert(xiaotai_button_gpio_create(&cfg, &key) == XIAOTAI_OK);
    assert(key->open(key->self) == XIAOTAI_OK); /* active high, held */
    s_mock_read_rc = XIAOTAI_FAIL;
    assert(key->open(key->self) == XIAOTAI_OK);
    bool pressed = true;
    assert(xiaotai_button_gpio_pressed(key, &pressed) == XIAOTAI_FAIL && pressed);
    pressed = false;
    assert(xiaotai_button_gpio_pressed(key, &pressed) == XIAOTAI_FAIL && !pressed);
    report_capture_t cap = {0};
    xiaotai_button_gpio_report(key, capture_line, &cap);
    assert(cap.count == 1U && strstr(cap.lines[0], "level unknown"));
    s_mock_read_rc = XIAOTAI_OK;
    /* An out-of-band query does not seed the engine's debounce state. */
    assert(xiaotai_button_gpio_pressed(key, &pressed) == XIAOTAI_OK && pressed);
    s_mock_read_level = 0U;
    assert(key->poll(key->self) == 0U); /* released at first valid sample */
    s_mock_read_level = 1U;
    assert(key->poll(key->self) == 0U);
    s_now_us += 20000;
    assert(key->poll(key->self) == XIAOTAI_INPUT_PRESSED);
    xiaotai_button_gpio_test_reset();
}

/* Pause the diagnostic once in its GPIO transfer, then once in the
 * consumer. The engine must serialize the transfer but not the consumer. */
enum { READ_PAUSED = 1, RESUME_READ, OUTPUT_PAUSED, RESUME_OUTPUT };
static pthread_mutex_t s_gate_lock;
static pthread_cond_t s_gate_changed;
static unsigned s_stage;
static _Thread_local bool s_pause_read;

/* The two threads take turns advancing the stage. A signal may arrive
 * before its peer starts waiting, so always check the stage under lock. */
static void signal_stage(unsigned stage)
{
    assert(pthread_mutex_lock(&s_gate_lock) == 0);
    assert(stage == s_stage + 1U);
    s_stage = stage;
    assert(pthread_cond_signal(&s_gate_changed) == 0);
    assert(pthread_mutex_unlock(&s_gate_lock) == 0);
}

static void wait_for_stage(unsigned stage)
{
    assert(pthread_mutex_lock(&s_gate_lock) == 0);
    while (s_stage < stage) {
        assert(pthread_cond_wait(&s_gate_changed, &s_gate_lock) == 0);
    }
    assert(pthread_mutex_unlock(&s_gate_lock) == 0);
}

static xiaotai_err_t paused_read(xiaotai_gpio_t *pin, uint32_t *level, uint32_t timeout_ms)
{
    if (s_pause_read) {
        s_pause_read = false;
        signal_stage(READ_PAUSED);
        wait_for_stage(RESUME_READ);
    }
    return mock_read(pin, level, timeout_ms);
}

static void check_report(void *ctx, const char *line)
{
    const xiaotai_input_t *key = ctx;
    bool pressed = true;
    assert(xiaotai_button_gpio_pressed(key, &pressed) == XIAOTAI_OK && !pressed);
    signal_stage(OUTPUT_PAUSED);
    wait_for_stage(RESUME_OUTPUT);
    assert(strstr(line, "level 1, open, 0 presses 0 releases"));
}

static void *report_thread(void *ctx)
{
    s_pause_read = true;
    xiaotai_button_gpio_report(ctx, check_report, ctx);
    return NULL;
}

static void test_concurrent_report(void)
{
    reset_mock_cap();
    s_mock_ops.read = paused_read;
    xiaotai_button_gpio_test_set_query(mock_query);
    xiaotai_button_gpio_test_set_time(fake_time_us);
    const xiaotai_button_gpio_config_t cfg = {
        .pin = 4, .active_low = true, .pullup = true, .role = "main", .debounce_ms = 20U,
    };
    const xiaotai_input_t *key = NULL;
    assert(xiaotai_button_gpio_create(&cfg, &key) == XIAOTAI_OK);
    assert(key->open(key->self) == XIAOTAI_OK && s_mock_reads == 1U);

    pthread_t t;
    s_stage = 0U;
    assert(pthread_mutex_init(&s_gate_lock, NULL) == 0);
    assert(pthread_cond_init(&s_gate_changed, NULL) == 0);
    assert(pthread_create(&t, NULL, report_thread, (void *)key) == 0);
    wait_for_stage(READ_PAUSED);
    assert(key->poll(key->self) == 0U && s_mock_reads == 1U);
    bool pressed = true;
    assert(xiaotai_button_gpio_pressed(key, &pressed) == XIAOTAI_ERR_BUSY && pressed);
    assert(s_mock_reads == 1U);
    signal_stage(RESUME_READ);

    wait_for_stage(OUTPUT_PAUSED);
    for (unsigned level = 0; level <= 1; ++level) {
        s_mock_read_level = level;
        s_now_us += 10000;
        assert(key->poll(key->self) == 0U);
        s_now_us += 20000;
        assert(key->poll(key->self) == (level ? XIAOTAI_INPUT_RELEASED : XIAOTAI_INPUT_PRESSED));
    }
    signal_stage(RESUME_OUTPUT);
    assert(pthread_join(t, NULL) == 0);
    assert(pthread_cond_destroy(&s_gate_changed) == 0);
    assert(pthread_mutex_destroy(&s_gate_lock) == 0);

    report_capture_t cap = {0};
    xiaotai_button_gpio_report(key, capture_line, &cap);
    assert(cap.count == 1U && strstr(cap.lines[0], "level 1, open, 1 presses 1 releases"));
    xiaotai_button_gpio_test_reset();
}

int main(void)
{
    test_invalid_args_and_cap_validation();
    test_host_pull_rollback_and_eight_button_limit();
    test_debounce_edges_boot_held_and_report();
    test_reopen_waits_for_valid_baseline();
    test_concurrent_report();
    test_live_start_without_first_sample();
    xiaotai_button_gpio_test_reset();
    printf("PASS hal_button_gpio\n");
    return 0;
}
