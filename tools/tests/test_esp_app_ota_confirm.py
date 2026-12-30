#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Regression tests for shared firmware/esp-idf/app OTA rollback confirmation."""

from __future__ import annotations

from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
APP_MAIN = ROOT / "firmware/esp-idf/app/main/main.c"
APP_MAIN_CMAKE = ROOT / "firmware/esp-idf/app/main/CMakeLists.txt"

MOCK_HEADERS: dict[str, str] = {
    "sdkconfig.h": "/* mock sdkconfig */\n#define XIAOTAI_DISCOVERY_URL \"https://example.invalid\"\n",
    "esp_err.h": """\
#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_NOT_SUPPORTED 0x106
""",
    "esp_log.h": """\
#pragma once
extern int g_log_info_calls;
extern int g_log_warn_calls;
__attribute__((format(printf, 2, 3))) static inline void mock_log_check(const char *tag, const char *fmt, ...)
{
    (void)tag;
    (void)fmt;
}
#define ESP_LOGI(tag, fmt, ...) do { mock_log_check((tag), (fmt), ##__VA_ARGS__); ++g_log_info_calls; } while (0)
#define ESP_LOGW(tag, fmt, ...) do { mock_log_check((tag), (fmt), ##__VA_ARGS__); ++g_log_warn_calls; } while (0)
""",
    "esp_partition.h": """\
#pragma once
#include <stdint.h>
typedef struct {
    char label[17];
    uint32_t subtype;
} esp_partition_t;
""",
    "esp_ota_ops.h": """\
#pragma once
#include "esp_err.h"
#include "esp_partition.h"
typedef enum {
    ESP_OTA_IMG_NEW = 0,
    ESP_OTA_IMG_PENDING_VERIFY = 1,
    ESP_OTA_IMG_VALID = 2,
    ESP_OTA_IMG_INVALID = 3,
    ESP_OTA_IMG_ABORTED = 4,
    ESP_OTA_IMG_UNDEFINED = 0xFFFFFFFFU,
} esp_ota_img_states_t;
const esp_partition_t *esp_ota_get_running_partition(void);
esp_err_t esp_ota_get_state_partition(const esp_partition_t *partition, esp_ota_img_states_t *ota_state);
esp_err_t esp_ota_mark_app_valid_cancel_rollback(void);
esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot(void);
""",
    "xiaotai/esp_app.h": """\
#pragma once
void xiaotai_esp_app_start(const char *discovery_url, void (*boot)(void));
""",
    "xiaotai/port/os.h": """\
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int xiaotai_err_t;
#define XIAOTAI_OK 0
#define XIAOTAI_ERR_NO_MEM -3
#define XIAOTAI_ERR_INVALID_STATE -4
typedef enum {
    XIAOTAI_MEM_INTERNAL = 0,
    XIAOTAI_MEM_BULK = 1,
} xiaotai_mem_kind_t;
#define XIAOTAI_CORE_ANY (-1)
typedef struct {
    int dummy;
} xiaotai_task_t;
typedef struct {
    const char *name;
    void (*entry)(void *arg);
    void *arg;
    size_t stack_bytes;
    xiaotai_mem_kind_t stack;
    unsigned priority;
    int core;
} xiaotai_task_config_t;
xiaotai_err_t xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task);
void xiaotai_task_exit(void);
void xiaotai_delay_ms(uint32_t ms);
xiaotai_err_t xiaotai_require_internal_stack(const char *operation);
""",
}

HARNESS = r"""
#include <assert.h>
#include <setjmp.h>
#include "xiaotai/app_start.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define XIAOTAI_OTA_CONFIRM_HOST_TEST 1
#include "main.c"

int g_log_info_calls;
int g_log_warn_calls;

static const esp_partition_t *g_running;
static esp_err_t g_state_rc;
static esp_ota_img_states_t g_state_val;
static bool g_flip_state_after_delay;
static esp_ota_img_states_t g_state_after_delay;
static esp_err_t g_confirm_rc;
static int g_confirm_calls;
static int g_rollback_calls;
static xiaotai_err_t g_task_create_rc;
static int g_task_create_calls;
static xiaotai_task_config_t g_last_task_cfg;
static int g_delay_calls;
static uint32_t g_last_delay_ms;
static int g_task_exit_calls;
static xiaotai_err_t g_internal_stack_rc;
static int g_internal_stack_calls;
static uint32_t g_elapsed_ms;
static uint32_t g_ready_at_ms;
static int g_health_calls;
static xiaotai_app_ota_health_t g_initial_health;
static jmp_buf g_offline_window;

static void reset_mocks(void)
{
    g_log_info_calls = 0;
    g_log_warn_calls = 0;
    g_running = NULL;
    g_state_rc = ESP_OK;
    g_state_val = ESP_OTA_IMG_UNDEFINED;
    g_flip_state_after_delay = false;
    g_state_after_delay = ESP_OTA_IMG_UNDEFINED;
    g_confirm_rc = ESP_OK;
    g_confirm_calls = 0;
    g_rollback_calls = 0;
    g_task_create_rc = XIAOTAI_OK;
    g_task_create_calls = 0;
    memset(&g_last_task_cfg, 0, sizeof(g_last_task_cfg));
    g_delay_calls = 0;
    g_last_delay_ms = 0U;
    g_task_exit_calls = 0;
    g_internal_stack_rc = XIAOTAI_OK;
    g_internal_stack_calls = 0;
    g_elapsed_ms = 0;
    g_ready_at_ms = 1000U;
    g_health_calls = 0;
    g_initial_health = XIAOTAI_APP_OTA_PENDING;
}

/* Replay assembly outputs only; firmware must not infer readiness from uptime. */
xiaotai_app_ota_health_t xiaotai_app_ota_health(void)
{
    assert(g_health_calls == g_delay_calls);
    ++g_health_calls;
    if (g_elapsed_ms >= g_ready_at_ms) return XIAOTAI_APP_OTA_READY;
    return g_initial_health;
}

void xiaotai_esp_app_start(const char *discovery_url, void (*boot)(void))
{
    (void)discovery_url;
    (void)boot;
}

const esp_partition_t *esp_ota_get_running_partition(void) { return g_running; }

esp_err_t esp_ota_get_state_partition(const esp_partition_t *partition, esp_ota_img_states_t *ota_state)
{
    if (!partition || !ota_state) return ESP_ERR_INVALID_ARG;
    if (g_state_rc == ESP_OK) *ota_state = g_state_val;
    return g_state_rc;
}

esp_err_t esp_ota_mark_app_valid_cancel_rollback(void)
{
    ++g_confirm_calls;
    return g_confirm_rc;
}

esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot(void)
{
    ++g_rollback_calls;
    return ESP_FAIL; /* Success reboots and never returns. */
}

xiaotai_err_t xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task)
{
    assert(config != NULL && task != NULL);
    ++g_task_create_calls;
    g_last_task_cfg = *config;
    if (g_task_create_rc != XIAOTAI_OK) return g_task_create_rc;
    task->dummy = 1;
    return XIAOTAI_OK;
}

void xiaotai_task_exit(void) { ++g_task_exit_calls; }

void xiaotai_delay_ms(uint32_t ms)
{
    assert(ms >= 1000U && g_confirm_calls == 0 && g_rollback_calls == 0);
    assert(g_delay_calls < 30);
    ++g_delay_calls;
    g_elapsed_ms += ms;
    if (g_ready_at_ms == UINT32_MAX && g_elapsed_ms >= 20000U) {
        longjmp(g_offline_window, 1);
    }
    g_last_delay_ms = ms;
    if (g_flip_state_after_delay) {
        g_state_val = g_state_after_delay;
    }
}

xiaotai_err_t xiaotai_require_internal_stack(const char *operation)
{
    assert(operation != NULL);
    ++g_internal_stack_calls;
    return g_internal_stack_rc;
}

int main(void)
{
    static const esp_partition_t ota0 = {.label = "ota_0", .subtype = 0x10};
    static const esp_partition_t factory = {.label = "factory", .subtype = 0x00};

    /* 1. NULL running partition -> no task, no confirm. */
    reset_mocks();
    ota_confirm_schedule();
    assert(g_task_create_calls == 0 && g_confirm_calls == 0);

    /* 2. Non-OTA / single-slot / unsupported / missing otadata errors -> no task, no confirm. */
    static const esp_err_t non_ota_errs[] = {
        ESP_ERR_NOT_SUPPORTED,
        ESP_ERR_NOT_FOUND,
        ESP_ERR_INVALID_ARG,
        ESP_FAIL,
    };
    for (size_t i = 0; i < sizeof(non_ota_errs) / sizeof(non_ota_errs[0]); ++i) {
        reset_mocks();
        g_running = &factory;
        g_state_rc = non_ota_errs[i];
        ota_confirm_schedule();
        assert(g_task_create_calls == 0 && g_confirm_calls == 0);
    }

    /* 3. Non-pending states (VALID / INVALID / ABORTED / NEW / UNDEFINED) -> no task, no confirm. */
    static const esp_ota_img_states_t skip_states[] = {
        ESP_OTA_IMG_VALID,
        ESP_OTA_IMG_INVALID,
        ESP_OTA_IMG_ABORTED,
        ESP_OTA_IMG_NEW,
        ESP_OTA_IMG_UNDEFINED,
    };
    for (size_t i = 0; i < sizeof(skip_states) / sizeof(skip_states[0]); ++i) {
        reset_mocks();
        g_running = &ota0;
        g_state_val = skip_states[i];
        ota_confirm_schedule();
        assert(g_task_create_calls == 0 && g_confirm_calls == 0);
    }

    /* 4. PENDING_VERIFY -> spawns internal-RAM task, delays stability window, confirms once. */
    reset_mocks();
    g_running = &ota0;
    g_state_val = ESP_OTA_IMG_PENDING_VERIFY;
    ota_confirm_schedule();
    assert(g_task_create_calls == 1);
    assert(g_last_task_cfg.stack == XIAOTAI_MEM_INTERNAL);
    assert(g_last_task_cfg.stack_bytes >= 3072U);
    assert(g_last_task_cfg.entry != NULL);
    assert(g_confirm_calls == 0); /* not confirmed before delay window */
    g_last_task_cfg.entry(g_last_task_cfg.arg);
    assert(g_delay_calls == 1 && g_last_delay_ms > 0U);
    assert(g_internal_stack_calls == 1);
    assert(g_confirm_calls == 1 && g_rollback_calls == 0);
    assert(g_log_info_calls == 1 && g_log_warn_calls == 0);
    assert(g_task_exit_calls == 1);

    /* 5. State changed out of PENDING_VERIFY during stability window -> skip confirm. */
    reset_mocks();
    g_running = &ota0;
    g_state_val = ESP_OTA_IMG_PENDING_VERIFY;
    g_flip_state_after_delay = true;
    g_state_after_delay = ESP_OTA_IMG_VALID;
    ota_confirm_schedule();
    assert(g_task_create_calls == 1);
    g_last_task_cfg.entry(g_last_task_cfg.arg);
    assert(g_delay_calls == 1 && g_confirm_calls == 0 && g_task_exit_calls == 1);

    /* 6. Non-internal stack guard failure -> warns and refuses to write flash. */
    reset_mocks();
    g_running = &ota0;
    g_state_val = ESP_OTA_IMG_PENDING_VERIFY;
    g_internal_stack_rc = XIAOTAI_ERR_INVALID_STATE;
    ota_confirm_schedule();
    assert(g_task_create_calls == 1);
    g_last_task_cfg.entry(g_last_task_cfg.arg);
    assert(g_internal_stack_calls == 1 && g_confirm_calls == 0);
    assert(g_log_warn_calls == 1 && g_task_exit_calls == 1);

    /* 7. Confirm flash error -> warns only, does not crash, exits cleanly. */
    reset_mocks();
    g_running = &ota0;
    g_state_val = ESP_OTA_IMG_PENDING_VERIFY;
    g_confirm_rc = ESP_FAIL;
    ota_confirm_schedule();
    assert(g_task_create_calls == 1);
    g_last_task_cfg.entry(g_last_task_cfg.arg);
    assert(g_confirm_calls == 1 && g_log_warn_calls == 1 && g_task_exit_calls == 1);

    /* 8. Task creation failure -> warns only, does not crash. */
    reset_mocks();
    g_running = &ota0;
    g_state_val = ESP_OTA_IMG_PENDING_VERIFY;
    g_task_create_rc = XIAOTAI_ERR_NO_MEM;
    ota_confirm_schedule();
    assert(g_task_create_calls == 1 && g_confirm_calls == 0 && g_log_warn_calls == 1);

    /* 9. Successful unbound boot: assembly becomes ready at 10 seconds. */
    reset_mocks();
    g_running = &ota0;
    g_state_val = ESP_OTA_IMG_PENDING_VERIFY;
    g_ready_at_ms = 10000U;
    ota_confirm_schedule();
    g_last_task_cfg.entry(g_last_task_cfg.arg);
    assert(g_elapsed_ms == 10000U && g_health_calls == 11);
    assert(g_confirm_calls == 1 && g_task_exit_calls == 1);

    /* 10. Bound online: profile accepted before the fallback window. */
    reset_mocks();
    g_running = &ota0;
    g_state_val = ESP_OTA_IMG_PENDING_VERIFY;
    g_ready_at_ms = 3000U;
    ota_confirm_schedule();
    g_last_task_cfg.entry(g_last_task_cfg.arg);
    assert(g_elapsed_ms == 3000U && g_health_calls == 4);
    assert(g_confirm_calls == 1 && g_task_exit_calls == 1);

    /* 11. Bound offline: interrupt the still-pending worker after 20 seconds. */
    reset_mocks();
    g_running = &ota0;
    g_state_val = ESP_OTA_IMG_PENDING_VERIFY;
    g_ready_at_ms = UINT32_MAX;
    ota_confirm_schedule();
    if (setjmp(g_offline_window) == 0) {
        g_last_task_cfg.entry(g_last_task_cfg.arg);
        assert(0 && "offline worker stopped polling");
    }
    assert(g_health_calls == 20 && g_confirm_calls == 0 && g_task_exit_calls == 0);

    /* 12. Unknown health never authorizes either flash operation. */
    reset_mocks();
    g_running = &ota0;
    g_state_val = ESP_OTA_IMG_PENDING_VERIFY;
    g_initial_health = (xiaotai_app_ota_health_t)99;
    ota_confirm_schedule();
    g_last_task_cfg.entry(g_last_task_cfg.arg);
    assert(g_health_calls == 1 && g_delay_calls == 0);
    assert(g_confirm_calls == 0 && g_rollback_calls == 0 && g_task_exit_calls == 1);

    /* 13. Recheck the trial and stack after scheduling, even on startup failure. */
    enum { TRIAL, ALREADY_VALID, READ_ERROR, BAD_STACK };
    for (int scenario = TRIAL; scenario <= BAD_STACK; ++scenario) {
        reset_mocks();
        g_running = &ota0;
        g_state_val = ESP_OTA_IMG_PENDING_VERIFY;
        g_initial_health = XIAOTAI_APP_OTA_START_FAILED;
        ota_confirm_schedule();
        if (scenario == ALREADY_VALID) g_state_val = ESP_OTA_IMG_VALID;
        if (scenario == READ_ERROR) g_state_rc = ESP_FAIL;
        if (scenario == BAD_STACK) g_internal_stack_rc = XIAOTAI_ERR_INVALID_STATE;
        g_last_task_cfg.entry(g_last_task_cfg.arg);
        assert(g_health_calls == 1 && g_delay_calls == 0);
        assert(g_confirm_calls == 0 && g_task_exit_calls == 1);
#if CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
        assert(g_rollback_calls == (scenario == TRIAL));
        assert(g_internal_stack_calls == (scenario == TRIAL || scenario == BAD_STACK));
        assert(g_log_warn_calls >= (scenario == TRIAL ? 2 : 1));
#else
        assert(g_rollback_calls == 0 && g_internal_stack_calls == 0);
#endif
    }

    puts("esp_app_ota_confirm: ok");
    return 0;
}
"""


class EspAppOtaConfirmTest(unittest.TestCase):
    def test_state_machine_and_internal_stack_contract(self) -> None:
        self.run_harness("-DCONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=1")

    def test_rollback_disabled(self) -> None:
        self.run_harness()

    def run_harness(self, *flags: str) -> None:
        with tempfile.TemporaryDirectory(prefix="xiaotai-ota-confirm-") as tmp:
            tmp_dir = Path(tmp)
            inc_dir = tmp_dir / "include"
            for rel, content in MOCK_HEADERS.items():
                path = inc_dir / rel
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(content, encoding="utf-8")
            harness = tmp_dir / "harness.c"
            harness.write_text(HARNESS, encoding="utf-8")
            exe = tmp_dir / "harness"
            compile_res = subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    *flags,
                    f"-I{inc_dir}",
                    f"-I{ROOT / 'common/framework/include'}",
                    f"-I{APP_MAIN.parent}",
                    str(harness),
                    "-o",
                    str(exe),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(
                compile_res.returncode,
                0,
                f"compile failed:\nstdout:\n{compile_res.stdout}\nstderr:\n{compile_res.stderr}",
            )
            run_res = subprocess.run([str(exe)], cwd=tmp_dir, capture_output=True, text=True, check=False, timeout=10)
            self.assertEqual(
                run_res.returncode,
                0,
                f"harness failed:\nstdout:\n{run_res.stdout}\nstderr:\n{run_res.stderr}",
            )
            self.assertIn("esp_app_ota_confirm: ok", run_res.stdout)

    def test_shared_app_wiring_and_cmake_dependencies(self) -> None:
        main_src = APP_MAIN.read_text(encoding="utf-8")
        cmake_src = APP_MAIN_CMAKE.read_text(encoding="utf-8")

        self.assertIn("esp_ota_mark_app_valid_cancel_rollback", main_src)
        self.assertIn("ESP_OTA_IMG_PENDING_VERIFY", main_src)
        self.assertIn("XIAOTAI_MEM_INTERNAL", main_src)
        self.assertNotIn("nvs_flash_deinit_partition", main_src)

        app_main_match = re.search(r"void\s+app_main\s*\(\s*void\s*\)\s*\{([^}]*)\}", main_src, re.S)
        self.assertIsNotNone(app_main_match, "app_main(void) definition missing")
        body = app_main_match.group(1)
        start_pos = body.find("xiaotai_esp_app_start")
        confirm_pos = body.find("ota_confirm_schedule")
        self.assertGreaterEqual(start_pos, 0, "app_main must call xiaotai_esp_app_start")
        self.assertGreater(confirm_pos, start_pos, "ota_confirm_schedule must run after xiaotai_esp_app_start")

        self.assertIn("app_update", cmake_src)
        self.assertIn("esp_partition", cmake_src)


if __name__ == "__main__":
    unittest.main()
