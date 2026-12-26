// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "xt_linux.h"
#include <cjson/cJSON.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define VQE_MAX_BYTES (64u * 1024u)
#define JSON_MAX_DEPTH 16

static int invalid(const char *reason) {
    fprintf(stderr, "Configuration invalid: %s\n", reason);
    return -1;
}
static int hex_digit(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static int whitespace(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}
static int digit(unsigned char c) { return c >= '0' && c <= '9'; }

/* cJSON supplies the grammar/tree parser; this pass rejects permissive numeric
 * and string forms, bounds recursion before allocation, and prevents NUL
 * truncation. This keeps the device_protocol_parse guards with a local 64KiB
 * limit, rather than weakening the protocol's 16KiB network-message limit. */
static int json_lexical(const unsigned char *s, size_t n) {
    size_t i = 0;
    int depth = 0;
    while (i < n) {
        unsigned char c = s[i++];
        if (whitespace(c) || c == ':' || c == ',') continue;
        if (c == '{' || c == '[') { if (++depth > JSON_MAX_DEPTH) return 0; continue; }
        if (c == '}' || c == ']') { if (--depth < 0) return 0; continue; }
        if (c == '"') {
            int closed = 0;
            while (i < n) {
                c = s[i++];
                if (c == '"') { closed = 1; break; }
                if (c < 0x20) return 0;
                if (c == '\\') {
                    if (i >= n) return 0;
                    c = s[i++];
                    if (strchr("\"\\/bfnrt", c)) continue;
                    if (c != 'u' || n - i < 4) return 0;
                    unsigned value = 0;
                    for (int k = 0; k < 4; ++k) {
                        int h = hex_digit(s[i++]);
                        if (h < 0) return 0;
                        value = value * 16u + (unsigned)h;
                    }
                    if (!value) return 0;
                    /* cJSON also rejects unpaired UTF-16 surrogate escapes. */
                } else if (c >= 0x80) {
                    unsigned value, min_value;
                    size_t continuation;
                    if (c >= 0xc2 && c <= 0xdf) { continuation = 1; value = c & 31u; min_value = 0x80; }
                    else if (c >= 0xe0 && c <= 0xef) { continuation = 2; value = c & 15u; min_value = 0x800; }
                    else if (c >= 0xf0 && c <= 0xf4) { continuation = 3; value = c & 7u; min_value = 0x10000; }
                    else return 0;
                    if (n - i < continuation) return 0;
                    for (size_t k = 0; k < continuation; ++k) {
                        c = s[i++];
                        if ((c & 0xc0u) != 0x80u) return 0;
                        value = value * 64u + (c & 63u);
                    }
                    if (value < min_value || value > 0x10ffff ||
                        (value >= 0xd800 && value <= 0xdfff)) return 0;
                }
            }
            if (!closed) return 0;
            continue;
        }
        if (c == '-' || digit(c)) {
            size_t start = i - 1;
            i = start;
            if (s[i] == '-' && ++i == n) return 0;
            if (s[i] == '0') ++i;
            else {
                if (s[i] < '1' || s[i] > '9') return 0;
                while (i < n && digit(s[i])) ++i;
            }
            if (i < n && s[i] == '.') {
                if (++i == n || !digit(s[i])) return 0;
                while (i < n && digit(s[i])) ++i;
            }
            if (i < n && (s[i] == 'e' || s[i] == 'E')) {
                if (++i == n) return 0;
                if (s[i] == '+' || s[i] == '-') { if (++i == n) return 0; }
                if (!digit(s[i])) return 0;
                while (i < n && digit(s[i])) ++i;
            }
            if (i < n && !whitespace(s[i]) && !strchr(",]}", s[i])) return 0;
            /* Do not let underflow turn a nonzero reference selector into 0. */
            errno = 0;
            char *end;
            double value = strtod((const char *)s + start, &end);
            if (end != (const char *)s + i || errno == ERANGE || !isfinite(value)) return 0;
            continue;
        }
        const char *literal = c == 't' ? "true" : c == 'f' ? "false" : c == 'n' ? "null" : NULL;
        if (!literal) return 0;
        size_t length = strlen(literal);
        if (n - (i - 1) < length || memcmp(s + i - 1, literal, length)) return 0;
        i += length - 1;
    }
    return depth == 0;
}
static int unique_keys(const cJSON *node) {
    for (const cJSON *a = node->child; a; a = a->next) {
        if (cJSON_IsObject(node)) {
            for (const cJSON *b = a->next; b; b = b->next)
                if (a->string && b->string && !strcmp(a->string, b->string)) return 0;
        }
        if ((cJSON_IsObject(a) || cJSON_IsArray(a)) && !unique_keys(a)) return 0;
    }
    return 1;
}
static cJSON *read_vqe(const char *path) {
    if (!path || !*path) { invalid("VQE file path is missing"); return NULL; }
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) { invalid("VQE file cannot be opened"); return NULL; }
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        (uint64_t)st.st_size > VQE_MAX_BYTES) {
        close(fd); invalid("VQE must be a nonempty regular file of at most 64 KiB"); return NULL;
    }
    unsigned char *data = malloc(VQE_MAX_BYTES + 1);
    if (!data) { close(fd); invalid("VQE validation allocation failed"); return NULL; }
    size_t used = 0;
    int error = 0;
    while (used <= VQE_MAX_BYTES) {
        ssize_t got = read(fd, data + used, VQE_MAX_BYTES + 1 - used);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) { error = 1; break; }
        if (!got) break;
        used += (size_t)got;
    }
    close(fd);
    cJSON *root = NULL;
    if (!error && used && used <= VQE_MAX_BYTES && !memchr(data, 0, used)) {
        data[used] = 0;
        if (json_lexical(data, used)) root = cJSON_ParseWithLengthOpts((char *)data, used + 1, NULL, 1);
    }
    free(data);
    if (!root || !cJSON_IsObject(root) || !unique_keys(root)) {
        cJSON_Delete(root);
        invalid("VQE is not a strict JSON object (size, syntax, depth or duplicate key)");
        return NULL;
    }
    return root;
}
static int validate_ca(const char *path) {
    if (!path || !*path) return invalid("CA bundle path is missing");
    /* Reject devices/FIFOs before the OpenSSL loader opens the path. */
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return invalid("CA bundle cannot be opened");
    struct stat st;
    int regular = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0;
    close(fd);
    if (!regular) return invalid("CA bundle must be a nonempty regular file");
    ERR_clear_error();
    SSL_CTX *context = SSL_CTX_new(TLS_client_method());
    if (!context) { ERR_clear_error(); return invalid("TLS context allocation failed"); }
    int loaded = SSL_CTX_load_verify_locations(context, path, NULL);
    SSL_CTX_free(context);
    ERR_clear_error();
    return loaded == 1 ? 0 : invalid("CA bundle cannot be parsed as trusted certificates");
}
int xt_linux_config_validate(const char *ca_file, const char *vqe_file) {
    if (validate_ca(ca_file)) return -1;
    cJSON *root = read_vqe(vqe_file);
    if (!root) return -1;
    const cJSON *skv = cJSON_GetObjectItemCaseSensitive(root, "skv_configs");
    const cJSON *aec = cJSON_GetObjectItemCaseSensitive(skv, "aec");
    const cJSON *status = cJSON_GetObjectItemCaseSensitive(aec, "status");
    const cJSON *reference = cJSON_GetObjectItemCaseSensitive(aec, "drop_ref_channel");
    const char *reason = NULL;
    if (!cJSON_IsObject(skv) || !cJSON_IsObject(aec)) reason = "VQE requires skv_configs.aec objects";
    else if (!cJSON_IsString(status) || strcmp(status->valuestring, "enable"))
        reason = "VQE skv_configs.aec.status must be enable";
    else if (!cJSON_IsNumber(reference) || reference->valuedouble != 0.0)
        reason = "VQE skv_configs.aec.drop_ref_channel must be numeric zero";
    cJSON_Delete(root);
    return reason ? invalid(reason) : 0;
}
