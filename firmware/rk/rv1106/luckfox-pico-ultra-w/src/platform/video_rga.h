#ifndef VIDEO_RGA_H
#define VIDEO_RGA_H
#include <stddef.h>
#include <stdint.h>

/* Worker-owned optional backend. No global RK_MPI, camera, audio or UI access.
 * BGRA 320x240, centre crop 170x240, rotate 90 degrees clockwise, then
 * scale to the 720x512 call viewport. Other profiles use the CPU path. */
typedef struct VideoRga VideoRga;
int video_rga_open(VideoRga **out);
int video_rga_fit(VideoRga *context, const uint32_t *source, size_t source_bytes,
                  unsigned char *destination, size_t destination_bytes);
void video_rga_close(VideoRga *context);
#endif
