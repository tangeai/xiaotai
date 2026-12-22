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
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "live_internal.h"
#include "live_screen.h"
#include "live_start.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/framework.h"
#include "xiaotai/hal.h"
#include "xiaotai/identity.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/needs.h"
#include "xiaotai/net.h"
#include "xiaotai/port/os.h"
#include "xiaotai/preferences.h"
#include "xiaotai/ui_contract.h"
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
static char g_reply_buf[1024];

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
    (void)w;
    (void)h;
    assert(rgb565 != NULL);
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
    *available_needs = XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_KEY;
    *out = (xiaotai_live_display_t){
        .width = 320U,
        .height = 240U,
        .strip_rows = 24U,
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

int main(void)
{
    xiaotai_net_host_reset();
    xiaotai_net_reset();
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    xiaotai_live_reset();
    xiaotai_live_ui_reset();
    xiaotai_preferences_reset();
    xiaotai_identity_reset();

    /* Launch entire real upper-layer live stack through xiaotai_esp_app_start()! */
    xiaotai_esp_app_start("http://ep.example.test/services", boot_hook);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(atomic_load(&g_boot_calls) == 1U);
    assert(atomic_load(&g_prepare_calls) == 1U);
    assert(xiaotai_framework_active());

    /* UI snapshot from real L2 business works */
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(snap)};
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert(snap.binding.state == XIAOTAI_UI_UNBOUND);

    /* Real L1 live_ui app already painted & polled at least once on start */
    assert(atomic_load(&g_present_calls) > 0U);
    assert(atomic_load(&g_poll_calls) > 0U);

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
    xiaotai_net_reset();
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    xiaotai_live_reset();
    xiaotai_live_ui_reset();
    xiaotai_preferences_reset();
    xiaotai_identity_reset();
    xiaotai_net_host_reset();

    printf("live_assembly_smoke: PASS\n");
    return 0;
}
