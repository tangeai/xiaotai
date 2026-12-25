// SPDX-License-Identifier: MIT
/* The common KV worker serializes one transaction at a time. A failed write
 * never replaces the previously committed values with a partly updated set.
 * The record layout for identity is projected onto the existing two-key file. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "kv_backend.h"
#include <cjson/cJSON.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { MAX_KEYS = 64, NAME_BYTES = XIAOTAI_KV_NAME_MAX + 1, RECORD = 322, ID_BYTES = 65 };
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
    bool writing, open, identity;
    char file[64];
} txn;
static int root = -1;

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
    if (!dir || !*dir) dir = "/userdata/tirtc";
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
    /* Never authorize recovery as an unbound device on storage faults. */
    (void)err;
    return false;
}

static bool valid_field(const char *p, size_t capacity)
{
    if (!p || !*p || strnlen(p,capacity) >= capacity) return false;
    for (; *p; p++) if ((unsigned char)*p <= 32 || *p == 127) return false;
    return true;
}

static int load_identity(int fd, size_t size)
{
    if (size < 2 || size > 4096) return -1;
    char text[4097] = {0};
    int rc = -1;
    cJSON *doc = NULL, *secret = NULL;
    if (transfer(fd,text,size,false) || memchr(text,0,size) || strstr(text,"\\u0000")) goto done;
    doc = cJSON_ParseWithOpts(text,NULL,1);
    if (!cJSON_IsObject(doc) || cJSON_GetArraySize(doc) != 2) goto done;
    cJSON *id = cJSON_GetObjectItemCaseSensitive(doc,"device_id");
    secret = cJSON_GetObjectItemCaseSensitive(doc,"device_key");
    if (!cJSON_IsString(id) || !cJSON_IsString(secret) ||
        !valid_field(id->valuestring,ID_BYTES) || !valid_field(secret->valuestring,RECORD-ID_BYTES)) goto done;
    Item *item = &txn.items[0];
    strcpy(item->key,"identity");
    item->type = BLOB;
    item->size = RECORD;
    strcpy((char *)item->data,id->valuestring);
    strcpy((char *)item->data+ID_BYTES,secret->valuestring);
    txn.count = 1;
    rc = 0;
done:
    if (cJSON_IsString(secret)) wipe(secret->valuestring,strlen(secret->valuestring));
    cJSON_Delete(doc);
    wipe(text,sizeof(text));
    return rc;
}

static int store_identity(int fd)
{
    const Item *item = &txn.items[0];
    const char *id = (const char *)item->data, *key = id + ID_BYTES;
    if (txn.count != 1 || strcmp(item->key,"identity") || item->type != BLOB ||
        item->size != RECORD || !valid_field(id,ID_BYTES) || !valid_field(key,RECORD-ID_BYTES)) return -1;
    cJSON *doc = cJSON_CreateObject();
    if (!doc) return -1;
    cJSON *secret = cJSON_AddStringToObject(doc,"device_key",key);
    char *json = secret && cJSON_AddStringToObject(doc,"device_id",id) ? cJSON_PrintUnformatted(doc) : NULL;
    if (secret) wipe(secret->valuestring,strlen(secret->valuestring));
    cJSON_Delete(doc);
    if (!json) return -1;
    size_t n = strlen(json);
    int rc = transfer(fd,json,n,true);
    wipe(json,n);
    cJSON_free(json);
    return rc;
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
    txn.identity = !strcmp(space,"identity");
    if (txn.identity) strcpy(txn.file,"identity.json");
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
                  (txn.identity ? load_identity(fd,(size_t)st.st_size) : load_values(fd,(size_t)st.st_size));
        close(fd);
        if (bad) { wipe(&txn,sizeof txn); return XIAOTAI_ERR_INVALID_RESPONSE; }
    }
    txn.writing = writing;
    txn.open = true;
    *handle = 1;
    return XIAOTAI_OK;
}

void xiaotai_kv_backend_close(xiaotai_kv_handle_t h) { if (h == 1) wipe(&txn,sizeof txn); }

static xiaotai_err_t get(xiaotai_kv_handle_t h, const char *key, int type, bool strict, void *data, size_t *n)
{
    if (!txn.open || h != 1 || !key || !data || !n) return XIAOTAI_ERR_INVALID_ARG;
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
    size_t n = sizeof(*value);
    return get(h,k,INT_BASE+t,false,value,&n);
}

static xiaotai_err_t put(xiaotai_kv_handle_t h, const char *key, unsigned type, const void *data, size_t n)
{
    if (!txn.open || !txn.writing || h != 1 || !data || !key || !*key || strlen(key)>=NAME_BYTES)
        return XIAOTAI_ERR_INVALID_ARG;
    if (n > XIAOTAI_KV_VALUE_MAX) return XIAOTAI_ERR_INVALID_SIZE;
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
{ return put(h,k,INT_BASE+t,&value,sizeof(value)); }

xiaotai_err_t xiaotai_kv_backend_erase(xiaotai_kv_handle_t h, const char *k)
{
    if (!txn.writing || h != 1 || !k) return XIAOTAI_ERR_INVALID_ARG;
    Item *p = lookup(k);
    if (p) {
        *p = txn.items[--txn.count];
        wipe(&txn.items[txn.count],sizeof(*p));
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_erase_all(xiaotai_kv_handle_t h)
{
    if (!txn.writing || h != 1) return XIAOTAI_ERR_INVALID_ARG;
    txn.count = 0;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_commit(xiaotai_kv_handle_t h)
{
    if (!txn.writing || h != 1) return XIAOTAI_ERR_INVALID_ARG;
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
    int bad = (txn.identity ? store_identity(fd) : store_values(fd)) || fsync(fd);
    if (close(fd)) bad = 1;
    if (bad || renameat(root,name,root,txn.file)) {
        (void)unlinkat(root,name,0);
        return XIAOTAI_FAIL;
    }
    return fsync(root) ? XIAOTAI_FAIL : XIAOTAI_OK;
}
