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

/* The unassigned target compiles kv_vm.c without any ID override. */
#ifndef XIAOTAI_BYLE_KV_VM_ID
#define XIAOTAI_BYLE_KV_VM_ID 0
#endif

enum { LIMIT = 4095, WAIT = 3000 };
static struct flash {
    unsigned len;
    uint8_t bytes[LIMIT];
} *flash;
static const uint8_t empty[] = {'X','K','V',1,0,0,0,0,0,0};
static unsigned reads, writes, allocs;
static int read_error;
static enum { NORMAL, SHORT, FULL, LOST, BLOCK } mode;
static xiaotai_signal_t entered, resume, callback;
static unsigned callbacks;
static void *images[2];
static atomic_uint fail_image, fail_guard;

xiaotai_err_t __real_xiaotai_require_internal_stack(const char *operation);

xiaotai_err_t __wrap_xiaotai_require_internal_stack(const char *operation)
{
    if (fail_guard && !--fail_guard) return XIAOTAI_ERR_INVALID_STATE;
    return __real_xiaotai_require_internal_stack(operation);
}

void *__real_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size);
void __real_xiaotai_mem_free(void *p);

void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    if (size != LIMIT) return __real_xiaotai_mem_alloc(kind, size);
    assert(kind == XIAOTAI_MEM_INTERNAL);
    ++allocs;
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
    ++reads;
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

static void guards(void)
{
    /* A valid image would make both requests succeed without the guards. */
    xiaotai_err_t local;
    const int64_t heap = xiaotai_mem_host_outstanding();
    fail_guard = 1;
    assert(xiaotai_kv_init_boot(&local) == XIAOTAI_ERR_INVALID_STATE && local == XIAOTAI_OK);
    assert(!fail_guard && !reads && !writes && !allocs);
    assert(xiaotai_mem_host_outstanding() == heap);
    assert(!xiaotai_kv_init());
    const int64_t ready = xiaotai_mem_host_outstanding();

    fail_guard = 1; /* Refuse open before allocating or reading. */
    assert(xiaotai_kv_set_u8("ns", "k", 3, WAIT) == XIAOTAI_ERR_INVALID_STATE);
    assert(!fail_guard && reads == 1 && allocs == 1 && !writes);
    fail_guard = 2; /* Allow open, refuse commit before reserving readback. */
    assert(xiaotai_kv_set_u8("ns", "k", 3, WAIT) == XIAOTAI_ERR_INVALID_STATE);
    assert(!fail_guard && reads == 2 && allocs == 2 && !writes);
    assert(xiaotai_mem_host_outstanding() == ready);
    assert(!xiaotai_kv_set_u8("ns", "k", 3, WAIT));
    assert(!xiaotai_kv_erase_space("ns", WAIT));
}

/* Compute a fresh IEEE CRC for each malformed payload so that rejection
 * actually exercises the record parser, not the checksum error path. */
static void malformed(void)
{
    static const struct { unsigned len; uint8_t data[16]; } bad[] = {
        {4, {1,1,0,0}},                          /* partial entry header */
        {6, {1,1,0,0,0,'a'}},                    /* missing key */
        {7, {1,1,0,1,0,'a','k'}},                /* missing value */
        {7, {0,1,0,1,0,'k',0}},                  /* empty namespace */
        {7, {1,0,0,1,0,'a',0}},                  /* empty key */
        {7, {1,1,0,0,0,0,'k'}},                  /* NUL in namespace */
        {7, {1,1,0,0,0,'a',0}},                  /* NUL in key */
        {7, {1,1,10,0,0,'a','k'}},               /* unknown tag */
        {7, {1,1,1,0,0,'a','k'}},                /* string without storage */
        {8, {1,1,1,1,0,'a','k','x'}},            /* missing terminator */
        {9, {1,1,1,2,0,'a','k',0,0}},            /* embedded NUL */
        {9, {1,1,2,2,0,'a','k',1,2}},            /* long U8 */
        {8, {1,1,9,1,0,'a','k',0}},              /* short I64 */
        {14,{1,1,0,0,0,'a','k',1,1,0,0,0,'a','k'}}, /* duplicate key */
    };
    assert(!xiaotai_kv_init());
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        uint32_t crc = UINT32_MAX;
        for (unsigned j = 0; j < bad[i].len; ++j) {
            crc ^= bad[i].data[j];
            for (unsigned bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
        flash->len = sizeof(empty) + bad[i].len;
        flash->bytes[4] = (uint8_t)bad[i].len;
        for (unsigned j = 0; j < 4; ++j) flash->bytes[6 + j] = (uint8_t)(~crc >> (8 * j));
        memcpy(flash->bytes + sizeof(empty), bad[i].data, bad[i].len);
        assert(xiaotai_kv_set_u8("a", "k", 7, WAIT) == XIAOTAI_ERR_INVALID_RESPONSE);
        assert(!writes && !images[0] && !images[1]);
    }
    flash->len = sizeof(empty);
    memcpy(flash->bytes, empty, sizeof(empty));
}

static void capacity(void)
{
    /* Header 10 + two entries of 5 + 1 + 1 bytes + 2048 + 2023 = 4095. */
    uint8_t a[2048], b[2024], value[2048];
    memset(a, 0x41, sizeof(a));
    memset(b, 0x42, sizeof(b));
    assert(!xiaotai_kv_init());
    assert(!xiaotai_kv_set("a", "k", a, sizeof(a), WAIT));
    assert(!xiaotai_kv_set("b", "k", b, sizeof(b) - 1, WAIT));
    assert(flash->len == LIMIT && writes == 2);
    assert(xiaotai_kv_set("b", "k", b, sizeof(b), WAIT) == XIAOTAI_ERR_NO_MEM);
    assert(flash->len == LIMIT && writes == 2);
    size_t n = sizeof(value);
    assert(!xiaotai_kv_get("a", "k", value, &n, WAIT));
    assert(n == sizeof(a) && !memcmp(value, a, n));
    assert(!xiaotai_kv_erase_space("a", WAIT));
    n = sizeof(value);
    assert(!xiaotai_kv_get("b", "k", value, &n, WAIT));
    assert(n == sizeof(b) - 1 && !memcmp(value, b, n));
    assert(!xiaotai_kv_erase("b", "k", WAIT));
    assert(flash->len == sizeof(empty));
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
    if (!XIAOTAI_BYLE_KV_VM_ID) {
        xiaotai_err_t local;
        const int64_t heap = xiaotai_mem_host_outstanding();
        assert(xiaotai_kv_init_boot(&local) == XIAOTAI_ERR_NOT_SUPPORTED);
        assert(local == XIAOTAI_OK && !reads && !writes && !allocs);
        assert(xiaotai_mem_host_outstanding() == heap);
        assert(!munmap(flash, sizeof(*flash)));
        return 0;
    }
    void (*boots[])(void) = {errors, guards, malformed, capacity, populate, reload, erased};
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
