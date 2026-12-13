#pragma once
#include <SDL3/SDL.h>
#include <stdio.h>

enum { DESKTOP_LOG_LIMIT = 1024 * 1024 };
typedef struct {
    FILE *stream;
    char directory[4096], path[4096], previous[4096];
} desktop_log_file_t;

bool desktop_log_open(desktop_log_file_t *file, const char *directory);
bool desktop_log_start(desktop_log_file_t *file);
void desktop_log_write(desktop_log_file_t *file, const char *line);
void desktop_log_close(desktop_log_file_t *file);
