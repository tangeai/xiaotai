// SPDX-License-Identifier: MIT
/* One boot per process. Test board selection with simulated SDK registers
 * and sampling clock, real host locks, shared live input and BR28 GPIO. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "mock_gpio.h"
#include "byle_gpio.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/drivers/button_gpio.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/port/os.h"
#include "byle_input.h"

enum { PB1_BIT = 2, FIRST_MS = 3000 };
struct mock_port_b mock_b;
static unsigned reads, now_ms, read_cost;
static int level = 1;
static const xiaotai_input_t *key;
static xiaotai_live_display_t live;

int64_t xiaotai_time_us(void) { return (int64_t)now_ms * 1000; }
void xiaotai_delay_ms(uint32_t ms) { assert(ms == 10U); now_ms += ms; }

void spin_lock(unsigned *lock) { assert(!*lock); *lock = 1; }
void spin_unlock(unsigned *lock) { assert(*lock); *lock = 0; }
int gpio_set_direction(uint32_t pin, uint32_t dir)
{
    assert(pin == IO_PORTB_01 && dir == 1 && mock_b.DIR == PB1_BIT);
    return 0;
}
int gpio_set_die(uint32_t pin, int on) { assert(pin == IO_PORTB_01 && on); mock_b.DIE = PB1_BIT; return 0; }
int gpio_set_pull_up(uint32_t pin, int on) { assert(pin == IO_PORTB_01 && on); mock_b.PU = PB1_BIT; return 0; }
int gpio_set_pull_down(uint32_t pin, int on) { assert(pin == IO_PORTB_01 && !on); mock_b.PD = 0; return 0; }

/* Hold a diagnostic transfer across exactly one engine poll. The host mutex
 * really times out. The two threads exchange the sample clock under gate. */
static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static bool pause_read, paused;
static unsigned reports;

int gpio_read(uint32_t pin)
{
    assert(pin == IO_PORTB_01 && mock_b.DIE == PB1_BIT && mock_b.PU == PB1_BIT && !mock_b.PD);
    if (!reads) assert(now_ms == FIRST_MS);
    ++reads;
    if (pause_read) {
        assert(!pthread_mutex_lock(&gate));
        paused = true;
        assert(!pthread_cond_signal(&changed));
        while (pause_read) assert(!pthread_cond_wait(&changed, &gate));
        assert(!pthread_mutex_unlock(&gate));
    }
    now_ms += read_cost;
    read_cost = 0;
    return level;
}

static xiaotai_err_t init(void *ctx)
{
    (void)ctx;
    return xt_byle_input_create(BYLE_GPIO_PB1, TEST_KEY_ROLE, &key);
}

static const xiaotai_input_t *input(void *ctx, size_t index)
{
    (void)ctx;
    return index ? NULL : key;
}

static void report(void *ctx, xiaotai_hal_write_fn_t write, void *sink)
{
    (void)ctx;
    xiaotai_button_gpio_report(key, write, sink);
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {.init = init, .input = input, .report = report};
    return &board;
}

static void poll_at(unsigned ms, int raw, uint32_t expected)
{
    assert(ms >= now_ms);
    now_ms = ms;
    level = raw;
    xiaotai_live_input_t sample = {0};
    assert(live.poll(&sample) == XIAOTAI_OK);
    if (sample.keys != expected) fprintf(stderr, "%u ms: got %u, expected %u\n", ms, sample.keys, expected);
    assert(sample.keys == expected && !sample.down);
    if (sample.keys) printf("%u ms: %s\n", now_ms, raw ? "released" : "pressed");
}

static void check_line(void *ctx, const char *line)
{
    assert(strstr(line, "button main on gpio 17 (active low)"));
    assert(strstr(line, ctx));
    ++reports;
}

static void *diagnostic(void *unused)
{
    (void)unused;
    xiaotai_hal_report(check_line, "level unknown, open, 0 presses 0 releases");
    return NULL;
}

static void missed_poll(void)
{
    pthread_t thread;
    now_ms = 3250;
    pause_read = true;
    assert(!pthread_mutex_lock(&gate));
    assert(!pthread_create(&thread, NULL, diagnostic, NULL));
    while (!paused) assert(!pthread_cond_wait(&changed, &gate));
    const unsigned before = reads;
    poll_at(3250, 0, 0);
    assert(reads == before);
    /* Advance the diagnostic clock separately from the host lock wait. */
    now_ms += 5;
    pause_read = false;
    assert(!pthread_cond_signal(&changed));
    assert(!pthread_mutex_unlock(&gate));
    assert(!pthread_join(thread, NULL));
    assert(reports == 1);
}

int main(int argc, char **argv)
{
    const char *start = argc == 2 ? argv[1] : "released";
    if (!strcmp(start, "busy")) {
        assert(xiaotai_hal_init() == XIAOTAI_ERR_BUSY);
        assert(!xiaotai_hal_input(0) && !(xiaotai_hal_needs() & XIAOTAI_NEED_KEY) && !reads);
        return 0;
    }
    mock_b = (struct mock_port_b){.DIR = PB1_BIT, .PD = PB1_BIT};
    assert(xiaotai_hal_init() == XIAOTAI_OK);
    assert(key && xiaotai_hal_input_by_role("main") == key && !xiaotai_hal_input(1));
    assert(key->desc.events == (XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED));
    assert(!xiaotai_hal_display(0) && !xiaotai_hal_touch(0) && !xiaotai_hal_camera(0));

    /* The caller decides when to prepare. Never open during the guard. */
    now_ms = FIRST_MS - 1;
    if (strcmp(start, "released")) level = 0;
    if (!strcmp(start, "timeout")) read_cost = 5;
    assert(!reads);
    now_ms = FIRST_MS;
    uint32_t needs = 0;
    assert(xiaotai_hal_live_prepare(&needs, &live) == XIAOTAI_OK);
    assert(needs == XIAOTAI_NEED_KEY && live.poll && !live.present && !live.width && !live.height);
    assert(live.declared_keys == (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN));
    assert(reads == 21 && now_ms == (!strcmp(start, "timeout") ? 3205U : 3200U));
    poll_at(3210, 1, 0);
    poll_at(3220, 1, 0);
    poll_at(3230, 1, 0); /* first release only arms */

    poll_at(3240, 0, 0);
    missed_poll(); /* no GPIO sample: elapsed time still counts */
    poll_at(3260, 0, XIAOTAI_LIVE_KEY_PRESSED);
    poll_at(3270, 1, 0);
    poll_at(3280, 1, 0);
    poll_at(3290, 1, XIAOTAI_LIVE_KEY_RELEASED);

    poll_at(3300, 0, 0);
    const unsigned before = reads;
    read_cost = 5;
    poll_at(3310, 0, 0); /* got lock, GPIO timeout resets candidate */
    assert(reads == before + 1 && now_ms == 3315);
    poll_at(3320, 0, 0);
    read_cost = 4;
    poll_at(3330, 0, 0); /* inside the per-read budget */
    assert(now_ms == 3334);
    poll_at(3340, 0, XIAOTAI_LIVE_KEY_PRESSED);
    poll_at(3350, 1, 0);
    poll_at(3360, 1, 0);
    poll_at(3370, 1, XIAOTAI_LIVE_KEY_RELEASED);
    poll_at(3380, 1, 0);
    xiaotai_hal_report(check_line, "level 1, open, 2 presses 2 releases");
    assert(reports == 2);
    return 0;
}
