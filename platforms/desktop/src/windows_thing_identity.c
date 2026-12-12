#include "desktop_thing_identity.h"

#include <SDL3/SDL.h>
#include <windows.h>
#include <wincrypt.h>

static char *identity_path(void)
{
    char *directory = SDL_GetPrefPath("Tange", "XiaoTai Desktop");
    char *path = NULL;
    if (directory) SDL_asprintf(&path, "%sthing-connect.dpapi", directory);
    SDL_free(directory);
    return path;
}

desktop_identity_result_t desktop_identity_load(desktop_thing_identity_t *identity)
{
    char *path = identity_path();
    if (!path) return DESKTOP_IDENTITY_ERROR;
    wchar_t *wide = (wchar_t *)SDL_iconv_string("UTF-16LE", "UTF-8", path, SDL_strlen(path) + 1);
    if (!wide) {
        SDL_free(path);
        return DESKTOP_IDENTITY_ERROR;
    }
    const DWORD attributes = GetFileAttributesW(wide);
    const DWORD error = attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
    SDL_free(wide);
    size_t size = 0;
    unsigned char *ciphertext = error == ERROR_SUCCESS ? SDL_LoadFile(path, &size) : NULL;
    SDL_free(path);
    if (error == ERROR_FILE_NOT_FOUND) return DESKTOP_IDENTITY_MISSING;
    if (!ciphertext || size > 4096) {
        SDL_free(ciphertext);
        return DESKTOP_IDENTITY_ERROR;
    }
    DATA_BLOB encrypted = {.cbData = (DWORD)size, .pbData = ciphertext};
    DATA_BLOB plaintext = {0};
    bool valid = false;
    if (CryptUnprotectData(&encrypted, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &plaintext)) {
        valid = desktop_identity_decode(identity, plaintext.pbData, plaintext.cbData);
        SecureZeroMemory(plaintext.pbData, plaintext.cbData);
        LocalFree(plaintext.pbData);
    }
    SDL_free(ciphertext);
    return valid ? DESKTOP_IDENTITY_FOUND : DESKTOP_IDENTITY_ERROR;
}

bool desktop_identity_save(const desktop_thing_identity_t *identity)
{
    if (!desktop_identity_valid(identity)) return false;
    DATA_BLOB record = {.cbData = sizeof(*identity), .pbData = (BYTE *)identity};
    DATA_BLOB encrypted = {0};
    if (!CryptProtectData(&record, L"XiaoTai Desktop", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &encrypted))
        return false;
    char *path = identity_path(), *temporary = NULL;
    bool saved = false;
    if (path && SDL_asprintf(&temporary, "%s.%llu.tmp", path,
                             (unsigned long long)SDL_GetPerformanceCounter()) > 0) {
        saved = SDL_SaveFile(temporary, encrypted.pbData, encrypted.cbData) && SDL_RenamePath(temporary, path);
        if (!saved) SDL_RemovePath(temporary);
    }
    SDL_free(temporary);
    SDL_free(path);
    LocalFree(encrypted.pbData);
    return saved;
}

bool desktop_identity_clear(void)
{
    char *path = identity_path();
    if (!path) return false;
    SDL_PathInfo info;
    bool cleared = true;
    if (SDL_GetPathInfo(path, &info)) cleared = SDL_RemovePath(path);
    SDL_free(path);
    return cleared;
}
