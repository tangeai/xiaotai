#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "app_identity.h"
#include "device_protocol.h"
#include <cjson/cJSON.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void erase(void *p, size_t n) {
    volatile unsigned char *v = p;
    while (n--) *v++ = 0;
}

int app_identity_fingerprint(int dirfd, char hex[65])
{
    unsigned char data[4096], digest[SHA256_DIGEST_LENGTH];
    struct stat st;
    int fd=openat(dirfd,"identity.json",O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
    if(fd<0)return -errno;
    int result=0;
    if(fstat(fd,&st) || !S_ISREG(st.st_mode) || st.st_uid!=geteuid() ||
       (st.st_mode&077) || st.st_nlink!=1 || st.st_size<2 ||
       st.st_size>(off_t)sizeof(data)) result=-EINVAL;
    size_t used=0;
    while(!result && used<(size_t)st.st_size) {
        ssize_t n=read(fd,data+used,(size_t)st.st_size-used);
        if(n<0 && errno==EINTR)continue;
        if(n<=0){result=n<0 ? -errno : -EIO;break;}
        used+=(size_t)n;
    }
    if(!result) {
        if(!SHA256(data,used,digest)) result=-EIO;
        else for(unsigned i=0;i<SHA256_DIGEST_LENGTH;++i)
            snprintf(hex+i*2,3,"%02x",digest[i]);
    }
    erase(data,sizeof(data));
    erase(digest,sizeof(digest));
    close(fd);return result;
}
static int valid_text(const char *s, size_t max) {
    if (!s || !s[0] || strnlen(s, max) >= max) return 0;
    for (; *s; ++s) if ((unsigned char)*s <= 32 || (unsigned char)*s == 127) return 0;
    return 1;
}

static int load_identity(void *ctx, const char *slot, char *id, size_t ids,
                         char *key, size_t keys) {
    (void)slot;
    AppIdentity *store = ctx;
    if (!id || !key || ids < 2 || keys < 2) return -1;
    id[0] = key[0] = 0;
    int fd = openat(store->dirfd, "identity.json", O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat st;
    char data[4097] = {0};
    int rc = -1;
    cJSON *root = NULL;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 077) || st.st_nlink != 1 || st.st_size < 2 || st.st_size > 4096)
        goto done;
    size_t used = 0;
    while (used < (size_t)st.st_size) {
        ssize_t n = read(fd, data + used, (size_t)st.st_size - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) goto done;
        used += (size_t)n;
    }
    if (memchr(data, 0, used)) goto done;
    root = device_protocol_parse(data, used);
    if (!cJSON_IsObject(root) || cJSON_GetArraySize(root) != 2) goto done;
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(root, "device_id");
    const cJSON *b = cJSON_GetObjectItemCaseSensitive(root, "device_key");
    if (!cJSON_IsString(a) || !cJSON_IsString(b) ||
        !valid_text(a->valuestring, ids) || !valid_text(b->valuestring, keys)) goto done;
    memcpy(id, a->valuestring, strlen(a->valuestring) + 1);
    memcpy(key, b->valuestring, strlen(b->valuestring) + 1);
    rc = 0;
done:
    if (root) {
        cJSON *b = cJSON_GetObjectItemCaseSensitive(root, "device_key");
        if (cJSON_IsString(b) && b->valuestring) erase(b->valuestring, strlen(b->valuestring));
    }
    cJSON_Delete(root);
    erase(data, sizeof(data));
    close(fd);
    return rc;
}

static int save_identity(void *ctx, const char *slot, const char *id, const char *key) {
    (void)slot;
    AppIdentity *store = ctx;
    if (!valid_text(id, 64) || !valid_text(key, 256)) return -1;
    if (store->before_save && store->before_save()) return -1;
    cJSON *root = cJSON_CreateObject();
    if (!root) return -1;
    if (!cJSON_AddStringToObject(root, "device_id", id) ||
        !cJSON_AddStringToObject(root, "device_key", key)) { cJSON_Delete(root); return -1; }
    char *json = cJSON_PrintUnformatted(root);
    cJSON *secret = cJSON_GetObjectItemCaseSensitive(root, "device_key");
    erase(secret->valuestring, strlen(secret->valuestring));
    cJSON_Delete(root);
    if (!json) return -1;
    unsigned char rnd[8];
    char tmp[64] = "";
    int fd = -1, rc = -1;
    size_t length = strlen(json);
    if (device_security_random_bytes(rnd, sizeof(rnd))) goto done;
    snprintf(tmp, sizeof(tmp), ".identity-%02x%02x%02x%02x%02x%02x%02x%02x.tmp",
             rnd[0],rnd[1],rnd[2],rnd[3],rnd[4],rnd[5],rnd[6],rnd[7]);
    fd = openat(store->dirfd, tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) { tmp[0] = 0; goto done; }
    size_t used = 0;
    while (used < length) {
        ssize_t n = write(fd, json + used, length - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) goto done;
        used += (size_t)n;
    }
    if (fsync(fd)) goto done;
    if (close(fd)) { fd = -1; goto done; }
    fd = -1;
    if (renameat(store->dirfd, tmp, store->dirfd, "identity.json")) goto done;
    tmp[0] = 0;
    if (fsync(store->dirfd)) goto done;
    rc = 0;
done:
    if (fd >= 0) close(fd);
    if (tmp[0]) unlinkat(store->dirfd, tmp, 0);
    erase(json, length);
    free(json);
    return rc;
}

static int clear_identity(void *ctx, const char *slot) {
    (void)slot;
    AppIdentity *store = ctx;
    if (unlinkat(store->dirfd, "identity.json", 0) && errno != ENOENT) return -1;
    return fsync(store->dirfd);
}

int app_identity_open(AppIdentity *identity, const char *directory) {
    identity->dirfd = -1;
    identity->before_save = NULL;
    if (mkdir(directory, 0700) && errno != EEXIST) return -1;
    int fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) || st.st_uid != geteuid() || (st.st_mode & 077)) { close(fd); return -1; }
    identity->dirfd = fd;
    if (fstatat(fd, "identity.json", &st, AT_SYMLINK_NOFOLLOW)) {
        if (errno == ENOENT) return 0;
    } else {
        char id[64], key[256];
        int rc = load_identity(identity, "", id, sizeof(id), key, sizeof(key));
        erase(key, sizeof(key));
        if (!rc) return 0;
    }
    app_identity_close(identity);
    return -1;
}

void app_identity_install(AppIdentity *identity, DeviceAdapterV1 *adapter) {
    adapter->identity = (DeviceIdentityOps){identity, load_identity, save_identity, clear_identity};
}
void app_identity_close(AppIdentity *identity) {
    if (identity->dirfd >= 0) close(identity->dirfd);
    identity->dirfd = -1;
}
