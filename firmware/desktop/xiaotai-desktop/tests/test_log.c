#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "desktop_log_file.h"

int main(int argc, char **argv)
{
    assert(argc == 2);
    desktop_log_file_t file = {0};
    assert(desktop_log_open(&file, argv[1]));
    FILE *reader = fopen(file.path, "rb");
    char header[4352];
    assert(reader && fgets(header, sizeof(header), reader) && strstr(header, file.path));
    fclose(reader);
    char row[4097];
    memset(row, 'x', sizeof(row));
    row[4095] = '\n';
    row[4096] = 0;
    for (int i = 0; i < 600; ++i) desktop_log_write(&file, row);
    desktop_log_write(&file, "last event\n");
    desktop_log_close(&file);
    SDL_PathInfo current, previous;
    assert(SDL_GetPathInfo(file.path, &current) && current.size <= DESKTOP_LOG_LIMIT);
    assert(SDL_GetPathInfo(file.previous, &previous) && previous.size == DESKTOP_LOG_LIMIT);
    char *data = SDL_LoadFile(file.path, NULL);
    assert(data && strstr(data, "last event"));
    SDL_free(data);
    assert(SDL_RemovePath(file.path) && SDL_RemovePath(file.previous));
    return 0;
}
