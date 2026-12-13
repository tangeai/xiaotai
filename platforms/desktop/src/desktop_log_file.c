#include "desktop_log_file.h"
#include "desktop_paths.h"
#include <time.h>

void desktop_log_close(desktop_log_file_t *file)
{
    if (file->stream) SDL_CloseIO(file->stream);
    file->stream = NULL;
}

static bool rotate(desktop_log_file_t *file)
{
    desktop_log_close(file);
    SDL_PathInfo info;
    if (SDL_GetPathInfo(file->previous, &info) && !SDL_RemovePath(file->previous)) return false;
    if (!SDL_RenamePath(file->path, file->previous)) return false;
    file->stream = SDL_IOFromFile(file->path, "ab");
    return file->stream != NULL;
}

/* Only the UI thread touches the files. SDL uses Unicode paths on Windows. */
void desktop_log_write(desktop_log_file_t *file, const char *line)
{
    if (!file->stream) return;
    size_t length = strlen(line);
    Sint64 size = SDL_GetIOSize(file->stream);
    if (size < 0 || length > DESKTOP_LOG_LIMIT) {
        desktop_log_close(file);
        return;
    }
    if (size + length > DESKTOP_LOG_LIMIT && !rotate(file)) return;
    if (SDL_WriteIO(file->stream, line, length) != length || !SDL_FlushIO(file->stream))
        desktop_log_close(file);
}

bool desktop_log_open(desktop_log_file_t *file, const char *directory)
{
    if (!directory || !*directory || !SDL_CreateDirectory(directory) ||
        SDL_snprintf(file->path, sizeof(file->path), "%s" DESKTOP_SEP "xiaotai.log",
                     directory) >= (int)sizeof(file->path) ||
        SDL_snprintf(file->previous, sizeof(file->previous), "%s" DESKTOP_SEP "xiaotai.previous.log",
                     directory) >= (int)sizeof(file->previous)) return false;
    /* An old build might already have exceeded the limit before upgrading. */
    SDL_PathInfo info;
    if (SDL_GetPathInfo(file->previous, &info) && info.type == SDL_PATHTYPE_FILE &&
        info.size > DESKTOP_LOG_LIMIT && !SDL_RemovePath(file->previous)) return false;
    if (SDL_GetPathInfo(file->path, &info) && info.type == SDL_PATHTYPE_FILE &&
        info.size > DESKTOP_LOG_LIMIT && !SDL_RemovePath(file->path)) return false;
    file->stream = SDL_IOFromFile(file->path, "ab");
    if (!file->stream) return false;
    SDL_strlcpy(file->directory, directory, sizeof(file->directory));
    char line[4352], stamp[32] = "";
    time_t now = time(NULL);
    struct tm *date = localtime(&now);
    if (date) strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", date);
    SDL_snprintf(line, sizeof(line), "%s [INFO] starter_product: log=%s\n", stamp, file->path);
    desktop_log_write(file, line);
    return file->stream != NULL;
}

bool desktop_log_start(desktop_log_file_t *file)
{
    char root[4096], directory[4096];
    if (desktop_root(root) &&
        SDL_snprintf(directory, sizeof(directory), "%s" DESKTOP_SEP "logs", root) < (int)sizeof(directory) &&
        desktop_log_open(file, directory)) return true;
#ifdef _WIN32
    const char *home = SDL_getenv("LOCALAPPDATA");
    const char *suffix = "\\XiaoTai\\logs";
#else
    const char *home = SDL_getenv("HOME");
    const char *suffix = "/Library/Logs/XiaoTai";
#endif
    return home && *home &&
        SDL_snprintf(directory, sizeof(directory), "%s%s", home, suffix) < (int)sizeof(directory) &&
        desktop_log_open(file, directory);
}
