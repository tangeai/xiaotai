// SPDX-License-Identifier: MIT
/* xiaotai/port/log.h on the host: the app threshold, module thresholds and
 * the thresholds kept across restarts. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "xiaotai/port/log.h"

#include <assert.h>
#include <stdatomic.h>
#include <string.h>

#include "xiaotai/port/kv.h"
#include "xiaotai/port/os.h"

static void test_app_threshold(void)
{
    /* The default is the story: info on, debug off. */
    assert(xiaotai_log_level() == XIAOTAI_LOG_LEVEL_INFO && xiaotai_log_level_max() == XIAOTAI_LOG_LEVEL_DEBUG);
    assert(xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_ERROR, "call") && xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_INFO, "call"));
    assert(!xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, "call"));
    assert(xiaotai_log_set_level(5) == XIAOTAI_ERR_INVALID_ARG && xiaotai_log_level() == XIAOTAI_LOG_LEVEL_INFO);
    assert(xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_OFF) == XIAOTAI_OK);
    assert(!xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_ERROR, "call") && !xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_ERROR, NULL));
    assert(xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_DEBUG) == XIAOTAI_OK);
    assert(xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, "call"));
    assert(xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_INFO) == XIAOTAI_OK);
}

static void test_module_thresholds(void)
{
    const char *name = NULL;
    uint8_t level = 0;
    assert(!xiaotai_log_module_at(0, &name, &level));
    /* Names are module tags; anything else is refused before it takes a slot. */
    assert(xiaotai_log_set_module_level(NULL, 4) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_log_set_module_level("", 4) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_log_set_module_level("Media", 4) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_log_set_module_level("abcdefghijklmnop", 4) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_log_set_module_level("media", 5) == XIAOTAI_ERR_INVALID_ARG);
    /* Giving back a threshold nobody set is not an error and takes no slot. */
    assert(xiaotai_log_set_module_level("media", XIAOTAI_LOG_LEVEL_INHERIT) == XIAOTAI_OK);
    assert(!xiaotai_log_module_at(0, &name, &level));

    /* One module at debug, the rest at info. */
    assert(xiaotai_log_set_module_level("media", XIAOTAI_LOG_LEVEL_DEBUG) == XIAOTAI_OK);
    assert(xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, "media") && !xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, "call"));
    assert(!xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, "media2") && !xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, NULL));
    /* One talkative module below the rest. */
    assert(xiaotai_log_set_module_level("camera.dvp", XIAOTAI_LOG_LEVEL_ERROR) == XIAOTAI_OK);
    assert(!xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_WARN, "camera.dvp") &&
           xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_ERROR, "camera.dvp"));
    assert(xiaotai_log_module_at(0, &name, &level) && !strcmp(name, "media") && level == XIAOTAI_LOG_LEVEL_DEBUG);
    assert(xiaotai_log_module_at(1, &name, &level) && !strcmp(name, "camera.dvp") && level == XIAOTAI_LOG_LEVEL_ERROR);
    assert(!xiaotai_log_module_at(2, &name, &level));
    /* Changing one in place; the app threshold does not touch it. */
    assert(xiaotai_log_set_module_level("media", XIAOTAI_LOG_LEVEL_WARN) == XIAOTAI_OK);
    assert(xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_DEBUG) == XIAOTAI_OK);
    assert(!xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_INFO, "media") && xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, "call"));
    assert(xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_INFO) == XIAOTAI_OK);

    /* The table is static: full means an error, and a freed slot is reused. */
    assert(xiaotai_log_set_module_level("net", 4) == XIAOTAI_OK && xiaotai_log_set_module_level("call", 4) == XIAOTAI_OK);
    assert(xiaotai_log_set_module_level("wechat", 4) == XIAOTAI_ERR_NO_MEM);
    assert(!xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, "wechat"));
    assert(xiaotai_log_set_module_level("net", XIAOTAI_LOG_LEVEL_INHERIT) == XIAOTAI_OK);
    assert(!xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, "net"));
    assert(xiaotai_log_set_module_level("wechat", 4) == XIAOTAI_OK && xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, "wechat"));
    assert(xiaotai_log_module_at(2, &name, &level) && !strcmp(name, "wechat"));
    static const char *const all[] = {"media", "camera.dvp", "wechat", "call"};
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); ++i) {
        assert(xiaotai_log_set_module_level(all[i], XIAOTAI_LOG_LEVEL_INHERIT) == XIAOTAI_OK);
    }
    assert(!xiaotai_log_module_at(0, &name, &level) && !xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, "media"));
}

typedef struct {
    atomic_bool stop;
    atomic_uint torn_hits;
    atomic_uint checks;
    xiaotai_signal_t ready;
    xiaotai_signal_t done;
} log_reader_t;

static const char *const k_debug_tags[] = {"m0_alpha_dbg", "m2_gamma_dbg", "m4_eps_debug"};
static const char *const k_error_tags[] = {"m1_beta_err", "m3_delta_err", "m5_zeta_err"};
static const char *const k_unconfigured_tags[] = {"m0_", "m1_", "m0_beta_err", "m1_alpha_dbg"};

static void log_reader_task(void *arg)
{
    log_reader_t *r = arg;
    xiaotai_signal_give(&r->ready);
    while (!atomic_load_explicit(&r->stop, memory_order_acquire)) {
        /* Error-group tags are only ever ERROR (1) or inherited INFO (3): never DEBUG. */
        for (size_t i = 0; i < sizeof(k_error_tags) / sizeof(k_error_tags[0]); ++i) {
            if (xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, k_error_tags[i])) {
                atomic_fetch_add_explicit(&r->torn_hits, 1U, memory_order_relaxed);
            }
        }
        /* Debug-group tags are only ever DEBUG (4) or inherited INFO (3): always >= WARN. */
        for (size_t i = 0; i < sizeof(k_debug_tags) / sizeof(k_debug_tags[0]); ++i) {
            if (!xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_WARN, k_debug_tags[i])) {
                atomic_fetch_add_explicit(&r->torn_hits, 1U, memory_order_relaxed);
            }
        }
        /* Unconfigured prefix and cross-mix tags must always follow app INFO (3). */
        for (size_t i = 0; i < sizeof(k_unconfigured_tags) / sizeof(k_unconfigured_tags[0]); ++i) {
            if (xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_DEBUG, k_unconfigured_tags[i]) ||
                !xiaotai_log_enabled(XIAOTAI_LOG_LEVEL_WARN, k_unconfigured_tags[i])) {
                atomic_fetch_add_explicit(&r->torn_hits, 1U, memory_order_relaxed);
            }
        }
        atomic_fetch_add_explicit(&r->checks, 1U, memory_order_relaxed);
    }
    xiaotai_signal_give(&r->done);
    xiaotai_task_exit();
}

static void test_module_concurrency(void)
{
    assert(xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_INFO) == XIAOTAI_OK);
    /* Pin slots 0..2 so slot 3 is deterministically rewritten across 6 distinct
     * module names on every cycle. */
    assert(xiaotai_log_set_module_level("slot_a", XIAOTAI_LOG_LEVEL_INFO) == XIAOTAI_OK);
    assert(xiaotai_log_set_module_level("slot_b", XIAOTAI_LOG_LEVEL_INFO) == XIAOTAI_OK);
    assert(xiaotai_log_set_module_level("slot_c", XIAOTAI_LOG_LEVEL_INFO) == XIAOTAI_OK);

    enum { READERS = 3U, ITERATIONS = 10000U };
    static log_reader_t readers[READERS];
    for (unsigned i = 0; i < READERS; ++i) {
        atomic_init(&readers[i].stop, false);
        atomic_init(&readers[i].torn_hits, 0U);
        atomic_init(&readers[i].checks, 0U);
        assert(xiaotai_signal_init(&readers[i].ready) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&readers[i].done) == XIAOTAI_OK);
        xiaotai_task_t handle;
        const xiaotai_task_config_t cfg = {
            .name = "log_reader", .entry = log_reader_task, .arg = &readers[i],
            .stack_bytes = 8192U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 2U, .core = XIAOTAI_CORE_ANY,
        };
        assert(xiaotai_task_create(&cfg, &handle) == XIAOTAI_OK);
    }
    for (unsigned i = 0; i < READERS; ++i) {
        assert(xiaotai_signal_take(&readers[i].ready, 5000U));
    }

    for (unsigned iter = 0; iter < ITERATIONS; ++iter) {
        for (size_t k = 0; k < sizeof(k_debug_tags) / sizeof(k_debug_tags[0]); ++k) {
            assert(xiaotai_log_set_module_level(k_debug_tags[k], XIAOTAI_LOG_LEVEL_DEBUG) == XIAOTAI_OK);
            assert(xiaotai_log_set_module_level(k_debug_tags[k], XIAOTAI_LOG_LEVEL_INHERIT) == XIAOTAI_OK);
            assert(xiaotai_log_set_module_level(k_error_tags[k], XIAOTAI_LOG_LEVEL_ERROR) == XIAOTAI_OK);
            assert(xiaotai_log_set_module_level(k_error_tags[k], XIAOTAI_LOG_LEVEL_INHERIT) == XIAOTAI_OK);
        }
    }

    unsigned total_checks = 0U;
    for (unsigned i = 0; i < READERS; ++i) {
        atomic_store_explicit(&readers[i].stop, true, memory_order_release);
        assert(xiaotai_signal_take(&readers[i].done, 10000U));
        xiaotai_signal_deinit(&readers[i].done);
        xiaotai_signal_deinit(&readers[i].ready);
        assert(atomic_load(&readers[i].torn_hits) == 0U);
        total_checks += atomic_load(&readers[i].checks);
    }
    assert(total_checks > 0U);

    const char *name = NULL;
    uint8_t level = 0;
    assert(xiaotai_log_module_at(0, &name, &level) && !strcmp(name, "slot_a") && level == XIAOTAI_LOG_LEVEL_INFO);
    assert(xiaotai_log_module_at(1, &name, &level) && !strcmp(name, "slot_b") && level == XIAOTAI_LOG_LEVEL_INFO);
    assert(xiaotai_log_module_at(2, &name, &level) && !strcmp(name, "slot_c") && level == XIAOTAI_LOG_LEVEL_INFO);
    assert(!xiaotai_log_module_at(3, &name, &level));

    assert(xiaotai_log_set_module_level("slot_a", XIAOTAI_LOG_LEVEL_INHERIT) == XIAOTAI_OK);
    assert(xiaotai_log_set_module_level("slot_b", XIAOTAI_LOG_LEVEL_INHERIT) == XIAOTAI_OK);
    assert(xiaotai_log_set_module_level("slot_c", XIAOTAI_LOG_LEVEL_INHERIT) == XIAOTAI_OK);
    assert(!xiaotai_log_module_at(0, &name, &level));
}

static void test_stored_thresholds(void)
{
    uint8_t app = 9, system = 9;
    assert(xiaotai_kv_init() == XIAOTAI_OK);
    /* Nothing stored: the defaults stay. */
    xiaotai_log_load();
    assert(!xiaotai_log_saved(&app, &system) && xiaotai_log_level() == XIAOTAI_LOG_LEVEL_INFO);
    assert(xiaotai_log_system_level() == XIAOTAI_LOG_LEVEL_WARN);

    assert(xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_DEBUG) == XIAOTAI_OK);
    assert(xiaotai_log_set_system_level(4) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_log_set_system_level(XIAOTAI_LOG_LEVEL_INFO) == XIAOTAI_OK);
    assert(xiaotai_log_save() == XIAOTAI_OK && xiaotai_kv_flush(1000) == XIAOTAI_OK);
    assert(xiaotai_log_saved(&app, &system) && app == XIAOTAI_LOG_LEVEL_DEBUG && system == XIAOTAI_LOG_LEVEL_INFO);

    /* A restart: the thresholds are back at their defaults until storage is read. */
    assert(xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_INFO) == XIAOTAI_OK);
    assert(xiaotai_log_set_system_level(XIAOTAI_LOG_LEVEL_WARN) == XIAOTAI_OK);
    xiaotai_log_load();
    assert(xiaotai_log_level() == XIAOTAI_LOG_LEVEL_DEBUG && xiaotai_log_system_level() == XIAOTAI_LOG_LEVEL_INFO);

    /* Forgetting keeps what is in force and stores "nothing". */
    assert(xiaotai_log_forget() == XIAOTAI_OK && xiaotai_kv_flush(1000) == XIAOTAI_OK);
    assert(!xiaotai_log_saved(&app, &system) && xiaotai_log_level() == XIAOTAI_LOG_LEVEL_DEBUG);
    assert(xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_INFO) == XIAOTAI_OK);
    assert(xiaotai_log_set_system_level(XIAOTAI_LOG_LEVEL_WARN) == XIAOTAI_OK);
    xiaotai_log_load();
    assert(xiaotai_log_level() == XIAOTAI_LOG_LEVEL_INFO && xiaotai_log_system_level() == XIAOTAI_LOG_LEVEL_WARN);

    /* A value this build cannot apply (written by another build) is ignored field by field. */
    assert(xiaotai_kv_set_int("xt_log", "levels", XIAOTAI_KV_U16, 0x0704, 1000) == XIAOTAI_OK);
    xiaotai_log_load();
    assert(xiaotai_log_level() == XIAOTAI_LOG_LEVEL_DEBUG && xiaotai_log_system_level() == XIAOTAI_LOG_LEVEL_WARN);
    assert(!xiaotai_log_saved(&app, &system));
    assert(xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_INFO) == XIAOTAI_OK);
}

int main(void)
{
    test_app_threshold();
    test_module_thresholds();
    test_module_concurrency();
    test_stored_thresholds();
    /* The macros compile with and without arguments and respect the gate. */
    XIAOTAI_LOGI("log_test", "plain");
    XIAOTAI_LOGD("log_test", "hidden %d", 1);
    XIAOTAI_LOGE("log_test", "shown %s %d", "text", 2);
    return 0;
}
