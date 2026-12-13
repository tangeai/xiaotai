#pragma once
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#define DESKTOP_SEP "\\"
#else
#ifdef __APPLE__
#include <mach-o/dyld.h>
#else
#include <unistd.h>
#endif
#include <stdlib.h>
#include <stdint.h>
#define DESKTOP_SEP "/"
#endif

/* Resolve from the executable even when a launcher sets a different cwd. */
static inline bool desktop_root(char root[4096])
{
#ifdef _WIN32
    wchar_t executable[4096];
    DWORD n = GetModuleFileNameW(NULL, executable, 4096);
    if (!n || n >= 4096 || !WideCharToMultiByte(CP_UTF8, 0, executable, -1, root, 4096, NULL, NULL))
        return false;
#elif defined(__APPLE__)
    char executable[4096];
    uint32_t n = sizeof(executable);
    if (_NSGetExecutablePath(executable, &n) || !realpath(executable, root)) return false;
    char *bundle = strstr(root, ".app/Contents/MacOS/");
    if (bundle) *bundle = 0;
#else
    ssize_t n = readlink("/proc/self/exe", root, 4096);
    if (n <= 0 || n >= 4096) return false;
    root[n] = 0;
#endif
    char *slash = strrchr(root, DESKTOP_SEP[0]);
    if (!slash) return false;
    *slash = 0;
    return true;
}
