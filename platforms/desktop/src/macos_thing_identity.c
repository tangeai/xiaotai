#include "desktop_thing_identity.h"

#include <Security/Security.h>
#include <openssl/crypto.h>
#include <string.h>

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
    CFMutableDictionaryRef query = query_identity();
    if (!query) return DESKTOP_IDENTITY_ERROR;
    CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
    CFTypeRef answer = NULL;
    const OSStatus status = SecItemCopyMatching(query, &answer);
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
    OSStatus status = update ? SecItemUpdate(query, update) : errSecAllocate;
    if (status == errSecItemNotFound) {
        CFDictionarySetValue(query, kSecValueData, record);
        status = SecItemAdd(query, NULL);
    }
    if (update) CFRelease(update);
    CFRelease(record);
    CFRelease(query);
    return status == errSecSuccess;
}

bool desktop_identity_clear(void)
{
    CFMutableDictionaryRef query = query_identity();
    if (!query) return false;
    const OSStatus status = SecItemDelete(query);
    CFRelease(query);
    return status == errSecSuccess || status == errSecItemNotFound;
}
