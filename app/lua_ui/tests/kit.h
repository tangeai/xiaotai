/* SPDX-License-Identifier: MIT */
/* 主机测试支撑：LVGL + 虚拟时间 + 模拟触摸 + 真实 ui_contract 接口的假数据。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"
#include "xiaotai/ui_contract.h"

/* 开一块 w x h 的 RGB565 屏；局部刷新，缓冲 = w * 40 行，和小内存板一致。 */
lv_display_t *kit_open(int w, int h);
void kit_run(uint32_t ms);                 /* 虚拟时间推进，每步 16 ms */
void kit_skip(uint32_t ms);                /* 一下子过去这么久，LVGL 没机会跑 */
void kit_touch(int x, int y, bool down);   /* 改触点；之后要 kit_run */
void kit_tap(int x, int y);                /* 按 60 ms 再放开 60 ms */
uint16_t kit_pixel(int x, int y);          /* 屏上这一点现在的 RGB565 */
const lv_font_t *kit_font(int px, bool bold); /* LVGL 自带字体，中文会是方框，不影响测试 */

/* 业务假数据。UI 代码照常调 xiaotai_ui_snapshot()/contact()/room_member()/post()。 */
typedef enum {
    KIT_IDLE, KIT_OFFLINE, KIT_SETUP, KIT_BINDING, KIT_LISTENING, KIT_THINKING, KIT_SPEAKING,
    KIT_INCOMING, KIT_DIALING, KIT_TALKING, KIT_VIDEO, KIT_ENDED, KIT_ROOM, KIT_ROOM_TALK, KIT_MUTED,
    KIT_STATES
} kit_state_t;
extern const char *const kit_state_name[KIT_STATES];
xiaotai_ui_snapshot_t *kit_snap(void);     /* 可直接改；改完调 kit_bump() */
void kit_bump(void);                       /* revision + 1 */
void kit_state(kit_state_t s);             /* 切到一个典型场景并 bump */
void kit_refuse(unsigned n);                /* 接下来 n 个动作回答「忙」，不计入收到的动作 */
unsigned kit_posts(void);                  /* 收到的动作数 */
xiaotai_ui_request_t kit_last_post(void);

/* 与机器忙闲无关的绘制开销 */
typedef struct {
    uint32_t refreshes, flushes;           /* 有内容的刷新次数、送屏块数 */
    uint64_t pixels;                       /* 送屏像素总数 */
    uint32_t max_pixels;                   /* 单次刷新最多像素 */
    uint32_t mem_used, mem_peak;           /* LVGL 堆，字节（含预览字体缓存） */
} kit_stats_t;
void kit_stats_reset(void);
kit_stats_t kit_stats(void);
