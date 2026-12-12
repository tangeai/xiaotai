#include "desktop_thing_identity.h"

#include <Security/Security.h>
#include <openssl/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool test_identity_path(char *out, size_t capacity)
{
    const char *dir = getenv("XIAOTAI_DESKTOP_TEST_PROFILE");
    if (!dir || !*dir) return false;
    const size_t len = strlen(dir);
    const int n = snprintf(out, capacity, "%s%sidentity.bin", dir,
                           (len > 0 && dir[len - 1] == '/') ? "" : "/");
    return n > 0 && (size_t)n < capacity;
}

static CFMutableDictionaryRef query_identity(void)
{
    CFMutableDictionaryRef query = CFDictionaryCreateMutable(NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (query) {
        CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
        CFDictionarySetValue(query, kSecAttrService, CFSTR("ai.tange.xiaotai.desktop"));
        CFDictionarySetValue(query, kSecAttrAccount, CFSTR("thing-connect"));
    }
    return query;
}

desktop_identity_result_t desktop_identity_load(desktop_thing_identity_t *identity)
{
    char test_path[1024];
    if (test_identity_path(test_path, sizeof(test_path))) {
        FILE *fp = fopen(test_path, "rb");
        if (!fp) return DESKTOP_IDENTITY_MISSING;
        uint8_t buf[sizeof(*identity) + 16];
        const size_t rd = fread(buf, 1, sizeof(buf), fp);
        fclose(fp);
        const bool ok = desktop_identity_decode(identity, buf, rd);
        OPENSSL_cleanse(buf, sizeof(buf));
        return ok ? DESKTOP_IDENTITY_FOUND : DESKTOP_IDENTITY_ERROR;
    }
    CFMutableDictionaryRef query = query_identity();
    if (!query) return DESKTOP_IDENTITY_ERROR;
    CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
    CFTypeRef answer = NULL;
    /* Legacy login.keychain-db ACL prompts block background worker threads
     * indefinitely when upgrading between ad-hoc signed local builds. Disable
     * modal CDSA interaction around the lookup so ACL mismatches fail fast and
     * surface the explicit Reset action instead of hanging "连接中...". */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    Boolean previous_allowed = true;
    (void)SecKeychainGetUserInteractionAllowed(&previous_allowed);
    (void)SecKeychainSetUserInteractionAllowed(false);
    const OSStatus status = SecItemCopyMatching(query, &answer);
    (void)SecKeychainSetUserInteractionAllowed(previous_allowed);
#pragma clang diagnostic pop
    CFRelease(query);
    if (status == errSecItemNotFound) return DESKTOP_IDENTITY_MISSING;
    if (status != errSecSuccess || !answer) return DESKTOP_IDENTITY_ERROR;
    const bool valid = CFGetTypeID(answer) == CFDataGetTypeID() &&
        desktop_identity_decode(identity, CFDataGetBytePtr(answer), (size_t)CFDataGetLength(answer));
    CFRelease(answer);
    return valid ? DESKTOP_IDENTITY_FOUND : DESKTOP_IDENTITY_ERROR;
}

bool desktop_identity_save(const desktop_thing_identity_t *identity)
{
    if (!desktop_identity_valid(identity)) return false;
    char test_path[1024];
    if (test_identity_path(test_path, sizeof(test_path))) {
        FILE *fp = fopen(test_path, "wb");
        if (!fp) return false;
        const size_t wr = fwrite(identity, 1, sizeof(*identity), fp);
        return fclose(fp) == 0 && wr == sizeof(*identity);
    }
    CFMutableDictionaryRef query = query_identity();
    if (!query) return false;
    CFDataRef record = CFDataCreateWithBytesNoCopy(NULL,
        (const UInt8 *)identity, sizeof(*identity), kCFAllocatorNull);
    if (!record) {
        CFRelease(query);
        return false;
    }
    const void *keys[] = {kSecValueData};
    const void *values[] = {record};
    CFDictionaryRef update = CFDictionaryCreate(NULL, keys, values, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    Boolean previous_allowed = true;
    (void)SecKeychainGetUserInteractionAllowed(&previous_allowed);
    (void)SecKeychainSetUserInteractionAllowed(false);
    OSStatus status = update ? SecItemUpdate(query, update) : errSecAllocate;
    if (status == errSecItemNotFound) {
        CFDictionarySetValue(query, kSecValueData, record);
        status = SecItemAdd(query, NULL);
    }
    (void)SecKeychainSetUserInteractionAllowed(previous_allowed);
#pragma clang diagnostic pop
    if (update) CFRelease(update);
    CFRelease(record);
    CFRelease(query);
    return status == errSecSuccess;
}

bool desktop_identity_clear(void)
{
    char test_path[1024];
    if (test_identity_path(test_path, sizeof(test_path))) {
        return unlink(test_path) == 0 || access(test_path, F_OK) != 0;
    }
    CFMutableDictionaryRef query = query_identity();
    if (!query) return false;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    Boolean previous_allowed = true;
    (void)SecKeychainGetUserInteractionAllowed(&previous_allowed);
    (void)SecKeychainSetUserInteractionAllowed(false);
    const OSStatus status = SecItemDelete(query);
    (void)SecKeychainSetUserInteractionAllowed(previous_allowed);
#pragma clang diagnostic pop
    CFRelease(query);
    return status == errSecSuccess || status == errSecItemNotFound;
}
