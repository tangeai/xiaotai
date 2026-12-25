// SPDX-License-Identifier: MIT
/* One explicitly provisioned VM item. Only port/common/kv_worker.c owns
 * this session. One batch edits a private image and issues one syscfg write. */
#ifdef XIAOTAI_BYLE_KV_SDK_HEADER
#include XIAOTAI_BYLE_KV_SDK_HEADER
#else
#include "system/includes.h"
#include "syscfg_id.h"
#include "device/vm.h"
#endif

#include "kv_backend.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include <string.h>

#ifndef XIAOTAI_BYLE_KV_VM_ID
#define XIAOTAI_BYLE_KV_VM_ID 0
#endif
enum {
    ITEM = XIAOTAI_BYLE_KV_VM_ID,
    LIMIT = 4095, /* BR28 VM stores the length in 12 bits. */
    HEADER = 10, ENTRY = 5,
    BLOB = 0, TEXT = 1, INTEGER = 2,
};
_Static_assert(!ITEM || (ITEM >= CFG_USER_DEFINE_BEGIN && ITEM <= CFG_USER_DEFINE_END),
               "reserve a user VM item, never a system ID");
_Static_assert(HEADER + ENTRY + 2 * XIAOTAI_KV_NAME_MAX + XIAOTAI_KV_VALUE_MAX <= LIMIT,
               "a maximum-sized value must fit");
_Static_assert(XIAOTAI_KV_U8 == 0 && XIAOTAI_KV_I64 == 7, "integer tags");

static struct {
    uint8_t *image;
    size_t used;
    char space[XIAOTAI_KV_NAME_MAX + 1];
    bool writable, dirty;
} job;

static void discard(uint8_t *p)
{
    volatile uint8_t *bytes = p;
    for (size_t i = 0; i < LIMIT; ++i) bytes[i] = 0;
    xiaotai_mem_free(p);
}

/* All lengths, integers and the payload CRC are little endian. */
static uint64_t unpack(const uint8_t *p, unsigned bytes)
{
    uint64_t value = 0;
    while (bytes) value = (value << 8) | p[--bytes];
    return value;
}

static void pack(uint8_t *p, uint64_t value, unsigned bytes)
{
    while (bytes--) {
        *p++ = (uint8_t)value;
        value >>= 8;
    }
}

static uint32_t checksum(void)
{
    uint32_t crc = UINT32_MAX;
    for (size_t i = HEADER; i < job.used; ++i) {
        crc ^= job.image[i];
        for (unsigned j = 0; j < 8; ++j)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    }
    return ~crc;
}

/* Entry: namespace length, key length, type, u16 value length, then
 * namespace and key bytes without NUL, followed by the value. */
static size_t names(const uint8_t *p) { return ENTRY + p[0] + p[1]; }
static size_t length(const uint8_t *p) { return names(p) + (size_t)unpack(p + 3, 2); }

static xiaotai_err_t validate(void)
{
    if (job.used < HEADER || memcmp(job.image, "XKV\x01", 4) ||
        unpack(job.image + 4, 2) != job.used - HEADER) return XIAOTAI_ERR_INVALID_RESPONSE;
    if (unpack(job.image + 6, 4) != checksum()) return XIAOTAI_ERR_INVALID_CRC;

    uint8_t *start = job.image + HEADER, *end = job.image + job.used;
    for (uint8_t *p = start; p < end; p += length(p)) {
        if ((size_t)(end - p) < ENTRY || !p[0] || p[0] > XIAOTAI_KV_NAME_MAX ||
            !p[1] || p[1] > XIAOTAI_KV_NAME_MAX || p[2] > INTEGER + XIAOTAI_KV_I64 ||
            length(p) > (size_t)(end - p) || memchr(p + ENTRY, 0, p[0] + p[1]))
            return XIAOTAI_ERR_INVALID_RESPONSE;
        const size_t n = length(p) - names(p);
        if (n > XIAOTAI_KV_VALUE_MAX ||
            (p[2] >= INTEGER && n != (1u << ((p[2] - INTEGER) / 2))) ||
            (p[2] == TEXT && (!n || memchr(p + names(p), 0, n) != p + length(p) - 1)))
            return XIAOTAI_ERR_INVALID_RESPONSE;
        for (uint8_t *q = start; q < p; q += length(q))
            if (p[0] == q[0] && p[1] == q[1] && !memcmp(p + ENTRY, q + ENTRY, p[0] + p[1]))
                return XIAOTAI_ERR_INVALID_RESPONSE;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t io_error(int rc)
{
    if (rc == VM_NOT_INIT) return XIAOTAI_ERR_INVALID_STATE;
    if (rc == VM_WRITE_OVERFLOW) return XIAOTAI_ERR_NO_MEM;
    return XIAOTAI_FAIL;
}

static xiaotai_err_t load(void)
{
    if (!ITEM) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (job.image) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_err_t stack = xiaotai_require_internal_stack("syscfg_read");
    if (stack != XIAOTAI_OK) return stack;
    job.image = xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, LIMIT);
    if (!job.image) return XIAOTAI_ERR_NO_MEM;
    /* vm_read truncates to capacity. Ask for the entire native range.
     * Missing and bad-CRC records both yield VM_READ_DATA_ERR on this SDK.
     * Never turn an ambiguous read into permission to initialize flash. */
    int rc = syscfg_read(ITEM, job.image, LIMIT);
    if (rc <= 0 || rc > LIMIT) return io_error(rc);
    job.used = (size_t)rc;
    return validate();
}

void xiaotai_kv_backend_close(xiaotai_kv_handle_t handle)
{
    (void)handle;
    if (job.image) discard(job.image);
    memset(&job, 0, sizeof(job));
}

xiaotai_err_t xiaotai_kv_backend_init(void)
{
    xiaotai_err_t err = load();
    xiaotai_kv_backend_close(0);
    return err;
}

bool xiaotai_kv_backend_recovery_error(xiaotai_err_t error)
{
    (void)error;
    return false; /* No BR28 error authorizes destructive recovery. */
}

/* NULL key matches every entry of the current namespace. */
static uint8_t *find(const char *key)
{
    size_t ns = strlen(job.space), k = key ? strlen(key) : 0;
    for (uint8_t *p = job.image + HEADER; p < job.image + job.used; p += length(p))
        if (p[0] == ns && !memcmp(p + ENTRY, job.space, ns) &&
            (!key || (p[1] == k && !memcmp(p + ENTRY + ns, key, k)))) return p;
    return NULL;
}

xiaotai_err_t xiaotai_kv_backend_open(const char *space, bool write, xiaotai_kv_handle_t *handle)
{
    if (job.image) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_err_t err = load();
    if (err == XIAOTAI_OK) {
        memcpy(job.space, space, strlen(space) + 1);
        if (write || find(NULL)) {
            job.writable = write;
            *handle = ITEM;
            return XIAOTAI_OK;
        }
        err = XIAOTAI_ERR_NOT_FOUND;
    }
    xiaotai_kv_backend_close(0);
    return err;
}

static xiaotai_err_t get(xiaotai_kv_handle_t h, const char *key, unsigned tag,
                         bool strict, void *data, size_t *size)
{
    if (!job.image || h != ITEM) return XIAOTAI_ERR_INVALID_STATE;
    uint8_t *p = find(key);
    if (!p) return XIAOTAI_ERR_NOT_FOUND;
    if (p[2] != tag) return strict ? XIAOTAI_ERR_INVALID_ARG : XIAOTAI_ERR_NOT_FOUND;
    size_t capacity = *size;
    *size = length(p) - names(p);
    if (capacity < *size) return XIAOTAI_ERR_INVALID_SIZE;
    if (*size) memcpy(data, p + names(p), *size);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_get(xiaotai_kv_handle_t h, const char *key, bool text,
                                     void *data, size_t *size)
{
    return get(h, key, text ? TEXT : BLOB, false, data, size);
}

xiaotai_err_t xiaotai_kv_backend_get_blob_strict(xiaotai_kv_handle_t h, const char *key,
                                                 void *data, size_t *size)
{
    return get(h, key, BLOB, true, data, size);
}

xiaotai_err_t xiaotai_kv_backend_get_str_strict(xiaotai_kv_handle_t h, const char *key,
                                                void *data, size_t *size)
{
    return get(h, key, TEXT, true, data, size);
}

xiaotai_err_t xiaotai_kv_backend_get_int(xiaotai_kv_handle_t h, const char *key,
                                         xiaotai_kv_int_t type, int64_t *out)
{
    uint8_t bytes[8];
    size_t n = sizeof(bytes);
    xiaotai_err_t err = get(h, key, INTEGER + type, false, bytes, &n);
    if (err) return err;
    uint64_t bits = unpack(bytes, n);
    if ((type & 1) && n < 8 && (bytes[n - 1] & 0x80)) bits |= UINT64_MAX << (8 * n);
    memcpy(out, &bits, sizeof(bits));
    return XIAOTAI_OK;
}

static xiaotai_err_t remove_entries(xiaotai_kv_handle_t h, const char *key)
{
    if (h != ITEM || !job.writable) return XIAOTAI_ERR_INVALID_STATE;
    uint8_t *p;
    while ((p = find(key)) != NULL) {
        size_t n = length(p);
        job.used -= n;
        memmove(p, p + n, (size_t)(job.image + job.used - p));
        job.dirty = true;
        if (key) break;
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_erase(xiaotai_kv_handle_t h, const char *key)
{
    return remove_entries(h, key);
}

xiaotai_err_t xiaotai_kv_backend_erase_all(xiaotai_kv_handle_t h)
{
    return remove_entries(h, NULL);
}

static xiaotai_err_t put(xiaotai_kv_handle_t h, const char *key, unsigned tag,
                         const void *data, size_t n)
{
    xiaotai_err_t err = remove_entries(h, key);
    if (err) return err;
    size_t ns = strlen(job.space), k = strlen(key);
    if (ENTRY + ns + k + n > LIMIT - job.used) return XIAOTAI_ERR_NO_MEM;
    uint8_t *p = job.image + job.used;
    p[0] = (uint8_t)ns;
    p[1] = (uint8_t)k;
    p[2] = (uint8_t)tag;
    pack(p + 3, n, 2);
    memcpy(p + ENTRY, job.space, ns);
    memcpy(p + ENTRY + ns, key, k);
    if (n) memcpy(p + names(p), data, n);
    job.used += length(p);
    job.dirty = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_set(xiaotai_kv_handle_t h, const char *key, bool text,
                                     const void *data, size_t size)
{
    return put(h, key, text ? TEXT : BLOB, data, size);
}

xiaotai_err_t xiaotai_kv_backend_set_int(xiaotai_kv_handle_t h, const char *key,
                                         xiaotai_kv_int_t type, int64_t value)
{
    uint8_t bytes[8];
    unsigned n = 1u << (type / 2);
    pack(bytes, (uint64_t)value, n);
    return put(h, key, INTEGER + type, bytes, n);
}

xiaotai_err_t xiaotai_kv_backend_commit(xiaotai_kv_handle_t h)
{
    if (h != ITEM || !job.writable) return XIAOTAI_ERR_INVALID_STATE;
    if (!job.dirty) return XIAOTAI_OK;
    const xiaotai_err_t stack = xiaotai_require_internal_stack("syscfg_write");
    if (stack != XIAOTAI_OK) return stack;
    /* Reserve readback before changing storage. On the pinned SDK a full
     * write count alone cannot tell whether both flash writes succeeded. */
    uint8_t *check = xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, LIMIT);
    if (!check) return XIAOTAI_ERR_NO_MEM;
    pack(job.image + 4, job.used - HEADER, 2);
    pack(job.image + 6, checksum(), 4);
    int rc = syscfg_write(ITEM, job.image, (uint16_t)job.used);
    xiaotai_err_t err = io_error(rc);
    if (rc == (int)job.used) {
        rc = syscfg_read(ITEM, check, LIMIT);
        if (rc != (int)job.used) err = io_error(rc);
        else if (memcmp(check, job.image, job.used)) err = XIAOTAI_ERR_INVALID_RESPONSE;
        else err = XIAOTAI_OK;
    }
    discard(check);
    return err;
}
