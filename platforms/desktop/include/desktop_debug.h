#pragma once
#include <SDL3/SDL.h>

enum { DBG_AUDIO_TX, DBG_AUDIO_RX, DBG_VIDEO_TX, DBG_VIDEO_RX, DBG_KINDS };
void desktop_debug_packet(int kind, unsigned codec, const void *data, unsigned bytes);
bool desktop_debug_snapshot(SDL_Surface *frame, bool native);
void desktop_debug_video(bool tx, bool rx);
void desktop_debug_begin(Uint32 generation);
void desktop_debug_finish(Uint32 generation);
void desktop_debug_end(void);
void desktop_debug_reset(void);
bool desktop_debug_wide(void);
bool desktop_debug_paused(void);
void desktop_debug_sdk(bool loaded, bool levels);
int desktop_debug_log_level(void);
const char *desktop_debug_command(const char *name, const char *arg, bool busy, bool device_video, char *out,
                                  size_t size);
