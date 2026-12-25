// SPDX-License-Identifier: MIT
/* The parent never starts a worker. Only the mock flash bytes survive
 * between children, so no port state can satisfy a cold read. */
#include "mock_kv.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai_mem_host.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

enum { LIMIT = 4095, WAIT = 3000 };
static struct flash {
    unsigned len;
    uint8_t bytes[LIMIT];
} *flash;
static const uint8_t empty[] = {'X','K','V',1,0,0,0,0,0,0};
static unsigned writes;
static int read_error;
static enum { NORMAL, SHORT, FULL, LOST, BLOCK } mode;
static xiaotai_signal_t entered, resume, callback;
static unsigned callbacks;
static void *images[2];
static atomic_uint fail_image;

void *__real_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size);
void __real_xiaotai_mem_free(void *p);

void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    if (size != LIMIT) return __real_xiaotai_mem_alloc(kind, size);
    assert(kind == XIAOTAI_MEM_INTERNAL);
    if (fail_image && !--fail_image) return NULL;
    unsigned i = images[0] != NULL;
    assert(!images[i]);
    return images[i] = __real_xiaotai_mem_alloc(kind, size);
}

void __wrap_xiaotai_mem_free(void *p)
{
    if (p) for (unsigned i = 0; i < 2; ++i) if (images[i] == p) {
        for (unsigned n = 0; n < LIMIT; ++n) assert(((uint8_t *)p)[n] == 0);
        images[i] = NULL;
    }
    __real_xiaotai_mem_free(p);
}

int syscfg_read(uint16_t id, void *data, uint16_t len)
{
    assert(id == XIAOTAI_BYLE_KV_VM_ID);
    if (read_error) return read_error;
    if (!flash->len) return VM_READ_DATA_ERR; /* Same as a failed VM checksum. */
    if (len > flash->len) len = flash->len;
    memcpy(data, flash->bytes, len);
    return len;
}

int syscfg_write(uint16_t id, void *data, uint16_t len)
{
    assert(id == XIAOTAI_BYLE_KV_VM_ID && len && len <= LIMIT);
    ++writes;
    if (mode == BLOCK) {
        xiaotai_signal_give(&entered);
        assert(xiaotai_signal_take(&resume, WAIT));
        return VM_WRITE_OVERFLOW;
    }
    if (mode == SHORT) return len - 1;
    if (mode == FULL) return VM_WRITE_OVERFLOW;
    if (mode != LOST) {
        flash->len = len;
        memcpy(flash->bytes, data, len);
    }
    return len;
}

static void done(xiaotai_err_t result, void *ctx)
{
    assert(ctx == &callbacks && result == XIAOTAI_ERR_NO_MEM);
    ++callbacks;
    assert(xiaotai_kv_flush(0) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_signal_give(&callback);
    assert(xiaotai_signal_take(&resume, WAIT));
}

static void errors(void)
{
    xiaotai_err_t local;
    const int64_t empty_heap = xiaotai_mem_host_outstanding();
    assert(!xiaotai_kv_flush(0));
    assert(xiaotai_kv_init_boot(&local) != XIAOTAI_OK && local == XIAOTAI_OK);
    flash->len = sizeof(empty);
    memcpy(flash->bytes, empty, sizeof(empty));
    flash->bytes[0] ^= 1;
    assert(xiaotai_kv_init() != XIAOTAI_OK);
    flash->bytes[0] ^= 1;
    flash->bytes[6] ^= 1;
    assert(xiaotai_kv_init() != XIAOTAI_OK);
    flash->bytes[6] ^= 1;
    read_error = VM_NOT_INIT;
    assert(xiaotai_kv_init() == XIAOTAI_ERR_INVALID_STATE);
    read_error = 0;
    fail_image = 1;
    assert(xiaotai_kv_init_boot(&local) == XIAOTAI_ERR_NO_MEM && local == XIAOTAI_OK);
    assert(!writes && !images[0] && !images[1]);
    assert(xiaotai_mem_host_outstanding() == empty_heap);
    assert(!xiaotai_kv_init() && !xiaotai_kv_init());

    const int64_t baseline = xiaotai_mem_host_outstanding();
    for (unsigned nth = 1; nth <= 2; ++nth) {
        fail_image = nth;
        assert(xiaotai_kv_set_u8("ns", "k", 3, WAIT) == XIAOTAI_ERR_NO_MEM);
        assert(!writes && xiaotai_mem_host_outstanding() == baseline);
    }
    read_error = VM_READ_DATA_ERR;
    assert(xiaotai_kv_erase_space("ns", WAIT) != XIAOTAI_OK && !writes);
    read_error = 0;
    mode = SHORT;
    assert(xiaotai_kv_set_u8("ns", "k", 3, WAIT) != XIAOTAI_OK);
    mode = LOST; /* A positive byte count without the corresponding data. */
    assert(xiaotai_kv_set_u8("ns", "k", 3, WAIT) != XIAOTAI_OK);
    mode = NORMAL;
    assert(!xiaotai_kv_set_u8("ns", "k", 2, WAIT));
    mode = LOST;
    assert(xiaotai_kv_set_u8("ns", "k", 3, WAIT) == XIAOTAI_ERR_INVALID_RESPONSE);
    mode = NORMAL;
    assert(!xiaotai_kv_erase_space("ns", WAIT));
    mode = FULL;
    assert(xiaotai_kv_set_u8("ns", "k", 3, WAIT) == XIAOTAI_ERR_NO_MEM);
    assert(!xiaotai_signal_init(&entered) && !xiaotai_signal_init(&callback));
    assert(!xiaotai_signal_init(&resume));
    xiaotai_kv_stats_t before, after;
    xiaotai_kv_stats(&before);
    mode = BLOCK;
    xiaotai_kv_op_t op = {.kind = XIAOTAI_KV_OP_SET_STR, .key = "k", .data = "demo"};
    assert(!xiaotai_kv_commit_async("ns", &op, 1, done, &callbacks));
    assert(xiaotai_signal_take(&entered, WAIT) && !callbacks);
    assert(xiaotai_kv_flush(0) == XIAOTAI_ERR_TIMEOUT);
    xiaotai_signal_give(&resume);
    assert(xiaotai_signal_take(&callback, WAIT));
    assert(xiaotai_kv_flush(1) == XIAOTAI_ERR_TIMEOUT);
    xiaotai_signal_give(&resume);
    assert(!xiaotai_kv_flush(WAIT));
    xiaotai_kv_stats(&after);
    assert(callbacks == 1 && after.failures == before.failures + 1);
    assert(after.completed == before.completed + 1 && after.submitted == before.submitted + 1);
    assert(xiaotai_mem_host_outstanding() == baseline);
    xiaotai_signal_deinit(&entered);
    xiaotai_signal_deinit(&callback);
    xiaotai_signal_deinit(&resume);
    assert(flash->len == sizeof(empty) && !memcmp(flash->bytes, empty, sizeof(empty)));
}

static void populate(void)
{
    assert(!xiaotai_kv_init());
    uint8_t blob[XIAOTAI_KV_VALUE_MAX];
    memset(blob, 0x5a, sizeof(blob));
    assert(!xiaotai_kv_set("a:b", "c", blob, sizeof(blob), WAIT));
    assert(!xiaotai_kv_set_str_async("a", "b:c", "example"));
    assert(!xiaotai_kv_flush(WAIT));
    const xiaotai_kv_op_t ops[] = {
        {.kind = XIAOTAI_KV_OP_SET_STR, .key = "key", .data = "temporary"},
        {.kind = XIAOTAI_KV_OP_SET_INT, .key = "key", .int_type = XIAOTAI_KV_I16, .number = -32768},
        {.kind = XIAOTAI_KV_OP_SET, .key = "empty"},
    };
    assert(!xiaotai_kv_commit("a", ops, 3, WAIT) && writes == 3);
    const xiaotai_kv_op_t overflow[] = {
        {.kind = XIAOTAI_KV_OP_ERASE, .key = "key"},
        {.kind = XIAOTAI_KV_OP_SET, .key = "too-big", .data = blob, .size = sizeof(blob)},
    };
    assert(xiaotai_kv_commit("a", overflow, 2, WAIT) == XIAOTAI_ERR_NO_MEM);
    assert(writes == 3);
    const int64_t numbers[] = {255, -128, 65535, -32768, UINT32_MAX, INT32_MIN, -1, INT64_MIN};
    for (unsigned i = 0; i < 8; ++i) {
        int64_t n = 0;
        assert(!xiaotai_kv_set_int("a", "int", i, numbers[i], WAIT));
        assert(!xiaotai_kv_get_int("a", "int", i, &n, WAIT) && n == numbers[i]);
    }
}

static void reload(void)
{
    assert(!xiaotai_kv_init());
    uint8_t data[XIAOTAI_KV_VALUE_MAX] = {0};
    size_t size = 1;
    assert(xiaotai_kv_get("a:b", "c", data, &size, WAIT) == XIAOTAI_ERR_INVALID_SIZE);
    assert(size == sizeof(data) && !data[0]);
    assert(!xiaotai_kv_get_blob_strict("a:b", "c", data, &size, WAIT));
    for (unsigned i = 0; i < sizeof(data); ++i) assert(data[i] == 0x5a);
    char text[16];
    assert(!xiaotai_kv_get_str_strict("a", "b:c", text, sizeof(text), WAIT));
    assert(!strcmp(text, "example"));
    assert(xiaotai_kv_get_str_strict("a", "key", text, sizeof(text), WAIT) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_kv_get("a", "key", data, &size, WAIT) == XIAOTAI_ERR_NOT_FOUND);
    assert(xiaotai_kv_get_blob_strict("a", "key", data, &size, WAIT) == XIAOTAI_ERR_INVALID_ARG);
    int64_t n = 0;
    assert(!xiaotai_kv_get_int("a", "key", XIAOTAI_KV_I16, &n, WAIT) && n == -32768);
    assert(!xiaotai_kv_get("a", "empty", data, &size, WAIT) && size == 0);
    assert(!xiaotai_kv_erase("a", "key", WAIT));
    assert(!xiaotai_kv_erase("a", "key", WAIT));
    assert(!xiaotai_kv_erase_space("a:b", WAIT));
    assert(!xiaotai_kv_erase_space("absent", WAIT) && writes == 2);
}

static void erased(void)
{
    assert(!xiaotai_kv_init());
    char text[16];
    int64_t n;
    xiaotai_kv_read_stage_t stage;
    assert(xiaotai_kv_get_int_with_stage("a", "key", XIAOTAI_KV_I16, &n, &stage, WAIT)
           == XIAOTAI_ERR_NOT_FOUND && stage == XIAOTAI_KV_READ_STAGE_ENTRY);
    assert(xiaotai_kv_get_int_with_stage("a:b", "c", XIAOTAI_KV_U8, &n, &stage, WAIT)
           == XIAOTAI_ERR_NOT_FOUND && stage == XIAOTAI_KV_READ_STAGE_OPEN);
    assert(!xiaotai_kv_get_str("a", "b:c", text, sizeof(text), WAIT) && !strcmp(text, "example"));
    assert(!xiaotai_kv_erase_space("a", WAIT));
    assert(flash->len == sizeof(empty) && !memcmp(flash->bytes, empty, sizeof(empty)));
}

int main(void)
{
    flash = mmap(NULL, sizeof(*flash), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    assert(flash != MAP_FAILED);
    void (*boots[])(void) = {errors, populate, reload, erased};
    for (unsigned i = 0; i < sizeof(boots) / sizeof(boots[0]); ++i) {
        pid_t pid = fork();
        assert(pid >= 0);
        if (!pid) {
            boots[i]();
            assert(!images[0] && !images[1]);
            _exit(0);
        }
        int status;
        assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
    }
    assert(!munmap(flash, sizeof(*flash)));
    puts("BR28 KV worker, storage errors, readback and cold erase passed");
}
