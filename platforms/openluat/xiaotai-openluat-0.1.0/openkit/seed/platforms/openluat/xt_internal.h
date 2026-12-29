#ifndef XT_INTERNAL_H
#define XT_INTERNAL_H
#include "xt_services.h"
void xt_report(const char *label,int32_t value);
extern const xt_services_t xt_services;
extern const xiaotai_board_camera_adapter_t xt_cam;
extern const xiaotai_board_audio_adapter_t xt_audio;
extern volatile xt_counters_t xt_counts;
int xt_screen_init(void);
int xt_screen_light(int enabled);
int xt_screen_write(int x, int y, int w, int h, const uint16_t *rgb);
int xt_launch(void);
uint32_t xt_base_crc(void);
int xt_pin(unsigned pin,unsigned high);
extern const xt_video_t xt_video;
#endif
