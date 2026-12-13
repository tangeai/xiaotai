#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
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


#include "desktop_paths.h"

#ifdef _WIN32
typedef wchar_t identity_path_t[4096];
#define remove_file _wremove
#else
typedef char identity_path_t[4096];
#define remove_file remove
#endif

static bool identity_path(identity_path_t path, const char *name)
{
    char root[4096], full[4096];
    if (!desktop_root(root)) return false;
    int n = snprintf(full, sizeof(full), "%s" DESKTOP_SEP "%s", root, name);
    if (n < 0 || n >= (int)sizeof(full)) return false;
#ifdef _WIN32
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, full, -1, path, 4096) > 0;
#else
    memcpy(path, full, n + 1);
    return true;
#endif
}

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
    identity_path_t target;
    if (!identity_path(target, "device_creds.json")) return DESKTOP_IDENTITY_ERROR;
#ifdef _WIN32
    FILE *file = _wfopen(target, L"rb");
#else
    FILE *file = fopen(target, "rb");
#endif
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
    valid = valid && desktop_identity_valid(&next);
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
    char name[] = ".device-creds-0000000000000000.tmp";
    for (unsigned i = 0; i < sizeof(suffix); ++i) {
        static const char digits[] = "0123456789abcdef";
        name[14 + 2*i] = digits[suffix[i] >> 4];
        name[15 + 2*i] = digits[suffix[i] & 15];
    }
    identity_path_t target, path;
    if (!identity_path(target, "device_creds.json") || !identity_path(path, name)) return false;
#ifdef _WIN32
    int fd = _wopen(path, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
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
        ok = MoveFileExW(path, target, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
        ok = rename(path, target) == 0;
#endif
    }
    if (!ok) remove_file(path);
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
    identity_path_t target;
    return identity_path(target, "device_creds.json") && (remove_file(target) == 0 || errno == ENOENT);
}
