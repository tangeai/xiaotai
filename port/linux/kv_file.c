// SPDX-License-Identifier: MIT
/* The common KV worker serializes one transaction at a time. A failed write
 * never replaces the previously committed values with a partly updated set. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "kv_backend.h"
#include "kv_file.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { MAX_KEYS = 64, NAME_BYTES = XIAOTAI_KV_NAME_MAX + 1, FILE_LIMIT = 4096 };
enum { BLOB = 1, TEXT, INT_BASE };
typedef struct {
    char key[NAME_BYTES];
    unsigned char type;
    size_t size;
    unsigned char data[XIAOTAI_KV_VALUE_MAX];
} Item;
static struct {
    Item items[MAX_KEYS];
    unsigned count;
    bool writing, open, mapped;
    char file[64];
} txn;
static int root = -1;
static const xt_linux_record_t *mapping;
static uint32_t epoch;
_Static_assert(4U + 2U * XIAOTAI_KV_NAME_MAX <= sizeof(txn.file), "namespace file name");

bool xt_linux_kv_map(const xt_linux_record_t *binding)
{
    if (root >= 0 || mapping || !binding ||
        !binding->space || !*binding->space || strlen(binding->space) >= NAME_BYTES ||
        !binding->key || !*binding->key || strlen(binding->key) >= NAME_BYTES ||
        !binding->file || !*binding->file || binding->file[0] == '.' ||
        strchr(binding->file, '/') || !strncmp(binding->file, "kv-", 3) ||
        strlen(binding->file) >= sizeof(txn.file) ||
        !binding->bytes || binding->bytes > XIAOTAI_KV_VALUE_MAX ||
        !binding->decode || !binding->encode) return false;
    mapping = binding;
    return true;
}

static void wipe(void *p, size_t n)
{
    volatile unsigned char *b = p;
    while (n--) *b++ = 0;
}

static int transfer(int fd, void *p, size_t n, bool writing)
{
    unsigned char *b = p;
    while (n) {
        ssize_t k = writing ? write(fd,b,n) : read(fd,b,n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        b += k;
        n -= (size_t)k;
    }
    return 0;
}

xiaotai_err_t xiaotai_kv_backend_init(void)
{
    if (root >= 0) return XIAOTAI_OK;
    const char *dir = getenv("XIAOTAI_STATE_DIR");
    if (!dir || !*dir) return XIAOTAI_ERR_INVALID_ARG;
    if (*dir != '/' || (mkdir(dir,0700) && errno != EEXIST)) return XIAOTAI_FAIL;
    int fd = open(dir,O_DIRECTORY|O_CLOEXEC|O_RDONLY|O_NOFOLLOW);
    if (fd < 0) return XIAOTAI_FAIL;
    struct stat st;
    if (fstat(fd,&st) || st.st_uid != geteuid() || (st.st_mode & 077)) {
        close(fd);
        return XIAOTAI_FAIL;
    }
    root = fd;
    return XIAOTAI_OK;
}

bool xiaotai_kv_backend_recovery_error(xiaotai_err_t err)
{
    /* A storage fault must not trigger an automatic erase. */
    (void)err;
    return false;
}

static int mapped_record(int fd, size_t size, bool writing)
{
    static char text[FILE_LIMIT + 1];
    Item *item = &txn.items[0];
    int result = -1;
    if (writing) {
        if (txn.count != 1 || strcmp(item->key, mapping->key) ||
            item->type != BLOB || item->size != mapping->bytes) return -1;
        size = mapping->encode(item->data, text, sizeof(text));
        if (size && size <= FILE_LIMIT) result = transfer(fd, text, size, true);
    } else if (size && size <= FILE_LIMIT && !transfer(fd, text, size, false) &&
               !memchr(text, 0, size) && mapping->decode(text, size, item->data)) {
        strcpy(item->key, mapping->key);
        item->type = BLOB;
        item->size = mapping->bytes;
        txn.count = 1;
        result = 0;
    }
    wipe(text, sizeof(text));
    return result;
}

static Item *lookup(const char *key)
{
    for (unsigned i=0; i<txn.count; i++)
        if (!strcmp(txn.items[i].key,key)) return &txn.items[i];
    return NULL;
}

/* Compact versioned TLV. File sizes, key uniqueness and types are checked
 * before any previously persisted item becomes visible to callers. */
static int load_values(int fd, size_t size)
{
    uint8_t head[5];
    if (size < sizeof head || transfer(fd,head,sizeof head,false) ||
        memcmp(head,"XTK1",4) || head[4] > MAX_KEYS) return -1;
    size -= sizeof head;
    for (unsigned i=0; i<head[4]; ++i) {
        uint8_t h[4];
        if (size < sizeof h || transfer(fd,h,sizeof h,false)) return -1;
        size -= sizeof h;
        Item *p = &txn.items[i];
        p->type = h[0];
        p->size = (size_t)h[2] | (size_t)h[3]<<8;
        if (p->type < BLOB || p->type > INT_BASE+XIAOTAI_KV_I64 || !h[1] || h[1]>=NAME_BYTES ||
            p->size > sizeof p->data || (p->type >= INT_BASE && p->size != 8) ||
            size < h[1]+p->size || transfer(fd,p->key,h[1],false) || memchr(p->key,0,h[1]) ||
            lookup(p->key) || transfer(fd,p->data,p->size,false)) return -1;
        if (p->type == TEXT && (!p->size || p->data[p->size-1] || memchr(p->data,0,p->size-1))) return -1;
        txn.count++;
        size -= h[1]+p->size;
    }
    return size ? -1 : 0;
}

static int store_values(int fd)
{
    uint8_t head[5] = {'X','T','K','1',(uint8_t)txn.count};
    if (transfer(fd,head,sizeof head,true)) return -1;
    for (unsigned i=0; i<txn.count; ++i) {
        Item *p = &txn.items[i];
        uint8_t h[] = {p->type, (uint8_t)strlen(p->key), (uint8_t)p->size, (uint8_t)(p->size>>8)};
        if (transfer(fd,h,sizeof h,true) || transfer(fd,p->key,h[1],true) ||
            transfer(fd,p->data,p->size,true)) return -1;
    }
    return 0;
}

xiaotai_err_t xiaotai_kv_backend_open(const char *space, bool writing, xiaotai_kv_handle_t *handle)
{
    if (root < 0 || txn.open || !handle || !space || !*space || strlen(space)>=NAME_BYTES)
        return XIAOTAI_ERR_INVALID_ARG;
    wipe(&txn,sizeof txn);
    txn.mapped = mapping && !strcmp(space, mapping->space);
    if (txn.mapped) strcpy(txn.file, mapping->file);
    else {
        strcpy(txn.file,"kv-");
        for (size_t i=0; space[i]; ++i) snprintf(txn.file+3+i*2,3,"%02x",(unsigned char)space[i]);
    }
    int fd = openat(root,txn.file,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
    if (fd < 0) {
        if (errno != ENOENT) return XIAOTAI_FAIL;
        if (!writing) return XIAOTAI_ERR_NOT_FOUND;
    } else {
        struct stat st;
        int bad = fstat(fd,&st) || st.st_uid != geteuid() || (st.st_mode & 077) ||
                  !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size < 0 ||
                  (uint64_t)st.st_size > sizeof(txn) ||
                  (txn.mapped ? mapped_record(fd,(size_t)st.st_size,false) : load_values(fd,(size_t)st.st_size));
        close(fd);
        if (bad) { wipe(&txn,sizeof txn); return XIAOTAI_ERR_INVALID_RESPONSE; }
    }
    txn.writing = writing;
    txn.open = true;
    if (++epoch == 0) ++epoch;
    *handle = epoch;
    return XIAOTAI_OK;
}

void xiaotai_kv_backend_close(xiaotai_kv_handle_t h) { if (txn.open && h == epoch) wipe(&txn,sizeof txn); }

static xiaotai_err_t get(xiaotai_kv_handle_t h, const char *key, int type, bool strict, void *data, size_t *n)
{
    if (!txn.open || h != epoch || !key || !data || !n) return XIAOTAI_ERR_INVALID_ARG;
    Item *p = lookup(key);
    if (!p) return XIAOTAI_ERR_NOT_FOUND;
    if (p->type != type) return strict ? XIAOTAI_ERR_INVALID_ARG : XIAOTAI_ERR_NOT_FOUND;
    size_t cap = *n;
    *n = p->size;
    if (cap < p->size) return XIAOTAI_ERR_INVALID_SIZE;
    memcpy(data,p->data,p->size);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_get(xiaotai_kv_handle_t h, const char *k, bool text, void *data, size_t *n)
{ return get(h,k,text ? TEXT : BLOB,false,data,n); }
xiaotai_err_t xiaotai_kv_backend_get_blob_strict(xiaotai_kv_handle_t h, const char *k, void *data, size_t *n)
{ return get(h,k,BLOB,true,data,n); }
xiaotai_err_t xiaotai_kv_backend_get_str_strict(xiaotai_kv_handle_t h, const char *k, void *data, size_t *n)
{ return get(h,k,TEXT,true,data,n); }
xiaotai_err_t xiaotai_kv_backend_get_int(xiaotai_kv_handle_t h, const char *k, xiaotai_kv_int_t t, int64_t *value)
{
    if ((unsigned)t > XIAOTAI_KV_I64) return XIAOTAI_ERR_INVALID_ARG;
    size_t n = sizeof(*value);
    return get(h,k,INT_BASE+t,false,value,&n);
}

static xiaotai_err_t put(xiaotai_kv_handle_t h, const char *key, unsigned type, const void *data, size_t n)
{
    if (!txn.open || !txn.writing || h != epoch || !data || !key || !*key || strlen(key)>=NAME_BYTES)
        return XIAOTAI_ERR_INVALID_ARG;
    if (n > XIAOTAI_KV_VALUE_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    if (txn.mapped && (type != BLOB || n != mapping->bytes || strcmp(key,mapping->key)))
        return XIAOTAI_ERR_INVALID_ARG;
    if (type == TEXT && (!n || ((const char *)data)[n-1] || memchr(data,0,n-1))) return XIAOTAI_ERR_INVALID_ARG;
    Item *item = lookup(key);
    if (!item) {
        if (txn.count >= MAX_KEYS) return XIAOTAI_ERR_NO_MEM;
        item = &txn.items[txn.count++];
    }
    wipe(item,sizeof *item);
    strcpy(item->key,key);
    item->type = type;
    item->size = n;
    memcpy(item->data,data,n);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_set(xiaotai_kv_handle_t h, const char *k, bool text, const void *p, size_t n)
{ return put(h,k,text ? TEXT : BLOB,p,n); }
xiaotai_err_t xiaotai_kv_backend_set_int(xiaotai_kv_handle_t h, const char *k, xiaotai_kv_int_t t, int64_t value)
{
    if ((unsigned)t > XIAOTAI_KV_I64) return XIAOTAI_ERR_INVALID_ARG;
    return put(h,k,INT_BASE+t,&value,sizeof(value));
}

xiaotai_err_t xiaotai_kv_backend_erase(xiaotai_kv_handle_t h, const char *k)
{
    if (!txn.writing || h != epoch || !k) return XIAOTAI_ERR_INVALID_ARG;
    Item *p = lookup(k);
    if (p) {
        *p = txn.items[--txn.count];
        wipe(&txn.items[txn.count],sizeof(*p));
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_erase_all(xiaotai_kv_handle_t h)
{
    if (!txn.writing || h != epoch) return XIAOTAI_ERR_INVALID_ARG;
    wipe(txn.items,sizeof txn.items);
    txn.count = 0;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_commit(xiaotai_kv_handle_t h)
{
    if (!txn.writing || h != epoch) return XIAOTAI_ERR_INVALID_ARG;
    if (!txn.count) {
        if (unlinkat(root,txn.file,0) && errno != ENOENT) return XIAOTAI_FAIL;
        return fsync(root) ? XIAOTAI_FAIL : XIAOTAI_OK;
    }
    char name[96];
    int fd = -1;
    for (int i=0; i<64; i++) {
        snprintf(name,sizeof name,".%s.tmp.%ld.%d",txn.file,(long)getpid(),i);
        fd = openat(root,name,O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC|O_NOFOLLOW,0600);
        if (fd >= 0 || errno != EEXIST) break;
    }
    if (fd < 0) return XIAOTAI_FAIL;
    int bad = (txn.mapped ? mapped_record(fd,0,true) : store_values(fd)) || fsync(fd);
    if (close(fd)) bad = 1;
    if (bad || renameat(root,name,root,txn.file)) {
        (void)unlinkat(root,name,0);
        return XIAOTAI_FAIL;
    }
    return fsync(root) ? XIAOTAI_FAIL : XIAOTAI_OK;
}
