// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/framework.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/os.h"
#include "xiaotai_mem_host.h"

enum { CMD_COUNT = 32, ROUNDS = 4 };

static char s_names[CMD_COUNT][24];
static char s_helps[CMD_COUNT][24];
static const char s_unset[] = "<unset>";

static atomic_bool s_reader_active;
static atomic_bool s_stop_reader;
static atomic_size_t s_max_seen;
static atomic_uint s_reader_polls;
static unsigned s_invoked;

static xiaotai_err_t dummy_handler(int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    assert(xiaotai_on_owner() && argc == 1 && strcmp(argv[0], s_names[0]) == 0);
    ++s_invoked;
    reply->write(reply->ctx, "ok");
    return XIAOTAI_OK;
}

static void reply_cb(void *ctx, const char *text)
{
    assert(strcmp(text, "ok") == 0);
    ++*(unsigned *)ctx;
}

static void *reader_main(void *arg)
{
    (void)arg;
    atomic_store_explicit(&s_reader_active, true, memory_order_release);
    size_t prev_count = 0;
    while (!atomic_load_explicit(&s_stop_reader, memory_order_acquire)) {
        const size_t count = xiaotai_command_count();
        assert(count >= prev_count && count <= CMD_COUNT);
        prev_count = count;
        for (size_t i = 0; i < count; ++i) {
            const char *name = s_unset;
            const char *help = s_unset;
            xiaotai_command_at(i, &name, &help);
            assert(name != NULL && name != s_unset);
            assert(help != NULL && help != s_unset);
            assert(strcmp(name, s_names[i]) == 0);
            const char *expected_help = (i % 4U == 3U) ? "" : s_helps[i];
            assert(strcmp(help, expected_help) == 0);
        }
        const char *oob_name = s_unset;
        const char *oob_help = s_unset;
        xiaotai_command_at(CMD_COUNT, &oob_name, &oob_help);
        assert(oob_name == s_unset && oob_help == s_unset);
        atomic_store_explicit(&s_max_seen, count, memory_order_release);
        atomic_fetch_add_explicit(&s_reader_polls, 1U, memory_order_relaxed);
    }
    return NULL;
}

static xiaotai_err_t init_commands(void)
{
    while (atomic_load_explicit(&s_reader_polls, memory_order_relaxed) < 8U) {
        xiaotai_delay_ms(1);
    }
    for (size_t i = 0; i < CMD_COUNT; ++i) {
        const char *help = (i % 4U == 3U) ? NULL : s_helps[i];
        assert(xiaotai_command_register(s_names[i], help, dummy_handler) == XIAOTAI_OK);
        if (i == 0U) {
            assert(xiaotai_command_register(s_names[0], "dup", dummy_handler) == XIAOTAI_ERR_INVALID_STATE);
        }
    }
    while (atomic_load_explicit(&s_max_seen, memory_order_acquire) < CMD_COUNT) {
        xiaotai_delay_ms(1);
    }
    return XIAOTAI_OK;
}

int main(void)
{
    for (size_t i = 0; i < CMD_COUNT; ++i) {
        snprintf(s_names[i], sizeof(s_names[i]), "AT+PUB%02zu", i);
        snprintf(s_helps[i], sizeof(s_helps[i]), "help-%02zu", i);
    }
    assert(xiaotai_kv_init() == XIAOTAI_OK);
    const int64_t baseline = xiaotai_mem_host_outstanding();

    assert(xiaotai_command_count() == 0U);
    const char *name = s_unset;
    const char *help = s_unset;
    xiaotai_command_at(0, &name, &help);
    assert(name == s_unset && help == s_unset);

    static const xiaotai_module_t mod = {.name = "cmdpub", .init = init_commands};
    static const xiaotai_module_t *const modules[] = {&mod};
    const xiaotai_framework_config_t cfg = {.modules = modules, .module_count = 1};

    for (unsigned round = 0; round < ROUNDS; ++round) {
        atomic_store_explicit(&s_reader_active, false, memory_order_relaxed);
        atomic_store_explicit(&s_stop_reader, false, memory_order_relaxed);
        atomic_store_explicit(&s_max_seen, 0U, memory_order_relaxed);
        atomic_store_explicit(&s_reader_polls, 0U, memory_order_relaxed);

        pthread_t reader;
        assert(pthread_create(&reader, NULL, reader_main, NULL) == 0);
        while (!atomic_load_explicit(&s_reader_active, memory_order_acquire) ||
               atomic_load_explicit(&s_reader_polls, memory_order_relaxed) < 4U) {
            xiaotai_delay_ms(1);
        }

        /* Reader thread concurrently calls xiaotai_command_count()/at() while
         * prepare() publishes s_registry and init_commands() registers entries. */
        assert(xiaotai_framework_start(&cfg) == XIAOTAI_OK);
        assert(xiaotai_command_count() == CMD_COUNT);

        atomic_store_explicit(&s_stop_reader, true, memory_order_release);
        assert(pthread_join(reader, NULL) == 0);

        unsigned replies = 0;
        const xiaotai_reply_t out = {.write = reply_cb, .ctx = &replies};
        assert(xiaotai_command_run(s_names[0], &out, 1000) == XIAOTAI_OK);
        assert(replies == 1U && s_invoked == round + 1U);

        xiaotai_framework_reset();
        assert(xiaotai_command_count() == 0U);
        assert(xiaotai_mem_host_outstanding() == baseline);
    }
    return 0;
}
