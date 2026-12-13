#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "desktop_thing_identity.h"

#include <cJSON.h>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#ifdef _WIN32
#include <io.h>
#include <sys/stat.h>
#include <windows.h>
#else
#include <unistd.h>
#endif
#include <string.h>

bool desktop_identity_valid(const desktop_thing_identity_t *identity)
{
    if (!identity || identity->mac[17] || !memchr(identity->id, 0, sizeof(identity->id)) ||
        !memchr(identity->key, 0, sizeof(identity->key)) || (!!identity->id[0] != !!identity->key[0]) ||
        !memchr(identity->rtc_client, 0, sizeof(identity->rtc_client)) ||
        (identity->rtc_client[0] && !identity->id[0]) ||
        !memchr(identity->pending_client, 0, sizeof(identity->pending_client)) ||
        !memchr(identity->pending_token, 0, sizeof(identity->pending_token)) ||
        (!!identity->pending_client[0] != !!identity->pending_token[0]) ||
        (identity->pending_client[0] && !identity->id[0]) ||
        (identity->broker_confirmed != 0 && (identity->broker_confirmed != 1 || !identity->pending_client[0])))
        return false;
    for (unsigned i = 0; i < 17; ++i) {
        const unsigned char digit = (unsigned char)identity->mac[i];
        if (i % 3 == 2) {
            if (digit != ':') return false;
        } else if (!digit || !strchr("0123456789ABCDEFabcdef", digit)) {
            return false;
        }
    }
    return true;
}


#define IDENTITY_FILE "device_creds.json"

static bool read_field(const cJSON *root, const char *name, char *out, size_t size)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name);
    if (!item) return true;
    const char *value = cJSON_GetStringValue(item);
    if (!value || strlen(value) >= size) return false;
    memcpy(out, value, strlen(value) + 1);
    return true;
}

desktop_identity_result_t desktop_identity_load(desktop_thing_identity_t *identity)
{
    FILE *file = fopen(IDENTITY_FILE, "rb");
    if (!file) return errno == ENOENT ? DESKTOP_IDENTITY_MISSING : DESKTOP_IDENTITY_ERROR;
    char text[16384];
    size_t count = fread(text, 1, sizeof(text) - 1, file);
    bool complete = feof(file) && !ferror(file) && !memchr(text, 0, count);
    fclose(file);
    text[count] = 0;
    cJSON *root = complete ? cJSON_ParseWithOpts(text, NULL, true) : NULL;
    desktop_thing_identity_t next = {0};
    bool valid = cJSON_IsObject(root) &&
        read_field(root, "mac", next.mac, sizeof(next.mac)) &&
        read_field(root, "device_id", next.id, sizeof(next.id)) &&
        read_field(root, "device_key", next.key, sizeof(next.key)) &&
        read_field(root, "client_id", next.rtc_client, sizeof(next.rtc_client)) &&
        read_field(root, "pending_client", next.pending_client, sizeof(next.pending_client)) &&
        read_field(root, "pending_token", next.pending_token, sizeof(next.pending_token));
    const cJSON *confirmed = cJSON_GetObjectItemCaseSensitive(root, "broker_confirmed");
    if (confirmed && !cJSON_IsBool(confirmed)) valid = false;
    next.broker_confirmed = cJSON_IsTrue(confirmed);
    if (valid) {
        /* Python records have no MAC. The session generates and persists one
         * before the first report, retaining all existing binding fields. */
        desktop_thing_identity_t check = next;
        if (!check.mac[0]) memcpy(check.mac, "02:00:00:00:00:00", sizeof(check.mac));
        valid = desktop_identity_valid(&check);
        OPENSSL_cleanse(&check, sizeof(check));
    }
    if (valid) *identity = next;
    cJSON_Delete(root);
    OPENSSL_cleanse(text, sizeof(text));
    OPENSSL_cleanse(&next, sizeof(next));
    return valid ? DESKTOP_IDENTITY_FOUND : DESKTOP_IDENTITY_ERROR;
}

static bool save_json(const char *text)
{
    unsigned char suffix[8];
    if (RAND_bytes(suffix, sizeof(suffix)) != 1) return false;
    char path[] = ".device-creds-0000000000000000.tmp";
    for (unsigned i = 0; i < sizeof(suffix); ++i) {
        static const char digits[] = "0123456789abcdef";
        path[14 + 2*i] = digits[suffix[i] >> 4];
        path[15 + 2*i] = digits[suffix[i] & 15];
    }
#ifdef _WIN32
    int fd = _open(path, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
    if (fd < 0) return false;
    FILE *file = _fdopen(fd, "wb");
    if (!file) _close(fd);
#else
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return false;
    FILE *file = fdopen(fd, "wb");
    if (!file) close(fd);
#endif
    bool ok = file && fputs(text, file) >= 0 && fputc('\n', file) != EOF && fflush(file) == 0;
    if (ok) {
#ifdef _WIN32
        ok = _commit(fd) == 0;
#else
        ok = fsync(fd) == 0;
#endif
    }
    if (file && fclose(file) != 0) ok = false;
    if (ok) {
#ifdef _WIN32
        ok = MoveFileExA(path, IDENTITY_FILE, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
        ok = rename(path, IDENTITY_FILE) == 0;
#endif
    }
    if (!ok) remove(path);
    return ok;
}

bool desktop_identity_save(const desktop_thing_identity_t *identity)
{
    if (!desktop_identity_valid(identity)) return false;
    cJSON *root = cJSON_CreateObject();
    if (!root) return false;
    bool ok = cJSON_AddStringToObject(root, "mac", identity->mac) &&
        cJSON_AddStringToObject(root, "device_id", identity->id) &&
        cJSON_AddStringToObject(root, "device_key", identity->key) &&
        cJSON_AddStringToObject(root, "client_id", identity->rtc_client) &&
        cJSON_AddBoolToObject(root, "serial_override", !!identity->rtc_client[0]) &&
        cJSON_AddStringToObject(root, "pending_client", identity->pending_client) &&
        cJSON_AddStringToObject(root, "pending_token", identity->pending_token) &&
        cJSON_AddBoolToObject(root, "broker_confirmed", identity->broker_confirmed);
    char *text = ok ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    ok = text && save_json(text);
    if (text) {
        OPENSSL_cleanse(text, strlen(text));
        cJSON_free(text);
    }
    return ok;
}

bool desktop_identity_clear(void)
{
    return remove(IDENTITY_FILE) == 0 || errno == ENOENT;
}
