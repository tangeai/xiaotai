#include "desktop_thing_identity.h"

#include <Security/Security.h>
#include <SDL3/SDL_log.h>
#include <openssl/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

static desktop_identity_result_t read_identity(desktop_thing_identity_t *identity,bool interactive)
{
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
    if (!interactive) (void)SecKeychainSetUserInteractionAllowed(false);
    const OSStatus status = SecItemCopyMatching(query, &answer);
    if (!interactive) (void)SecKeychainSetUserInteractionAllowed(previous_allowed);
#pragma clang diagnostic pop
    CFRelease(query);
    if (status == errSecItemNotFound) return DESKTOP_IDENTITY_MISSING;
    if (status != errSecSuccess || !answer) {
        SDL_LogError(SDL_LOG_CATEGORY_CUSTOM, "Keychain read failed OSStatus=%d%s",
                     (int)status, status==errSecInteractionNotAllowed ? " (interaction required)" : "");
        return DESKTOP_IDENTITY_ERROR;
    }
    const bool valid = CFGetTypeID(answer) == CFDataGetTypeID() &&
        desktop_identity_decode(identity, CFDataGetBytePtr(answer), (size_t)CFDataGetLength(answer));
    CFRelease(answer);
    if (!valid) SDL_LogError(SDL_LOG_CATEGORY_CUSTOM, "Keychain identity format invalid");
    return valid ? DESKTOP_IDENTITY_FOUND : DESKTOP_IDENTITY_ERROR;
}

desktop_identity_result_t desktop_identity_load(desktop_thing_identity_t *identity)
{
    return read_identity(identity,false);
}

desktop_identity_result_t desktop_identity_authorize(desktop_thing_identity_t *identity)
{
    return read_identity(identity,true);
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
    if (status!=errSecSuccess)
        SDL_LogError(SDL_LOG_CATEGORY_CUSTOM, "Keychain save failed OSStatus=%d",(int)status);
    return status == errSecSuccess;
}

bool desktop_identity_clear(void)
{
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
    if (status!=errSecSuccess && status!=errSecItemNotFound)
        SDL_LogError(SDL_LOG_CATEGORY_CUSTOM, "Keychain clear failed OSStatus=%d",(int)status);
    return status == errSecSuccess || status == errSecItemNotFound;
}
