// SPDX-License-Identifier: MIT
/* End-to-end joint smoke test linking REAL B2 Commit 1 targets:
 *   - core/cloud/assembly/live_start.c (xiaotai_live_start)
 *   - net/src/live_network.c (xiaotai_net_live_module + xiaotai_net_live_snapshot)
 *   - net/api/src/live_pump.c (xiaotai_net_live_pump_get)
 *   - app/status_panel/src/live_screen.c (xiaotai_live_ui_install + xiaotai_live_ui_app)
 *   - app/desk_console/src/live_commands.c (xiaotai_live_console_app)
 *   - core/desk/src/live_business.c (xiaotai_live_business_install + xiaotai_live_register)
 *   - core/identity (xiaotai_engine_identity_init)
 * Only L5 xiaotai_hal_live_prepare() and the host network part stub are faked. */
#undef NDEBUG
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "live_commands.h"
#include "live_internal.h"
#include "live_screen.h"
#include "live_start.h"
#include "xiaotai/app_start.h"
#include "xiaotai/at.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/eventlog.h"
#include "xiaotai/framework.h"
#include "xiaotai/hal.h"
#include "xiaotai/identity.h"
#include "xiaotai/business_live.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/net_live.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/needs.h"
#include "xiaotai/net.h"
#include "xiaotai/port/console.h"
#include "xiaotai/port/os.h"
#include "xiaotai/preferences.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai_console_host.h"
#include "xiaotai_net_host.h"

static xiaotai_network_t s_net_part = {
    .desc = {
        .kind = XIAOTAI_NETWORK_WIFI,
        .provisioning = XIAOTAI_PROVISION_PORTAL | XIAOTAI_PROVISION_SERIAL,
    },
};

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return NULL; }

size_t __real_xiaotai_hal_network_count(void);
size_t __wrap_xiaotai_hal_network_count(void)
{
    (void)__real_xiaotai_hal_network_count;
    return 1U;
}

const xiaotai_network_t *__real_xiaotai_hal_network(size_t index);
const xiaotai_network_t *__wrap_xiaotai_hal_network(size_t index)
{
    (void)__real_xiaotai_hal_network;
    return index == 0U ? &s_net_part : NULL;
}

static atomic_uint g_boot_calls;
static atomic_uint g_prepare_calls;
static atomic_uint g_present_calls;
static atomic_uint g_poll_calls;
static atomic_bool g_fail_console_open;
static atomic_uint g_non_black_pixels;
static bool g_compact = true;
static bool g_headless;
static char g_reply_buf[1024];

xiaotai_err_t __real_xiaotai_console_open(const xiaotai_console_config_t *config);
xiaotai_err_t __wrap_xiaotai_console_open(const xiaotai_console_config_t *config)
{
    if (atomic_load(&g_fail_console_open)) {
        return XIAOTAI_FAIL;
    }
    return __real_xiaotai_console_open(config);
}

static void boot_hook(void)
{
    /* Boot hook MUST execute before xiaotai_hal_live_prepare(). */
    assert(atomic_load(&g_prepare_calls) == 0U);
    atomic_fetch_add(&g_boot_calls, 1U);
}

static xiaotai_err_t smoke_present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *rgb565)
{
    (void)x;
    (void)y;
    assert(rgb565 != NULL);
    unsigned non_black = 0U;
    const size_t total = (size_t)w * (size_t)h;
    for (size_t i = 0U; i < total; ++i) {
        if (rgb565[i] != 0U) ++non_black;
    }
    if (non_black > 0U) atomic_fetch_add(&g_non_black_pixels, non_black);
    atomic_fetch_add(&g_present_calls, 1U);
    return XIAOTAI_OK;
}

static xiaotai_err_t smoke_poll(xiaotai_live_input_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    atomic_fetch_add(&g_poll_calls, 1U);
    return XIAOTAI_OK;
}

xiaotai_err_t __real_xiaotai_hal_live_prepare(uint32_t *available_needs, xiaotai_live_display_t *out);
xiaotai_err_t __wrap_xiaotai_hal_live_prepare(uint32_t *available_needs, xiaotai_live_display_t *out)
{
    (void)__real_xiaotai_hal_live_prepare;
    atomic_fetch_add(&g_prepare_calls, 1U);
    if (g_headless) {
        *available_needs = XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_KEY;
        *out = (xiaotai_live_display_t){
            .poll = smoke_poll,
            .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN,
        };
        return XIAOTAI_OK;
    }
    *available_needs = XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_KEY;
    *out = (xiaotai_live_display_t){
        .width = g_compact ? 128U : 320U,
        .height = g_compact ? 64U : 240U,
        .strip_rows = g_compact ? 8U : 24U,
        .swap_bytes = false,
        .present = smoke_present,
        .poll = smoke_poll,
    };
    return XIAOTAI_OK;
}

static void capture_reply(void *ctx, const char *text)
{
    (void)ctx;
    size_t used = strlen(g_reply_buf);
    snprintf(g_reply_buf + used, sizeof g_reply_buf - used, "%s\n", text);
}

static bool wait_console_text(char *buf, size_t cap, const char *needle, uint32_t timeout_ms)
{
    size_t used = 0U;
    buf[0] = '\0';
    for (uint32_t elapsed = 0U; elapsed < timeout_ms; elapsed += 5U) {
        if (used + 1U < cap) {
            const size_t got = xiaotai_console_host_take(buf + used, cap - 1U - used);
            used += got;
            buf[used] = '\0';
        }
        if (strstr(buf, needle) != NULL) return true;
        xiaotai_delay_ms(5U);
    }
    return strstr(buf, needle) != NULL;
}

static void reset_all(void)
{
    xiaotai_net_reset();
    xiaotai_framework_reset();
    xiaotai_live_console_reset();
    xiaotai_live_start_reset();
    xiaotai_live_reset();
    assert(!xiaotai_live_ui_installed(NULL) && !xiaotai_live_video_ui_installed(NULL));
    xiaotai_preferences_reset();
    xiaotai_identity_reset();
    xiaotai_net_host_reset();
}

int main(void)
{
    reset_all();
    xiaotai_console_host_pipe();
    atomic_store(&g_fail_console_open, false);
    atomic_store(&g_boot_calls, 0U);
    atomic_store(&g_prepare_calls, 0U);
    atomic_store(&g_present_calls, 0U);
    atomic_store(&g_poll_calls, 0U);
    atomic_store(&g_non_black_pixels, 0U);

    /* Phase 1: Full production stack with real live_ui + live_console (common/at). */
    xiaotai_app_start("http://ep.example.test/services", boot_hook);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(atomic_load(&g_boot_calls) == 1U);
    assert(atomic_load(&g_prepare_calls) == 1U);
    assert(xiaotai_framework_active());
    assert(xiaotai_at_active());
    xiaotai_live_video_source_t wired_video = {0};
    assert(xiaotai_live_video_ui_installed(&wired_video));
    assert(wired_video.acquire != NULL && wired_video.release != NULL);

    /* UI snapshot from real L2 business works */
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(snap)};
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert(snap.binding.state == XIAOTAI_UI_UNBOUND);

    /* Real L1 live_ui app already painted non-black first frame & polled at least once on start */
    assert(atomic_load(&g_present_calls) > 0U);
    assert(atomic_load(&g_non_black_pixels) > 0U);
    assert(atomic_load(&g_poll_calls) > 0U);

    /* Real L1 live_console app accepts serial AT commands end-to-end */
    char console_rx[1024];
    assert(wait_console_text(console_rx, sizeof console_rx, "+READY: at=1 source=platform", 1000U));
    assert(xiaotai_console_host_feed("AT+ROOM\r\n", 9U) == 9U);
    assert(wait_console_text(console_rx, sizeof console_rx, "OK\r\n", 1000U));
    assert(strstr(console_rx, "+ROOM: state=idle") != NULL);

    /* Real L1 live_console app registered AT+ROOM / AT+CALL / AT+BIND / AT+AI / AT+VIEW */
    const xiaotai_reply_t reply = {.write = capture_reply, .ctx = NULL};
    g_reply_buf[0] = '\0';
    assert(xiaotai_command_run("AT+ROOM", &reply, 2000U) == XIAOTAI_OK);
    assert(strstr(g_reply_buf, "+ROOM: state=idle") != NULL);

    /* External AT+BIND CONFIRM MUST be refused end-to-end with NOT_ALLOWED */
    g_reply_buf[0] = '\0';
    assert(xiaotai_command_run("AT+BIND CONFIRM", &reply, 2000U) == XIAOTAI_ERR_NOT_ALLOWED);

    /* Let live_ui periodic timer tick cleanly once before tearing down */
    const unsigned polls_before = atomic_load(&g_poll_calls);
    for (unsigned i = 0U; i < 50U && atomic_load(&g_poll_calls) == polls_before; ++i) {
        xiaotai_delay_ms(5U);
    }
    assert(atomic_load(&g_poll_calls) > polls_before);

    /* Clean teardown with zero leaks under ASan/LSan */
    reset_all();

    /* Phase 2: Console open failure MUST degrade gracefully without blocking framework or UI first frame! */
    xiaotai_console_host_pipe();
    atomic_store(&g_fail_console_open, true);
    atomic_store(&g_boot_calls, 0U);
    atomic_store(&g_prepare_calls, 0U);
    atomic_store(&g_present_calls, 0U);
    atomic_store(&g_poll_calls, 0U);
    atomic_store(&g_non_black_pixels, 0U);

    xiaotai_app_start("http://ep.example.test/services", boot_hook);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(xiaotai_framework_active());
    assert(!xiaotai_at_active());
    assert(atomic_load(&g_present_calls) > 0U);
    assert(atomic_load(&g_non_black_pixels) > 0U);
    assert(atomic_load(&g_poll_calls) > 0U);

    /* Registered business command still works even when interactive console degraded. */
    g_reply_buf[0] = '\0';
    assert(xiaotai_command_run("AT+ROOM", &reply, 2000U) == XIAOTAI_OK);
    assert(strstr(g_reply_buf, "+ROOM: state=idle") != NULL);

    reset_all();
    atomic_store(&g_fail_console_open, false);

    /* Without a companion renderer, a colour binding keeps keys and the console only. */
    g_compact = false;
    xiaotai_console_host_pipe();
    atomic_store(&g_prepare_calls, 0U);
    atomic_store(&g_present_calls, 0U);
    atomic_store(&g_poll_calls, 0U);
    xiaotai_app_start("http://ep.example.test/services", NULL);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(xiaotai_framework_active() && xiaotai_at_active());
    assert(atomic_load(&g_present_calls) == 0U && atomic_load(&g_poll_calls) > 0U);
    assert(wait_console_text(console_rx, sizeof console_rx, "+READY: at=1 source=platform", 1000U));
    /* READY only proves the banner: the serial line must still answer without a renderer. */
    assert(xiaotai_console_host_feed("AT+ROOM\r\n", 9U) == 9U);
    assert(wait_console_text(console_rx, sizeof console_rx, "OK\r\n", 1000U));
    assert(strstr(console_rx, "+ROOM: state=idle") != NULL);
    reset_all();

    /* No first frame after a failed screen bind: still poll keys and serve the console. */
    g_headless = true;
    xiaotai_console_host_pipe();
    atomic_store(&g_prepare_calls, 0U);
    atomic_store(&g_present_calls, 0U);
    atomic_store(&g_poll_calls, 0U);
    xiaotai_app_start("http://ep.example.test/services", NULL);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK && atomic_load(&g_prepare_calls) == 1U);
    assert(xiaotai_framework_active() && xiaotai_at_active());
    assert(atomic_load(&g_present_calls) == 0U && atomic_load(&g_poll_calls) > 0U);
    assert(wait_console_text(console_rx, sizeof console_rx, "+READY: at=1 source=platform", 1000U));
    assert(xiaotai_console_host_feed("AT+ROOM\r\n", 9U) == 9U);
    assert(wait_console_text(console_rx, sizeof console_rx, "OK\r\n", 1000U));
    assert(strstr(console_rx, "+ROOM: state=idle") != NULL);
    reset_all();

    printf("live_assembly_smoke: PASS\n");
    return 0;
}
