// SPDX-License-Identifier: MIT
#include "preferences_test.h"
#include <stdatomic.h>

enum { READERS = 12 };
static atomic_uint readers, loaded, reads, waiting;
static _Thread_local bool loading;
static xiaotai_signal_t admitted, release_read, done, all_waiting;
static _Thread_local bool counted;
static _Thread_local uintptr_t internal;
static _Thread_local size_t capacity;

void *__real_xiaotai_mem_alloc(xiaotai_mem_kind_t, size_t);
void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    void *p = __real_xiaotai_mem_alloc(kind, size);
    if (loading && kind == XIAOTAI_MEM_INTERNAL) {
        internal = (uintptr_t)p;
        capacity = size;
    }
    return p;
}

bool __real_xiaotai_signal_take(xiaotai_signal_t *, uint32_t);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *sig, uint32_t ms)
{
    if (loading && sig != &release_read && !counted && ms) {
        /* The entire kernel object belongs to the internal allocation,
         * never to the reader's external stack. */
        CHECK(internal && (uintptr_t)sig >= internal && capacity >= sizeof *sig);
        CHECK((uintptr_t)sig - internal <= capacity - sizeof *sig);
        counted = true;
        if (++waiting == READERS - 1) xiaotai_signal_give(&all_waiting);
    }
    return __real_xiaotai_signal_take(sig, ms);
}

void __real_xiaotai_delay_ms(uint32_t);
void __wrap_xiaotai_delay_ms(uint32_t ms)
{
    CHECK(!loading);
    __real_xiaotai_delay_ms(ms);
}

xiaotai_err_t __real_xiaotai_kv_get_blob_strict(const char *, const char *, void *, size_t *, uint32_t);
xiaotai_err_t __wrap_xiaotai_kv_get_blob_strict(const char *space, const char *key, void *data,
                                                size_t *size, uint32_t timeout)
{
    if (loading) {
        CHECK(++reads == 1);
        counted = true; /* Exclude the KV caller and its own storage-port wait. */
        xiaotai_signal_give(&admitted);
        CHECK(xiaotai_signal_take(&release_read, WAIT_MS));
    }
    return __real_xiaotai_kv_get_blob_strict(space, key, data, size, timeout);
}

static void load(void *arg)
{
    (void)arg;
    xiaotai_task_t self;
    CHECK(!xiaotai_task_borrow_current(&self));
    xiaotai_task_notify(&self);
    loading = true;
    ++readers;
    expect_pref_int("level", 0, 42);
    CHECK(xiaotai_task_wait_notify(0));
    if (++loaded == READERS) xiaotai_signal_give(&done);
    xiaotai_task_exit();
}

int main(void)
{
    static const xiaotai_preference_record_t record = {
        .space = "test", .key = "packed", .size = 1, .version_offset = XIAOTAI_PREFERENCE_NO_VERSION};
    static const xiaotai_preference_binding_t field = {
        .setting = "level", .storage = XIAOTAI_PREFERENCE_FIELD, .record = &record, .raw_max = 100};
    CHECK(!xiaotai_signal_init(&admitted) && !xiaotai_signal_init(&release_read) && !xiaotai_signal_init(&done));
    CHECK(!xiaotai_signal_init(&all_waiting));
    for (int round = 0; round < 8; ++round) {
        test_clear();
        readers = loaded = reads = waiting = 0;
        CHECK(!xiaotai_kv_set("test", "packed", (uint8_t[]){42}, 1, WAIT_MS));
        boot(&field, 1, 1000, NULL);
        for (int i = 0; i < READERS; ++i) {
            xiaotai_task_t task;
            CHECK(!xiaotai_task_create(&(xiaotai_task_config_t){
                .name = "reader", .entry = load, .stack_bytes = 32768,
                .stack = XIAOTAI_MEM_BULK, .priority = 3, .core = XIAOTAI_CORE_ANY}, &task));
            if (!i) CHECK(xiaotai_signal_take(&admitted, WAIT_MS));
        }
        CHECK(xiaotai_signal_take(&all_waiting, WAIT_MS) && waiting == READERS - 1);
        CHECK(readers == READERS && !loaded);
        xiaotai_signal_give(&release_read);
        CHECK(xiaotai_signal_take(&done, WAIT_MS) && loaded == READERS && reads == 1);
        CHECK(pref_stats().loads == READERS);
    }
    test_reset();
    xiaotai_signal_deinit(&admitted);
    xiaotai_signal_deinit(&release_read);
    xiaotai_signal_deinit(&done);
    xiaotai_signal_deinit(&all_waiting);
    return 0;
}
